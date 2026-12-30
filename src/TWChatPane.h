#import "TWUI.h"

@interface TWChatPane : TWView
@property (nonatomic) BOOL active;
@property (nonatomic, copy) void (^collapse)(void);
@property (nonatomic, readonly) NSUInteger messageCount;
@property (nonatomic, readonly) BOOL connected;
- (void)joinLogin:(NSString *)login channelID:(NSString *)channelID;
- (void)disconnect;
- (void)jumpToLatest:(id)sender;
@end
