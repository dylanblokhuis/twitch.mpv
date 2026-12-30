#import "TWStream.h"

NSErrorDomain const TWStreamErrorDomain = @"TWStreamErrorDomain";

// Public client ID of Twitch's own web player; anonymous playback needs no other credentials.
static NSString *const kClientID = @"kimne78kx3ncx6brgo4mv6wki5h1ko";

#define TOKEN_FIELD \
    "streamPlaybackAccessToken(channelName:$login,params:" \
    "{platform:\"web\",playerBackend:\"mediaplayer\",playerType:\"site\"}){value signature}"

static NSString *const kFullQuery =
    @"query($login:String!){user(login:$login){id displayName profileImageURL(width:150) "
     "broadcastSettings{title game{displayName}} stream{viewersCount title game{displayName}}} "
     TOKEN_FIELD "}";
// Used if Twitch ever rejects the metadata part of the query, so playback keeps working.
static NSString *const kTokenQuery = @"query($login:String!){" TOKEN_FIELD "}";

#pragma mark - Helpers

static NSDictionary *Dict(id value) { return [value isKindOfClass:NSDictionary.class] ? value : nil; }
static NSNumber *Number(id value) { return [value isKindOfClass:NSNumber.class] ? value : nil; }
static NSString *Text(id value) {
    return [value isKindOfClass:NSString.class] && [value length] ? value : nil;
}

static id JSON(NSData *data) {
    return data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL] : nil;
}

static BOOL Matches(NSString *string, NSString *pattern) {
    NSRange range = [string rangeOfString:pattern options:NSRegularExpressionSearch];
    return range.location == 0 && range.length == string.length;
}

static NSString *NumericID(id value) {
    NSString *string = Text(value) ?: Number(value).stringValue;
    return string && Matches(string, @"[0-9]+") ? string : nil;
}

// Deliberately has no underlying error: NSURLSession errors and Twitch's error bodies both carry
// the signed URL.
static NSError *Error(TWStreamErrorCode code, NSString *message) {
    return [NSError errorWithDomain:TWStreamErrorDomain
                               code:code
                           userInfo:@{NSLocalizedDescriptionKey: message}];
}

static NSError *OfflineError(NSString *name) {
    return Error(TWStreamErrorOffline, [NSString stringWithFormat:@"%@ is offline.", name]);
}

static NSError *ServiceError(void) {
    return Error(TWStreamErrorService, @"Twitch didn’t return a playable stream. Try again in a moment.");
}

static NSError *TransportError(NSError *error) {
    switch (error.code) {
        case NSURLErrorNotConnectedToInternet:
            return Error(TWStreamErrorNetwork, @"You’re not connected to the internet.");
        case NSURLErrorTimedOut:
            return Error(TWStreamErrorNetwork, @"Twitch took too long to respond.");
        default:
            return Error(TWStreamErrorNetwork, @"Couldn’t reach Twitch. Check your connection.");
    }
}

static NSError *StatusError(NSInteger status) {
    return status == 429 ? Error(TWStreamErrorService, @"Twitch is limiting requests. Try again in a moment.")
                         : ServiceError();
}

#pragma mark - Channel input

NSString *TWChannelLogin(NSString *input) {
    static NSSet<NSString *> *hosts, *reserved;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        hosts = [NSSet setWithArray:@[@"twitch.tv", @"www.twitch.tv", @"m.twitch.tv", @"go.twitch.tv"]];
        reserved = [NSSet setWithArray:@[
            @"activate", @"bits", @"broadcast", @"clips", @"collections", @"communities", @"dashboard",
            @"directory", @"downloads", @"drops", @"embed", @"following", @"friends", @"inventory",
            @"jobs", @"login", @"logout", @"messages", @"moderator", @"p", @"payments", @"popout",
            @"prime", @"products", @"search", @"settings", @"signup", @"store", @"subs",
            @"subscriptions", @"team", @"turbo", @"user", @"videos", @"wallet",
        ]];
    });

    NSString *candidate =
        [input stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    // Rejecting non-ASCII up front avoids Unicode case folding and IDNA turning lookalikes into matches.
    if (![candidate canBeConvertedToEncoding:NSASCIIStringEncoding]) return nil;

    if ([candidate rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:@"./:"]].length) {
        NSString *url = [candidate containsString:@"://"] ? candidate
                                                          : [@"https://" stringByAppendingString:candidate];
        NSURLComponents *parts = [NSURLComponents componentsWithString:url encodingInvalidCharacters:NO];
        NSString *scheme = parts.scheme.lowercaseString, *host = parts.host.lowercaseString;
        if (![scheme isEqual:@"https"] && ![scheme isEqual:@"http"]) return nil;
        if (parts.user || parts.password || parts.port) return nil;

        if ([host isEqual:@"player.twitch.tv"]) {
            if (parts.percentEncodedPath.length > 1) return nil;
            candidate = nil;
            for (NSURLQueryItem *item in parts.queryItems) {
                if (![item.name isEqual:@"channel"]) continue;
                if (candidate) return nil;
                candidate = item.value;
            }
        } else if (host && [hosts containsObject:host]) {
            NSString *path = parts.percentEncodedPath;
            if ([path hasPrefix:@"/"]) path = [path substringFromIndex:1];
            if ([path hasSuffix:@"/"]) path = [path substringToIndex:path.length - 1];
            candidate = path;
        } else {
            return nil;
        }
    }

    if (!candidate || !Matches(candidate, @"[A-Za-z0-9][A-Za-z0-9_]{0,24}")) return nil;
    candidate = candidate.lowercaseString;
    return [reserved containsObject:candidate] ? nil : candidate;
}

#pragma mark - Models

@interface TWVariant ()
@property (nonatomic, copy) NSString *label;
@property (nonatomic, copy) NSURL *url;
@property (nonatomic) BOOL audioOnly, source;
@property (nonatomic) NSInteger height, frameRate, width, bandwidth;
- (instancetype)initPrivate;
@end

@implementation TWVariant
- (instancetype)initPrivate { return [super init]; }
@end

@interface TWStream ()
@property (nonatomic, copy) NSString *login, *channelID, *displayName, *title, *game;
@property (nonatomic, copy) NSNumber *viewerCount;
@property (nonatomic, copy) NSURL *avatarURL;
@property (nonatomic, copy) NSArray<TWVariant *> *variants;
- (instancetype)initPrivate;
@end

@implementation TWStream
- (instancetype)initPrivate { return [super init]; }
@end

#pragma mark - Playlist

/// Parses `KEY=value,KEY="quoted, value"` after the tag's colon.
static NSDictionary<NSString *, NSString *> *Attributes(NSString *line) {
    static NSRegularExpression *regex;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        regex = [NSRegularExpression regularExpressionWithPattern:@"([A-Z0-9-]+)=(?:\"([^\"]*)\"|([^,]*))"
                                                          options:0
                                                            error:NULL];
    });
    NSUInteger start = NSMaxRange([line rangeOfString:@":"]);
    NSMutableDictionary *result = [NSMutableDictionary dictionary];
    for (NSTextCheckingResult *match in
         [regex matchesInString:line options:0 range:NSMakeRange(start, line.length - start)]) {
        NSRange quoted = [match rangeAtIndex:2];
        NSRange value = quoted.location != NSNotFound ? quoted : [match rangeAtIndex:3];
        result[[line substringWithRange:[match rangeAtIndex:1]]] = [line substringWithRange:value];
    }
    return result;
}

static TWVariant *Variant(NSDictionary<NSString *, NSString *> *info, NSString *name, NSURL *url) {
    NSString *group = info[@"VIDEO"];
    TWVariant *variant = [[TWVariant alloc] initPrivate];
    variant.url = url;
    variant.bandwidth = info[@"BANDWIDTH"].integerValue;
    variant.audioOnly = [group isEqual:@"audio_only"] ||
        (!info[@"RESOLUTION"] && [info[@"CODECS"] hasPrefix:@"mp4a"] && ![info[@"CODECS"] containsString:@","]);
    if (variant.audioOnly) {
        variant.label = @"Audio only";
        return variant;
    }

    variant.source = [group isEqual:@"chunked"] || [name.lowercaseString containsString:@"source"];
    NSArray<NSString *> *size = [info[@"RESOLUTION"] componentsSeparatedByString:@"x"];
    if (size.count == 2) {
        variant.width = size[0].integerValue;
        variant.height = size[1].integerValue;
    }
    variant.frameRate = lround(info[@"FRAME-RATE"].doubleValue);

    // Twitch's name is authoritative for the label ("480p" may really be 852x480 at 30 fps).
    NSRange quality = name ? [name rangeOfString:@"[0-9]+p[0-9]*" options:NSRegularExpressionSearch]
                           : NSMakeRange(NSNotFound, 0);
    NSString *label = nil;
    if (quality.location != NSNotFound) {
        label = [name substringWithRange:quality];
        NSArray<NSString *> *numbers = [label componentsSeparatedByString:@"p"];
        if (!variant.height) variant.height = numbers[0].integerValue;
        if (!variant.frameRate) variant.frameRate = numbers[1].integerValue;
    } else if (variant.height) {
        label = [NSString stringWithFormat:@"%ldp", (long)variant.height];
        if (variant.frameRate > 30) label = [label stringByAppendingFormat:@"%ld", (long)variant.frameRate];
    }
    if (variant.source) label = label ? [label stringByAppendingString:@" (Source)"] : @"Source";
    variant.label = label ?: (name.length ? name : @"Video");
    return variant;
}

static NSArray<TWVariant *> *Variants(NSString *playlist) {
    if (![playlist hasPrefix:@"#EXTM3U"]) return @[];
    NSMutableDictionary<NSString *, NSString *> *names = [NSMutableDictionary dictionary];
    NSMutableArray<TWVariant *> *variants = [NSMutableArray array];
    NSDictionary *info = nil;
    for (NSString *raw in [playlist componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        NSString *line = [raw stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if ([line hasPrefix:@"#EXT-X-MEDIA:"]) {
            NSDictionary *media = Attributes(line);
            if (media[@"GROUP-ID"]) names[media[@"GROUP-ID"]] = media[@"NAME"];
        } else if ([line hasPrefix:@"#EXT-X-STREAM-INF:"]) {
            info = Attributes(line);
        } else if (line.length && ![line hasPrefix:@"#"] && info) {
            NSURL *url = [NSURL URLWithString:line];
            NSString *group = info[@"VIDEO"];
            if ([url.scheme.lowercaseString isEqual:@"https"] && url.host.length)
                [variants addObject:Variant(info, group ? names[group] ?: group : nil, url)];
            info = nil;
        }
    }

    [variants sortWithOptions:NSSortStable usingComparator:^(TWVariant *a, TWVariant *b) {
        NSInteger left[] = {!a.audioOnly, a.source, a.width * a.height, a.height, a.frameRate, a.bandwidth};
        NSInteger right[] = {!b.audioOnly, b.source, b.width * b.height, b.height, b.frameRate, b.bandwidth};
        for (size_t i = 0; i < sizeof left / sizeof *left; i++) {
            if (left[i] != right[i]) return left[i] > right[i] ? NSOrderedAscending : NSOrderedDescending;
        }
        return NSOrderedSame;
    }];
    return variants;
}

#pragma mark - Resolver

@interface TWStreamResolver ()
- (instancetype)initWithConfiguration:(NSURLSessionConfiguration *)configuration; // Also used by tests.
@end

@implementation TWStreamResolver {
    NSURLSession *_session;
    NSURLSessionDataTask *_task;
    NSUInteger _generation; // Bumped by every start and cancel; callbacks from older ones are stale.
}

- (instancetype)init {
    return [self initWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration];
}

- (instancetype)initWithConfiguration:(NSURLSessionConfiguration *)configuration {
    if ((self = [super init])) {
        configuration.timeoutIntervalForRequest = 15;
        configuration.timeoutIntervalForResource = 30;
        configuration.URLCache = nil;
        configuration.HTTPCookieStorage = nil;
        _session = [NSURLSession sessionWithConfiguration:configuration
                                                 delegate:nil
                                            delegateQueue:NSOperationQueue.mainQueue];
    }
    return self;
}

- (void)dealloc {
    [_session invalidateAndCancel];
}

- (void)cancel {
    _generation++;
    [_task cancel];
    _task = nil;
}

- (void)resolveLogin:(NSString *)input completion:(void (^)(TWStream *, NSError *))completion {
    [self cancel];
    NSString *login = TWChannelLogin(input);
    if (!login) {
        NSUInteger generation = _generation;
        __weak typeof(self) weakSelf = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            typeof(self) self = weakSelf;
            if (self && self->_generation == generation)
                completion(nil, Error(TWStreamErrorInvalidChannel,
                                      @"Enter a Twitch channel name or a twitch.tv channel link."));
        });
        return;
    }
    [self requestToken:login query:kFullQuery completion:completion];
}

/// Runs a request; the handler is skipped if it was superseded, and transport errors go to completion.
- (void)send:(NSURLRequest *)request
  completion:(void (^)(TWStream *, NSError *))completion
     handler:(void (^)(TWStreamResolver *resolver, NSInteger status, NSData *data))handler {
    NSUInteger generation = _generation;
    __weak typeof(self) weakSelf = self;
    _task = [_session dataTaskWithRequest:request
                        completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        typeof(self) self = weakSelf;
        if (!self || self->_generation != generation) return;
        self->_task = nil;
        if (error) return completion(nil, TransportError(error));
        handler(self, [(NSHTTPURLResponse *)response statusCode], data);
    }];
    [_task resume];
}

- (void)requestToken:(NSString *)login query:(NSString *)query completion:(void (^)(TWStream *, NSError *))completion {
    NSMutableURLRequest *request =
        [NSMutableURLRequest requestWithURL:[NSURL URLWithString:@"https://gql.twitch.tv/gql"]];
    request.HTTPMethod = @"POST";
    [request setValue:kClientID forHTTPHeaderField:@"Client-ID"];
    [request setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
    request.HTTPBody = [NSJSONSerialization dataWithJSONObject:@{@"query": query, @"variables": @{@"login": login}}
                                                       options:0
                                                         error:NULL];

    [self send:request completion:completion handler:^(TWStreamResolver *self, NSInteger status, NSData *body) {
        NSDictionary *reply = Dict(JSON(body)), *data = Dict(reply[@"data"]);
        NSDictionary *user = Dict(data[@"user"]), *token = Dict(data[@"streamPlaybackAccessToken"]);
        BOOL partial = reply[@"errors"] != nil;

        // With GraphQL errors a null can mean "failed" rather than "doesn't exist".
        if (status == 200 && !partial) {
            if (data[@"user"] == NSNull.null || (!token && data[@"streamPlaybackAccessToken"] == NSNull.null && !user))
                return completion(nil, Error(TWStreamErrorNotFound,
                                             [NSString stringWithFormat:@"There’s no Twitch channel named “%@”.", login]));
            if (user[@"stream"] == NSNull.null)
                return completion(nil, OfflineError(Text(user[@"displayName"]) ?: login));
        }

        NSString *value = Text(token[@"value"]), *signature = Text(token[@"signature"]);
        if (!value || !signature) {
            if (partial && query == kFullQuery)
                return [self requestToken:login query:kTokenQuery completion:completion];
            return completion(nil, StatusError(status));
        }

        NSDictionary *live = Dict(user[@"stream"]), *settings = Dict(user[@"broadcastSettings"]);
        NSString *avatar = Text(user[@"profileImageURL"]);
        TWStream *stream = [[TWStream alloc] initPrivate];
        stream.login = login;
        stream.displayName = Text(user[@"displayName"]) ?: login;
        stream.channelID = NumericID(user[@"id"])
            ?: NumericID(Dict(JSON([value dataUsingEncoding:NSUTF8StringEncoding]))[@"channel_id"]);
        stream.title = Text(live[@"title"]) ?: Text(settings[@"title"]);
        stream.game = Text(Dict(live[@"game"])[@"displayName"]) ?: Text(Dict(settings[@"game"])[@"displayName"]);
        stream.viewerCount = Number(live[@"viewersCount"]);
        stream.avatarURL = avatar ? [NSURL URLWithString:avatar] : nil;
        [self requestPlaylist:stream token:value signature:signature completion:completion];
    }];
}

- (void)requestPlaylist:(TWStream *)stream
                  token:(NSString *)token
              signature:(NSString *)signature
             completion:(void (^)(TWStream *, NSError *))completion {
    NSDictionary<NSString *, NSString *> *query = @{
        @"allow_source": @"true",
        @"allow_audio_only": @"true",
        @"playlist_include_framerate": @"true",
        // No AV1: Macs before M3 would have to decode it in software.
        @"supported_codecs": @"h265,h264",
        @"platform": @"web",
        @"player": @"twitchweb",
        @"p": @(arc4random_uniform(10000000)).stringValue,
        @"sig": signature,
        @"token": token,
    };
    // NSURLQueryItem leaves "+" alone, which servers read as a space, so encode strictly instead.
    NSMutableCharacterSet *allowed = [NSMutableCharacterSet characterSetWithCharactersInString:
        @"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"];
    NSMutableArray *pairs = [NSMutableArray array];
    [query enumerateKeysAndObjectsUsingBlock:^(NSString *key, NSString *value, BOOL *stop) {
        [pairs addObject:[NSString stringWithFormat:@"%@=%@", key,
                          [value stringByAddingPercentEncodingWithAllowedCharacters:allowed]]];
    }];
    NSURL *url = [NSURL URLWithString:
        [NSString stringWithFormat:@"https://usher.ttvnw.net/api/channel/hls/%@.m3u8?%@", stream.login,
         [pairs componentsJoinedByString:@"&"]]];

    [self send:[NSURLRequest requestWithURL:url] completion:completion
       handler:^(TWStreamResolver *self, NSInteger status, NSData *data) {
        if (status == 404) return completion(nil, OfflineError(stream.displayName));
        if (status == 403) {
            // Only error_code is safe to read here: the body also echoes the signed URL.
            id reply = JSON(data);
            NSString *code = Text(Dict([reply isKindOfClass:NSArray.class] ? [reply firstObject] : reply)[@"error_code"]);
            if ([code hasPrefix:@"nauth"]) return completion(nil, ServiceError());
            if ([code containsString:@"geo"])
                return completion(nil, Error(TWStreamErrorRestricted, @"This stream isn’t available in your region."));
            return completion(nil, Error(TWStreamErrorRestricted,
                @"This stream is restricted, for example to subscribers, and can’t be watched anonymously."));
        }
        if (status != 200) return completion(nil, StatusError(status));

        stream.variants = Variants([[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding]);
        if (!stream.variants.count) return completion(nil, ServiceError());
        completion(stream, nil);
    }];
}

@end
