#import "TWOpenView.h"
#import "TWControls.h"
#import "TWChatPane.h"
#import "TWVideoView.h"

@interface TWPlayerView : TWView <NSWindowDelegate>
@property (nonatomic, readonly) TWOpenView *entry;
@property (nonatomic, readonly) TWVideoView *video;
@property (nonatomic, readonly) TWStream *stream;
@property (nonatomic, readonly) TWVariant *variant;
@property (nonatomic, readonly) TWChatPane *chat;
@property (nonatomic, readonly) TWControls *controls;
@property (nonatomic) BOOL startMuted;
+ (NSWindow *)makeWindow;
- (void)openChannel:(id)sender;
- (void)submit:(NSString *)input;
- (void)reload:(id)sender;
- (void)toggleInformation:(id)sender;
- (void)chooseVariant:(NSMenuItem *)item;
- (void)fullScreen:(id)sender;
- (void)shutdown;
@end
