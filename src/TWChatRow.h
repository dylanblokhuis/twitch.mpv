#import "TWChat.h"
#import "TWEmotes.h"

/// One Core Text layout. Retains the small emote descriptors, never decoded frames.
@interface TWChatRow : NSObject
@property (nonatomic, readonly) TWChatMessage *message;
@property (nonatomic) CGFloat top;
@property (nonatomic) NSTimeInterval nextFrame;
@property (nonatomic, readonly) CGFloat height;
- (instancetype)initWithMessage:(TWChatMessage *)message;
- (void)layoutAtWidth:(CGFloat)width emotes:(TWEmotes *)emotes;
- (void)drawInRect:(NSRect)dirty emotes:(TWEmotes *)emotes atTime:(NSTimeInterval)time;
- (NSTimeInterval)nextChangeAfter:(NSTimeInterval)time emotes:(TWEmotes *)emotes;
- (NSString *)emoteNameAtPoint:(NSPoint)point;
- (NSString *)toolTipAtPoint:(NSPoint)point;
/// Also returns the badge or emote's box in transcript coordinates, or NSZeroRect when there is none.
- (NSString *)toolTipAtPoint:(NSPoint)point rect:(NSRect *)rect;
@end
