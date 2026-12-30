#import <AppKit/AppKit.h>
#import "player.h"

@interface TWVideoView : NSView
@property (nonatomic, readonly) play_state playback;
@property (nonatomic, readonly) uint64_t frames, directFrames, skippedFrames;
@property (nonatomic, copy) void (^onChange)(play_state state);

- (BOOL)prepare;
- (void)playURL:(NSURL *)url audioOnly:(BOOL)audioOnly;
- (void)setPaused:(BOOL)pause;
- (void)setMuted:(BOOL)mute;
- (void)setVolume:(double)volume;
- (void)stop;
- (void)shutdown;
@end
