#import "TWVideoView.h"
#import <AVFoundation/AVFoundation.h>

// mpv may wake the client from arbitrary threads while holding internal locks.
// Coalesce wakeups and read the nonblocking event queue on the main thread.
static void wakeup(void *ctx) {
    dispatch_source_merge_data((__bridge dispatch_source_t)ctx, 1);
}

@implementation TWVideoView {
    AVSampleBufferDisplayLayer *_display;
    AVSampleBufferVideoRenderer *_renderer;
    player_surface _surface;
    dispatch_source_t _events;
    player *_player;
}

- (instancetype)initWithFrame:(NSRect)frame {
    if ((self = [super initWithFrame:frame])) {
        _display = [AVSampleBufferDisplayLayer layer];
        _display.backgroundColor = NSColor.blackColor.CGColor;
        _display.videoGravity = AVLayerVideoGravityResizeAspect;
        _renderer = _display.sampleBufferRenderer;
        _surface.renderer = (__bridge void *)_renderer;
        self.layer = _display;
        self.wantsLayer = YES;
    }
    return self;
}

- (BOOL)prepare {
    if (_player) return YES;
    int error;
    _player = player_create(&_surface, &error);
    if (!_player) return NO;
    _events = dispatch_source_create(DISPATCH_SOURCE_TYPE_DATA_ADD, 0, 0, dispatch_get_main_queue());
    __weak typeof(self) weakSelf = self;
    dispatch_source_set_event_handler(_events, ^{ [weakSelf readEvents]; });
    dispatch_resume(_events);
    player_set_wakeup(_player, wakeup, (__bridge void *)_events);
    return YES;
}

- (void)readEvents {
    if (!_player) return;
    _playback = player_drain(_player);
    if (_onChange) _onChange(_playback);
}

- (uint64_t)frames { return atomic_load(&_surface.frames); }
- (uint64_t)directFrames { return atomic_load(&_surface.direct_frames); }
- (uint64_t)skippedFrames { return atomic_load(&_surface.skipped); }

- (void)playURL:(NSURL *)url audioOnly:(BOOL)audioOnly {
    NSParameterAssert(_player && url);
    player_load(_player, url.absoluteString.UTF8String, audioOnly);
    [self readEvents];
}

- (void)setPaused:(BOOL)pause { if (_player) player_pause(_player, pause); }
- (void)setMuted:(BOOL)mute { if (_player) player_mute(_player, mute); }
- (void)setVolume:(double)volume { if (_player) player_volume(_player, volume); }

- (void)stop {
    if (!_player) return;
    player_stop(_player);
    [_renderer flushWithRemovalOfDisplayedImage:YES completionHandler:nil];
    [self readEvents];
}

- (void)shutdown {
    if (!_player) return;
    self.onChange = nil;
    player_destroy(_player);
    _player = NULL;
    dispatch_source_cancel(_events);
    _events = nil;
}

- (void)dealloc { [self shutdown]; }

@end
