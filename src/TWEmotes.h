#import <AppKit/AppKit.h>

NS_ASSUME_NONNULL_BEGIN

/// Immutable description of an emote. Cheap to keep; holds no pixels.
@interface TWEmote : NSObject
/// Identifies the image content. Aliases of one emote share a key.
@property (nonatomic, readonly, copy) NSString *key;
/// The chat token (a 7TV alias when the channel has renamed the emote).
@property (nonatomic, readonly, copy) NSString *name;
/// Draw on top of the preceding emote, without advancing.
@property (nonatomic, readonly) BOOL zeroWidth;
/// Reserve the right amount of inline space before image data arrives.
@property (nonatomic, readonly) CGFloat aspectRatio;
- (instancetype)init NS_UNAVAILABLE;
@end

/// Fully decoded, immutable image.
@interface TWEmoteImage : NSObject
/// Intrinsic size in pixels. Resolution varies by emote, so scale to the row
/// height using the aspect ratio rather than treating this as points.
@property (nonatomic, readonly) NSSize size;
@property (nonatomic, readonly) BOOL animated;
/// O(log frames), no decoding. Loops forever; every user of the same clock is in
/// phase. Returns the identical NSImage object while the frame is unchanged.
- (NSImage *)frameAtTime:(NSTimeInterval)seconds;
- (NSTimeInterval)timeUntilNextFrame:(NSTimeInterval)seconds;
- (instancetype)init NS_UNAVAILABLE;
@end

/// 7TV (global + channel) and native Twitch emotes, and Twitch chat badges.
/// Main queue only. Callbacks arrive on the main queue, never from inside a call.
@interface TWEmotes : NSObject
/// Token lookups may now return something different.
@property (nonatomic, copy, nullable) void (^onCatalogChanged)(void);
/// -imageForEmote: now returns an image for emotes with this key.
@property (nonatomic, copy, nullable) void (^onImageReady)(NSString *key);

/// Numeric Twitch user ID; nil leaves only global emotes and badges. Drops the old
/// channel's catalogs and cancels all outstanding image loads. Re-request visible images.
- (void)setChannelID:(NSString *_Nullable)channelID;
/// Exact, case-sensitive 7TV lookup. Channel emotes shadow global ones.
- (TWEmote *_Nullable)emoteForToken:(NSString *)token;
/// For IDs from the IRC `emotes` tag.
- (TWEmote *)twitchEmoteWithID:(NSString *)emoteID name:(NSString *)name;
/// For "setID/version" tokens from the IRC `badges` tag. The channel's own subscriber
/// and cheer badges shadow global ones. `name` is a human-readable title.
- (TWEmote *_Nullable)badgeForToken:(NSString *)token;
/// Cached image, or nil after queueing a load. Safe to call on every draw.
- (TWEmoteImage *_Nullable)imageForEmote:(TWEmote *)emote;
@end

NS_ASSUME_NONNULL_END
