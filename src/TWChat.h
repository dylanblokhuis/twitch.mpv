#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/// One chat line. Immutable.
@interface TWChatMessage : NSObject
@property (nonatomic, readonly, copy) NSString *name;       // display name, falls back to login
@property (nonatomic, readonly, copy) NSString *text;       // without the /me wrapper
@property (nonatomic, readonly, copy) NSString *userID;
@property (nonatomic, readonly, copy) NSString *messageID;
@property (nonatomic, readonly, copy) NSString *color;      // "#RRGGBB", or "" if the user never set one
@property (nonatomic, readonly, copy) NSArray<NSString *> *badges;                  // "setID/version" in tag order: "moderator/1", "subscriber/12", ...
@property (nonatomic, readonly, copy) NSDictionary<NSValue *, NSString *> *emotes;  // NSRange in text -> emote ID
@property (nonatomic, readonly) BOOL action;                // sent with /me
@property (nonatomic, readonly) NSDate *date;               // server timestamp
@end

/// Read-only anonymous Twitch chat for one channel at a time.
///
/// Call everything on the main queue. Callbacks arrive on the main queue, never from inside
/// join: or disconnect, and never for a channel that has since been left. Capture self weakly.
@interface TWChat : NSObject
@property (nonatomic, copy, nullable) void (^onMessage)(TWChatMessage *message);
@property (nonatomic, copy, nullable) void (^onState)(NSString *status, BOOL connected);
/// Numeric broadcaster ID, once per join:.
@property (nonatomic, copy, nullable) void (^onRoomID)(NSString *roomID);
/// userID: ban or timeout. messageID: one deleted message. Both nil: clear everything.
@property (nonatomic, copy, nullable) void (^onClear)(NSString *_Nullable userID, NSString *_Nullable messageID);

/// Leaves the current channel, then connects to this one. Reconnects by itself until disconnect.
- (void)join:(NSString *)login;
/// Silent: no callback fires after this returns.
- (void)disconnect;
@end

NS_ASSUME_NONNULL_END
