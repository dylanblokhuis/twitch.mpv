#import "TWChatRow.h"
#import "TWUI.h"
#import <CoreText/CoreText.h>

static const CGFloat kInset = 15, kEmoteHeight = 26;
static NSString *const kInline = @"TWInline";

// A run delegate reserves one inline box for a badge or stack of emotes.
// Zero-width 7TV modifiers share the previous box even across a line wrap.
@interface TWInline : NSObject
@property (nonatomic) NSImage *badge;
@property (nonatomic) NSMutableArray<TWEmote *> *stack;
@property (nonatomic) NSRect rect;
@end
@implementation TWInline
@end

static CGFloat Ascent(void *context) { return NSHeight([(__bridge TWInline *)context rect]) / 2 + 5; }
static CGFloat Descent(void *context) { return Ascent(context) - 10; }
static CGFloat Width(void *context) { return NSWidth([(__bridge TWInline *)context rect]) + 2; }
static void Release(void *context) { CFRelease(context); }

static void AppendBox(NSMutableAttributedString *line, TWInline *box) {
    CTRunDelegateCallbacks callbacks = {kCTRunDelegateVersion1, Release, Ascent, Descent, Width};
    CTRunDelegateRef delegate = CTRunDelegateCreate(&callbacks, (__bridge_retained void *)box);
    [line appendAttributedString:[[NSAttributedString alloc] initWithString:@"\uFFFC" attributes:@{
        (__bridge NSString *)kCTRunDelegateAttributeName:(__bridge id)delegate, kInline:box
    }]];
    CFRelease(delegate);
}

static NSDictionary *TextAttributes(NSFont *font, NSColor *color) {
    return @{NSFontAttributeName:font, (__bridge NSString *)kCTForegroundColorAttributeName:(id)color.CGColor};
}

static NSColor *NameColor(TWChatMessage *m) {
    static const uint32_t colors[] = {0xFF9690, 0x7EDDA1, 0x84C3FF, 0xFFBF7C, 0xB49AFF, 0xF397C8, 0x65D9DB};
    uint32_t rgb = colors[m.name.hash % (sizeof(colors) / sizeof(*colors))];
    if (m.color.length == 7) rgb = (uint32_t)strtoul(m.color.UTF8String + 1, NULL, 16);
    NSColor *c = TWColor(rgb);
    // Keep custom name hues recognizable on dark backgrounds, including Twitch's deep blues.
    CGFloat brightness = .2126 * c.redComponent + .7152 * c.greenComponent + .0722 * c.blueComponent;
    if (brightness < .58) c = [c blendedColorWithFraction:(.58 - brightness) / (1 - brightness)
                                                       ofColor:NSColor.whiteColor];
    return c;
}

static NSImage *Badge(NSArray<NSString *> *names) {
    static NSDictionary *images;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        images = @{
            @"broadcaster":TWSymbol(@"video.fill", 12, TWColor(0xFF6978)),
            @"moderator":TWSymbol(@"checkmark.shield.fill", 12, TWColor(0x4ED18A)),
            @"vip":TWSymbol(@"diamond.fill", 11, TWColor(0xFC73D2)),
            @"staff":TWSymbol(@"checkmark.seal.fill", 12, TWAccent()),
            @"subscriber":TWSymbol(@"star.fill", 11, TWAccent()),
            @"founder":TWSymbol(@"star.fill", 11, TWAccent()),
        };
    });
    for (NSString *name in names) if (images[name]) return images[name];
    return nil;
}

static NSRegularExpression *Words(void) {
    static NSRegularExpression *words;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        words = [NSRegularExpression regularExpressionWithPattern:@"\\S+" options:0 error:NULL];
    });
    return words;
}

static NSAttributedString *MessageText(TWChatMessage *m, TWEmotes *emotes) {
    NSMutableAttributedString *out = [NSMutableAttributedString new];
    NSImage *badge = Badge(m.badges);
    if (badge) {
        TWInline *box = [TWInline new];
        box.badge = badge;
        box.rect = NSMakeRect(0, 0, 15, 15);
        AppendBox(out, box);
    }
    NSColor *name = NameColor(m);
    NSString *prefix = [m.name stringByAppendingString:m.action ? @" " : @": "];
    [out appendAttributedString:[[NSAttributedString alloc] initWithString:prefix
        attributes:TextAttributes([NSFont systemFontOfSize:14 weight:NSFontWeightSemibold], name)]];
    NSDictionary *style = TextAttributes([NSFont systemFontOfSize:14], m.action ? name : TWColor(0xE2E2E9));
    NSString *text = m.text;
    NSMutableDictionary<NSValue *, TWEmote *> *tokens = [NSMutableDictionary dictionary];
    [m.emotes enumerateKeysAndObjectsUsingBlock:^(NSValue *range, NSString *emoteID, BOOL *stop) {
        NSString *token = [text substringWithRange:range.rangeValue];
        tokens[range] = [emotes twitchEmoteWithID:emoteID name:token];
    }];
    [Words() enumerateMatchesInString:text options:0 range:NSMakeRange(0, text.length)
                           usingBlock:^(NSTextCheckingResult *match, NSMatchingFlags flags, BOOL *stop) {
        TWEmote *emote = [emotes emoteForToken:[text substringWithRange:match.range]];
        if (!emote) return;
        for (NSValue *native in m.emotes)
            if (NSIntersectionRange(match.range, native.rangeValue).length) return;
        tokens[[NSValue valueWithRange:match.range]] = emote;
    }];
    NSArray *ranges = [tokens.allKeys sortedArrayUsingComparator:^NSComparisonResult(NSValue *a, NSValue *b) {
        return a.rangeValue.location < b.rangeValue.location ? NSOrderedAscending : NSOrderedDescending;
    }];
    TWInline *base = nil;
    NSUInteger cursor = 0;
    for (NSValue *key in ranges) {
        NSRange range = key.rangeValue;
        NSString *gap = [text substringWithRange:NSMakeRange(cursor, range.location - cursor)];
        TWEmote *emote = tokens[key];
        if (emote.zeroWidth && base && ![gap stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet].length) {
            [base.stack addObject:emote];
        } else {
            if (gap.length) [out appendAttributedString:[[NSAttributedString alloc] initWithString:gap attributes:style]];
            base = [TWInline new];
            base.stack = [NSMutableArray arrayWithObject:emote];
            CGFloat w = round(MAX(12, MIN(104, kEmoteHeight * emote.aspectRatio)));
            base.rect = NSMakeRect(0, 0, w, kEmoteHeight);
            AppendBox(out, base);
        }
        cursor = NSMaxRange(range);
    }
    if (cursor < text.length)
        [out appendAttributedString:[[NSAttributedString alloc] initWithString:[text substringFromIndex:cursor]
                                                                     attributes:style]];
    return out;
}

@interface TWLine : NSObject
@property (nonatomic) id glyphs;
@property (nonatomic) CGFloat baseline;
@end
@implementation TWLine
@end

@implementation TWChatRow {
    NSMutableArray<TWLine *> *_lines;
    NSMutableArray<TWInline *> *_boxes;
}

- (instancetype)initWithMessage:(TWChatMessage *)message {
    if ((self = [super init])) _message = message;
    return self;
}

- (void)layoutAtWidth:(CGFloat)width emotes:(TWEmotes *)emotes {
    _lines = [NSMutableArray array];
    _boxes = nil;
    _height = 3;
    NSAttributedString *text = MessageText(_message, emotes);
    CTTypesetterRef typesetter = CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)text);
    for (CFIndex start = 0; start < (CFIndex)text.length;) {
        CFIndex count = CTTypesetterSuggestLineBreak(typesetter, start, MAX(120, width - kInset * 2));
        if (count < 1) count = [text.string rangeOfComposedCharacterSequenceAtIndex:start].length;
        CTLineRef glyphs = CTTypesetterCreateLine(typesetter, CFRangeMake(start, count));
        CGFloat ascent, descent;
        CTLineGetTypographicBounds(glyphs, &ascent, &descent, NULL);
        TWLine *line = [TWLine new];
        line.glyphs = CFBridgingRelease(glyphs);
        line.baseline = _height + ceil(ascent);
        [_lines addObject:line];
        for (id part in (__bridge NSArray *)CTLineGetGlyphRuns(glyphs)) {
            CTRunRef run = (__bridge CTRunRef)part;
            NSDictionary *attrs = (__bridge NSDictionary *)CTRunGetAttributes(run);
            TWInline *box = attrs[kInline];
            if (!box || !CTRunGetGlyphCount(run)) continue;
            CGPoint pos = CGPointZero;
            CTRunGetPositions(run, CFRangeMake(0, 1), &pos);
            NSRect frame = box.rect;
            frame.origin = NSMakePoint(kInset + round(pos.x), line.baseline - round(NSHeight(frame) / 2 + 5));
            box.rect = frame;
            if (!_boxes) _boxes = [NSMutableArray array];
            [_boxes addObject:box];
        }
        _height = line.baseline + ceil(descent) + 2;
        start += count;
    }
    _height += 3;
    CFRelease(typesetter);
}

- (void)drawInRect:(NSRect)dirty emotes:(TWEmotes *)emotes atTime:(NSTimeInterval)time {
    CGContextRef ctx = NSGraphicsContext.currentContext.CGContext;
    CGContextSaveGState(ctx);
    CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
    CGContextScaleCTM(ctx, 1, -1);
    for (TWLine *line in _lines) {
        CGContextSetTextPosition(ctx, kInset, -(_top + line.baseline));
        CTLineDraw((__bridge CTLineRef)line.glyphs, ctx);
    }
    CGContextRestoreGState(ctx);
    for (TWInline *box in _boxes) {
        NSRect rect = NSOffsetRect(box.rect, 0, _top);
        if (!NSIntersectsRect(rect, dirty)) continue;
        if (box.badge) {
            NSSize size = box.badge.size;
            NSRect position = NSMakeRect(NSMidX(rect) - size.width / 2, NSMidY(rect) - size.height / 2,
                                         size.width, size.height);
            [box.badge drawInRect:position fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
                         fraction:1 respectFlipped:YES hints:nil];
        }
        for (TWEmote *emote in box.stack) {
            TWEmoteImage *image = [emotes imageForEmote:emote];
            if (!image) {
                if (emote == box.stack.firstObject) {
                    NSDictionary *attrs = @{NSFontAttributeName:[NSFont systemFontOfSize:11],
                                            NSForegroundColorAttributeName:TWSecondary()};
                    [emote.name drawInRect:NSInsetRect(rect, 0, 5) withAttributes:attrs];
                }
                continue;
            }
            CGFloat scale = MIN(NSWidth(rect) / image.size.width, NSHeight(rect) / image.size.height);
            NSSize size = NSMakeSize(image.size.width * scale, image.size.height * scale);
            NSRect dest = NSMakeRect(NSMidX(rect) - size.width / 2, NSMidY(rect) - size.height / 2,
                                     size.width, size.height);
            [[image frameAtTime:time] drawInRect:dest fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
                                        fraction:1 respectFlipped:YES hints:nil];
        }
    }
}

- (NSTimeInterval)nextChangeAfter:(NSTimeInterval)time emotes:(TWEmotes *)emotes {
    NSTimeInterval next = INFINITY;
    for (TWInline *box in _boxes) {
        for (TWEmote *emote in box.stack) {
            TWEmoteImage *image = [emotes imageForEmote:emote];
            if (image.animated) next = MIN(next, [image timeUntilNextFrame:time]);
        }
    }
    return next;
}

- (NSString *)emoteNameAtPoint:(NSPoint)point {
    for (TWInline *box in _boxes) {
        if (NSPointInRect(point, NSOffsetRect(box.rect, 0, _top)))
            return [[box.stack valueForKey:@"name"] componentsJoinedByString:@" + "];
    }
    return nil;
}
@end
