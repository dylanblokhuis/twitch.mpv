#import "TWChat.h"
#import <os/lock.h>
#import <time.h>

static const NSUInteger kMaxPending = 1000;      // events waiting for the main queue
static const NSUInteger kDrainBatch = 100;       // events delivered per main queue turn
static const NSInteger kMaxFrameBytes = 1 << 20;
static const double kTick = 5, kJoinTimeout = 15, kIdleBeforePing = 15, kPongTimeout = 10;
static const double kMaxBackoff = 30, kHealthyUptime = 30;

// Keeps counting while the Mac sleeps, so a dead socket is noticed right after wake.
static double Now(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1e9; }

#pragma mark - IRC parsing

// Compares UTF-16 units. NSString's default search honours grapheme clusters, so it would miss a
// delimiter that is followed by a combining mark.
static NSUInteger Find(NSString *s, unichar c, NSUInteger from, NSUInteger end) {
    CFStringInlineBuffer buffer;
    if (from >= end) return NSNotFound;
    CFStringInitInlineBuffer((__bridge CFStringRef)s, &buffer, CFRangeMake(from, end - from));
    for (NSUInteger i = 0; i < end - from; i++)
        if (CFStringGetCharacterFromInlineBuffer(&buffer, i) == c) return from + i;
    return NSNotFound;
}

static void Split(NSString *s, unichar separator, void (^body)(NSString *part)) {
    NSUInteger start = 0, length = s.length;
    while (start < length) {
        NSUInteger end = Find(s, separator, start, length);
        if (end == NSNotFound) end = length;
        if (end > start) body([s substringWithRange:NSMakeRange(start, end - start)]);
        start = end + 1;
    }
}

static BOOL IsNumber(NSString *s) {
    if (!s.length || s.length > 18) return NO;
    for (NSUInteger i = 0; i < s.length; i++) {
        unichar c = [s characterAtIndex:i];
        if (c < '0' || c > '9') return NO;
    }
    return YES;
}

static NSString *Unescape(NSString *s) {
    if (Find(s, '\\', 0, s.length) == NSNotFound) return s;
    NSMutableString *out = [NSMutableString stringWithCapacity:s.length];
    for (NSUInteger i = 0; i < s.length; i++) {
        unichar c = [s characterAtIndex:i];
        if (c == '\\') {
            if (++i == s.length) break;
            c = [s characterAtIndex:i];
            switch (c) {
                case ':': c = ';'; break;
                case 's': c = ' '; break;
                case 'r': c = '\r'; break;
                case 'n': c = '\n'; break;
            }
        }
        CFStringAppendCharacters((__bridge CFMutableStringRef)out, &c, 1);
    }
    return out;
}

static NSString *ParseColor(NSString *s) {
    if (s.length != 7 || [s characterAtIndex:0] != '#') return @"";
    for (NSUInteger i = 1; i < 7; i++) {
        unichar c = [s characterAtIndex:i];
        if (c > 127 || !isxdigit(c)) return @"";
    }
    return s;
}

// One "setID/version", e.g. "H1Z1_1/1" or "predictions/blue-1".
static BOOL IsBadge(NSString *s) {
    NSUInteger length = s.length, slash = NSNotFound;
    if (length > 128) return NO;
    for (NSUInteger i = 0; i < length; i++) {
        unichar c = [s characterAtIndex:i];
        if (c == '/') {
            if (slash != NSNotFound) return NO;
            slash = i;
        } else if (c > 127 || (!isalnum(c) && c != '_' && c != '-')) return NO;
    }
    return slash != NSNotFound && slash > 0 && slash + 1 < length;
}

static NSArray<NSString *> *ParseBadges(NSString *tag) {
    if (!tag.length) return @[];
    NSMutableArray *badges = [NSMutableArray array];
    Split(tag, ',', ^(NSString *badge) { if (IsBadge(badge)) [badges addObject:badge]; });
    return badges;
}

// "25:0-4,6-10/emotesv2_x:12-15". Twitch counts code points and NSRange counts UTF-16 units.
static NSDictionary<NSValue *, NSString *> *ParseEmotes(NSString *tag, NSString *text) {
    if (!tag.length || !text.length) return @{};
    NSUInteger length = text.length, points = 0;
    NSMutableData *map = [NSMutableData dataWithLength:(length + 1) * sizeof(NSUInteger)];
    NSUInteger *offsets = map.mutableBytes;
    for (NSUInteger i = 0; i < length; i++)
        if (!CFStringIsSurrogateLowCharacter([text characterAtIndex:i])) offsets[points++] = i;
    offsets[points] = length;

    NSMutableDictionary *emotes = [NSMutableDictionary dictionary];
    NSMutableIndexSet *used = [NSMutableIndexSet indexSet];
    Split(tag, '/', ^(NSString *entry) {
        NSUInteger colon = Find(entry, ':', 0, entry.length);
        if (colon == NSNotFound || colon == 0) return;
        NSString *emoteID = [entry substringToIndex:colon];
        Split([entry substringFromIndex:colon + 1], ',', ^(NSString *span) {
            NSUInteger dash = Find(span, '-', 0, span.length);
            if (dash == NSNotFound) return;
            NSString *first = [span substringToIndex:dash], *last = [span substringFromIndex:dash + 1];
            if (!IsNumber(first) || !IsNumber(last)) return;
            NSUInteger from = (NSUInteger)first.longLongValue, to = (NSUInteger)last.longLongValue;
            if (from > to || to >= points) return;
            NSRange range = NSMakeRange(offsets[from], offsets[to + 1] - offsets[from]);
            if ([used intersectsIndexesInRange:range]) return;
            [used addIndexesInRange:range];
            emotes[[NSValue valueWithRange:range]] = emoteID;
        });
    });
    return emotes;
}

@interface TWChatLine : NSObject {
@public
    NSDictionary<NSString *, NSString *> *tags;  // values still escaped
    NSString *login, *command, *target;
    NSString *trailing;  // nil if absent
}
@end
@implementation TWChatLine
@end

static TWChatLine *ParseLine(NSString *s) {
    TWChatLine *line = [TWChatLine new];
    NSUInteger at = 0, end = s.length;
    if (at < end && [s characterAtIndex:at] == '@') {
        NSUInteger space = Find(s, ' ', at, end);
        if (space == NSNotFound) return nil;
        NSMutableDictionary *tags = [NSMutableDictionary dictionaryWithCapacity:20];
        Split([s substringWithRange:NSMakeRange(1, space - 1)], ';', ^(NSString *tag) {
            NSUInteger equals = Find(tag, '=', 0, tag.length);
            if (equals != NSNotFound && equals + 1 < tag.length)
                tags[[tag substringToIndex:equals]] = [tag substringFromIndex:equals + 1];
        });
        line->tags = tags;
        at = space + 1;
    }
    if (at < end && [s characterAtIndex:at] == ':') {
        NSUInteger space = Find(s, ' ', at, end);
        if (space == NSNotFound) return nil;
        NSUInteger bang = Find(s, '!', at, space);
        if (bang != NSNotFound) line->login = [s substringWithRange:NSMakeRange(at + 1, bang - at - 1)];
        at = space + 1;
    }
    for (NSUInteger index = 0; at < end; index++) {
        if (index && [s characterAtIndex:at] == ':') {
            line->trailing = [s substringFromIndex:at + 1];
            break;
        }
        NSUInteger space = Find(s, ' ', at, end);
        if (space == NSNotFound) space = end;
        NSString *word = [s substringWithRange:NSMakeRange(at, space - at)];
        if (index == 0) line->command = word;
        else if (index == 1) line->target = word;
        else line->trailing = word;  // a last parameter may omit its colon
        at = space + 1;
    }
    return line->command.length ? line : nil;
}

@implementation TWChatMessage

- (instancetype)initWithLine:(TWChatLine *)line {
    if (!(self = [super init])) return nil;
    NSDictionary<NSString *, NSString *> *tags = line->tags;
    NSString *text = line->trailing ?: @"", *prefix = @"\001ACTION ";
    if ([text rangeOfString:prefix options:NSLiteralSearch | NSAnchoredSearch].length) {
        _action = YES;
        text = [text substringFromIndex:prefix.length];
        if (text.length && [text characterAtIndex:text.length - 1] == 1)
            text = [text substringToIndex:text.length - 1];
    }
    if ([text containsString:@"\U000E0002"])
        text = [text stringByReplacingOccurrencesOfString:@"\U000E0002" withString:@"\u200D"];
    if ([text hasSuffix:@"\U000E0000"]) text = [text substringToIndex:text.length - 2];
    _text = [text copy];
    NSString *name = [Unescape(tags[@"display-name"] ?: @"")
        stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
    _name = [name.length ? name : tags[@"login"] ?: line->login ?: @"" copy];
    _userID = [tags[@"user-id"] ?: @"" copy];
    _messageID = [tags[@"id"] ?: @"" copy];
    _color = [ParseColor(tags[@"color"]) copy];
    _badges = [ParseBadges(tags[@"badges"]) copy];
    _emotes = [ParseEmotes(tags[@"emotes"], _text) copy];
    NSString *sent = tags[@"tmi-sent-ts"];
    _date = IsNumber(sent) ? [NSDate dateWithTimeIntervalSince1970:sent.longLongValue / 1000.0] : [NSDate date];
    return self;
}

@end

#pragma mark - Connection

typedef NS_ENUM(NSInteger, TWEventKind) { TWEventMessage, TWEventClear, TWEventRoomID, TWEventState };

@interface TWChatEvent : NSObject {
@public
    TWEventKind kind;
    TWChatMessage *message;
    NSString *first, *second;  // clear: user ID, message ID. room: ID. state: status.
    BOOL connected;
}
@end
@implementation TWChatEvent
@end

@class TWChatConnection;

@interface TWChat ()
@property (nonatomic) TWChatConnection *connection;
@property (nonatomic) NSURL *endpoint;    // tests point this at a local server
@property (nonatomic) double timeScale;   // tests shorten every interval
@end

/// Serves a single join:, reconnects included. Private state lives on `_queue`, except the event
/// buffer, which is behind `_lock`.
@interface TWChatConnection : NSObject
- (instancetype)initWithOwner:(TWChat *)owner channel:(NSString *)channel;
- (void)start;
- (void)close;
@end

@implementation TWChatConnection {
    __weak TWChat *_owner;
    NSString *_channel;
    NSURL *_endpoint;
    double _scale;

    dispatch_queue_t _queue;
    dispatch_source_t _watchdog;
    NSURLSession *_session;
    NSURLSessionWebSocketTask *_task;  // nil while waiting to retry
    BOOL _closed;
    BOOL _sentRoomID;
    NSUInteger _failures;
    double _openedAt, _joinedAt, _receivedAt, _pingedAt;  // 0 if not yet

    os_unfair_lock _lock;
    NSMutableArray<TWChatEvent *> *_pending;
    BOOL _drainScheduled;
}

- (instancetype)initWithOwner:(TWChat *)owner channel:(NSString *)channel {
    if (!(self = [super init])) return nil;
    _owner = owner;
    _channel = [channel copy];
    _endpoint = owner.endpoint;
    _scale = owner.timeScale;
    _lock = OS_UNFAIR_LOCK_INIT;
    _pending = [NSMutableArray array];
    _queue = dispatch_queue_create("twitch.chat",
        dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL_WITH_AUTORELEASE_POOL, QOS_CLASS_UTILITY, 0));
    return self;
}

- (void)start {
    dispatch_async(_queue, ^{
        NSURLSessionConfiguration *config = NSURLSessionConfiguration.ephemeralSessionConfiguration;
        config.HTTPCookieStorage = nil;
        NSOperationQueue *callbacks = [NSOperationQueue new];
        callbacks.maxConcurrentOperationCount = 1;
        callbacks.underlyingQueue = self->_queue;
        self->_session = [NSURLSession sessionWithConfiguration:config delegate:nil delegateQueue:callbacks];

        __weak TWChatConnection *weakSelf = self;
        uint64_t interval = (uint64_t)(kTick * self->_scale * NSEC_PER_SEC);
        self->_watchdog = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, self->_queue);
        dispatch_source_set_timer(self->_watchdog, dispatch_time(DISPATCH_TIME_NOW, (int64_t)interval), interval, interval / 5);
        dispatch_source_set_event_handler(self->_watchdog, ^{ [weakSelf tick]; });
        dispatch_resume(self->_watchdog);

        [self emitStatus:@"Connecting…" connected:NO];
        [self open];
    });
}

- (void)close {
    dispatch_async(_queue, ^{ [self shutDown]; });
}

- (void)shutDown {
    if (_closed) return;
    _closed = YES;
    _task = nil;
    if (_watchdog) dispatch_source_cancel(_watchdog);
    [_session invalidateAndCancel];
    _session = nil;
}

- (void)open {
    if (_closed || _task) return;
    _openedAt = Now();
    _joinedAt = _receivedAt = _pingedAt = 0;
    _task = [_session webSocketTaskWithURL:_endpoint];
    _task.maximumMessageSize = kMaxFrameBytes;
    [_task resume];
    [self receive:_task];
    // Sends queue up until the handshake finishes. twitch.tv/membership is left out on purpose: it
    // only adds JOIN/PART traffic for every viewer.
    [self send:@"CAP REQ :twitch.tv/tags twitch.tv/commands"];
    [self send:[NSString stringWithFormat:@"NICK justinfan%u", 10000 + arc4random_uniform(90000)]];
    [self send:[@"JOIN #" stringByAppendingString:_channel]];
}

- (void)send:(NSString *)line {
    NSURLSessionWebSocketTask *task = _task;
    if (!task) return;
    __weak TWChatConnection *weakSelf = self;
    [task sendMessage:[[NSURLSessionWebSocketMessage alloc] initWithString:line] completionHandler:^(NSError *error) {
        if (error) [weakSelf task:task lost:@"Disconnected"];
    }];
}

- (void)receive:(NSURLSessionWebSocketTask *)task {
    __weak TWChatConnection *weakSelf = self;
    [task receiveMessageWithCompletionHandler:^(NSURLSessionWebSocketMessage *frame, NSError *error) {
        TWChatConnection *self = weakSelf;
        if (!self || self->_task != task) return;
        if (error || !frame) {
            [self task:task lost:@"Disconnected"];
            return;
        }
        self->_receivedAt = Now();
        self->_pingedAt = 0;  // any traffic proves the link works
        NSString *text = frame.string;
        if (!text && frame.data) text = [[NSString alloc] initWithData:frame.data encoding:NSUTF8StringEncoding];
        Split(text ?: @"", '\n', ^(NSString *line) {
            if (self->_task != task) return;  // an earlier line ended this connection
            if ([line characterAtIndex:line.length - 1] == '\r') line = [line substringToIndex:line.length - 1];
            [self handleLine:line];
        });
        if (self->_task == task) [self receive:task];
    }];
}

- (void)task:(NSURLSessionWebSocketTask *)task lost:(NSString *)reason {
    if (_closed || !task || _task != task) return;
    _task = nil;
    [task cancel];
    // A socket that joins and drops straight away must not reset the backoff.
    if (_joinedAt && Now() - _joinedAt >= kHealthyUptime * _scale) _failures = 0;
    double delay = MIN(kMaxBackoff, (double)(1u << MIN(_failures, 5u)));
    _failures++;
    [self emitStatus:[NSString stringWithFormat:@"%@, retrying in %.0fs…", reason, delay] connected:NO];
    delay *= 1 + arc4random_uniform(250) / 1000.0;
    __weak TWChatConnection *weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * _scale * NSEC_PER_SEC)), _queue, ^{ [weakSelf open]; });
}

- (void)tick {
    if (!_task) return;
    double now = Now();
    if (!_joinedAt) {
        if (now - _openedAt >= kJoinTimeout * _scale)
            [self task:_task lost:_receivedAt ? [@"Could not join #" stringByAppendingString:_channel] : @"Could not connect"];
    } else if (_pingedAt) {
        if (now - _pingedAt >= kPongTimeout * _scale) [self task:_task lost:@"Connection timed out"];
    } else if (now - _receivedAt >= kIdleBeforePing * _scale) {
        _pingedAt = now;
        [self send:@"PING :keepalive"];
    }
}

- (void)handleLine:(NSString *)raw {
    TWChatLine *line = ParseLine(raw);
    if (!line) return;
    NSString *command = line->command;
    NSDictionary<NSString *, NSString *> *tags = line->tags;

    if ([command isEqualToString:@"PRIVMSG"] ||
        // Announcements and resubs carry a chat message too. Plain sub notices have no text.
        ([command isEqualToString:@"USERNOTICE"] && line->trailing.length)) {
        TWChatEvent *event = [TWChatEvent new];
        event->kind = TWEventMessage;
        event->message = [[TWChatMessage alloc] initWithLine:line];
        [self emit:event];
    } else if ([command isEqualToString:@"PING"]) {
        [self send:[@"PONG :" stringByAppendingString:line->trailing ?: line->target ?: @"tmi.twitch.tv"]];
    } else if ([command isEqualToString:@"CLEARCHAT"]) {
        NSString *userID = tags[@"target-user-id"];
        if (line->trailing.length && !userID) return;  // names a user we cannot identify, so not a full clear
        [self emitClearUser:userID message:nil];
    } else if ([command isEqualToString:@"CLEARMSG"]) {
        if (tags[@"target-msg-id"]) [self emitClearUser:nil message:tags[@"target-msg-id"]];
    } else if ([command isEqualToString:@"ROOMSTATE"]) {
        NSString *roomID = tags[@"room-id"];
        if (!IsNumber(roomID)) return;
        if (!_sentRoomID) {
            _sentRoomID = YES;
            TWChatEvent *event = [TWChatEvent new];
            event->kind = TWEventRoomID;
            event->first = roomID;
            [self emit:event];
        }
        if (!_joinedAt) {  // also sent whenever slow mode etc. changes
            _joinedAt = Now();
            [self emitStatus:@"Connected" connected:YES];
        }
    } else if ([command isEqualToString:@"RECONNECT"]) {
        [self task:_task lost:@"Twitch asked to reconnect"];
    } else if ([command isEqualToString:@"NOTICE"] && [tags[@"msg-id"] isEqualToString:@"msg_channel_suspended"]) {
        [self emitStatus:line->trailing ?: @"Channel unavailable" connected:NO];
        [self shutDown];  // retrying cannot help
    }
}

#pragma mark Delivery

- (void)emitStatus:(NSString *)status connected:(BOOL)connected {
    TWChatEvent *event = [TWChatEvent new];
    event->kind = TWEventState;
    event->first = status;
    event->connected = connected;
    [self emit:event];
}

- (void)emitClearUser:(NSString *)userID message:(NSString *)messageID {
    TWChatEvent *event = [TWChatEvent new];
    event->kind = TWEventClear;
    event->first = userID;
    event->second = messageID;
    [self emit:event];
}

- (void)emit:(TWChatEvent *)event {
    os_unfair_lock_lock(&_lock);
    [_pending addObject:event];
    if (_pending.count > kMaxPending) [self trimPending];
    BOOL schedule = !_drainScheduled;
    _drainScheduled = YES;
    os_unfair_lock_unlock(&_lock);
    if (schedule) [self scheduleDrain];
}

// The main queue is stalled. Drop the oldest messages, but never lose a moderation event: if those
// alone overflow, collapse them into one full clear.
- (void)trimPending {
    __block NSUInteger excess = _pending.count - kMaxPending / 2;
    [_pending removeObjectsAtIndexes:[_pending indexesOfObjectsPassingTest:^BOOL(TWChatEvent *event, NSUInteger i, BOOL *stop) {
        if (event->kind != TWEventMessage) return NO;
        if (excess-- == 1) *stop = YES;
        return YES;
    }]];
    if (_pending.count <= kMaxPending) return;
    TWChatEvent *clear = [TWChatEvent new];
    clear->kind = TWEventClear;
    __block TWChatEvent *room = nil, *state = nil;
    for (TWChatEvent *event in _pending) {
        if (event->kind == TWEventRoomID) room = event;
        if (event->kind == TWEventState) state = event;
    }
    [_pending setArray:@[clear]];
    if (room) [_pending addObject:room];
    if (state) [_pending addObject:state];
}

- (void)scheduleDrain {
    __weak TWChatConnection *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf drain]; });
}

- (void)drain {
    os_unfair_lock_lock(&_lock);
    NSRange range = NSMakeRange(0, MIN(kDrainBatch, _pending.count));
    NSArray<TWChatEvent *> *batch = [_pending subarrayWithRange:range];
    [_pending removeObjectsInRange:range];
    BOOL more = _drainScheduled = _pending.count > 0;
    os_unfair_lock_unlock(&_lock);

    TWChat *owner = _owner;
    for (TWChatEvent *event in batch) {
        // join:, disconnect and this loop all run on main, so a replaced connection stops here, even
        // when it was a callback that replaced it.
        if (owner.connection != self) return;
        switch (event->kind) {
            case TWEventMessage: if (owner.onMessage) owner.onMessage(event->message); break;
            case TWEventClear: if (owner.onClear) owner.onClear(event->first, event->second); break;
            case TWEventRoomID: if (owner.onRoomID) owner.onRoomID(event->first); break;
            case TWEventState: if (owner.onState) owner.onState(event->first, event->connected); break;
        }
    }
    if (more) [self scheduleDrain];
}

@end

#pragma mark - Public API

@implementation TWChat

- (instancetype)init {
    if (!(self = [super init])) return nil;
    _endpoint = [NSURL URLWithString:@"wss://irc-ws.chat.twitch.tv:443"];
    _timeScale = 1;
    return self;
}

- (void)dealloc {
    [_connection close];
}

- (void)join:(NSString *)login {
    NSAssert(NSThread.isMainThread, @"TWChat is main queue only");
    [self disconnect];
    NSString *channel = [login stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet].lowercaseString;
    if ([channel hasPrefix:@"#"]) channel = [channel substringFromIndex:1];
    TWChatConnection *connection = [[TWChatConnection alloc] initWithOwner:self channel:channel];
    self.connection = connection;
    // Also keeps line breaks, and so other IRC commands, out of the JOIN.
    NSCharacterSet *invalid = [NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyz0123456789_"].invertedSet;
    if (!channel.length || channel.length > 25 || [channel rangeOfCharacterFromSet:invalid].location != NSNotFound)
        [connection emitStatus:@"Invalid channel name" connected:NO];
    else {
        // Changes in the same main-loop turn supersede each other. Don't
        // open a WebSocket or leave a pending handshake for a discarded room.
        __weak TWChat *owner = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (owner.connection == connection) [connection start];
        });
    }
}

- (void)disconnect {
    NSAssert(NSThread.isMainThread, @"TWChat is main queue only");
    [self.connection close];
    self.connection = nil;
}

@end
