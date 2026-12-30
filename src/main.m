#import "TWPlayerView.h"
#include <locale.h>

static NSMenu *submenu(NSMenu *bar, NSString *name) {
    NSMenu *menu = [[NSMenu alloc] initWithTitle:name];
    [bar addItemWithTitle:name action:nil keyEquivalent:@""].submenu = menu;
    return menu;
}

@interface TWApplication : NSObject <NSApplicationDelegate>
@property (nonatomic) NSWindow *window;
@end

@implementation TWApplication
- (void)applicationDidFinishLaunching:(NSNotification *)note {
    _window = [TWPlayerView makeWindow];
    TWPlayerView *view = (TWPlayerView *)_window.contentView;
    NSMenu *bar = [NSMenu new];
    NSMenu *app = submenu(bar,@"twitch.mpv");
    [app addItemWithTitle:@"About twitch.mpv" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:@"Hide twitch.mpv" action:@selector(hide:) keyEquivalent:@"h"];
    [app addItemWithTitle:@"Quit twitch.mpv" action:@selector(terminate:) keyEquivalent:@"q"];
    NSMenu *file = submenu(bar,@"Stream");
    [file addItemWithTitle:@"Open Channel…" action:@selector(openChannel:) keyEquivalent:@"l"].target = view;
    [file addItemWithTitle:@"Go Live" action:@selector(reload:) keyEquivalent:@"r"].target = view;
    [file addItemWithTitle:@"Playback Information" action:@selector(toggleInformation:) keyEquivalent:@"i"].target = view;
    [file addItem:NSMenuItem.separatorItem];
    [file addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
    NSMenu *edit = submenu(bar,@"Edit");
    [edit addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    [edit addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
    [edit addItem:NSMenuItem.separatorItem];
    [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    NSMenu *window = submenu(bar,@"Window");
    [window addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [window addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
    [window addItemWithTitle:@"Toggle Full Screen" action:@selector(toggleFullScreen:)
        keyEquivalent:@"f"].keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
    NSApp.mainMenu = bar;
    NSApp.windowsMenu = window;
    [_window makeKeyAndOrderFront:nil];
    [NSApp activate];
    [view.entry focus];
    NSString *input = nil;
    NSArray<NSString *> *arguments = NSProcessInfo.processInfo.arguments;
    for (NSUInteger i = 1; i < arguments.count; ++i) {
        NSString *argument = arguments[i];
        if ([argument isEqualToString:@"--mute"]) view.startMuted = YES;
        else if (![argument hasPrefix:@"-"]) input = argument;
    }
    if (input.length) {
        view.entry.field.stringValue = input;
        [view submit:input];
    }
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender { return YES; }
- (void)applicationWillTerminate:(NSNotification *)note {
    [(TWPlayerView *)_window.contentView shutdown];
}
@end

int main(void) {
    @autoreleasepool {
        setlocale(LC_NUMERIC,"C");
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        __attribute__((objc_precise_lifetime)) TWApplication *delegate = [TWApplication new];
        NSApp.delegate = delegate;
        [NSApp run];
    }
    return 0;
}
