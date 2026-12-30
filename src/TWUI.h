#import <AppKit/AppKit.h>

NSColor *TWColor(uint32_t rgb);
NSColor *TWAccent(void);
NSColor *TWText(void);
NSColor *TWSecondary(void);
NSColor *TWBackground(void);
NSColor *TWSeparator(void);
NSImage *TWSymbol(NSString *name, CGFloat points, NSColor *color);
NSImage *TWMark(CGFloat side, BOOL dockIcon);
NSTextField *TWLabel(NSString *text, CGFloat size, NSFontWeight weight, NSColor *color);

@interface TWView : NSView
@property (nonatomic) NSColor *fill;
@end

typedef NS_ENUM(NSInteger, TWButtonStyle) {
    TWPlain, TWQuiet, TWPrimary, TWLive,
};

@interface TWButton : NSButton
@property (nonatomic) TWButtonStyle style;
@property (nonatomic, copy) NSString *symbol;
@property (nonatomic) CGFloat symbolSize;
@property (nonatomic) BOOL chevron;
+ (instancetype)button:(NSString *)symbol title:(NSString *)title help:(NSString *)help
                target:(id)target action:(SEL)action;
@end
