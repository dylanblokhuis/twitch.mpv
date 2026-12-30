#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/// Lowercased login from a bare login or a twitch.tv channel URL; nil for anything else
/// (lookalike hosts, VODs, clips, directory pages, ...).
FOUNDATION_EXPORT NSString *_Nullable TWChannelLogin(NSString *input);

FOUNDATION_EXPORT NSErrorDomain const TWStreamErrorDomain;

/// localizedDescription is always fit to show to the user and never contains URLs or tokens.
typedef NS_ERROR_ENUM(TWStreamErrorDomain, TWStreamErrorCode) {
    TWStreamErrorInvalidChannel = 1,
    TWStreamErrorNotFound,
    TWStreamErrorOffline,
    TWStreamErrorRestricted,
    TWStreamErrorNetwork,
    TWStreamErrorService, ///< Twitch refused the request or answered unexpectedly.
};

@interface TWVariant : NSObject
@property (nonatomic, readonly, copy) NSString *label; ///< "1080p60 (Source)", "480p", "Audio only"
@property (nonatomic, readonly, copy) NSURL *url;      ///< Signed and short-lived. Do not log or persist.
@property (nonatomic, readonly) BOOL audioOnly;
@property (nonatomic, readonly) NSInteger height;      ///< 0 if unknown or audio only
@property (nonatomic, readonly) NSInteger frameRate;   ///< Rounded; 0 if unknown or audio only
@property (nonatomic, readonly) BOOL source;
- (instancetype)init NS_UNAVAILABLE;
@end

@interface TWStream : NSObject
@property (nonatomic, readonly, copy) NSString *login;
@property (nonatomic, readonly, copy, nullable) NSString *channelID; ///< Numeric broadcaster ID
@property (nonatomic, readonly, copy) NSString *displayName;         ///< Falls back to login
@property (nonatomic, readonly, copy, nullable) NSString *title;
@property (nonatomic, readonly, copy, nullable) NSString *game;
@property (nonatomic, readonly, copy, nullable) NSNumber *viewerCount;
@property (nonatomic, readonly, copy, nullable) NSURL *avatarURL;
@property (nonatomic, readonly, copy) NSArray<TWVariant *> *variants; ///< Never empty; best first, audio last
- (instancetype)init NS_UNAVAILABLE;
@end

/// Use from the main thread. Handles one request at a time: starting another, cancelling, or
/// releasing the resolver drops the pending one, and its completion is then never called.
@interface TWStreamResolver : NSObject
/// Accepts anything TWChannelLogin does. Completion is always asynchronous, on the main queue,
/// with exactly one of stream and error set.
- (void)resolveLogin:(NSString *)login
          completion:(void (^)(TWStream *_Nullable stream, NSError *_Nullable error))completion;
- (void)cancel;
@end

NS_ASSUME_NONNULL_END
