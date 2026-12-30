#import "TWPlayerView.h"
#import <QuartzCore/QuartzCore.h>

@implementation TWPlayerView {
    TWStreamResolver *_resolver;
    TWHeader *_header;
    TWPlaybackNotice *_notice;
    TWView *_info;
    NSTextField *_details, *_toast;
    BOOL _chatOpen, _full, _delayed, _closed, _recovering, _refreshing, _switching;
    BOOL _savedChat, _showBuffer;
    NSUInteger _failures;
    NSTimer *_retry, *_timeout, *_stable, *_hideControls, *_hideToast, *_stats;
    NSTimer *_bufferNotice, *_bufferTimeout;
    id<NSObject> _activity;
}

+ (NSWindow *)makeWindow {
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,600,254)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
                  NSWindowStyleMaskResizable | NSWindowStyleMaskFullSizeContentView
        backing:NSBackingStoreBuffered defer:NO];
    window.titleVisibility = NSWindowTitleHidden;
    window.titlebarAppearsTransparent = YES;
    window.title = @"twitch.mpv";
    window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    window.backgroundColor = TWBackground();
    window.contentMinSize = NSMakeSize(470,232);
    window.releasedWhenClosed = NO;
    window.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    window.acceptsMouseMovedEvents = YES;
    TWPlayerView *view = [[self alloc] initWithFrame:window.contentView.bounds];
    window.contentView = view;
    window.delegate = view;
    window.initialFirstResponder = view.entry.field;
    [window center];
    return window;
}

- (instancetype)initWithFrame:(NSRect)frame {
    if (!(self = [super initWithFrame:frame])) return nil;
    self.fill = TWBackground();
    _resolver = [TWStreamResolver new];
    _entry = [[TWOpenView alloc] initWithFrame:self.bounds];
    [self addSubview:_entry];
    __weak typeof(self) weakSelf = self;
    _entry.submit = ^(NSString *text) { [weakSelf submit:text]; };
    _entry.cancel = ^{ [weakSelf cancelOperation:nil]; };
    _entry.edited = ^{ [weakSelf cancelLookup]; };
    return self;
}

// No video/audio hardware, chat or emote workers until a playable channel is found.
- (BOOL)prepare {
    if (_video) return YES;
    TWVideoView *video = [TWVideoView new];
    if (![video prepare]) return NO;
    _video = video;
    if (_startMuted) [_video setMuted:YES];
    _header = [[TWHeader alloc] initWithTarget:self];
    _controls = [[TWControls alloc] initWithTarget:self];
    _controls.inFullscreen = _full;
    _chat = [TWChatPane new];
    _notice = [[TWPlaybackNotice alloc] initWithTarget:self];
    _info = [TWView new];
    _info.fill = [TWColor(0x16161A) colorWithAlphaComponent:.94];
    _info.layer.cornerRadius = 9;
    _details = TWLabel(@"",13,NSFontWeightRegular,TWText());
    _details.usesSingleLineMode = NO;
    _details.font = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightRegular];
    _details.frame = NSMakeRect(13,10,326,81);
    [_info addSubview:_details];
    _info.hidden = YES;
    _toast = TWLabel(@"",13,NSFontWeightMedium,TWText());
    _toast.alignment = NSTextAlignmentCenter;
    _toast.backgroundColor = TWColor(0x28282F);
    _toast.drawsBackground = YES;
    _toast.hidden = YES;
    for (NSView *v in @[_video, _notice, _header, _chat, _controls, _info, _toast])
        [self addSubview:v positioned:NSWindowBelow relativeTo:_entry];
    _chatOpen = YES;
    __weak typeof(self) weakSelf = self;
    _chat.collapse = ^{ [weakSelf toggleChat:nil]; };
    _video.onChange = ^(play_state state) { [weakSelf playbackChanged:state]; };
    NSClickGestureRecognizer *doubleClick = [[NSClickGestureRecognizer alloc]
        initWithTarget:self action:@selector(fullScreen:)];
    doubleClick.numberOfClicksRequired = 2;
    [_video addGestureRecognizer:doubleClick];
    return YES;
}

- (void)expand {
    NSWindow *w = self.window;
    w.contentMinSize = NSMakeSize(480,300);
    if (_full) return;
    NSRect screen = w.screen.visibleFrame;
    CGFloat width = MIN(1240, NSWidth(screen)-32);
    CGFloat height = MIN(round((width-334)*9/16)+106,NSHeight(screen)-32);
    NSRect rect = NSMakeRect(floor(NSMidX(w.frame)-width/2),floor(NSMidY(w.frame)-height/2),width,height);
    rect.origin.x = MAX(NSMinX(screen),MIN(NSMaxX(screen)-width,NSMinX(rect)));
    rect.origin.y = MAX(NSMinY(screen),MIN(NSMaxY(screen)-height,NSMinY(rect)));
    [w setFrame:rect display:YES];
}

- (void)layout {
    [super layout];
    _entry.frame = self.bounds;
    if (!_video) return;
    CGFloat w=NSWidth(self.bounds), h=NSHeight(self.bounds);
    CGFloat side = _chatOpen && w>=730 ? MIN(334, floor(w*.36)) : 0;
    CGFloat width=w-side, top=_full ? 0 : 58;
    _controls.chatShown = side>0;
    _header.hidden = _full;
    _header.frame = NSMakeRect(0,0,width,58);
    _video.frame = NSMakeRect(0,top,width,MAX(0,h-top-(_full?0:48)));
    _notice.frame = _video.frame;
    _controls.frame = NSMakeRect(0,h-48,width,48);
    _info.frame = NSMakeRect(14,top+14,MIN(349,width-28),99);
    _toast.frame = NSMakeRect(0,h-80,width,32);
    _chat.hidden = !side;
    if (side) _chat.frame = NSMakeRect(width,0,side,h);
    [self updateVisibility];
}

- (void)updateVisibility {
    BOOL visible = (self.window.occlusionState & NSWindowOcclusionStateVisible) != 0;
    _chat.active = visible && !_chat.hidden && _entry.hidden;
    play_state s = _video.playback;
    BOOL active = visible && s.phase==PLAY_RUNNING && !s.paused && !_variant.audioOnly;
    if (active && !_activity)
        _activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityIdleDisplaySleepDisabled
            reason:@"Playing Twitch video"];
    if (!active && _activity) {
        [NSProcessInfo.processInfo endActivity:_activity];
        _activity = nil;
    }
}

- (void)windowDidChangeOcclusionState:(NSNotification *)note { [self updateVisibility]; }
- (void)windowWillClose:(NSNotification *)note { [self shutdown]; }

- (void)cancelLookup {
    [_resolver cancel];
    _entry.busy = NO;
    _refreshing = NO;
}

- (void)openChannel:(id)sender {
    if (_entry.hidden) {
        [self cancelLookup];
        _entry.overlay = YES;
        _entry.field.stringValue = [@"https://www.twitch.tv/" stringByAppendingString:_stream.login];
        _entry.notice.stringValue = @"";
        _entry.hidden = NO;
        [self updateVisibility];
    }
    [_entry focus];
}

- (void)cancelOperation:(id)sender {
    if (!_entry.hidden) {
        [self cancelLookup];
        _entry.notice.stringValue = @"";
        if (!_stream) { [_entry focus]; return; }
        _entry.hidden = YES;
        [self.window makeFirstResponder:self];
        [self updateVisibility];
        if (_recovering && !_retry.valid) [self reload:nil];
    } else if (!_info.hidden) [self toggleInformation:nil];
    else if (_full) [self fullScreen:nil];
}

- (void)submit:(NSString *)input {
    if (_closed) return;
    _entry.busy = YES;
    __weak typeof(self) weakSelf = self;
    [_resolver resolveLogin:input completion:^(TWStream *stream, NSError *error) {
        typeof(self) self = weakSelf;
        if (!self || self->_closed) return;
        self.entry.busy = NO;
        if (!stream) { [self.entry showError:error.localizedDescription]; return; }
        [self adopt:stream];
    }];
}

- (TWVariant *)matchQuality:(NSArray<TWVariant *> *)choices {
    if (!_variant) return choices.firstObject;
    for (TWVariant *v in choices)
        if ((v.source && _variant.source) || (v.audioOnly && _variant.audioOnly) ||
            [v.label isEqual:_variant.label]) return v;
    if (!_variant.audioOnly && !_variant.source && _variant.height)
        for (TWVariant *v in choices)
            if (v.height>0 && v.height<=_variant.height) return v;
    return choices.firstObject;
}

- (void)adopt:(TWStream *)stream {
    if (![self prepare]) { [_entry showError:@"Couldn’t start mpv."]; return; }
    BOOL first = !_stream;
    BOOL changed = ![_stream.login isEqual:stream.login];
    if (changed) {
        _failures = 0;
        [_chat joinLogin:stream.login channelID:stream.channelID];
    }
    _stream = stream;
    [_header showStream:stream];
    self.window.title = [stream.displayName stringByAppendingString:@" — twitch.mpv"];
    _entry.hidden = YES;
    _entry.field.stringValue = @"";
    if (first) [self expand];
    [self.window makeFirstResponder:self];
    self.needsLayout = YES;
    [self play:[self matchQuality:stream.variants] keepPicture:!changed];
}

- (void)play:(TWVariant *)variant keepPicture:(BOOL)keep {
    [self cancelBuffering];
    [_timeout invalidate];
    [_stable invalidate];
    [_retry invalidate];
    _toast.hidden = YES;
    _recovering = _delayed = NO;
    _switching = keep && !_variant.audioOnly && !variant.audioOnly && _video.playback.phase==PLAY_RUNNING;
    _variant = variant;
    [_controls showVariant:variant];
    _timeout = [NSTimer scheduledTimerWithTimeInterval:25 target:self selector:@selector(timedOut:) userInfo:nil repeats:NO];
    [_video playURL:variant.url audioOnly:variant.audioOnly];
    [self revealControls];
}

- (void)timedOut:(NSTimer *)timer {
    [_video stop];
    [self recover:@"The stream took too long to start."];
}

- (void)recover:(NSString *)message {
    [self cancelBuffering];
    [_retry invalidate];
    [_timeout invalidate];
    [_stable invalidate];
    _recovering = YES;
    static const double waits[] = {1.5, 5, 15, 30};
    if (_failures >= sizeof(waits)/sizeof(*waits)) {
        [_notice show:message loading:NO retry:YES];
        return;
    }
    [_notice show:@"Reconnecting…" loading:YES retry:NO];
    _retry = [NSTimer scheduledTimerWithTimeInterval:waits[_failures++] target:self
        selector:@selector(reload:) userInfo:nil repeats:NO];
}

- (void)reload:(id)sender {
    if (!_stream || !_entry.hidden || _refreshing || _closed) return;
    [_retry invalidate];
    if (![sender isKindOfClass:NSTimer.class]) _failures = 0;
    _refreshing = YES;
    if (_recovering) [_notice show:@"Reconnecting…" loading:YES retry:NO];
    __weak typeof(self) weakSelf = self;
    [_resolver resolveLogin:_stream.login completion:^(TWStream *stream, NSError *error) {
        typeof(self) self = weakSelf;
        if (!self || self->_closed) return;
        self->_refreshing = NO;
        if (stream) { [self adopt:stream]; return; }
        if (!self->_recovering) {
            self->_toast.stringValue = error.localizedDescription;
            self->_toast.hidden = NO;
            [self->_hideToast invalidate];
            self->_hideToast = [NSTimer scheduledTimerWithTimeInterval:5 target:self
                selector:@selector(clearToast:) userInfo:nil repeats:NO];
        } else if (error.code == TWStreamErrorNetwork || error.code == TWStreamErrorService) {
            [self recover:error.localizedDescription];
        } else {
            [self->_notice show:error.localizedDescription loading:NO retry:YES];
        }
    }];
}

- (void)clearToast:(NSTimer *)timer { _toast.hidden = YES; }

- (void)cancelBuffering {
    [_bufferNotice invalidate];
    [_bufferTimeout invalidate];
    _showBuffer = NO;
}

- (void)buffering:(NSTimer *)timer {
    _showBuffer = YES;
    [_notice show:@"Buffering…" loading:YES retry:NO];
}

- (void)playbackChanged:(play_state)s {
    if (_closed) return;
    if (s.phase==PLAY_RUNNING && s.buffering && !s.paused) {
        if (!_bufferTimeout.valid) {
            _bufferNotice = [NSTimer scheduledTimerWithTimeInterval:1 target:self
                selector:@selector(buffering:) userInfo:nil repeats:NO];
            _bufferTimeout = [NSTimer scheduledTimerWithTimeInterval:20 target:self
                selector:@selector(timedOut:) userInfo:nil repeats:NO];
        }
    } else [self cancelBuffering];
    if (s.paused && s.phase==PLAY_RUNNING) _delayed = YES;
    [_controls update:s delayed:_delayed];
    [self updateVisibility];
    switch (s.phase) {
        case PLAY_OPENING:
            if (!_switching) [_notice show:@"Opening stream…" loading:YES retry:NO];
            break;
        case PLAY_RUNNING:
            [_timeout invalidate];
            if (!_stable.valid && _failures)
                _stable = [NSTimer scheduledTimerWithTimeInterval:15 target:self
                    selector:@selector(stable:) userInfo:nil repeats:NO];
            if (!_showBuffer) [_notice show:_variant.audioOnly ? @"Audio only" : nil loading:NO retry:NO];
            if (s.paused) [self revealControls];
            break;
        case PLAY_FAILED: case PLAY_ENDED:
            if (!_recovering) [self recover:@"The stream ended or couldn’t be played."];
            break;
        case PLAY_IDLE: break;
    }
}

- (void)stable:(NSTimer *)timer { _failures = 0; }

- (void)togglePause:(id)sender {
    if (_video.playback.phase==PLAY_RUNNING) [_video setPaused:!_video.playback.paused];
}

- (void)toggleMute:(id)sender {
    play_state s = _video.playback;
    if (s.volume<=0) [_video setVolume:50];
    [_video setMuted:s.volume>0 && !s.muted];
}

- (void)changeVolume:(NSSlider *)slider {
    [_video setVolume:slider.doubleValue];
    if (_video.playback.muted) [_video setMuted:NO];
}

- (void)toggleChat:(id)sender {
    if (!_stream || !_entry.hidden) return;
    if (_chat.hidden && NSWidth(self.bounds)<730 && !_full) {
        NSRect rect = self.window.frame;
        rect.size.width = MIN(NSWidth(self.window.screen.visibleFrame),NSWidth(rect)+300);
        [self.window setFrame:[self.window constrainFrameRect:rect toScreen:self.window.screen] display:YES];
        _chatOpen = YES;
    } else _chatOpen = !_chatOpen;
    self.needsLayout = YES;
}

- (void)qualityMenu:(id)sender {
    if (!_stream || !_entry.hidden) return;
    [self revealControls];
    NSMenu *menu = [[NSMenu alloc] initWithTitle:@"Video quality"];
    for (TWVariant *v in _stream.variants) {
        NSMenuItem *item = [menu addItemWithTitle:v.label action:@selector(chooseVariant:) keyEquivalent:@""];
        item.target = self;
        item.representedObject = v;
        item.state = v==_variant ? NSControlStateValueOn : NSControlStateValueOff;
    }
    [_hideControls invalidate];
    [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0,0) inView:_controls.quality];
    [self revealControls];
}

- (void)chooseVariant:(NSMenuItem *)item {
    TWVariant *v = item.representedObject;
    if (![_stream.variants containsObject:v] || !_entry.hidden) return;
    if (_refreshing) [self cancelLookup];
    _failures = 0;
    [self play:v keepPicture:YES];
}

- (void)toggleInformation:(id)sender {
    if (!_stream || !_entry.hidden) return;
    _info.hidden = !_info.hidden;
    [_stats invalidate];
    if (!_info.hidden) {
        [self refreshStats:nil];
        _stats = [NSTimer scheduledTimerWithTimeInterval:1 target:self selector:@selector(refreshStats:)
            userInfo:nil repeats:YES];
    }
}

- (void)refreshStats:(NSTimer *)timer {
    play_state s = _video.playback;
    NSString *video = _variant.audioOnly ? @"Audio only" :
        [NSString stringWithFormat:@"%lld × %lld   %s",s.width,s.height,s.codec];
    NSString *decoder = _variant.audioOnly ? @"Off" : !s.hwdec[0] || !strcmp(s.hwdec,"no") ?
        @"Software" : @(s.hwdec);
    _details.stringValue = [NSString stringWithFormat:
        @"Video     %@\nDecoder   %@\nAudio     %s   %s\nDropped   %lld   Skipped   %llu\nDirect    %llu / %llu frames",
        video,decoder,s.audio,s.ao,s.dropped,_video.skippedFrames,_video.directFrames,_video.frames];
}

- (void)fullScreen:(id)sender { [self.window toggleFullScreen:nil]; }
- (void)windowDidEnterFullScreen:(NSNotification *)note {
    _controls.inFullscreen = _full = YES;
    _savedChat = _chatOpen;
    _chatOpen = NO;
    self.needsLayout = YES;
    [self revealControls];
}
- (void)windowWillExitFullScreen:(NSNotification *)note {
    _controls.inFullscreen = _full = NO;
    _chatOpen = _savedChat;
    self.needsLayout = YES;
    [self revealControls];
}

- (void)revealControls {
    _controls.hidden = NO;
    [_hideControls invalidate];
    if (_full && _stream)
        _hideControls = [NSTimer scheduledTimerWithTimeInterval:2.5 target:self
            selector:@selector(hideControls:) userInfo:nil repeats:NO];
}

- (void)hideControls:(NSTimer *)timer {
    NSPoint location = [self convertPoint:self.window.mouseLocationOutsideOfEventStream fromView:nil];
    if (_full && _entry.hidden && !_video.playback.paused && !NSPointInRect(location,_controls.frame)) {
        _controls.hidden = YES;
        if (NSPointInRect(location,_video.frame) && self.window.keyWindow) [NSCursor setHiddenUntilMouseMoves:YES];
    }
}

- (void)mouseMoved:(NSEvent *)event { if (_full) [self revealControls]; }
- (BOOL)acceptsFirstResponder { return YES; }

- (void)keyDown:(NSEvent *)event {
    if (event.keyCode==53) { [self cancelOperation:nil]; return; }
    if (!_entry.hidden || (event.modifierFlags & (NSEventModifierFlagCommand|NSEventModifierFlagControl|NSEventModifierFlagOption))) {
        [super keyDown:event];
        return;
    }
    if (event.isARepeat) return;
    NSString *key = event.charactersIgnoringModifiers.lowercaseString;
    if ([key isEqual:@" "]) [self togglePause:nil];
    else if ([key isEqual:@"m"]) [self toggleMute:nil];
    else if ([key isEqual:@"f"]) [self fullScreen:nil];
    else if ([key isEqual:@"i"]) [self toggleInformation:nil];
    else if ([key isEqual:@"c"]) [self toggleChat:nil];
    else if ([key isEqual:@"q"]) [self qualityMenu:nil];
    else if ([key isEqual:@"l"]) [self reload:nil];
    else if (event.keyCode==119) [_chat jumpToLatest:nil];
    else { [super keyDown:event]; return; }
    [self revealControls];
}

- (void)shutdown {
    if (_closed) return;
    _closed = YES;
    [self cancelBuffering];
    [_timeout invalidate];
    [_retry invalidate];
    [_stable invalidate];
    [_hideControls invalidate];
    [_hideToast invalidate];
    [_stats invalidate];
    if (_activity) [NSProcessInfo.processInfo endActivity:_activity];
    _activity = nil;
    [_resolver cancel];
    [_chat disconnect];
    [_video shutdown];
}
@end
