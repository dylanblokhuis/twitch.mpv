#import "TWUI.h"

@interface TWOpenView : TWView <NSTextFieldDelegate>
@property (nonatomic, copy) void (^submit)(NSString *input);
@property (nonatomic, copy) void (^cancel)(void);
@property (nonatomic, copy) void (^edited)(void);
@property (nonatomic, readonly) NSTextField *field;
@property (nonatomic, readonly) TWButton *watch;
@property (nonatomic, readonly) NSTextField *notice;
@property (nonatomic) BOOL busy;
@property (nonatomic) BOOL overlay;
- (void)focus;
- (void)showError:(NSString *)message;
@end
