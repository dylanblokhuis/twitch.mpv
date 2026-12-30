#import "TWChatPane.h"
#import "TWChatRow.h"
#import <QuartzCore/QuartzCore.h>

static const CGFloat kHeaderHeight = 58;
static const NSUInteger kHistoryLimit = 350;

@interface TWTranscript : NSView
@property (nonatomic) NSMutableArray<TWChatRow *> *rows;
@property (nonatomic) TWEmotes *emotes;
@property (nonatomic) BOOL animate;
- (void)enumerateIn:(NSRect)area block:(void (^)(TWChatRow *))block;
- (void)updateHover;
- (void)clearHover;
@end

static NSDictionary *HoverAttributes(void) {
    static NSDictionary *attributes;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSMutableParagraphStyle *style = [NSMutableParagraphStyle new];
        style.alignment = NSTextAlignmentCenter;
        style.lineBreakMode = NSLineBreakByTruncatingTail;
        attributes = @{NSFontAttributeName:[NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold],
                       NSForegroundColorAttributeName:TWText(), NSParagraphStyleAttributeName:style};
    });
    return attributes;
}

@implementation TWTranscript {
    NSTrackingArea *_tracking;
    BOOL _pointerInside;
    // The name being shown, its badge or emote, and where the pill is drawn.
    NSString *_hoverText;
    NSRect _hoverTarget, _hoverPill;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }

- (void)enumerateIn:(NSRect)area block:(void (^)(TWChatRow *))block {
    NSUInteger lo = 0, hi = _rows.count;
    while (lo < hi) {
        NSUInteger mid = lo + (hi - lo) / 2;
        TWChatRow *row = _rows[mid];
        if (row.top + row.height <= NSMinY(area)) lo = mid + 1;
        else hi = mid;
    }
    for (NSUInteger i = lo; i < _rows.count && _rows[i].top < NSMaxY(area); ++i) block(_rows[i]);
}

- (void)drawRect:(NSRect)dirty {
    [TWColor(0x121216) setFill];
    NSRectFill(dirty);
    NSTimeInterval time = _animate ? CACurrentMediaTime() : 0;
    // AppKit may draw a strip just beyond the viewport during momentum scrolling.
    [self enumerateIn:dirty block:^(TWChatRow *row) {
        [row drawInRect:dirty emotes:self.emotes atTime:time];
    }];
    if (_hoverText && NSIntersectsRect(_hoverPill, dirty)) [self drawHover];
}

- (void)drawHover {
    NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(_hoverPill, 0.5, 0.5)
                                                         xRadius:6.5 yRadius:6.5];
    [TWColor(0x23232A) setFill];
    [path fill];
    [TWColor(0x4A4A55) setStroke];
    [path stroke];
    CGFloat height = ceil([_hoverText sizeWithAttributes:HoverAttributes()].height);
    NSRect text = NSInsetRect(_hoverPill, 8, 0);
    text.origin.y += round((NSHeight(text) - height) / 2);
    text.size.height = height;
    [_hoverText drawInRect:text withAttributes:HoverAttributes()];
}

// AppKit's own tooltips wait over a second, and only ask again when the pointer
// enters another registered rect. Track the pointer and draw the name instead.
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking) return; // NSTrackingInVisibleRect follows scrolling and resizing
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect
        options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect
          owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

- (void)mouseEntered:(NSEvent *)event { [self mouseMoved:event]; }

- (void)mouseMoved:(NSEvent *)event {
    _pointerInside = YES;
    [self hoverAt:event.locationInWindow];
}

- (void)mouseExited:(NSEvent *)event {
    _pointerInside = NO;
    [self clearHover];
}

// Rows can move under a resting pointer.
- (void)updateHover {
    if (_pointerInside && self.window) [self hoverAt:self.window.mouseLocationOutsideOfEventStream];
    else [self clearHover];
}

- (void)clearHover { [self showHover:nil target:NSZeroRect]; }

- (void)hoverAt:(NSPoint)location {
    NSPoint pos = [self convertPoint:location fromView:nil];
    NSRect target = NSZeroRect;
    NSString *text = nil;
    // Tracking areas ignore views on top, such as "Jump to latest" or a scroller.
    NSView *content = self.window.contentView;
    if (NSPointInRect(pos, self.visibleRect) &&
        [content hitTest:[content.superview convertPoint:location fromView:nil]] == self)
        text = [[self rowAt:pos] toolTipAtPoint:pos rect:&target];
    [self showHover:text target:target];
}

- (void)showHover:(NSString *)text target:(NSRect)target {
    NSRect pill = NSZeroRect, visible = self.visibleRect;
    if (text.length && NSIntersectsRect(target, visible)) {
        CGFloat width = ceil([text sizeWithAttributes:HoverAttributes()].width) + 20;
        pill.size = NSMakeSize(MIN(floor(NSWidth(visible)) - 12, MAX(34, width)), 26);
        CGFloat left = NSMinX(visible) + 6;
        CGFloat right = MAX(left, NSMaxX(visible) - NSWidth(pill) - 6);
        pill.origin.x = MIN(right, MAX(left, round(NSMidX(target) - NSWidth(pill) / 2)));
        pill.origin.y = NSMinY(target) - NSHeight(pill) - 5;
        if (NSMinY(pill) < NSMinY(visible) + 4) pill.origin.y = NSMaxY(target) + 5;
    } else {
        text = nil;
        target = NSZeroRect;
    }
    if ((text == _hoverText || [text isEqualToString:_hoverText]) &&
        NSEqualRects(target, _hoverTarget) && NSEqualRects(pill, _hoverPill)) return;
    if (_hoverText) [self setNeedsDisplayInRect:_hoverPill];
    _hoverText = [text copy];
    _hoverTarget = target;
    _hoverPill = pill;
    if (_hoverText) [self setNeedsDisplayInRect:_hoverPill];
}

- (TWChatRow *)rowAt:(NSPoint)point {
    __block TWChatRow *hit = nil;
    [self enumerateIn:NSMakeRect(point.x, point.y, 1, 0.1) block:^(TWChatRow *row) { hit = row; }];
    return hit;
}

- (NSMenu *)menuForEvent:(NSEvent *)event {
    NSPoint pos = [self convertPoint:event.locationInWindow fromView:nil];
    TWChatRow *row = [self rowAt:pos];
    if (!row) return nil;
    NSMenu *menu = [[NSMenu alloc] initWithTitle:@""];
    NSMenuItem *copy = [menu addItemWithTitle:@"Copy Message" action:@selector(copyLine:) keyEquivalent:@""];
    copy.target = self;
    copy.representedObject = row.message.text;
    NSString *name = [row emoteNameAtPoint:pos];
    if (name.length) {
        NSMenuItem *item = [menu addItemWithTitle:@"Copy Emote Name" action:@selector(copyLine:) keyEquivalent:@""];
        item.target = self;
        item.representedObject = name;
    }
    return menu;
}

- (void)copyLine:(NSMenuItem *)item {
    [NSPasteboard.generalPasteboard clearContents];
    [NSPasteboard.generalPasteboard setString:item.representedObject forType:NSPasteboardTypeString];
}

@end

@implementation TWChatPane {
    TWChat *_chat;
    TWTranscript *_document;
    NSScrollView *_scroll;
    NSTextField *_heading, *_status;
    TWView *_border, *_rule;
    TWButton *_collapseButton, *_jump, *_options;
    NSMutableArray<TWChatRow *> *_incoming;
    NSTimer *_batch, *_animation;
    CGFloat _layoutWidth;
    BOOL _following, _updating, _catalogChanged;
    NSString *_connectionStatus;
}

- (instancetype)initWithFrame:(NSRect)frame {
    if (!(self = [super initWithFrame:frame])) return nil;
    self.fill = TWColor(0x121216);
    _following = YES;
    _heading = TWLabel(@"Stream chat", 14, NSFontWeightSemibold, TWText());
    [self addSubview:_heading];
    _collapseButton = [TWButton button:@"sidebar.right" title:nil help:@"Hide chat (C)"
                               target:self action:@selector(collapseChat:)];
    [self addSubview:_collapseButton];
    _options = [TWButton button:@"ellipsis" title:nil help:@"Chat options" target:self action:@selector(options:)];
    [self addSubview:_options];
    _border = [TWView new];
    _border.fill = TWSeparator();
    [self addSubview:_border];
    _rule = [TWView new];
    _rule.fill = TWSeparator();
    [self addSubview:_rule];

    _incoming = [NSMutableArray array];
    _document = [TWTranscript new];
    _document.animate = !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
    _document.rows = [NSMutableArray array];
    _document.accessibilityLabel = @"Chat messages";
    _scroll = [NSScrollView new];
    _scroll.drawsBackground = NO;
    _scroll.horizontalScrollElasticity = NSScrollElasticityNone;
    _scroll.hasVerticalScroller = YES;
    _scroll.autohidesScrollers = YES;
    _scroll.scrollerStyle = NSScrollerStyleOverlay;
    _scroll.automaticallyAdjustsContentInsets = NO;
    _scroll.contentInsets = NSEdgeInsetsMake(0, 0, 0, 0);
    _scroll.documentView = _document;
    [self addSubview:_scroll];
    _scroll.contentView.postsBoundsChangedNotifications = YES;
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(scrolled:)
        name:NSViewBoundsDidChangeNotification object:_scroll.contentView];

    _status = TWLabel(@"Connecting…", 13, NSFontWeightRegular, TWSecondary());
    _status.alignment = NSTextAlignmentCenter;
    _status.usesSingleLineMode = NO;
    _status.lineBreakMode = NSLineBreakByWordWrapping;
    [self addSubview:_status];
    _jump = [TWButton button:@"arrow.down" title:@"Jump to latest" help:@"Resume live chat"
                     target:self action:@selector(jumpToLatest:)];
    _jump.style = TWPrimary;
    _jump.hidden = YES;
    _jump.symbolSize = 12;
    [self addSubview:_jump];

    _chat = [TWChat new];
    __weak typeof(self) weakSelf = self;
    _chat.onMessage = ^(TWChatMessage *message) { [weakSelf append:message]; };
    _chat.onState = ^(NSString *status, BOOL connected) { [weakSelf setStatus:status connected:connected]; };
    _chat.onRoomID = ^(NSString *roomID) { [weakSelf setChannel:roomID]; };
    _chat.onClear = ^(NSString *user, NSString *message) { [weakSelf removeUser:user message:message]; };
    return self;
}

- (void)layout {
    [super layout];
    CGFloat w = NSWidth(self.bounds), h = NSHeight(self.bounds);
    _heading.frame = NSMakeRect(14, 19, MAX(0, w - 105), 20);
    _options.frame = NSMakeRect(w - 83, 12, 34, 34);
    _collapseButton.frame = NSMakeRect(w - 45, 12, 34, 34);
    _border.frame = NSMakeRect(0, 0, 1, h);
    _rule.frame = NSMakeRect(1, kHeaderHeight - 1, MAX(0, w - 1), 1);
    _jump.frame = NSMakeRect(round((w - 150) / 2), h - 51, 150, 34);
    _updating = YES;
    CGFloat statusHeight = _connected || !_document.rows.count ? 0 : 44;
    _scroll.frame = NSMakeRect(1, kHeaderHeight + statusHeight, MAX(0, w - 1),
                               MAX(0, h - kHeaderHeight - statusHeight));
    _status.frame = NSMakeRect(15, statusHeight ? kHeaderHeight + 4 : round((h + kHeaderHeight) / 2 - 12),
                               MAX(0, w - 30), 40);
    _updating = NO;
    if (_active && w > 100) [self refresh];
}

- (NSUInteger)messageCount { return _document.rows.count + _incoming.count; }

- (void)setStatus:(NSString *)status connected:(BOOL)connected {
    _connected = connected;
    _connectionStatus = [status copy];
    _status.stringValue = connected ? @"Waiting for messages" : status;
    _status.hidden = connected && _document.rows.count > 0;
    self.needsLayout = YES;
}

- (void)joinLogin:(NSString *)login channelID:(NSString *)channelID {
    [self disconnect];
    [self setStatus:@"Connecting…" connected:NO];
    if (!_document.emotes) {
        _document.emotes = [TWEmotes new];
        __weak typeof(self) weakSelf = self;
        _document.emotes.onCatalogChanged = ^{ [weakSelf catalogChanged]; };
        _document.emotes.onImageReady = ^(NSString *key) { [weakSelf imageReady]; };
    }
    [self setChannel:channelID];
    [_chat join:login];
}

- (void)setChannel:(NSString *)channelID { [_document.emotes setChannelID:channelID]; }
- (void)catalogChanged { _catalogChanged = YES; [self scheduleBatch]; }

- (void)disconnect {
    [_chat disconnect];
    [_batch invalidate];
    _batch = nil;
    [_animation invalidate];
    _animation = nil;
    [_incoming removeAllObjects];
    [_document.rows removeAllObjects];
    [_document clearHover];
    _document.needsDisplay = YES;
    _following = YES;
    _jump.hidden = YES;
    _connected = NO;
}

- (void)setActive:(BOOL)active {
    if (_active == active) return;
    _active = active;
    [_animation invalidate];
    _animation = nil;
    if (_active) [self refresh];
    else [_document clearHover];
}

- (void)append:(TWChatMessage *)message {
    if (_incoming.count >= kHistoryLimit) [_incoming removeObjectAtIndex:0];
    [_incoming addObject:[[TWChatRow alloc] initWithMessage:message]];
    if (_following) [self scheduleBatch];
}

- (void)removeUser:(NSString *)user message:(NSString *)message {
    for (NSMutableArray<TWChatRow *> *rows in @[_incoming, _document.rows]) {
        if (!user && !message) { [rows removeAllObjects]; continue; }
        [rows removeObjectsAtIndexes:[rows indexesOfObjectsPassingTest:^BOOL(TWChatRow *row, NSUInteger i, BOOL *stop) {
            return [row.message.userID isEqual:user] || [row.message.messageID isEqual:message];
        }]];
    }
    [self scheduleBatch];
}

- (void)scheduleBatch {
    if (_batch || !_active) return;
    __weak typeof(self) weakSelf = self;
    _batch = [NSTimer scheduledTimerWithTimeInterval:0.04 repeats:NO block:^(NSTimer *timer) {
        [weakSelf refresh];
    }];
}

// Preserve the first visible message's offset when old history is evicted or
// a late 7TV catalog changes line breaks. Only new rows normally need layout.
- (void)refresh {
    [_batch invalidate];
    _batch = nil;
    CGFloat width = _scroll.contentSize.width;
    if (!_active || width < 100 || _updating) return;
    _updating = YES;
    NSMutableArray<TWChatRow *> *rows = _document.rows;
    CGFloat y = NSMinY(_scroll.contentView.bounds);
    __block TWChatRow *anchor = nil;
    if (!_following) [_document enumerateIn:_scroll.contentView.bounds block:^(TWChatRow *row) {
        if (!anchor) anchor = row;
    }];
    CGFloat offset = anchor ? y - anchor.top : 0;
    BOOL hadRows = rows.count > 0;
    // Keep the 350 visible-history rows stable until the reader catches up.
    // New arrivals stay in their own, independently bounded queue.
    if (_following || !rows.count) {
        [rows addObjectsFromArray:_incoming];
        [_incoming removeAllObjects];
        if (rows.count > kHistoryLimit) [rows removeObjectsInRange:NSMakeRange(0, rows.count - kHistoryLimit)];
    }
    BOOL reflow = _layoutWidth != width || _catalogChanged;
    _layoutWidth = width;
    _catalogChanged = NO;
    CGFloat height = 8;
    for (TWChatRow *row in rows) {
        if (!row.height || reflow) [row layoutAtWidth:width emotes:_document.emotes];
        row.top = height;
        height += row.height;
    }
    CGFloat viewport = _scroll.contentSize.height;
    height = MAX(viewport, height + 8);
    if (!NSEqualSizes(_document.frame.size, NSMakeSize(width, height)))
        [_document setFrameSize:NSMakeSize(width, height)];
    if (_following) y = height - viewport;
    else if (anchor) y = [rows containsObject:anchor] ? anchor.top + offset : 0;
    [_scroll.contentView scrollToPoint:NSMakePoint(0, MAX(0, MIN(y, height - viewport)))];
    [_scroll reflectScrolledClipView:_scroll.contentView];
    _following = NSMaxY(_scroll.contentView.bounds) >= height - 3;
    _jump.hidden = _following;
    [_document updateHover];
    _document.needsDisplay = YES;
    _status.hidden = _connected && rows.count > 0;
    if (hadRows != (rows.count > 0)) self.needsLayout = YES;
    _updating = NO;
    if (_following && _incoming.count) [self scheduleBatch];
    [self scheduleAnimation];
}

- (void)scrolled:(NSNotification *)note {
    if (_updating || !_active) return;
    _following = NSMaxY(_scroll.contentView.bounds) >= NSHeight(_document.bounds) - 3;
    _jump.hidden = _following;
    [_document updateHover];
    if (_following && _incoming.count) [self scheduleBatch];
    [self scheduleAnimation];
}

- (void)jumpToLatest:(id)sender {
    _following = YES;
    [self refresh];
}

- (void)imageReady {
    if (!_active) return;
    [_document setNeedsDisplayInRect:_scroll.contentView.bounds];
    [self scheduleAnimation];
}

// One one-shot timer for the next visible animated frame. It goes away when
// chat is hidden, the window is occluded or the visible emotes are static.
- (void)scheduleAnimation {
    [_animation invalidate];
    _animation = nil;
    if (!_active || !_document.animate) return;
    NSTimeInterval now = CACurrentMediaTime();
    __block NSTimeInterval next = INFINITY;
    [_document enumerateIn:_scroll.contentView.bounds block:^(TWChatRow *row) {
        NSTimeInterval delay = [row nextChangeAfter:now emotes:self->_document.emotes];
        row.nextFrame = now + delay;
        next = MIN(next, delay);
    }];
    if (!isfinite(next)) return;
    __weak typeof(self) weakSelf = self;
    _animation = [NSTimer timerWithTimeInterval:MAX(1.0 / 30.0, next) repeats:NO block:^(NSTimer *timer) {
        [weakSelf animate];
    }];
    [NSRunLoop.mainRunLoop addTimer:_animation forMode:NSRunLoopCommonModes];
}

- (void)animate {
    NSTimeInterval now = CACurrentMediaTime();
    [_document enumerateIn:_scroll.contentView.bounds block:^(TWChatRow *row) {
        if (row.nextFrame <= now + 0.001)
            [self->_document setNeedsDisplayInRect:NSMakeRect(0, row.top, self->_layoutWidth, row.height)];
    }];
    [self scheduleAnimation];
}

- (void)collapseChat:(id)sender { if (self.collapse) self.collapse(); }

- (void)options:(id)sender {
    NSMenu *menu = [[NSMenu alloc] initWithTitle:@"Chat"];
    NSMenuItem *motion = [menu addItemWithTitle:@"Animate Emotes" action:@selector(toggleAnimation:) keyEquivalent:@""];
    motion.state = _document.animate ? NSControlStateValueOn : NSControlStateValueOff;
    motion.target = self;
    [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0, NSHeight(_options.bounds)) inView:_options];
}

- (void)toggleAnimation:(id)sender {
    _document.animate = !_document.animate;
    [self imageReady];
}

- (void)dealloc {
    [_animation invalidate];
    [_batch invalidate];
    [NSNotificationCenter.defaultCenter removeObserver:self];
}
@end
