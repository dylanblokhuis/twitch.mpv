#import "TWUI.h"
#import <QuartzCore/QuartzCore.h>

NSColor *TWColor(uint32_t rgb) {
    return [NSColor colorWithSRGBRed:(rgb >> 16 & 255) / 255.0 green:(rgb >> 8 & 255) / 255.0
                                blue:(rgb & 255) / 255.0 alpha:1];
}
NSColor *TWAccent(void) { return TWColor(0xB49AFF); }
NSColor *TWText(void) { return TWColor(0xF5F5F8); }
NSColor *TWSecondary(void) { return TWColor(0xA8A8B5); }
NSColor *TWBackground(void) { return TWColor(0x16161A); }
NSColor *TWSeparator(void) { return TWColor(0x313137); }

NSImage *TWSymbol(NSString *name, CGFloat points, NSColor *color) {
    if (!name.length) return nil;
    NSImage *image = [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
    NSImageSymbolConfiguration *size = [NSImageSymbolConfiguration configurationWithPointSize:points
                                                                                       weight:NSFontWeightMedium];
    NSImageSymbolConfiguration *palette = [NSImageSymbolConfiguration configurationWithPaletteColors:@[color]];
    return [image imageWithSymbolConfiguration:[size configurationByApplyingConfiguration:palette]];
}

// One vector mark, shared by the launch window, About panel and iconset.
NSImage *TWMark(CGFloat side, BOOL dockIcon) {
    return [NSImage imageWithSize:NSMakeSize(side, side) flipped:NO drawingHandler:^BOOL(NSRect rect) {
        NSAffineTransform *transform = [NSAffineTransform transform];
        [transform scaleBy:side / 100.0];
        [transform concat];
        if (dockIcon) {
            NSBezierPath *tile = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(8, 8, 84, 84)
                                                                xRadius:19 yRadius:19];
            [NSGraphicsContext saveGraphicsState];
            NSShadow *shadow = [NSShadow new];
            shadow.shadowOffset = NSMakeSize(0, -2);
            shadow.shadowColor = [NSColor.blackColor colorWithAlphaComponent:0.32];
            shadow.shadowBlurRadius = 3;
            [shadow set];
            [TWBackground() setFill];
            [tile fill];
            [NSGraphicsContext restoreGraphicsState];
            NSGradient *shine = [[NSGradient alloc] initWithStartingColor:TWColor(0x34333D)
                                                              endingColor:TWColor(0x121117)];
            [shine drawInBezierPath:tile angle:-90];
            NSAffineTransform *inset = [NSAffineTransform transform];
            [inset translateXBy:19 yBy:18];
            [inset scaleBy:0.62];
            [inset concat];
        }
        NSBezierPath *body = [NSBezierPath bezierPath];
        [body moveToPoint:NSMakePoint(25, 23)];
        [body lineToPoint:NSMakePoint(19, 23)];
        [body curveToPoint:NSMakePoint(4, 38) controlPoint1:NSMakePoint(10, 23) controlPoint2:NSMakePoint(4, 29)];
        [body lineToPoint:NSMakePoint(4, 78)];
        [body curveToPoint:NSMakePoint(19, 93) controlPoint1:NSMakePoint(4, 87) controlPoint2:NSMakePoint(10, 93)];
        [body lineToPoint:NSMakePoint(81, 93)];
        [body curveToPoint:NSMakePoint(96, 78) controlPoint1:NSMakePoint(90, 93) controlPoint2:NSMakePoint(96, 87)];
        [body lineToPoint:NSMakePoint(96, 38)];
        [body curveToPoint:NSMakePoint(81, 23) controlPoint1:NSMakePoint(96, 29) controlPoint2:NSMakePoint(90, 23)];
        [body lineToPoint:NSMakePoint(51, 23)];
        [body lineToPoint:NSMakePoint(30, 7)];
        [body curveToPoint:NSMakePoint(25, 10) controlPoint1:NSMakePoint(27, 5) controlPoint2:NSMakePoint(25, 6)];
        [body closePath];
        [body moveToPoint:NSMakePoint(41, 77)];
        [body curveToPoint:NSMakePoint(36, 74) controlPoint1:NSMakePoint(38, 79) controlPoint2:NSMakePoint(36, 77)];
        [body lineToPoint:NSMakePoint(36, 42)];
        [body curveToPoint:NSMakePoint(41, 39) controlPoint1:NSMakePoint(36, 39) controlPoint2:NSMakePoint(38, 37)];
        [body lineToPoint:NSMakePoint(69, 55)];
        [body curveToPoint:NSMakePoint(69, 61) controlPoint1:NSMakePoint(72, 57) controlPoint2:NSMakePoint(72, 59)];
        [body closePath];
        body.windingRule = NSWindingRuleEvenOdd;
        NSGradient *ink = [[NSGradient alloc] initWithStartingColor:TWColor(0xCFB9FF) endingColor:TWColor(0x9362FF)];
        [ink drawInBezierPath:body angle:-68];
        return YES;
    }];
}

NSTextField *TWLabel(NSString *text, CGFloat size, NSFontWeight weight, NSColor *color) {
    NSTextField *field = [NSTextField labelWithString:text];
    field.font = [NSFont systemFontOfSize:size weight:weight];
    field.textColor = color;
    field.lineBreakMode = NSLineBreakByTruncatingTail;
    field.usesSingleLineMode = YES;
    return field;
}

@implementation TWView
- (BOOL)isFlipped { return YES; }
- (void)setFill:(NSColor *)fill {
    _fill = fill;
    self.wantsLayer = YES;
    self.layer.backgroundColor = fill.CGColor;
}
@end

@implementation TWButton {
    NSTrackingArea *_tracking;
    BOOL _hover;
}

+ (instancetype)button:(NSString *)symbol title:(NSString *)title help:(NSString *)help
                target:(id)target action:(SEL)action {
    TWButton *button = [self buttonWithTitle:title ?: @"" target:target action:action];
    button.symbol = symbol;
    button.symbolSize = 15;
    button.toolTip = help;
    button.accessibilityLabel = help ?: title;
    button.bordered = NO;
    button.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    button.focusRingType = NSFocusRingTypeExterior;
    return button;
}

- (void)setSymbol:(NSString *)symbol {
    if ([_symbol isEqual:symbol]) return;
    _symbol = [symbol copy];
    self.needsDisplay = YES;
}

- (void)updateTrackingAreas {
    if (_tracking) [self removeTrackingArea:_tracking];
    [super updateTrackingAreas];
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect
        options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
        owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}
- (void)mouseEntered:(NSEvent *)event { _hover = YES; self.needsDisplay = YES; }
- (void)mouseExited:(NSEvent *)event { _hover = NO; self.needsDisplay = YES; }
- (void)resetCursorRects {
    if (self.enabled) [self addCursorRect:self.bounds cursor:NSCursor.pointingHandCursor];
}

- (void)drawRect:(NSRect)dirty {
    BOOL primary = _style == TWPrimary;
    BOOL hovered = _hover && self.enabled;
    BOOL down = self.highlighted;
    NSColor *tint = primary ? TWColor(0x1C1236) : TWText();
    if (!self.enabled) tint = [tint colorWithAlphaComponent:0.42];
    NSColor *background = nil;
    if (primary)
        background = !self.enabled ? TWColor(0x62547D) : down ? TWColor(0x9C80E9) :
                     hovered ? TWColor(0xC6B2FF) : TWAccent();
    else if (hovered || down || _style == TWQuiet)
        background = [NSColor.whiteColor colorWithAlphaComponent:down ? 0.18 : hovered ? 0.12 : 0.075];
    if (background) {
        CGFloat r = primary ? 10 : 7;
        [background setFill];
        [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:r yRadius:r] fill];
    }
    NSImage *icon = TWSymbol(_symbol, _symbolSize, tint);
    NSImage *arrow = _chevron ? TWSymbol(@"chevron.down", 10, TWSecondary()) : nil;
    NSDictionary *attrs = @{NSFontAttributeName: self.font, NSForegroundColorAttributeName: tint};
    NSSize text = [self.title sizeWithAttributes:attrs];
    CGFloat leading = _style == TWLive ? 13 : icon ? icon.size.width + (text.width ? 6 : 0) : 0;
    CGFloat width = leading + text.width + (arrow ? arrow.size.width + 6 : 0);
    CGFloat x = round((NSWidth(self.bounds) - width) / 2);
    CGFloat midY = NSMidY(self.bounds);
    if (_style == TWLive) {
        [TWColor(0xFF5364) setFill];
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(x, midY - 3.5, 7, 7)] fill];
    } else if (icon) {
        NSRect dest = NSMakeRect(x, round(midY - icon.size.height / 2), icon.size.width, icon.size.height);
        [icon drawInRect:dest fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1
          respectFlipped:YES hints:nil];
    }
    if (text.width) [self.title drawAtPoint:NSMakePoint(x + leading, round(midY - text.height / 2))
                              withAttributes:attrs];
    if (arrow) {
        NSRect dest = NSMakeRect(x + leading + text.width + 6, round(midY - arrow.size.height / 2),
                                 arrow.size.width, arrow.size.height);
        [arrow drawInRect:dest fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
                 fraction:1 respectFlipped:YES hints:nil];
    }
}
@end
