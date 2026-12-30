// Exercise AppKit and the embedded mpv output together. The offline case uses
// the same local H.264/AAC fixture as Windows, with neither Twitch nor 7TV.
#import "TWPlayerView.h"
#import "TWChatRow.h"
#import <objc/runtime.h>
#import <AVFoundation/AVFoundation.h>
#include <locale.h>

@interface TWStream (Fixture)
- (instancetype)initPrivate;
@end
@interface TWVariant (Fixture)
- (instancetype)initPrivate;
@end
@interface TWPlayerView (Fixture)
- (void)adopt:(TWStream *)stream;
- (void)playbackChanged:(play_state)state;
@end
@interface TWChatPane (Fixture)
- (void)append:(TWChatMessage *)message;
- (void)refresh;
- (void)scrolled:(NSNotification *)note;
- (void)removeUser:(NSString *)user message:(NSString *)message;
@end

@interface TWEmote (Fixture)
- (instancetype)initWithKey:(NSString *)key name:(NSString *)name zeroWidth:(BOOL)zeroWidth url:(NSURL *)url;
@end
@interface TWEmoteImage (Fixture)
- (instancetype)initWithFrames:(NSArray<NSImage *> *)frames ends:(NSData *)ends size:(NSSize)size;
@end

// Stands in for TWEmotes, which would go online.
@interface FakeEmotes : NSObject
@property (nonatomic) NSDictionary<NSString *, TWEmote *> *badges, *emotes;
@property (nonatomic) NSMutableDictionary<NSString *, TWEmoteImage *> *images;
@end
@implementation FakeEmotes
- (TWEmote *)badgeForToken:(NSString *)token { return _badges[token]; }
- (TWEmote *)emoteForToken:(NSString *)token { return _emotes[token]; }
- (TWEmoteImage *)imageForEmote:(TWEmote *)emote { return _images[emote.key]; }
@end

// Counts redraws the transcript asks for.
@interface TWTranscript : NSView
@end
@interface HoverTranscript : TWTranscript
@property (nonatomic) int redraws;
@property (nonatomic) NSRect redrawn;
@end
@implementation HoverTranscript
- (void)setNeedsDisplayInRect:(NSRect)rect {
    _redraws++;
    _redrawn = NSUnionRect(_redrawn,rect);
    [super setNeedsDisplayInRect:rect];
}
@end

// Rows move under a pointer that rests where the test puts it.
@interface HoverWindow : NSWindow
@property (nonatomic) NSPoint pointer;
@end
@implementation HoverWindow
- (NSPoint)mouseLocationOutsideOfEventStream { return _pointer; }
@end

static int checks, failures;
#define CHECK(test) do { checks++; if (!(test)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #test); failures++; } } while (0)
#define WAIT(seconds, test) do { \
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:(seconds)]; \
    while (!(test) && end.timeIntervalSinceNow > 0) spin(.01); \
    CHECK(test); \
} while(0)

static void spin(NSTimeInterval seconds) {
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (end.timeIntervalSinceNow > 0) @autoreleasepool {
        NSTimeInterval step = MIN(.01,end.timeIntervalSinceNow);
        NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
            untilDate:[NSDate dateWithTimeIntervalSinceNow:step] inMode:NSDefaultRunLoopMode dequeue:YES];
        if (event) [NSApp sendEvent:event];
        [NSApp updateWindows];
    }
}

static TWStream *fixture(void) {
    TWStream *stream = [[TWStream alloc] initPrivate];
    [stream setValue:@"fixture" forKey:@"login"];
    [stream setValue:@"Fixture" forKey:@"displayName"];
    [stream setValue:@"Local H.264 and AAC" forKey:@"title"];
    NSMutableArray *variants = [NSMutableArray array];
    for (NSString *label in @[@"720p (Source)",@"480p",@"Audio only"]) {
        TWVariant *v = [[TWVariant alloc] initPrivate];
        [v setValue:label forKey:@"label"];
        [v setValue:@([label hasSuffix:@"(Source)"]) forKey:@"source"];
        [v setValue:@([label hasPrefix:@"Audio"]) forKey:@"audioOnly"];
        [v setValue:@(label.integerValue) forKey:@"height"];
        [v setValue:[NSURL fileURLWithPath:label.integerValue==480 ?
            @"tests/fixtures/low.mp4" : @"tests/fixtures/bars.mp4"] forKey:@"url"];
        [variants addObject:v];
    }
    [stream setValue:variants forKey:@"variants"];
    return stream;
}

// Test process only. Prevent any room connection for the local fixture.
static void noChat(id pane, SEL cmd, NSString *login, NSString *channelID) {}

static void checkHistory(TWChatPane *pane) {
    pane.active = YES;
    NSScrollView *scroll = [pane valueForKey:@"scroll"];
    NSArray<TWChatRow *> *rows = [scroll.documentView valueForKey:@"rows"];
    for (int i=0; i<2350; ++i) {
        TWChatMessage *message = [TWChatMessage new];
        [message setValue:@"Viewer" forKey:@"name"];
        [message setValue:@(i).stringValue forKey:@"messageID"];
        [message setValue:[NSString stringWithFormat:@"Test message %d 👋",i] forKey:@"text"];
        [pane append:message];
        if (i==349) {
            [pane refresh];
            CHECK(rows.count==350);
            if (rows.count!=350) return;
            [scroll.contentView scrollToPoint:NSMakePoint(0,rows[20].top+4)];
            [pane scrolled:nil];
        }
        if (i>349 && !(i%100)) [pane refresh];
    }
    [pane refresh];
    CHECK(pane.messageCount==700 && rows.count==350);
    CHECK([rows[20].message.messageID isEqualToString:@"20"]);
    CHECK(fabs(NSMinY(scroll.contentView.bounds)-rows[20].top-4)<1);
    [pane removeUser:nil message:@"2349"];
    [pane jumpToLatest:nil];
    CHECK([rows.lastObject.message.messageID isEqualToString:@"2348"]);
    CHECK(rows.count==350 && pane.messageCount==350);
}

static TWEmote *named(NSString *name) { return [[TWEmote alloc] initWithKey:name name:name zeroWidth:NO url:nil]; }

static NSBitmapImageRep *render(TWChatRow *row, FakeEmotes *emotes) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:340 pixelsHigh:(NSInteger)ceil(row.height)
        bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    CGContextRef ctx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep].CGContext;
    CGContextTranslateCTM(ctx,0,rep.pixelsHigh);
    CGContextScaleCTM(ctx,1,-1);
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:ctx flipped:YES];
    [row drawInRect:NSMakeRect(0,0,340,row.height) emotes:(id)emotes atTime:0];
    [NSGraphicsContext restoreGraphicsState];
    return rep;
}

// Number of drawn pixels in an area.
static int ink(NSBitmapImageRep *rep, NSRect area) {
    int count = 0;
    for (NSInteger y=(NSInteger)NSMinY(area); y<NSMaxY(area); ++y)
        for (NSInteger x=(NSInteger)NSMinX(area); x<NSMaxX(area); ++x)
            count += [rep colorAtX:x y:y].alphaComponent > .05;
    return count;
}

static void checkBadges(void) {
    FakeEmotes *emotes = [FakeEmotes new];
    emotes.badges = @{@"subscriber/3012":named(@"1-Year Subscriber"),@"sub-gifter/50":named(@"50 Gift Subs")};
    emotes.emotes = @{@"Kappa":named(@"Kappa")};
    emotes.images = [NSMutableDictionary dictionary];
    TWChatMessage *message = [TWChatMessage new];
    [message setValue:@"Viewer" forKey:@"name"];
    [message setValue:@"Kappa hello" forKey:@"text"];
    [message setValue:@[@"moderator/1",@"subscriber/3012",@"unknown/9",@"sub-gifter/50"] forKey:@"badges"];
    TWChatRow *row = [[TWChatRow alloc] initWithMessage:message];
    [row layoutAtWidth:340 emotes:(id)emotes];
    NSArray *boxes = [row valueForKey:@"boxes"];
    CHECK(boxes.count==4); // three badges and Kappa; nothing for the unknown badge
    if (boxes.count!=4) return;
    NSArray *titles = @[@"Moderator",@"1-Year Subscriber",@"50 Gift Subs",@"Kappa"];
    NSRect rects[4];
    NSPoint centers[4];
    for (int i=0; i<4; ++i) {
        rects[i] = [[boxes[i] valueForKey:@"rect"] rectValue];
        centers[i] = NSMakePoint(NSMidX(rects[i]),NSMidY(rects[i]));
        CHECK(NSMinY(rects[i])>=0 && NSMaxY(rects[i])<=row.height);
        if (i<3) CHECK(NSEqualSizes(rects[i].size,NSMakeSize(18,18)) && NSMinY(rects[i])==NSMinY(rects[0]));
        if (i) CHECK(NSMinX(rects[i])>=NSMaxX(rects[i-1])+2);
        CHECK([[row toolTipAtPoint:centers[i]] isEqual:titles[i]]);
        CHECK(i<3 ? ![row emoteNameAtPoint:centers[i]].length : [[row emoteNameAtPoint:centers[i]] isEqual:@"Kappa"]);
    }
    CHECK(NSMinX(rects[2])<=NSMinX(rects[0])+44);
    CHECK(![row toolTipAtPoint:NSMakePoint(2,2)]);

    // Loading: a symbol where there is one, otherwise blank. Only emotes show their name.
    NSBitmapImageRep *loading = render(row,emotes);
    CHECK(ink(loading,rects[0])>20 && ink(loading,rects[1])>20 && ink(loading,rects[3])>20);
    CHECK(ink(loading,rects[2])==0);
    NSImage *red = [NSImage imageWithSize:NSMakeSize(36,36) flipped:NO drawingHandler:^BOOL(NSRect rect) {
        [NSColor.redColor setFill];
        NSRectFill(rect);
        return YES;
    }];
    for (NSString *name in @[@"1-Year Subscriber",@"50 Gift Subs"])
        emotes.images[name] = [[TWEmoteImage alloc] initWithFrames:@[red] ends:NSData.data size:red.size];
    NSBitmapImageRep *loaded = render(row,emotes);
    CHECK(ink(loaded,rects[1])==18*18 && ink(loaded,rects[2])==18*18);
    NSColor *pixel = [loaded colorAtX:(NSInteger)centers[2].x y:(NSInteger)centers[2].y];
    CHECK(pixel.redComponent>.9 && pixel.blueComponent<.3);
    CHECK(ink(loaded,rects[0])==ink(loading,rects[0]));

    // The menu copies the name of an emote, never the title of a badge.
    NSView *transcript = [[NSClassFromString(@"TWTranscript") alloc] initWithFrame:NSMakeRect(0,0,340,200)];
    [transcript setValue:[@[row] mutableCopy] forKey:@"rows"];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:transcript.frame styleMask:NSWindowStyleMaskBorderless
                                                     backing:NSBackingStoreBuffered defer:YES];
    window.releasedWhenClosed = NO;
    window.contentView = transcript;
    for (int i=0; i<4; ++i) {
        NSEvent *event = [NSEvent mouseEventWithType:NSEventTypeRightMouseDown location:[transcript convertPoint:centers[i] toView:nil]
            modifierFlags:0 timestamp:0 windowNumber:window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1];
        NSMenu *menu = [transcript menuForEvent:event];
        CHECK(menu && [menu indexOfItemWithTitle:@"Copy Message"]==0);
        CHECK(menu && ([menu indexOfItemWithTitle:@"Copy Emote Name"]>=0)==(i==3));
    }
    [window close];

    NSMutableArray *many = [NSMutableArray array];
    for (int i=0; i<12; ++i) [many addObject:i%2 ? @"vip/1" : @"lead_moderator/1"];
    [message setValue:many forKey:@"badges"];
    [message setValue:@"hello" forKey:@"text"];
    [row layoutAtWidth:340 emotes:(id)emotes];
    boxes = [row valueForKey:@"boxes"];
    CHECK(boxes.count==8);
    CHECK([[boxes[0] valueForKey:@"badgeTitle"] isEqual:@"Lead Moderator"] && [[boxes[1] valueForKey:@"badgeTitle"] isEqual:@"VIP"]);

    // Too narrow for one line: badges wrap instead of running out of the row.
    [row layoutAtWidth:140 emotes:(id)emotes];
    boxes = [row valueForKey:@"boxes"];
    CHECK(boxes.count==8);
    NSRect previous = NSZeroRect;
    for (id box in boxes) {
        NSRect rect = [[box valueForKey:@"rect"] rectValue];
        CHECK(NSMinX(rect)>=0 && NSMaxX(rect)<=140 && NSMinY(rect)>=0 && NSMaxY(rect)<=row.height);
        CHECK(NSMinX(rect)>=NSMaxX(previous) || NSMinY(rect)>=NSMaxY(previous));
        previous = rect;
    }
    CHECK(NSMinY(previous)>NSMinY([[boxes.firstObject valueForKey:@"rect"] rectValue]));

    // An animated badge schedules redraws by itself; a still one does not.
    [message setValue:@[@"subscriber/3012"] forKey:@"badges"];
    [row layoutAtWidth:340 emotes:(id)emotes];
    CHECK(isinf([row nextChangeAfter:0 emotes:(id)emotes]));
    const double ends[] = {.1,.3};
    emotes.images[@"1-Year Subscriber"] = [[TWEmoteImage alloc] initWithFrames:@[red,red]
        ends:[NSData dataWithBytes:ends length:sizeof ends] size:red.size];
    CHECK(fabs([row nextChangeAfter:0 emotes:(id)emotes]-.1)<1e-6);
    CHECK(fabs([row nextChangeAfter:.15 emotes:(id)emotes]-.15)<1e-6);
}

static TWChatRow *chatRow(NSString *text, NSArray *badges) {
    TWChatMessage *message = [TWChatMessage new];
    [message setValue:@"Viewer" forKey:@"name"];
    [message setValue:text forKey:@"text"];
    [message setValue:badges forKey:@"badges"];
    return [[TWChatRow alloc] initWithMessage:message];
}

static NSRect boxRect(TWChatRow *row, NSUInteger index) {
    return NSOffsetRect([[[row valueForKey:@"boxes"][index] valueForKey:@"rect"] rectValue],0,row.top);
}

static HoverWindow *hoverWindow(NSView *content) {
    HoverWindow *window = [[HoverWindow alloc] initWithContentRect:content.frame styleMask:NSWindowStyleMaskBorderless
                                                          backing:NSBackingStoreBuffered defer:YES];
    window.releasedWhenClosed = NO;
    window.contentView = content;
    return window;
}

static void movePointer(NSView *view, NSPoint point) {
    HoverWindow *window = (HoverWindow *)view.window;
    window.pointer = [view convertPoint:point toView:nil];
    [view mouseMoved:[NSEvent mouseEventWithType:NSEventTypeMouseMoved location:window.pointer modifierFlags:0 timestamp:0
        windowNumber:window.windowNumber context:nil eventNumber:0 clickCount:0 pressure:0]];
}

static void leave(NSView *view) {
    [view mouseExited:[NSEvent enterExitEventWithType:NSEventTypeMouseExited location:NSMakePoint(-1,-1) modifierFlags:0
        timestamp:0 windowNumber:view.window.windowNumber context:nil eventNumber:0 trackingNumber:0 userData:NULL]];
}

static NSMenu *menuAt(NSView *view, NSPoint point) {
    return [view menuForEvent:[NSEvent mouseEventWithType:NSEventTypeRightMouseDown location:[view convertPoint:point toView:nil]
        modifierFlags:0 timestamp:0 windowNumber:view.window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]];
}

static NSPoint middle(NSRect rect) { return NSMakePoint(NSMidX(rect),NSMidY(rect)); }
static NSString *hoverText(NSView *view) { return [view valueForKey:@"hoverText"]; }
static NSRect hoverPill(NSView *view) { return [[view valueForKey:@"hoverPill"] rectValue]; }

static NSBitmapImageRep *snapshot(NSView *view) {
    NSBitmapImageRep *rep = [view bitmapImageRepForCachingDisplayInRect:view.bounds];
    [view cacheDisplayInRect:view.bounds toBitmapImageRep:rep];
    return rep;
}

// Pixels that differ between two snapshots, inside or outside an area of the view.
static int changed(NSBitmapImageRep *a, NSBitmapImageRep *b, NSRect area, BOOL inside) {
    CGFloat scale = a.pixelsWide/a.size.width;
    int count = 0;
    for (NSInteger y=0; y<a.pixelsHigh; ++y)
        for (NSInteger x=0; x<a.pixelsWide; ++x)
            if (NSPointInRect(NSMakePoint((x+.5)/scale,(y+.5)/scale),area)==inside)
                count += ![[a colorAtX:x y:y] isEqual:[b colorAtX:x y:y]];
    return count;
}

static void checkHover(void) {
    FakeEmotes *emotes = [FakeEmotes new];
    emotes.badges = @{@"subscriber/3012":named(@"1-Year Subscriber")};
    NSString *longName = [@"" stringByPaddingToLength:90 withString:@"LongEmoteName" startingAtIndex:0];
    emotes.emotes = @{@"Kappa":named(@"Kappa"),@"FeelsOkayMan":named(@"FeelsOkayMan"),longName:named(longName),
        @"SnowTime":[[TWEmote alloc] initWithKey:@"SnowTime" name:@"SnowTime" zeroWidth:YES url:nil]};
    TWChatRow *top = chatRow(@"Kappa plain words",@[@"moderator/1",@"subscriber/3012"]);
    TWChatRow *stacked = chatRow(@"look here at FeelsOkayMan SnowTime Kappa",nil);
    TWChatRow *wide = chatRow(longName,nil);
    HoverTranscript *view = [[HoverTranscript alloc] initWithFrame:NSMakeRect(0,0,340,220)];
    [view setValue:emotes forKey:@"emotes"];
    [view setValue:[@[top,stacked,wide] mutableCopy] forKey:@"rows"];
    CGFloat y = 8;
    for (TWChatRow *row in @[top,stacked,wide]) {
        [row layoutAtWidth:340 emotes:(id)emotes];
        row.top = y;
        y += row.height+30;
    }
    HoverWindow *window = hoverWindow(view);
    [view updateTrackingAreas];
    NSTrackingAreaOptions wanted = NSTrackingMouseMoved|NSTrackingMouseEnteredAndExited|NSTrackingActiveAlways|NSTrackingInVisibleRect;
    int tracked = 0;
    for (NSTrackingArea *area in view.trackingAreas) tracked += area.owner==view && (area.options&wanted)==wanted;
    CHECK(tracked==1);

    NSRect rect = NSZeroRect;
    CHECK([[stacked toolTipAtPoint:middle(boxRect(stacked,0)) rect:&rect] isEqual:@"FeelsOkayMan + SnowTime"]);
    CHECK(NSEqualRects(rect,boxRect(stacked,0)));
    CHECK(![stacked toolTipAtPoint:NSMakePoint(2,stacked.top+2) rect:&rect] && NSIsEmptyRect(rect));

    // Copying gives what one types in chat. Badges and text only offer the message.
    CHECK([[stacked emoteNameAtPoint:middle(boxRect(stacked,0))] isEqual:@"FeelsOkayMan SnowTime"]);
    NSMenu *menu = menuAt(view,middle(boxRect(stacked,0)));
    CHECK(menu.numberOfItems==2 && [menu.itemArray.firstObject.representedObject isEqual:stacked.message.text]);
    CHECK([menu.itemArray.lastObject.title isEqual:@"Copy Emote Name"] &&
        [menu.itemArray.lastObject.representedObject isEqual:@"FeelsOkayMan SnowTime"]);
    CHECK([menuAt(view,middle(boxRect(stacked,1))).itemArray.lastObject.representedObject isEqual:@"Kappa"]);
    CHECK(menuAt(view,middle(boxRect(top,0))).numberOfItems==1);
    CHECK(menuAt(view,NSMakePoint(2,stacked.top+2)).numberOfItems==1);

    // From one box straight to the next, over both rows: name and pill follow each time.
    NSBitmapImageRep *plain = snapshot(view);
    struct { TWChatRow *__unsafe_unretained row; int box; NSString *__unsafe_unretained name; BOOL below; } steps[] = {
        {top,0,@"Moderator",YES}, {top,1,@"1-Year Subscriber",YES}, {top,2,@"Kappa",YES},
        {stacked,0,@"FeelsOkayMan + SnowTime",NO}, {stacked,1,@"Kappa",NO}, {wide,0,longName,NO},
    };
    NSRect previous = NSZeroRect;
    for (size_t i=0; i<sizeof steps/sizeof *steps; ++i) {
        NSRect target = boxRect(steps[i].row,steps[i].box);
        view.redraws = 0;
        view.redrawn = NSZeroRect;
        movePointer(view,middle(target));
        NSRect pill = hoverPill(view);
        CHECK([hoverText(view) isEqual:steps[i].name]);
        CHECK(!NSEqualRects(pill,previous) && NSHeight(pill)==26);
        CHECK(NSContainsRect(view.redrawn,pill) && (!i || NSContainsRect(view.redrawn,previous)));
        CHECK(NSMinX(pill)>=6 && NSMaxX(pill)<=334 && NSMinY(pill)>=4);
        CHECK(NSMinX(pill)==6 || NSMaxX(pill)==334 || fabs(NSMidX(pill)-NSMidX(target))<=1);
        CHECK(steps[i].below ? NSMinY(pill)==NSMaxY(target)+5 : NSMaxY(pill)==NSMinY(target)-5);
        NSBitmapImageRep *shown = snapshot(view);
        CHECK(changed(plain,shown,pill,YES)>NSWidth(pill)*NSHeight(pill)*.9);
        CHECK(changed(plain,shown,pill,NO)==0);
        // Moving within the same box is free.
        int redraws = view.redraws;
        movePointer(view,NSMakePoint(NSMidX(target)+2,NSMidY(target)+1));
        CHECK(view.redraws==redraws);
        previous = pill;
    }
    CHECK(NSWidth(previous)==340-12); // the long name is truncated

    // Plain text clears it once, then costs nothing.
    view.redraws = 0;
    NSPoint words = NSMakePoint(NSMaxX(boxRect(top,2))+20,NSMidY(boxRect(top,2)));
    movePointer(view,words);
    CHECK(!hoverText(view) && view.redraws==1 && changed(plain,snapshot(view),view.bounds,YES)==0);
    movePointer(view,NSMakePoint(words.x+9,words.y));
    CHECK(view.redraws==1);
    movePointer(view,middle(boxRect(stacked,0)));
    CHECK(hoverText(view) && changed(plain,snapshot(view),view.bounds,YES)>0);
    leave(view);
    CHECK(!hoverText(view) && changed(plain,snapshot(view),view.bounds,YES)==0);
    leave(view);
    CHECK(view.redraws==3);

    // A view on top, like "Jump to latest", hides what is under it.
    NSView *cover = [[NSView alloc] initWithFrame:boxRect(stacked,0)];
    [view addSubview:cover];
    movePointer(view,middle(boxRect(stacked,0)));
    CHECK(!hoverText(view));
    [window close];
}

// The pointer rests while chat scrolls, reflows and goes away beneath it.
static void checkHoverScrolling(void) {
    FakeEmotes *emotes = [FakeEmotes new];
    NSMutableDictionary *names = [NSMutableDictionary dictionary];
    for (int i=0; i<60; ++i) {
        NSString *name = [NSString stringWithFormat:@"Emote%d",i];
        names[name] = named(name);
    }
    emotes.emotes = names;
    TWChatPane *pane = [[TWChatPane alloc] initWithFrame:NSMakeRect(0,0,340,400)];
    HoverWindow *window = hoverWindow(pane);
    NSScrollView *scroll = [pane valueForKey:@"scroll"];
    NSView *view = scroll.documentView;
    [view setValue:emotes forKey:@"emotes"];
    pane.active = YES;
    [pane layoutSubtreeIfNeeded];
    for (int i=0; i<59; ++i) [pane append:chatRow([NSString stringWithFormat:@"Emote%d",i],nil).message];
    [pane refresh];
    [pane layoutSubtreeIfNeeded];
    NSArray<TWChatRow *> *rows = [view valueForKey:@"rows"];
    CHECK(rows.count==59);
    if (rows.count!=59) return;
    [scroll.contentView scrollToPoint:NSMakePoint(0,rows[20].top)];
    movePointer(view,middle(boxRect(rows[20],0)));
    CHECK([hoverText(view) isEqual:@"Emote20"]);
    CHECK(NSMinY(hoverPill(view))==NSMaxY(boxRect(rows[20],0))+5); // top of the viewport, not of the document
    [scroll.contentView scrollToPoint:NSMakePoint(0,rows[23].top)];
    CHECK([hoverText(view) isEqual:@"Emote23"]);
    CHECK(NSMinY(hoverPill(view))==NSMaxY(boxRect(rows[23],0))+5);
    [scroll.contentView scrollToPoint:NSMakePoint(0,rows[23].top-60)];
    movePointer(view,middle(boxRect(rows[23],0)));
    CHECK(NSMaxY(hoverPill(view))==NSMinY(boxRect(rows[23],0))-5);

    [pane jumpToLatest:nil];
    movePointer(view,middle(boxRect(rows[57],0)));
    CHECK([hoverText(view) isEqual:@"Emote57"]);
    [pane append:chatRow(@"Emote59",nil).message];
    [pane refresh];
    CHECK([hoverText(view) isEqual:@"Emote58"]);

    pane.active = NO;
    CHECK(!hoverText(view));
    pane.active = YES;
    CHECK([hoverText(view) isEqual:@"Emote58"]);
    leave(view);
    [pane refresh];
    CHECK(!hoverText(view));
    movePointer(view,middle(boxRect(rows[57],0)));
    CHECK(hoverText(view));
    [pane disconnect];
    CHECK(!hoverText(view));
    pane.active = NO;
    [window close];
}

static void inspect(TWPlayerView *view);

static void checkBuffering(TWPlayerView *view) {
    play_state state = view.video.playback;
    state.buffering = true;
    [view playbackChanged:state];
    NSTimer *timeout=[view valueForKey:@"bufferTimeout"];
    NSTimer *notice=[view valueForKey:@"bufferNotice"];
    CHECK(timeout.valid && notice.valid);
    [view playbackChanged:state];
    CHECK([view valueForKey:@"bufferTimeout"]==timeout);
    [notice fire];
    CHECK(![[view valueForKey:@"notice"] isHidden]);
    state.paused = true;
    [view playbackChanged:state];
    CHECK(!timeout.valid);
    state.paused = false;
    [view playbackChanged:state];
    timeout=[view valueForKey:@"bufferTimeout"];
    [timeout fire];
    NSTimer *retry=[view valueForKey:@"retry"];
    CHECK(retry.valid && !timeout.valid);
    [view adopt:fixture()];
    CHECK(!retry.valid);
    inspect(view);
}

static void inspect(TWPlayerView *view) {
    TWVideoView *video = view.video;
    uint64_t before = video.frames;
    WAIT(25,video.playback.phase==PLAY_RUNNING);
    if (!view.variant.audioOnly) {
        WAIT(5,video.frames>=before+8);
        CHECK(video.playback.width>0 && video.playback.height>0);
        if (view.variant.url.isFileURL) CHECK(video.playback.height==view.variant.height);
        AVSampleBufferDisplayLayer *layer = (id)video.layer;
        if (@available(macOS 14.4, *)) WAIT(3,layer.readyForDisplay);
    } else CHECK(!video.playback.width);
    play_state s=video.playback;
    CHECK(s.muted && s.audio[0] && s.ao[0]);
    printf("%s %lldx%lld %s hwdec=%s audio=%s/%s frames=%llu direct=%llu dropped=%lld skipped=%llu\n",
           view.variant.label.UTF8String,s.width,s.height,s.codec,s.hwdec,s.audio,s.ao,
           video.frames,video.directFrames,s.dropped,video.skippedFrames);
}

static void selectQuality(TWPlayerView *view, TWVariant *choice) {
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:choice.label action:@selector(chooseVariant:) keyEquivalent:@""];
    item.representedObject = choice;
    [view chooseVariant:item];
    CHECK(view.variant==choice);
    inspect(view);
}

static void exercise(TWPlayerView *view, NSString *live) {
    view.startMuted = YES;
    [view.entry focus];
    view.entry.field.stringValue = @"https://www.twitch.tv/videos/123";
    [view.entry.watch performClick:nil];
    WAIT(2,!view.entry.busy);
    CHECK(view.entry.notice.stringValue.length && !view.video);
    if (live) {
        view.entry.field.stringValue = live;
        [view.entry.watch performClick:nil];
        WAIT(35,!view.entry.busy);
        CHECK(view.stream && view.entry.hidden);
        if (!view.stream) { fprintf(stderr,"%s\n",view.entry.notice.stringValue.UTF8String); return; }
    } else {
        Method method = class_getInstanceMethod(TWChatPane.class,@selector(joinLogin:channelID:));
        method_setImplementation(method,(IMP)noChat);
        [view adopt:fixture()];
    }
    CHECK(view.stream.variants.count && view.video);
    inspect(view);
    TWVideoView *video=view.video;
    [view.controls.pause performClick:nil];
    WAIT(2,video.playback.paused);
    [view.controls.pause performClick:nil];
    WAIT(2,!video.playback.paused);
    [view toggleInformation:nil];
    spin(.1);
    [view toggleInformation:nil];
    [view.controls.chat performClick:nil];
    spin(.12);
    CHECK(view.chat.hidden);
    [view.controls.chat performClick:nil];
    spin(.12);
    CHECK(!view.chat.hidden);
    TWVariant *other=nil, *audio=nil;
    for (TWVariant *v in view.stream.variants) {
        if (v.audioOnly) audio=v;
        else if (v!=view.variant && (!other || v.height==480)) other=v;
    }
    if (other) selectQuality(view,other);
    if (audio) selectQuality(view,audio);
    selectQuality(view,view.stream.variants.firstObject);
    CHECK(view.video==video && view.entry.hidden);
    [view openChannel:nil];
    CHECK(!view.entry.hidden && view.entry.overlay);
    view.entry.field.stringValue = @"https://not-twitch.tv/fixture";
    [view.entry.watch performClick:nil];
    WAIT(2,!view.entry.busy);
    CHECK(view.entry.notice.stringValue.length && video.playback.phase==PLAY_RUNNING);
    [view cancelOperation:nil];
    CHECK(view.entry.hidden && video.playback.phase==PLAY_RUNNING);
    if (live) {
        WAIT(15,view.chat.connected);
        spin(4);
        printf("chat connected=%d rows=%lu\n",view.chat.connected,view.chat.messageCount);
    } else {
        checkHistory(view.chat);
        checkBuffering(view);
    }
    if ([NSProcessInfo.processInfo.environment[@"TW_REQUIRE_GPU"] boolValue])
        CHECK(video.directFrames && !strcmp(video.playback.hwdec,"videotoolbox"));
    printf("finished frames=%llu direct=%llu dropped=%lld skipped=%llu\n",
           video.frames, video.directFrames, video.playback.dropped, video.skippedFrames);
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        setlocale(LC_NUMERIC,"C");
        setbuf(stdout,NULL);
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [NSApp finishLaunching];
        checkBadges();
        checkHover();
        checkHoverScrolling();
        NSWindow *window = [TWPlayerView makeWindow];
        [window orderFront:nil];
        printf("test window=%ld\n",window.windowNumber);
        exercise((TWPlayerView *)window.contentView,argc==2 ? @(argv[1]) : nil);
        NSDate *closing=NSDate.date;
        [window close];
        spin(.04);
        printf("closed in %.0fms, %d checks, %d failures\n",-1000*closing.timeIntervalSinceNow,checks,failures);
        return failures ? 1 : 0;
    }
}
