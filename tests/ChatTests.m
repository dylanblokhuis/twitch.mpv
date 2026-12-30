// clang -fobjc-arc -fblocks -mmacosx-version-min=14.0 -framework Foundation -framework Network \
//     src/TWChat.m tests/ChatTests.m -o /tmp/chat-tests && /tmp/chat-tests [--live <channel>]
//
// Offline tests run the real client against a WebSocket server on localhost.
#import <Foundation/Foundation.h>
#import <Network/Network.h>
#import "../src/TWChat.h"

@interface TWChat (Testing)
@property (nonatomic) NSURL *endpoint;
@property (nonatomic) double timeScale;
@property (nonatomic, readonly) NSObject *connection;
@end

static int checks, failures;
#define CHECK(condition) do { checks++; if (!(condition)) { failures++; \
    printf("FAIL %s:%d  %s\n", __func__, __LINE__, #condition); } } while (0)

static BOOL Wait(double seconds, BOOL (^done)(void)) {
    NSDate *limit = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (!done()) {
        if (limit.timeIntervalSinceNow < 0) return NO;
        @autoreleasepool {
            [NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
        }
    }
    return YES;
}
static void Pause(double seconds) { Wait(seconds, ^{ return NO; }); }

#pragma mark - Local server

@interface Server : NSObject
@property (nonatomic) uint16_t port;
@property (atomic) NSUInteger opened, live;
@property (atomic) BOOL autoJoin, autoPong;
@property (nonatomic) NSMutableArray<NSString *> *received;  // guarded by @synchronized(self)
@end

@implementation Server {
    dispatch_queue_t _queue;
    nw_listener_t _listener;
    nw_connection_t _latest;
}

- (instancetype)init {
    self = [super init];
    _received = [NSMutableArray array];
    _autoJoin = _autoPong = YES;
    _queue = dispatch_queue_create("server", 0);
    nw_parameters_t parameters = nw_parameters_create_secure_tcp(NW_PARAMETERS_DISABLE_PROTOCOL, NW_PARAMETERS_DEFAULT_CONFIGURATION);
    nw_protocol_stack_prepend_application_protocol(nw_parameters_copy_default_protocol_stack(parameters),
                                                   nw_ws_create_options(nw_ws_version_13));
    nw_parameters_set_local_endpoint(parameters, nw_endpoint_create_host("127.0.0.1", "0"));
    _listener = nw_listener_create(parameters);
    nw_listener_set_queue(_listener, _queue);
    dispatch_semaphore_t ready = dispatch_semaphore_create(0);
    nw_listener_set_state_changed_handler(_listener, ^(nw_listener_state_t state, nw_error_t error) {
        if (state == nw_listener_state_ready || state == nw_listener_state_failed) dispatch_semaphore_signal(ready);
    });
    nw_listener_set_new_connection_handler(_listener, ^(nw_connection_t connection) {
        self->_latest = connection;
        self.opened++;
        self.live++;
        nw_connection_set_queue(connection, self->_queue);
        nw_connection_start(connection);
        [self read:connection];
    });
    nw_listener_start(_listener);
    dispatch_semaphore_wait(ready, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
    _port = nw_listener_get_port(_listener);
    return self;
}

- (void)read:(nw_connection_t)connection {
    nw_connection_receive_message(connection, ^(dispatch_data_t data, nw_content_context_t context, bool complete, nw_error_t error) {
        NSString *line = data ? [[NSString alloc] initWithData:(NSData *)data encoding:NSUTF8StringEncoding] : nil;
        if (error || !line.length) {
            self.live--;
            nw_connection_cancel(connection);
            return;
        }
        @synchronized(self) { [self.received addObject:line]; }
        if (self.autoJoin && [line hasPrefix:@"JOIN "])
            [self send:[NSString stringWithFormat:@"@room-id=123;slow=0 :tmi.twitch.tv ROOMSTATE %@\r\n", [line substringFromIndex:5]] to:connection];
        if (self.autoPong && [line hasPrefix:@"PING"]) [self send:@":tmi.twitch.tv PONG tmi.twitch.tv :keepalive\r\n" to:connection];
        [self read:connection];
    });
}

- (void)send:(NSString *)text to:(nw_connection_t)connection {
    NSData *bytes = [text dataUsingEncoding:NSUTF8StringEncoding];
    dispatch_data_t data = dispatch_data_create(bytes.bytes, bytes.length, nil, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    nw_content_context_t context = nw_content_context_create("text");
    nw_content_context_set_metadata_for_protocol(context, nw_ws_create_metadata(nw_ws_opcode_text));
    nw_connection_send(connection, data, context, true, ^(nw_error_t error) {});
}

- (void)send:(NSString *)text { dispatch_sync(_queue, ^{ [self send:text to:self->_latest]; }); }
- (void)drop { dispatch_sync(_queue, ^{ nw_connection_force_cancel(self->_latest); }); }
- (void)stop { nw_listener_cancel(_listener); }
- (NSUInteger)count:(NSString *)prefix {
    NSUInteger count = 0;
    @synchronized(self) { for (NSString *line in _received) count += [line hasPrefix:prefix]; }
    return count;
}
@end

#pragma mark - Recording client

@interface Client : NSObject
@property (nonatomic) TWChat *chat;
@property (nonatomic) NSMutableArray<TWChatMessage *> *messages;
@property (nonatomic) NSMutableArray<NSString *> *states, *rooms, *clears, *order;
@property (nonatomic) BOOL connected, offMain;
@end
@implementation Client
- (instancetype)initWithServer:(Server *)server scale:(double)scale {
    self = [super init];
    _messages = [NSMutableArray array]; _states = [NSMutableArray array]; _rooms = [NSMutableArray array];
    _clears = [NSMutableArray array]; _order = [NSMutableArray array];
    _chat = [TWChat new];
    if (server) _chat.endpoint = [NSURL URLWithString:[NSString stringWithFormat:@"ws://127.0.0.1:%d", server.port]];
    _chat.timeScale = scale;
    __weak Client *weakSelf = self;
    _chat.onMessage = ^(TWChatMessage *message) {
        if (!NSThread.isMainThread) weakSelf.offMain = YES;
        [weakSelf.messages addObject:message];
        [weakSelf.order addObject:message.text];
    };
    _chat.onState = ^(NSString *status, BOOL connected) {
        if (!NSThread.isMainThread) weakSelf.offMain = YES;
        [weakSelf.states addObject:status];
        weakSelf.connected = connected;
    };
    _chat.onRoomID = ^(NSString *roomID) { [weakSelf.rooms addObject:roomID]; };
    _chat.onClear = ^(NSString *userID, NSString *messageID) {
        NSString *clear = [NSString stringWithFormat:@"%@|%@", userID ?: @"-", messageID ?: @"-"];
        [weakSelf.clears addObject:clear];
        [weakSelf.order addObject:clear];
    };
    return self;
}
- (BOOL)join:(NSString *)channel {
    [self.chat join:channel];
    return Wait(5, ^{ return self.connected; });
}
@end

static NSString *Privmsg(NSString *tags, NSString *text) {
    return [NSString stringWithFormat:@"@%@ :bob!bob@bob.tmi.twitch.tv PRIVMSG #chan :%@\r\n", tags, text];
}
static NSString *EmoteText(TWChatMessage *message, NSString *emoteID) {  // every range for an ID, in order
    NSMutableArray *found = [NSMutableArray array];
    NSArray *ranges = [message.emotes.allKeys sortedArrayUsingComparator:^(NSValue *a, NSValue *b) {
        return [@(a.rangeValue.location) compare:@(b.rangeValue.location)];
    }];
    for (NSValue *range in ranges)
        if ([message.emotes[range] isEqual:emoteID]) [found addObject:[message.text substringWithRange:range.rangeValue]];
    return [found componentsJoinedByString:@","];
}

#pragma mark - Tests

static void TestParsing(void) {
    Server *server = [Server new];
    Client *client = [[Client alloc] initWithServer:server scale:1];
    CHECK([client join:@" #Chan "]);
    CHECK([server count:@"JOIN #chan"] == 1);
    CHECK([server count:@"NICK justinfan"] == 1);
    CHECK([server count:@"PASS"] == 0);

    NSMutableString *frame = [NSMutableString string];  // several lines share one frame
    [frame appendString:Privmsg(@"badge-info=subscriber/14;badges=moderator/1,subscriber/12,vip/1;color=#1E90FF;"
        "display-name=Bob\\sX;emotes=;id=m-1;tmi-sent-ts=1700000000123;user-id=42", @"hello : world ")];
    [frame appendString:Privmsg(@"emotes=25:0-4,9-13/emotesv2_ab:6-7", @"Kappa hi Kappa")];
    [frame appendString:Privmsg(@"emotes=25:3-7,12-16", @"😀👍 Kappa é🎉 Kappa")];
    [frame appendString:Privmsg(@"emotes=25:0-4;color=#FFF", @"\001ACTION Kappa waves\001")];
    [frame appendString:Privmsg(@"emotes=1:0-99,3-1,x-2,-1-2,5/2:/:0-1/3:99999999999999999999-5/4:0-1,1-2;color=;display-name=", @"abc")];
    [frame appendString:Privmsg(@"id=combining", @"\u0301x")];
    [frame appendString:Privmsg(@"display-name=a\\:b\\\\c\\", @"\001ACTION \u0301\001")];
    [frame appendString:@"@msg-id=announcement;login=amy;display-name=Amy;id=u-1;user-id=7;emotes=25:0-4 :tmi.twitch.tv USERNOTICE #chan :Kappa news\r\n"];
    [frame appendString:@"@msg-id=sub;login=amy :tmi.twitch.tv USERNOTICE #chan\r\n"];
    [frame appendString:@"@broken\r\n:x\r\n\r\n \r\n@a=b :c\r\n:tmi.twitch.tv 001 justinfan1 :Welcome\r\nPRIVMSG\r\n"];
    [frame appendString:Privmsg(@"id=end", @"end")];
    [server send:frame];
    CHECK(Wait(5, ^BOOL { return [client.messages.lastObject.messageID isEqual:@"end"]; }));
    CHECK(client.messages.count == 10);  // includes the bare PRIVMSG, as an empty message
    if (client.messages.count != 10) return;

    TWChatMessage *m = client.messages[0];
    CHECK([m.name isEqual:@"Bob X"]);
    CHECK([m.text isEqual:@"hello : world "]);
    CHECK([m.userID isEqual:@"42"] && [m.messageID isEqual:@"m-1"] && [m.color isEqual:@"#1E90FF"]);
    CHECK([m.badges isEqual:(@[@"moderator/1", @"subscriber/12", @"vip/1"])]);
    CHECK(!m.action && m.emotes.count == 0);
    CHECK(fabs(m.date.timeIntervalSince1970 - 1700000000.123) < 0.001);
    CHECK([EmoteText(client.messages[1], @"25") isEqual:@"Kappa,Kappa"]);
    CHECK([EmoteText(client.messages[1], @"emotesv2_ab") isEqual:@"hi"]);
    CHECK([EmoteText(client.messages[2], @"25") isEqual:@"Kappa,Kappa"]);
    m = client.messages[3];
    CHECK(m.action && [m.text isEqual:@"Kappa waves"] && [EmoteText(m, @"25") isEqual:@"Kappa"]);
    CHECK([m.color isEqual:@""]);
    m = client.messages[4];
    CHECK([m.name isEqual:@"bob"] && [m.color isEqual:@""] && m.userID && m.badges.count == 0);
    CHECK(m.emotes.count == 1 && [EmoteText(m, @"4") isEqual:@"ab"]);
    CHECK([client.messages[5].text isEqualToString:@"\u0301x"]);
    CHECK([client.messages[6].name isEqual:@"a;b\\c"] && client.messages[6].action && client.messages[6].text.length == 1);
    CHECK([client.messages[7].name isEqual:@"Amy"] && [EmoteText(client.messages[7], @"25") isEqual:@"Kappa"]);
    [server send:Privmsg(@"emotes=25:4-8", @"👩\U000E0002💻 Kappa\U000E0000")];
    CHECK(Wait(5, ^BOOL { return client.messages.count == 11; }));
    CHECK([client.messages.lastObject.text isEqual:@"👩‍💻 Kappa"] &&
          [EmoteText(client.messages.lastObject,@"25") isEqual:@"Kappa"]);

    NSString *(^fill)(NSUInteger) = ^(NSUInteger n) { return [@"" stringByPaddingToLength:n withString:@"a" startingAtIndex:0]; };
    NSString *longest = [fill(126) stringByAppendingString:@"/1"], *tooLong = [fill(127) stringByAppendingString:@"/1"];
    NSArray *valid = @[@"H1Z1_1/1", @"crimson-desert---crest/1", @"predictions/blue-1", @"subscriber/3018", @"no_audio/1", longest];
    NSArray *malformed = @[@"", @"moderator", @"/", @"/1", @"vip/", @"a/b/1", @"a//1", @"sp\\sace/1", @"dot.ted/1",
                           @"é/1", @"vip/１", @"vip/\u03011", @"../1", tooLong];
    NSMutableArray *mixed = [NSMutableArray array];
    for (NSUInteger i = 0; i < malformed.count; i++) {
        [mixed addObject:malformed[i]];
        if (i < valid.count) [mixed addObject:valid[i]];
    }
    [server send:Privmsg([@"id=badges;badges=" stringByAppendingString:[mixed componentsJoinedByString:@","]], @"hi")];
    CHECK(Wait(5, ^BOOL { return client.messages.count == 12; }));
    CHECK([client.messages.lastObject.badges isEqual:valid]);
    CHECK(!client.offMain);
    [client.chat disconnect];
    [server stop];
}

static void TestModerationAndPing(void) {
    Server *server = [Server new];
    Client *client = [[Client alloc] initWithServer:server scale:1];
    CHECK([client join:@"chan"]);
    [server send:[@[Privmsg(@"id=1", @"a"),
        @"@ban-duration=5;target-user-id=42 :tmi.twitch.tv CLEARCHAT #chan :bob\r\n", Privmsg(@"id=2", @"b"),
        @"@login=bob;target-msg-id=2 :tmi.twitch.tv CLEARMSG #chan :b\r\n",
        @"@room-id=123 :tmi.twitch.tv CLEARCHAT #chan :bob\r\n", @"@login=bob :tmi.twitch.tv CLEARMSG #chan :b\r\n",
        @"@room-id=123 :tmi.twitch.tv CLEARCHAT #chan\r\n",
        @"@room-id=123;slow=10 :tmi.twitch.tv ROOMSTATE #chan\r\n", @"PING :tmi.twitch.tv\r\n"] componentsJoinedByString:@""]];
    CHECK(Wait(5, ^BOOL { return [server count:@"PONG :tmi.twitch.tv"] == 1 && client.order.count >= 5; }));
    CHECK([client.order isEqual:(@[@"a", @"42|-", @"b", @"-|2", @"-|-"])]);
    CHECK([client.rooms isEqual:@[@"123"]]);
    CHECK([client.states isEqual:(@[@"Connecting…", @"Connected"])]);

    [server send:@"@msg-id=msg_channel_suspended :tmi.twitch.tv NOTICE #chan :Suspended.\r\n"];
    CHECK(Wait(5, ^BOOL { return [client.states.lastObject isEqual:@"Suspended."] && server.live == 0; }));
    CHECK(!client.connected && server.opened == 1);
    [client.chat disconnect];
    [server stop];
}

static void TestReconnect(void) {
    Server *server = [Server new];
    Client *client = [[Client alloc] initWithServer:server scale:0.02];
    CHECK([client join:@"chan"]);
    client.connected = NO;
    [server drop];
    CHECK(Wait(5, ^{ return client.connected; }));
    client.connected = NO;
    [server send:@":tmi.twitch.tv RECONNECT\r\n"];
    CHECK(Wait(5, ^{ return client.connected; }));
    CHECK(server.opened == 3 && [server count:@"JOIN #chan"] == 3);
    CHECK(client.rooms.count == 1);
    NSArray *retries = [client.states filteredArrayUsingPredicate:[NSPredicate predicateWithFormat:@"self CONTAINS 'retrying'"]];
    CHECK(retries.count == 2 && [retries[0] hasSuffix:@"in 1s…"] && [retries[1] hasSuffix:@"in 2s…"]);

    // A quiet but healthy link is pinged and kept (idle ping is due every 0.3s here).
    NSUInteger opened = server.opened;
    Pause(1.2);
    CHECK([server count:@"PING"] >= 2 && server.opened == opened && client.connected);
    // A dead one is replaced.
    server.autoPong = NO;
    CHECK(Wait(5, ^BOOL { return server.opened > opened; }));
    CHECK([[client.states componentsJoinedByString:@"\n"] containsString:@"timed out"]);
    // A server that never confirms the join is retried as well.
    server.autoJoin = NO;
    [server drop];
    CHECK(Wait(5, ^{ return [[client.states componentsJoinedByString:@"\n"] containsString:@"Could not connect"]; }));
    [client.chat disconnect];
    CHECK(Wait(5, ^BOOL { return server.live == 0; }));
    opened = server.opened;
    NSUInteger states = client.states.count;
    Pause(1);
    CHECK(server.opened == opened && client.states.count == states);  // disconnect cancels a pending retry
    [server stop];

    // Nothing listening: delays double, then stay at the cap.
    client = [[Client alloc] initWithServer:server scale:0.005];
    [client.chat join:@"chan"];
    CHECK(Wait(10, ^BOOL { return client.states.count >= 9; }));
    NSArray *delays = @[@"1s", @"2s", @"4s", @"8s", @"16s", @"30s", @"30s", @"30s"];
    for (NSUInteger i = 0; i < delays.count && i + 1 < client.states.count; i++)
        CHECK(([client.states[i + 1] hasSuffix:[NSString stringWithFormat:@"in %@…", delays[i]]]));
    [client.chat disconnect];
}

static void TestSwitchAndShutdown(void) {
    Server *server = [Server new];
    Client *client = [[Client alloc] initWithServer:server scale:1];
    CHECK([client join:@"one"]);
    __weak NSObject *old = client.chat.connection;
    NSMutableString *burst = [NSMutableString string];
    for (int i = 0; i < 500; i++) [burst appendString:Privmsg(@"id=old", @"old")];

    // Events already queued for main when the channel changes must not surface.
    [server send:burst];
    [NSThread sleepForTimeInterval:0.2];
    [client.chat join:@"two"];
    client.connected = NO;
    [client.states removeAllObjects];
    CHECK(Wait(5, ^{ return client.connected; }));
    CHECK(client.messages.count == 0);
    CHECK([client.states isEqual:(@[@"Connecting…", @"Connected"])]);
    CHECK(Wait(5, ^BOOL { return old == nil && server.live == 1; }));

    // Leaving from inside a callback stops the rest of that batch.
    __weak Client *weakClient = client;
    client.chat.onMessage = ^(TWChatMessage *message) {
        [weakClient.messages addObject:message];
        [weakClient.chat disconnect];
    };
    old = client.chat.connection;
    [server send:burst];
    CHECK(Wait(5, ^BOOL { return client.messages.count > 0; }));
    Pause(0.2);
    CHECK(client.messages.count == 1);
    CHECK(Wait(5, ^BOOL { return old == nil && server.live == 0; }));

    // Rapid switching ends on one socket, in the last channel.
    client.connected = NO;
    NSUInteger prior = server.opened;
    for (int i = 0; i < 30; i++) [client.chat join:[NSString stringWithFormat:@"c%d", i]];
    CHECK(Wait(5, ^{ return client.connected; }));
    CHECK(Wait(5, ^BOOL { return server.live == 1; }));
    CHECK(server.opened==prior+1);
    CHECK([server count:@"JOIN #c29"] == 1);

    // Invalid names never reach the network.
    NSUInteger opened = server.opened;
    for (NSString *bad in @[@"", @"a b", @"x\r\nQUIT", @"ünï", @"abcdefghijklmnopqrstuvwxyz"]) {
        [client.states removeAllObjects];
        [client.chat join:bad];
        CHECK(client.states.count == 0);  // never from inside join:
        Pause(0.05);
        CHECK([client.states isEqual:@[@"Invalid channel name"]]);
    }
    CHECK(server.opened == opened);

    // Releasing the client without disconnect closes the socket.
    CHECK([client join:@"last"]);
    __weak TWChat *weakChat;
    @autoreleasepool {
        weakChat = client.chat;
        old = client.chat.connection;
        client.chat = nil;
    }
    CHECK(Wait(5, ^BOOL { return weakChat == nil && old == nil && server.live == 0; }));
    [server stop];
}

static void TestStalledMainQueue(void) {
    Server *server = [Server new];
    Client *client = [[Client alloc] initWithServer:server scale:1];
    CHECK([client join:@"chan"]);
    [server send:@"@target-user-id=9 :tmi.twitch.tv CLEARCHAT #chan :x\r\n"];
    const int total = 20000;
    for (int i = 0; i < total; i += 100) {
        NSMutableString *frame = [NSMutableString string];
        for (int j = i; j < i + 100; j++)
            [frame appendString:Privmsg([NSString stringWithFormat:@"id=%d;emotes=25:3-7", j], @"😀👍 Kappa")];
        [server send:frame];
    }
    [server send:@"PING :parsed\r\n"];
    NSDate *start = [NSDate date];
    while ([server count:@"PONG :parsed"] == 0 && start.timeIntervalSinceNow > -10) [NSThread sleepForTimeInterval:0.005];
    printf("  %d messages received and parsed in %.0f ms\n", total, -start.timeIntervalSinceNow * 1000);
    CHECK([server count:@"PONG :parsed"] == 1);  // still answers PING while main is blocked
    CHECK(Wait(5, ^BOOL { return client.messages.lastObject.messageID.intValue == total - 1; }));
    CHECK(client.messages.count >= 400 && client.messages.count <= 1000);
    CHECK([client.clears isEqual:@[@"9|-"]]);
    int previous = -1;
    BOOL ordered = YES;
    for (TWChatMessage *message in client.messages) {
        ordered &= message.messageID.intValue > previous;
        previous = message.messageID.intValue;
    }
    CHECK(ordered);

    // Moderation alone overflowing becomes a full clear.
    [client.clears removeAllObjects];
    NSMutableString *flood = [NSMutableString string];
    for (int i = 0; i < 1500; i++) [flood appendFormat:@"@target-user-id=%d :tmi.twitch.tv CLEARCHAT #chan :x\r\n", i];
    [server send:[flood stringByAppendingString:@"PING :flood\r\n"]];
    start = [NSDate date];
    while ([server count:@"PONG :flood"] == 0 && start.timeIntervalSinceNow > -10) [NSThread sleepForTimeInterval:0.005];
    CHECK(Wait(5, ^BOOL { return [client.clears.lastObject isEqual:@"1499|-"]; }));
    CHECK([client.clears.firstObject isEqual:@"-|-"] && client.clears.count <= 1000);
    [client.chat disconnect];
    [server stop];
}

static int Live(NSString *channel, double seconds) {
    __block NSUInteger messages = 0, withEmotes = 0, clears = 0;
    __block BOOL connected = NO, joined = NO;
    __block NSString *room = nil;
    TWChat *chat = [TWChat new];
    chat.onState = ^(NSString *status, BOOL up) { printf("[state] %s (%d)\n", status.UTF8String, up); connected = up; joined |= up; };
    chat.onRoomID = ^(NSString *roomID) { printf("[room] %s\n", roomID.UTF8String); room = roomID; };
    chat.onClear = ^(NSString *userID, NSString *messageID) { clears++; };
    chat.onMessage = ^(TWChatMessage *message) {
        withEmotes += message.emotes.count > 0;
        if (++messages > 5) return;
        NSMutableArray *emotes = [NSMutableArray array];
        for (NSValue *range in message.emotes) [emotes addObject:[message.text substringWithRange:range.rangeValue]];
        printf("[msg] badges=%s color=%s emotes=%s length=%lu lag=%.2fs\n", [message.badges componentsJoinedByString:@","].UTF8String,
               message.color.UTF8String, [emotes componentsJoinedByString:@","].UTF8String,
               (unsigned long)message.text.length, -message.date.timeIntervalSinceNow);
    };
    [chat join:channel];
    Pause(seconds);
    printf("%lu messages, %lu with emotes, %lu clears in %.0fs\n", messages, withEmotes, clears, seconds);
    __weak NSObject *connection = chat.connection;
    [chat disconnect];
    NSUInteger before = messages;
    BOOL released = Wait(5, ^BOOL { return connection == nil; });
    Pause(1);
    printf("after disconnect: %lu late messages, connection released=%d\n", messages - before, released);
    return joined && connected && room && messages && released && messages == before ? 0 : 1;
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        if (argc >= 3 && !strcmp(argv[1], "--live")) return Live(@(argv[2]), argc > 3 ? atof(argv[3]) : 15);
        TestParsing();
        TestModerationAndPing();
        TestReconnect();
        TestSwitchAndShutdown();
        TestStalledMainQueue();
        printf("%d checks, %d failed\n", checks, failures);
        return failures ? 1 : 0;
    }
}
