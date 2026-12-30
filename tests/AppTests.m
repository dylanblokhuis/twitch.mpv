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
