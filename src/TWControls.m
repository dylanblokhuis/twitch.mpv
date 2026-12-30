#import "TWControls.h"
#import <QuartzCore/QuartzCore.h>

@implementation TWHeader {
    NSTextField *_name, *_subtitle, *_category;
    TWButton *_open;
    TWView *_separator;
    NSURLSessionDataTask *_request;
    NSString *_login;
}

- (instancetype)initWithTarget:(id)target {
    if (!(self = [super initWithFrame:NSZeroRect])) return nil;
    self.fill = TWBackground();
    _separator = [TWView new];
    _separator.fill = TWSeparator();
    [self addSubview:_separator];
    _avatar = [NSImageView new];
    _avatar.wantsLayer = YES;
    _avatar.layer.cornerRadius = 17;
    _avatar.layer.masksToBounds = YES;
    _avatar.imageScaling = NSImageScaleProportionallyUpOrDown;
    [self addSubview:_avatar];
    _name = TWLabel(@"", 14.5, NSFontWeightBold, TWText());
    _subtitle = TWLabel(@"", 12.5, NSFontWeightRegular, TWSecondary());
    _category = TWLabel(@"", 12, NSFontWeightMedium, TWAccent());
    for (NSView *field in @[_name, _category, _subtitle]) [self addSubview:field];
    _open = [TWButton button:@"link" title:@"Open" help:@"Open a Twitch channel (⌘L)"
                      target:target action:@selector(openChannel:)];
    _open.style = TWQuiet;
    _open.symbolSize = 13;
    [self addSubview:_open];
    return self;
}

- (void)layout {
    [super layout];
    CGFloat width = NSWidth(self.bounds);
    _open.frame = NSMakeRect(width - 95, 13, 80, 32);
    _separator.frame = NSMakeRect(88, 18, 1, 22);
    _avatar.frame = NSMakeRect(106, 12, 34, 34);
    CGFloat x = 149, available = MAX(0, NSMinX(_open.frame) - x - 15);
    CGFloat nameWidth = MIN(available, ceil(_name.intrinsicContentSize.width)+5);
    _name.frame = NSMakeRect(x, _subtitle.stringValue.length ? 9 : 19, nameWidth, 20);
    _category.frame = NSMakeRect(x + nameWidth + 7, NSMinY(_name.frame) + 2, MAX(0, available - nameWidth - 7), 18);
    _category.hidden = NSWidth(_category.frame) < 70;
    _subtitle.frame = NSMakeRect(x, 30, available, 18);
}

- (void)showStream:(TWStream *)stream {
    _name.stringValue = stream.displayName;
    _subtitle.stringValue = stream.title ?: @"";
    _category.stringValue = stream.game ?: @"";
    _subtitle.toolTip = stream.title;
    _category.toolTip = stream.game;
    _name.toolTip = [@"twitch.tv/" stringByAppendingString:stream.login];
    self.needsLayout = YES;
    if ([_login isEqual:stream.login]) return;
    [_request cancel];
    _login = stream.login;
    _avatar.image = TWMark(34, NO);
    if (![stream.avatarURL.scheme.lowercaseString isEqual:@"https"]) return;
    __weak typeof(self) weakSelf = self;
    NSString *login = _login;
    _request = [NSURLSession.sharedSession dataTaskWithURL:stream.avatarURL
        completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        if (error || !data.length || data.length > 1024 * 1024) return;
        NSImage *image = [[NSImage alloc] initWithData:data];
        if (!image) return;
        dispatch_async(dispatch_get_main_queue(), ^{
            typeof(self) self = weakSelf;
            if (self && [self->_login isEqual:login]) self.avatar.image = image;
        });
    }];
    [_request resume];
}
- (void)dealloc { [_request cancel]; }
@end

@interface TWVolumeCell : NSSliderCell
@end
@implementation TWVolumeCell
- (void)drawBarInside:(NSRect)rect flipped:(BOOL)flipped {
    NSRect track = NSMakeRect(NSMinX(rect) + 4, floor(NSMidY(rect)) - 1.5, NSWidth(rect) - 8, 3);
    [TWColor(0x47474F) setFill];
    [[NSBezierPath bezierPathWithRoundedRect:track xRadius:1.5 yRadius:1.5] fill];
    track.size.width *= self.doubleValue / 100;
    [TWAccent() setFill];
    [[NSBezierPath bezierPathWithRoundedRect:track xRadius:1.5 yRadius:1.5] fill];
}
- (void)drawKnob:(NSRect)rect {
    [TWText() setFill];
    [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(round(NSMidX(rect)) - 5, floor(NSMidY(rect)) - 5, 10, 10)] fill];
}
@end

@implementation TWControls
- (instancetype)initWithTarget:(id)target {
    if (!(self = [super initWithFrame:NSZeroRect])) return nil;
    self.fill = TWBackground();
    _pause = [TWButton button:@"pause.fill" title:nil help:@"Pause (Space)" target:target action:@selector(togglePause:)];
    _speaker = [TWButton button:@"speaker.wave.2.fill" title:nil help:@"Mute (M)" target:target action:@selector(toggleMute:)];
    _volume = [NSSlider new];
    _volume.cell = [TWVolumeCell new];
    _volume.minValue = 0;
    _volume.maxValue = 100;
    _volume.continuous = YES;
    _volume.target = target;
    _volume.action = @selector(changeVolume:);
    _volume.accessibilityLabel = @"Volume";
    _live = [TWButton button:nil title:@"LIVE" help:@"Reload live stream (⌘R)" target:target action:@selector(reload:)];
    _live.style = TWLive;
    _live.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightBold];
    _quality = [TWButton button:nil title:@"Quality" help:@"Video quality" target:target action:@selector(qualityMenu:)];
    _quality.chevron = YES;
    _chat = [TWButton button:@"sidebar.right" title:nil help:@"Show chat (C)" target:target action:@selector(toggleChat:)];
    _fullscreen = [TWButton button:@"arrow.up.left.and.arrow.down.right" title:nil
                             help:@"Enter full screen (F)" target:target action:@selector(fullScreen:)];
    for (NSView *v in @[_pause, _speaker, _volume, _live, _quality, _chat, _fullscreen]) [self addSubview:v];
    return self;
}

- (void)layout {
    [super layout];
    CGFloat width = NSWidth(self.bounds), mid = NSMidY(self.bounds);
    _pause.frame = NSMakeRect(10, mid - 17, 34, 34);
    _speaker.frame = NSMakeRect(47, mid - 17, 34, 34);
    _volume.frame = NSMakeRect(83, mid - 12, width < 500 ? 70 : 98, 24);
    _live.frame = NSMakeRect(NSMaxX(_volume.frame) + 9, mid - 15, 74, 30);
    _fullscreen.frame = NSMakeRect(width - 44, mid - 17, 34, 34);
    _chat.frame = NSMakeRect(width - 83, mid - 17, 34, 34);
    CGFloat edge = _chatShown ? width - 51 : width - 90;
    CGFloat qw = ceil([_quality.title sizeWithAttributes:@{NSFontAttributeName:_quality.font}].width) + 40;
    _quality.frame = NSMakeRect(edge - qw, mid - 16, qw, 32);
    _live.hidden = NSMaxX(_live.frame) + 2 > NSMinX(_quality.frame);
}

- (void)setChatShown:(BOOL)shown {
    _chatShown = shown;
    _chat.hidden = shown;
    self.needsLayout = YES;
}

- (void)setInFullscreen:(BOOL)fullscreen {
    _inFullscreen = fullscreen;
    _fullscreen.symbol = fullscreen ? @"arrow.down.right.and.arrow.up.left" : @"arrow.up.left.and.arrow.down.right";
    _fullscreen.accessibilityLabel = _fullscreen.toolTip = fullscreen ? @"Exit full screen (F)" : @"Enter full screen (F)";
    self.fill = fullscreen ? [TWColor(0x101014) colorWithAlphaComponent:.92] : TWBackground();
}

- (void)showVariant:(TWVariant *)variant {
    _quality.title = [variant.label stringByReplacingOccurrencesOfString:@" (Source)" withString:@""];
    _quality.accessibilityLabel = [@"Quality, " stringByAppendingString:variant.label];
    _quality.toolTip = [@"Video quality · " stringByAppendingString:variant.label];
    self.needsLayout = YES;
}

- (void)update:(play_state)s delayed:(BOOL)delayed {
    _pause.enabled = s.phase == PLAY_RUNNING;
    _pause.symbol = s.paused ? @"play.fill" : @"pause.fill";
    _pause.accessibilityLabel = _pause.toolTip = s.paused ? @"Play (Space)" : @"Pause (Space)";
    BOOL silent = s.muted || s.volume <= 0;
    _speaker.symbol = silent ? @"speaker.slash.fill" : s.volume < 33 ? @"speaker.wave.1.fill" :
                      s.volume < 70 ? @"speaker.wave.2.fill" : @"speaker.wave.3.fill";
    _speaker.accessibilityLabel = _speaker.toolTip = silent ? @"Unmute (M)" : @"Mute (M)";
    if (!_volume.cell.highlighted) _volume.doubleValue = silent ? 0 : s.volume;
    _volume.toolTip = [NSString stringWithFormat:@"Volume %.0f%%", _volume.doubleValue];
    BOOL live = s.phase == PLAY_RUNNING && !delayed && !s.paused && !s.buffering;
    _live.style = live ? TWLive : TWPlain;
    _live.title = live ? @"LIVE" : s.phase == PLAY_RUNNING ? @"Go live" : @"Reload";
    _live.accessibilityLabel = _live.title;
    _live.needsDisplay = YES;
}
@end

@implementation TWPlaybackNotice {
    NSProgressIndicator *_spinner;
    NSTextField *_text;
    TWButton *_retry;
    NSImageView *_symbol;
}

- (instancetype)initWithTarget:(id)target {
    if (!(self = [super initWithFrame:NSZeroRect])) return nil;
    self.fill = TWColor(0x0B0B0E);
    _text = TWLabel(@"", 15, NSFontWeightMedium, TWText());
    _text.alignment = NSTextAlignmentCenter;
    _text.usesSingleLineMode = NO;
    _text.lineBreakMode = NSLineBreakByWordWrapping;
    _spinner = [NSProgressIndicator new];
    _spinner.style = NSProgressIndicatorStyleSpinning;
    _spinner.displayedWhenStopped = NO;
    _symbol = [NSImageView imageViewWithImage:TWSymbol(@"waveform", 34, TWAccent())];
    _retry = [TWButton button:@"arrow.clockwise" title:@"Retry" help:@"Retry playback"
                       target:target action:@selector(reload:)];
    _retry.style = TWQuiet;
    _retry.symbolSize = 13;
    for (NSView *v in @[_text, _spinner, _symbol, _retry]) [self addSubview:v];
    return self;
}

- (void)show:(NSString *)message loading:(BOOL)loading retry:(BOOL)retry {
    self.hidden = message == nil;
    _text.stringValue = message ?: @"";
    _retry.hidden = !retry;
    _symbol.hidden = retry || loading || !message;
    if (loading) [_spinner startAnimation:nil];
    else [_spinner stopAnimation:nil];
    self.needsLayout = YES;
}

- (void)layout {
    [super layout];
    CGFloat cx = floor(NSMidX(self.bounds)), cy = floor(NSMidY(self.bounds));
    _spinner.frame = NSMakeRect(cx - 16, cy - 33, 32, 32);
    _symbol.frame = NSMakeRect(cx - 35, cy - 44, 70, 50);
    _text.frame = NSMakeRect(24, cy + (_retry.hidden ? 16 : -44), MAX(0, NSWidth(self.bounds) - 48), 48);
    _retry.frame = NSMakeRect(cx - 50, cy + 10, 100, 34);
}
@end
