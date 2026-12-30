#import "TWOpenView.h"
#import <QuartzCore/QuartzCore.h>

@implementation TWOpenView {
    TWView *_box;
    TWView *_input;
    TWButton *_close;
    NSProgressIndicator *_spinner;
    NSImageView *_link;
    NSImageView *_logo;
    NSTextField *_wordmark;
}

- (instancetype)initWithFrame:(NSRect)frame {
    if (!(self = [super initWithFrame:frame])) return nil;
    _box = [TWView new];
    _box.fill = TWBackground();
    [self addSubview:_box];
    _logo = [NSImageView imageViewWithImage:TWMark(44, NO)];
    [_box addSubview:_logo];
    _wordmark = TWLabel(@"twitch.mpv", 31, NSFontWeightBold, TWText());
    [_wordmark sizeToFit];
    [_box addSubview:_wordmark];

    _input = [TWView new];
    _input.fill = TWColor(0x23232A);
    _input.layer.cornerRadius = 10;
    _input.layer.borderWidth = 1;
    _input.layer.borderColor = TWColor(0x45454E).CGColor;
    [_box addSubview:_input];
    _link = [NSImageView imageViewWithImage:TWSymbol(@"link", 16, TWSecondary())];
    [_input addSubview:_link];
    _field = [NSTextField new];
    _field.accessibilityLabel = @"Twitch channel link or name";
    _field.placeholderAttributedString = [[NSAttributedString alloc] initWithString:@"twitch.tv/channel or channel name"
         attributes:@{NSForegroundColorAttributeName:TWColor(0xA1A1AF)}];
    _field.bordered = NO;
    _field.drawsBackground = NO;
    _field.focusRingType = NSFocusRingTypeNone;
    _field.usesSingleLineMode = YES;
    _field.font = [NSFont systemFontOfSize:15];
    _field.textColor = TWText();
    _field.target = self;
    _field.action = @selector(open:);
    _field.delegate = self;
    [_input addSubview:_field];

    _watch = [TWButton button:@"play.fill" title:@"Watch" help:@"Watch stream" target:self action:@selector(open:)];
    _watch.style = TWPrimary;
    _watch.symbolSize = 12;
    _watch.font = [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold];
    [_box addSubview:_watch];
    _spinner = [NSProgressIndicator new];
    _spinner.style = NSProgressIndicatorStyleSpinning;
    _spinner.controlSize = NSControlSizeSmall;
    _spinner.displayedWhenStopped = NO;
    [_input addSubview:_spinner];
    _notice = TWLabel(@"", 13, NSFontWeightRegular, TWColor(0xFF969C));
    _notice.usesSingleLineMode = NO;
    _notice.lineBreakMode = NSLineBreakByWordWrapping;
    _notice.maximumNumberOfLines = 2;
    [_box addSubview:_notice];
    _close = [TWButton button:@"xmark" title:nil help:@"Cancel" target:self action:@selector(cancelOperation:)];
    _close.symbolSize = 13;
    [_box addSubview:_close];
    self.overlay = NO;
    return self;
}

- (void)setOverlay:(BOOL)overlay {
    _overlay = overlay;
    _close.hidden = !overlay;
    _box.layer.cornerRadius = overlay ? 18 : 0;
    _box.layer.borderWidth = overlay ? 1 : 0;
    _box.layer.borderColor = TWColor(0x414149).CGColor;
    self.fill = overlay ? [NSColor.blackColor colorWithAlphaComponent:0.6] : TWBackground();
    self.needsLayout = YES;
}

- (void)layout {
    [super layout];
    CGFloat width = MIN(600, NSWidth(self.bounds) - (_overlay ? 36 : 0));
    CGFloat height = MIN(254, NSHeight(self.bounds) - (_overlay ? 30 : 0));
    _box.frame = NSMakeRect(floor(NSMidX(self.bounds) - width / 2), floor(NSMidY(self.bounds) - height / 2), width, height);
    CGFloat margin = width < 525 ? 22 : 42;
    CGFloat wordX = floor((width - NSWidth(_wordmark.bounds) - 53) / 2);
    CGFloat base = floor(height / 2);
    _logo.frame = NSMakeRect(wordX, base - 65, 44, 44);
    [_wordmark setFrameOrigin:NSMakePoint(wordX + 53, base - 64)];
    _input.frame = NSMakeRect(margin, base + 9, width - 2 * margin - 118, 46);
    _link.frame = NSMakeRect(13, 11, 24, 24);
    _spinner.frame = NSMakeRect(17, 15, 16, 16);
    _field.frame = NSMakeRect(44, 13, NSWidth(_input.bounds) - 54, 22);
    _watch.frame = NSMakeRect(width - margin - 108, base + 9, 108, 46);
    _notice.frame = NSMakeRect(margin, base + 65, width - margin * 2, 39);
    _close.frame = NSMakeRect(width - 43, 11, 32, 32);
}

- (void)focus {
    [self.window makeFirstResponder:_field];
    [_field selectText:nil];
    _input.layer.borderColor = TWAccent().CGColor;
}

- (void)setBusy:(BOOL)busy {
    _busy = busy;
    _link.hidden = busy;
    _watch.enabled = !busy;
    if (busy) {
        [_spinner startAnimation:nil];
        _notice.stringValue = @"";
    } else {
        [_spinner stopAnimation:nil];
    }
}

- (void)showError:(NSString *)message {
    self.busy = NO;
    _notice.stringValue = message;
    [self focus];
    _input.layer.borderColor = _notice.textColor.CGColor;
    NSAccessibilityPostNotificationWithUserInfo(self, NSAccessibilityAnnouncementRequestedNotification,
        @{NSAccessibilityAnnouncementKey:message, NSAccessibilityPriorityKey:@(NSAccessibilityPriorityHigh)});
}

- (void)open:(id)sender {
    if (!_busy && _submit) _submit(_field.stringValue);
}

- (void)controlTextDidBeginEditing:(NSNotification *)note {
    _input.layer.borderColor = TWAccent().CGColor;
}

- (void)controlTextDidChange:(NSNotification *)note {
    if (_busy && _edited) _edited();
    _notice.stringValue = @"";
    _input.layer.borderColor = TWAccent().CGColor;
}

- (BOOL)control:(NSControl *)control textView:(NSTextView *)textView doCommandBySelector:(SEL)command {
    if (command == @selector(cancelOperation:)) {
        [self cancelOperation:nil];
        return YES;
    }
    if (command == @selector(insertNewline:)) {
        [self open:control];
        return YES;
    }
    return NO;
}

- (void)cancelOperation:(id)sender { if (_cancel) _cancel(); }

- (void)mouseDown:(NSEvent *)event {
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    if (_overlay && !NSPointInRect(point, _box.frame)) [self cancelOperation:nil];
    else [self focus];
}
@end
