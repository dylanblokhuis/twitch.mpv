#import "TWUI.h"
#import "TWStream.h"
#import "player.h"

@interface TWHeader : TWView
@property (nonatomic, readonly) NSImageView *avatar;
- (instancetype)initWithTarget:(id)target;
- (void)showStream:(TWStream *)stream;
@end

@interface TWControls : TWView
@property (nonatomic, readonly) TWButton *pause, *speaker, *live, *quality, *chat, *fullscreen;
@property (nonatomic, readonly) NSSlider *volume;
@property (nonatomic) BOOL inFullscreen;
@property (nonatomic) BOOL chatShown;
- (instancetype)initWithTarget:(id)target;
- (void)update:(play_state)playback delayed:(BOOL)delayed;
- (void)showVariant:(TWVariant *)variant;
@end

@interface TWPlaybackNotice : TWView
- (instancetype)initWithTarget:(id)target;
- (void)show:(NSString *)message loading:(BOOL)loading retry:(BOOL)retry;
@end
