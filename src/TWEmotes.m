#import "TWEmotes.h"
#import <ImageIO/ImageIO.h>
#import <webp/decode.h>
#import <webp/demux.h>
#include <math.h>
#include <stdatomic.h>

// Rows are ~26pt, i.e. 52px at 2x.
static const NSInteger kTargetPixelHeight = 52;
static const NSUInteger kMaxCatalogBytes = 32 << 20;
static const NSUInteger kMaxImageFileBytes = 8 << 20;
static const NSUInteger kMaxCatalogEmotes = 10000;
static const size_t kMaxDimension = 2048;
static const size_t kMaxCanvasPixels = 2 << 20;
static const size_t kMaxDecodeWorkPixels = 128 << 20; // canvas pixels * source frames
static const size_t kMaxDecodedBytes = 12 << 20;      // retained by one image
static const NSUInteger kMaxActiveLoads = 6;
static const NSUInteger kMaxOutstandingLoads = 256;
static const NSUInteger kMaxAttempts = 3;

#pragma mark - Model

@interface TWEmote ()
@property (nonatomic, readonly, nullable) NSURL *url;
@property (nonatomic) CGFloat aspectRatio;
@end

@implementation TWEmote
- (instancetype)initWithKey:(NSString *)key name:(NSString *)name zeroWidth:(BOOL)zeroWidth url:(NSURL *)url {
    if ((self = [super init])) {
        _key = [key copy];
        _name = [name copy];
        _zeroWidth = zeroWidth;
        _aspectRatio = 1;
        _url = url;
    }
    return self;
}
@end

@interface TWEmoteImage ()
@property (nonatomic, readonly) NSUInteger cost;
@end

@implementation TWEmoteImage {
    NSArray<NSImage *> *_frames;
    NSData *_ends; // double[], cumulative end time of each frame
}
- (instancetype)initWithFrames:(NSArray<NSImage *> *)frames ends:(NSData *)ends size:(NSSize)size {
    if ((self = [super init])) {
        _frames = [frames copy];
        _ends = [ends copy];
        _size = size;
        _cost = (NSUInteger)(size.width * size.height * 4) * frames.count;
    }
    return self;
}
- (BOOL)animated { return _frames.count > 1; }
- (NSUInteger)frameIndex:(NSTimeInterval)seconds next:(NSTimeInterval *)next {
    NSUInteger count = _frames.count;
    if (count == 1 || !isfinite(seconds)) return 0;
    const double *ends = _ends.bytes;
    double t = fmod(seconds, ends[count - 1]);
    if (t < 0) t += ends[count - 1];
    NSUInteger lo = 0, hi = count - 1;
    while (lo < hi) {
        NSUInteger mid = (lo + hi) / 2;
        if (t < ends[mid]) hi = mid; else lo = mid + 1;
    }
    if (next) *next = ends[lo] - t;
    return lo;
}
- (NSImage *)frameAtTime:(NSTimeInterval)seconds {
    return _frames[[self frameIndex:seconds next:NULL]];
}
- (NSTimeInterval)timeUntilNextFrame:(NSTimeInterval)seconds {
    NSTimeInterval delay = INFINITY;
    [self frameIndex:seconds next:&delay];
    return delay;
}
@end

#pragma mark - Decoding (background)

/// Collects frames, thinning them evenly when a long animation would exceed the
/// per-image budget. Total duration is preserved.
@interface TWFrameSink : NSObject
@end

@implementation TWFrameSink {
    size_t _width, _height, _stride, _seen;
    CGColorSpaceRef _space;
    NSMutableArray<NSImage *> *_frames;
    NSMutableData *_ends;
    double _end;
}
- (instancetype)initWithWidth:(size_t)width height:(size_t)height sourceFrames:(size_t)count {
    if ((self = [super init])) {
        _width = width;
        _height = height;
        size_t fit = MAX((size_t)1, kMaxDecodedBytes / (width * height * 4));
        _stride = (count + fit - 1) / fit;
        _space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        _frames = [NSMutableArray array];
        _ends = [NSMutableData data];
    }
    return self;
}
- (void)dealloc { CGColorSpaceRelease(_space); }
- (BOOL)wantsNext { return _seen % _stride == 0; }
/// `pixels` is tightly packed premultiplied BGRA, or nil when !wantsNext.
- (BOOL)addPixels:(NSData *)pixels duration:(double)duration {
    // Like browsers and Chatterino: delays up to 10ms mean "unspecified".
    _end += duration <= 0.0101 ? 0.1 : MIN(MAX(duration, 0.02), 60);
    if (_seen++ % _stride) {
        ((double *)_ends.mutableBytes)[_frames.count - 1] = _end;
        return YES;
    }
    CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)pixels);
    CGImageRef cg = CGImageCreate(_width, _height, 8, 32, _width * 4, _space,
                                  kCGBitmapByteOrder32Little | (CGBitmapInfo)kCGImageAlphaPremultipliedFirst,
                                  provider, NULL, true, kCGRenderingIntentDefault);
    CGDataProviderRelease(provider);
    if (!cg) return NO;
    NSImage *image = [[NSImage alloc] initWithCGImage:cg size:NSMakeSize(_width, _height)];
    CGImageRelease(cg);
    image.cacheMode = NSImageCacheNever; // already in a drawable format
    [_frames addObject:image];
    [_ends appendBytes:&_end length:sizeof _end];
    return YES;
}
- (TWEmoteImage *)finish {
    if (!_frames.count) return nil;
    return [[TWEmoteImage alloc] initWithFrames:_frames ends:_ends size:NSMakeSize(_width, _height)];
}
@end

static BOOL CanvasAllowed(size_t w, size_t h) {
    return w && h && w <= kMaxDimension && h <= kMaxDimension && w * h <= kMaxCanvasPixels;
}

/// Animations too expensive to walk are shown as their first frame.
static size_t FramesToDecode(size_t w, size_t h, size_t count) {
    return count > kMaxDecodeWorkPixels / (w * h) ? 1 : count;
}

static TWEmoteImage *DecodeWebP(NSData *data) {
    WebPBitstreamFeatures features;
    if (WebPGetFeatures(data.bytes, data.length, &features) != VP8_STATUS_OK ||
        !CanvasAllowed((size_t)features.width, (size_t)features.height)) return nil;
    WebPAnimDecoderOptions options;
    if (!WebPAnimDecoderOptionsInit(&options)) return nil;
    options.color_mode = MODE_bgrA;
    WebPData input = {data.bytes, data.length};
    WebPAnimDecoder *decoder = WebPAnimDecoderNew(&input, &options);
    if (!decoder) return nil;
    TWEmoteImage *result = nil;
    WebPAnimInfo info;
    if (WebPAnimDecoderGetInfo(decoder, &info) && info.frame_count &&
        CanvasAllowed(info.canvas_width, info.canvas_height)) {
        size_t w = info.canvas_width, h = info.canvas_height;
        size_t count = FramesToDecode(w, h, info.frame_count);
        TWFrameSink *sink = [[TWFrameSink alloc] initWithWidth:w height:h sourceFrames:count];
        int previous = 0;
        for (size_t i = 0; i < count; i++) {
            uint8_t *pixels;
            int timestamp;
            // A damaged tail still leaves a usable shorter animation.
            if (!WebPAnimDecoderGetNext(decoder, &pixels, &timestamp)) break;
            NSData *copy = sink.wantsNext ? [NSData dataWithBytes:pixels length:w * h * 4] : nil;
            if (![sink addPixels:copy duration:(timestamp - previous) / 1000.0]) break;
            previous = timestamp;
        }
        result = [sink finish];
    }
    WebPAnimDecoderDelete(decoder);
    return result;
}

static double GIFDelay(CGImageSourceRef source, size_t index) {
    NSDictionary *props = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, index, NULL));
    NSDictionary *gif = props[(__bridge id)kCGImagePropertyGIFDictionary];
    NSNumber *delay = gif[(__bridge id)kCGImagePropertyGIFUnclampedDelayTime] ?: gif[(__bridge id)kCGImagePropertyGIFDelayTime];
    return delay.doubleValue;
}

static TWEmoteImage *DecodeImageIO(NSData *data) {
    CGImageSourceRef source = CGImageSourceCreateWithData((__bridge CFDataRef)data, NULL);
    if (!source) return nil;
    TWEmoteImage *result = nil;
    NSDictionary *props = CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, 0, NULL));
    NSDictionary *all = CFBridgingRelease(CGImageSourceCopyProperties(source, NULL));
    NSDictionary *gif = all[(__bridge id)kCGImagePropertyGIFDictionary];
    // Frame 0 may be smaller than the GIF canvas; check both before decoding.
    size_t w = [props[(__bridge id)kCGImagePropertyPixelWidth] unsignedLongValue];
    size_t h = [props[(__bridge id)kCGImagePropertyPixelHeight] unsignedLongValue];
    size_t canvasW = [gif[(__bridge id)kCGImagePropertyGIFCanvasPixelWidth] unsignedLongValue] ?: w;
    size_t canvasH = [gif[(__bridge id)kCGImagePropertyGIFCanvasPixelHeight] unsignedLongValue] ?: h;
    size_t count = CGImageSourceGetCount(source);
    if (count && CanvasAllowed(w, h) && CanvasAllowed(canvasW, canvasH)) {
        // Only GIF is treated as animated here; other multi-image containers aren't timelines.
        BOOL isGIF = CFEqual(CGImageSourceGetType(source) ?: CFSTR(""), CFSTR("com.compuserve.gif"));
        count = isGIF ? FramesToDecode(canvasW, canvasH, count) : 1;
        TWFrameSink *sink = [[TWFrameSink alloc] initWithWidth:w height:h sourceFrames:count];
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        for (size_t i = 0; i < count; i++) @autoreleasepool {
            NSMutableData *pixels = nil;
            if (sink.wantsNext) {
                CGImageRef frame = CGImageSourceCreateImageAtIndex(source, i, NULL);
                if (!frame) break;
                pixels = [NSMutableData dataWithLength:w * h * 4];
                CGContextRef ctx = CGBitmapContextCreate(pixels.mutableBytes, w, h, 8, w * 4, space,
                    kCGBitmapByteOrder32Little | (CGBitmapInfo)kCGImageAlphaPremultipliedFirst);
                if (ctx) CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), frame);
                CGContextRelease(ctx);
                CGImageRelease(frame);
                if (!ctx) break;
            }
            if (![sink addPixels:pixels duration:isGIF ? GIFDelay(source, i) : 0]) break;
        }
        CGColorSpaceRelease(space);
        result = [sink finish];
    }
    CFRelease(source);
    return result;
}

static TWEmoteImage *DecodeImage(NSData *data) {
    if (data.length >= 12 && !memcmp(data.bytes, "RIFF", 4) && !memcmp((const char *)data.bytes + 8, "WEBP", 4))
        return DecodeWebP(data);
    return DecodeImageIO(data);
}

#pragma mark - Catalog parsing (background)

static id Typed(id value, Class cls) { return [value isKindOfClass:cls] ? value : nil; }
static NSDictionary *Dict(id value) { return Typed(value, NSDictionary.class); }
static NSArray *Array(id value) { return Typed(value, NSArray.class); }
static NSString *String(id value) { return Typed(value, NSString.class); }
static long long Integer(id value) { return [Typed(value, NSNumber.class) longLongValue]; }

/// Smallest file that is sharp at the target height, else the largest there is.
static NSString *PickFile(NSArray *files) {
    // AVIF is skipped like in Chatterino; every 7TV emote also has WebP.
    for (NSString *format in @[@"WEBP", @"GIF", @"PNG"]) {
        NSString *best = nil;
        long long bestHeight = 0;
        for (id entry in files) {
            NSDictionary *file = Dict(entry);
            NSString *name = String(file[@"name"]);
            long long height = Integer(file[@"height"]);
            if (!name.length || [name containsString:@"/"] || height <= 0 ||
                ![String(file[@"format"]) isEqualToString:format]) continue;
            BOOL better = bestHeight < kTargetPixelHeight ? height > bestHeight
                                                          : height >= kTargetPixelHeight && height < bestHeight;
            if (!best || better) { best = name; bestHeight = height; }
        }
        if (best) return best;
    }
    return nil;
}

static NSDictionary<NSString *, TWEmote *> *ParseEmotes(NSArray *entries) {
    NSMutableDictionary *result = [NSMutableDictionary dictionary];
    for (id entry in entries) {
        if (result.count >= kMaxCatalogEmotes) break;
        NSDictionary *active = Dict(entry), *data = Dict(active[@"data"]), *host = Dict(data[@"host"]);
        NSString *emoteID = String(active[@"id"]), *name = String(active[@"name"]);
        // Chatterino's default policy: no unlisted emotes, none banned on Twitch (1 << 24).
        if (!emoteID.length || !name.length || !Integer(data[@"listed"]) ||
            (Integer(data[@"flags"]) & (1 << 24))) continue;
        NSString *file = PickFile(Array(host[@"files"])), *base = String(host[@"url"]);
        if (!file || !base) continue;
        if ([base hasPrefix:@"//"]) base = [@"https:" stringByAppendingString:base];
        NSURL *url = [NSURL URLWithString:[NSString stringWithFormat:@"%@/%@", base, file]];
        NSString *domain = url.host.lowercaseString;
        if (![url.scheme isEqualToString:@"https"] || !([domain hasSuffix:@".7tv.app"] || [domain hasSuffix:@".7tv.io"])) continue;
        // The set entry's flag is authoritative; data.flags (1 << 8) is only a recommendation.
        TWEmote *emote = [[TWEmote alloc] initWithKey:[@"7tv:" stringByAppendingString:emoteID] name:name
                                          zeroWidth:(Integer(active[@"flags"]) & 1) != 0 url:url];
        for (id item in Array(host[@"files"])) {
            NSDictionary *dimensions = Dict(item);
            double w = Integer(dimensions[@"width"]), h = Integer(dimensions[@"height"]);
            if (w > 0 && h > 0) { emote.aspectRatio = w / h; break; }
        }
        result[name] = emote;
    }
    return result;
}

static BOOL IsIdentifier(NSString *s) {
    static NSCharacterSet *invalid;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        invalid = [NSCharacterSet characterSetWithCharactersInString:
            @"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-"].invertedSet;
    });
    return s.length && s.length <= 128 && ![s rangeOfCharacterFromSet:invalid].length;
}

static BOOL IsBadgeToken(NSString *token) {
    if (token.length > 128) return NO;
    NSArray<NSString *> *parts = [token componentsSeparatedByString:@"/"];
    return parts.count == 2 && IsIdentifier(parts[0]) && IsIdentifier(parts[1]);
}

/// Badges are drawn at 18pt; the 36px file is exact at 2x.
static NSURL *BadgeURL(NSDictionary *badge) {
    for (NSString *size in @[@"image2x", @"image4x", @"image1x"]) {
        NSString *string = String(badge[size]);
        NSURL *url = string.length ? [NSURL URLWithString:string] : nil;
        NSString *host = url.host.lowercaseString;
        if ([url.scheme.lowercaseString isEqualToString:@"https"] &&
            ([host hasSuffix:@".jtvnw.net"] || [host hasSuffix:@".twitchcdn.net"])) return url;
    }
    return nil;
}

static NSDictionary<NSString *, TWEmote *> *ParseBadges(NSArray *entries) {
    NSMutableDictionary *result = [NSMutableDictionary dictionary];
    for (id entry in entries) {
        if (result.count >= kMaxCatalogEmotes) break;
        NSDictionary *badge = Dict(entry);
        NSString *setID = String(badge[@"setID"]), *title = String(badge[@"title"]);
        NSString *token = [NSString stringWithFormat:@"%@/%@", setID, String(badge[@"version"]) ?: @""];
        NSURL *url = BadgeURL(badge);
        if (!setID || !IsBadgeToken(token) || !url) continue;
        // Keyed by URL: "subscriber/0" is a different picture in every channel.
        result[token] = [[TWEmote alloc] initWithKey:[@"badge:" stringByAppendingString:url.absoluteString]
                                                name:title.length ? title : setID zeroWidth:NO url:url];
    }
    return result;
}

#pragma mark - HTTP with a hard body limit

typedef void (^TWFetchCompletion)(NSData *_Nullable data, NSInteger status);

@interface TWFetch : NSObject
@property (nonatomic) NSUInteger limit;
@property (nonatomic) NSMutableData *data;
@property (nonatomic) BOOL tooLarge;
@property (nonatomic, copy) TWFetchCompletion completion;
@end
@implementation TWFetch
@end

/// Separate from TWEmotes because NSURLSession retains its delegate.
/// Delegate methods and completions run on one serial background queue.
@interface TWFetcher : NSObject <NSURLSessionDataDelegate>
@property (nonatomic) NSURLSession *session;
@end

@implementation TWFetcher {
    NSMutableDictionary<NSNumber *, TWFetch *> *_fetches;
    NSOperationQueue *_queue;
}
- (instancetype)initWithConfiguration:(NSURLSessionConfiguration *)configuration {
    if ((self = [super init])) {
        _fetches = [NSMutableDictionary dictionary];
        _queue = [NSOperationQueue new];
        _queue.maxConcurrentOperationCount = 1;
        _queue.qualityOfService = NSQualityOfServiceUtility;
        _session = [NSURLSession sessionWithConfiguration:configuration delegate:self delegateQueue:_queue];
    }
    return self;
}
/// Completion gets data only for a complete 2xx body. Status is 0 for transport
/// errors, and 413 for a body over the limit.
- (NSURLSessionTask *)fetch:(NSURLRequest *)request limit:(NSUInteger)limit completion:(TWFetchCompletion)completion {
    NSURLSessionDataTask *task = [_session dataTaskWithRequest:request];
    TWFetch *fetch = [TWFetch new];
    fetch.limit = limit;
    fetch.data = [NSMutableData data];
    fetch.completion = completion;
    [_queue addOperationWithBlock:^{
        self->_fetches[@(task.taskIdentifier)] = fetch;
        [task resume];
    }];
    return task;
}
- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveResponse:(NSURLResponse *)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))handler {
    TWFetch *fetch = _fetches[@(task.taskIdentifier)];
    fetch.tooLarge = response.expectedContentLength > (long long)fetch.limit;
    handler(fetch.tooLarge ? NSURLSessionResponseCancel : NSURLSessionResponseAllow);
}
- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveData:(NSData *)data {
    TWFetch *fetch = _fetches[@(task.taskIdentifier)];
    if (fetch.tooLarge) return;
    if (data.length > fetch.limit - fetch.data.length) {
        fetch.tooLarge = YES;
        fetch.data = nil;
        [task cancel];
        return;
    }
    [fetch.data appendData:data];
}
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
    TWFetch *fetch = _fetches[@(task.taskIdentifier)];
    [_fetches removeObjectForKey:@(task.taskIdentifier)];
    if (!fetch) return;
    NSInteger status = [Typed(task.response, NSHTTPURLResponse.class) statusCode];
    if (fetch.tooLarge) fetch.completion(nil, 413);
    else if (error) fetch.completion(nil, 0);
    else fetch.completion(status / 100 == 2 ? fetch.data : nil, status);
}
@end

static BOOL IsTransient(NSInteger status) { return status == 0 || status == 408 || status == 429 || status >= 500; }

#pragma mark - Catalogs

/// `root` is nil without a 2xx JSON object. Returns nil on failure, and may then
/// replace `status` to say whether a retry makes sense.
typedef NSDictionary<NSString *, TWEmote *> *_Nullable (^TWCatalogParser)(NSDictionary *_Nullable root, NSInteger *status);

/// One downloadable token table. Main queue only, except for the immutable parser.
@interface TWCatalog : NSObject
@property (nonatomic, readonly) NSURLRequest *request;
@property (nonatomic, readonly) TWCatalogParser parse;
@property (nonatomic) NSDictionary<NSString *, TWEmote *> *entries; // nil until loaded
@property (nonatomic) BOOL loading;                                 // or waiting for a quick retry
@property (nonatomic) BOOL cancelled;                               // its channel was left
@property (nonatomic) NSURLSessionTask *task;
@end

@implementation TWCatalog
- (instancetype)initWithRequest:(NSMutableURLRequest *)request parse:(TWCatalogParser)parse {
    if ((self = [super init])) {
        request.cachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
        _request = [request copy];
        _parse = [parse copy];
    }
    return self;
}
- (void)cancel {
    _cancelled = YES;
    [_task cancel];
    _task = nil;
}
@end

static NSMutableURLRequest *Get(NSString *url) { return [NSMutableURLRequest requestWithURL:[NSURL URLWithString:url]]; }

static NSMutableURLRequest *TwitchQuery(NSDictionary *body) {
    NSMutableURLRequest *request = Get(@"https://gql.twitch.tv/gql");
    request.HTTPMethod = @"POST";
    request.HTTPBody = [NSJSONSerialization dataWithJSONObject:body options:0 error:NULL];
    [request setValue:@"kimne78kx3ncx6brgo4mv6wki5h1ko" forHTTPHeaderField:@"Client-ID"];
    [request setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
    return request;
}

#define BADGE_FIELDS "{setID version title image1x:imageURL(size:NORMAL) " \
    "image2x:imageURL(size:DOUBLE) image4x:imageURL(size:QUADRUPLE)}"

static TWCatalog *GlobalEmotes(void) {
    return [[TWCatalog alloc] initWithRequest:Get(@"https://7tv.io/v3/emote-sets/global")
                                        parse:^NSDictionary *(NSDictionary *root, NSInteger *status) {
        return root ? ParseEmotes(Array(root[@"emotes"])) : nil;
    }];
}

static TWCatalog *ChannelEmotes(NSString *channelID) {
    return [[TWCatalog alloc] initWithRequest:Get([@"https://7tv.io/v3/users/twitch/" stringByAppendingString:channelID])
                                        parse:^NSDictionary *(NSDictionary *root, NSInteger *status) {
        if (root) return ParseEmotes(Array(Dict(root[@"emote_set"])[@"emotes"]));
        return *status == 404 ? @{} : nil; // no 7TV account
    }];
}

static BOOL HasErrors(NSDictionary *root) {
    id errors = root[@"errors"];
    return errors && ![errors isEqual:NSNull.null] && (![errors isKindOfClass:NSArray.class] || [(NSArray *)errors count] > 0);
}

// GraphQL reports its own failures with HTTP 200; without usable badges those are treated as a 503.
static TWCatalog *GlobalBadges(void) {
    return [[TWCatalog alloc] initWithRequest:TwitchQuery(@{@"query": @"{badges" BADGE_FIELDS "}"})
                                        parse:^NSDictionary *(NSDictionary *root, NSInteger *status) {
        NSArray *badges = Array(Dict(root[@"data"])[@"badges"]);
        if (badges) return ParseBadges(badges);
        if (*status / 100 == 2) *status = 503;
        return nil;
    }];
}

static TWCatalog *ChannelBadges(NSString *channelID) {
    NSDictionary *body = @{@"query": @"query($id:ID!){user(id:$id){broadcastBadges" BADGE_FIELDS "}}",
                           @"variables": @{@"id": channelID}};
    return [[TWCatalog alloc] initWithRequest:TwitchQuery(body)
                                        parse:^NSDictionary *(NSDictionary *root, NSInteger *status) {
        NSDictionary *data = Dict(root[@"data"]), *user = Dict(data[@"user"]);
        NSArray *badges = Array(user[@"broadcastBadges"]);
        if (badges) return ParseBadges(badges);
        if (!HasErrors(root) && ([data[@"user"] isEqual:NSNull.null] || [user[@"broadcastBadges"] isEqual:NSNull.null]))
            return @{}; // unknown user, or no badges
        if (*status / 100 == 2) *status = 503;
        return nil;
    }];
}

#pragma mark - Provider

@interface TWImageJob : NSObject {
    @public atomic_bool cancelled; // read by the decode queue
}
@property (nonatomic) TWEmote *emote;
@property (nonatomic) NSURLSessionTask *task;
@property (nonatomic) NSUInteger attempts;
@end
@implementation TWImageJob
@end

@interface TWCacheEntry : NSObject
@property (nonatomic) TWEmoteImage *image;
@property (nonatomic) uint64_t lastUse;
@end
@implementation TWCacheEntry
@end

@interface TWEmotes ()
// Not in the header; tests redeclare these.
@property (nonatomic) NSUInteger cacheLimit;
@property (nonatomic, readonly) NSUInteger cacheBytes;
@property (nonatomic) NSTimeInterval retryDelay;
@property (nonatomic) NSTimeInterval catalogRetryDelay;
@end

@implementation TWEmotes {
    TWFetcher *_fetcher;
    NSOperationQueue *_workQueue;

    TWCatalog *_global, *_globalBadges;
    TWCatalog *_channel, *_channelBadges; // nil without a channel
    NSString *_channelID;
    NSUInteger _generation; // bumped by every channel change

    NSMutableDictionary<NSString *, TWCacheEntry *> *_cache;
    uint64_t _useCounter;
    NSMutableDictionary<NSString *, TWImageJob *> *_jobs; // queued, active or awaiting retry
    NSMutableArray<TWImageJob *> *_queued;                // served newest first
    NSUInteger _active;
    NSMutableDictionary<NSString *, NSNumber *> *_failedUntil;
}

- (instancetype)init {
    NSURLSessionConfiguration *configuration = NSURLSessionConfiguration.defaultSessionConfiguration;
    // Emote files are immutable; disk makes a reload after memory eviction cheap.
    NSURL *caches = [NSFileManager.defaultManager URLsForDirectory:NSCachesDirectory inDomains:NSUserDomainMask].firstObject;
    configuration.URLCache = [[NSURLCache alloc] initWithMemoryCapacity:0 diskCapacity:192 << 20
        directoryURL:[caches URLByAppendingPathComponent:@"twitch.mpv/emotes" isDirectory:YES]];
    configuration.HTTPShouldSetCookies = NO;
    configuration.HTTPCookieStorage = nil;
    return [self initWithSessionConfiguration:configuration];
}

- (instancetype)initWithSessionConfiguration:(NSURLSessionConfiguration *)configuration {
    if ((self = [super init])) {
        configuration.timeoutIntervalForRequest = 15;
        configuration.timeoutIntervalForResource = 60;
        _fetcher = [[TWFetcher alloc] initWithConfiguration:configuration];
        _workQueue = [NSOperationQueue new];
        _workQueue.maxConcurrentOperationCount = 2;
        _workQueue.qualityOfService = NSQualityOfServiceUtility;
        _global = GlobalEmotes();
        _globalBadges = GlobalBadges();
        _cache = [NSMutableDictionary dictionary];
        _jobs = [NSMutableDictionary dictionary];
        _queued = [NSMutableArray array];
        _failedUntil = [NSMutableDictionary dictionary];
        _cacheLimit = 64 << 20;
        _retryDelay = 2;
        _catalogRetryDelay = 60;
        // Deferred so construction has no side effects before the owner is set up.
        __weak typeof(self) weak = self;
        dispatch_async(dispatch_get_main_queue(), ^{ [weak loadGlobal]; });
    }
    return self;
}

- (void)dealloc {
    [_fetcher.session invalidateAndCancel];
    [_workQueue cancelAllOperations];
}

#pragma mark Catalogs

- (void)loadGlobal {
    [self loadIfNeeded:_global];
    [self loadIfNeeded:_globalBadges];
}

- (void)loadIfNeeded:(TWCatalog *)catalog {
    if (catalog && !catalog.entries && !catalog.loading) [self load:catalog attempt:1];
}

- (void)load:(TWCatalog *)catalog attempt:(NSUInteger)attempt {
    __weak typeof(self) weak = self;
    NSOperationQueue *work = _workQueue;
    catalog.loading = YES;
    catalog.task = [_fetcher fetch:catalog.request limit:kMaxCatalogBytes completion:^(NSData *data, NSInteger status) {
        [work addOperationWithBlock:^{
            NSInteger result = status;
            NSDictionary *root = data ? Dict([NSJSONSerialization JSONObjectWithData:data options:0 error:NULL]) : nil;
            NSDictionary *entries = catalog.parse(root, &result);
            dispatch_async(dispatch_get_main_queue(), ^{
                [weak finish:catalog entries:entries status:result attempt:attempt];
            });
        }];
    }];
}

- (void)finish:(TWCatalog *)catalog entries:(NSDictionary *)entries status:(NSInteger)status attempt:(NSUInteger)attempt {
    if (catalog.cancelled) return;
    catalog.task = nil;
    if (entries) {
        catalog.loading = NO;
        catalog.entries = entries;
        if (entries.count && self.onCatalogChanged) self.onCatalogChanged();
    } else if (IsTransient(status) && attempt < kMaxAttempts) {
        [self after:_retryDelay * attempt * attempt run:^(TWEmotes *me) {
            if (!catalog.cancelled) [me load:catalog attempt:attempt + 1];
        }];
    } else {
        catalog.loading = NO;
        if (IsTransient(status)) [self after:_catalogRetryDelay run:^(TWEmotes *me) {
            if (!catalog.cancelled && !catalog.loading && !catalog.entries) [me load:catalog attempt:kMaxAttempts];
        }];
    }
}

- (void)after:(NSTimeInterval)delay run:(void (^)(TWEmotes *me))block {
    __weak typeof(self) weak = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        TWEmotes *me = weak;
        if (me) block(me);
    });
}

- (void)setChannelID:(NSString *)channelID {
    NSAssert(NSThread.isMainThread, @"TWEmotes is main-queue only");
    NSCharacterSet *nonDigits = [NSCharacterSet characterSetWithCharactersInString:@"0123456789"].invertedSet;
    if (!channelID.length || channelID.length > 20 || [channelID rangeOfCharacterFromSet:nonDigits].length) channelID = nil;
    [self loadGlobal];
    if (channelID == _channelID || [channelID isEqualToString:_channelID]) {
        // Same channel: only useful as a retry after giving up.
        [self loadIfNeeded:_channel];
        [self loadIfNeeded:_channelBadges];
        return;
    }
    NSUInteger generation = ++_generation;
    BOOL hadEntries = _channel.entries.count || _channelBadges.entries.count;
    [_channel cancel];
    [_channelBadges cancel];
    _channelID = [channelID copy];
    _channel = _channelID ? ChannelEmotes(_channelID) : nil;
    _channelBadges = _channelID ? ChannelBadges(_channelID) : nil;
    [self cancelImageLoads];
    [self loadIfNeeded:_channel];
    [self loadIfNeeded:_channelBadges];
    if (hadEntries) [self after:0 run:^(TWEmotes *me) {
        if (me->_generation == generation && me.onCatalogChanged) me.onCatalogChanged();
    }];
}

- (TWEmote *)emoteForToken:(NSString *)token {
    NSAssert(NSThread.isMainThread, @"TWEmotes is main-queue only");
    if (!token) return nil;
    return _channel.entries[token] ?: _global.entries[token];
}

- (TWEmote *)badgeForToken:(NSString *)token {
    NSAssert(NSThread.isMainThread, @"TWEmotes is main-queue only");
    if (!IsBadgeToken(token)) return nil;
    return _channelBadges.entries[token] ?: _globalBadges.entries[token];
}

- (TWEmote *)twitchEmoteWithID:(NSString *)emoteID name:(NSString *)name {
    NSURL *url = nil;
    if (IsIdentifier(emoteID)) {
        // "default" serves a GIF for animated emotes and a PNG otherwise.
        url = [NSURL URLWithString:[NSString stringWithFormat:
            @"https://static-cdn.jtvnw.net/emoticons/v2/%@/default/dark/2.0", emoteID]];
    }
    return [[TWEmote alloc] initWithKey:[@"twitch:" stringByAppendingString:emoteID ?: @""] name:name ?: @"" zeroWidth:NO url:url];
}

#pragma mark Images

- (TWEmoteImage *)imageForEmote:(TWEmote *)emote {
    NSAssert(NSThread.isMainThread, @"TWEmotes is main-queue only");
    NSString *key = emote.key;
    if (!key) return nil;
    TWCacheEntry *entry = _cache[key];
    if (entry) {
        entry.lastUse = ++_useCounter;
        return entry.image;
    }
    if (!emote.url || _jobs[key]) return nil;
    NSNumber *failedUntil = _failedUntil[key];
    if (failedUntil) {
        if (NSProcessInfo.processInfo.systemUptime < failedUntil.doubleValue) return nil;
        [_failedUntil removeObjectForKey:key];
    }
    if (_jobs.count >= kMaxOutstandingLoads) {
        // The oldest waiting request has most likely scrolled away.
        TWImageJob *oldest = _queued.firstObject;
        if (!oldest) return nil;
        [_queued removeObjectAtIndex:0];
        [_jobs removeObjectForKey:oldest.emote.key];
    }
    TWImageJob *job = [TWImageJob new];
    job.emote = emote;
    _jobs[key] = job;
    [_queued addObject:job];
    [self startLoads];
    return nil;
}

- (void)startLoads {
    while (_active < kMaxActiveLoads && _queued.count) {
        TWImageJob *job = _queued.lastObject;
        [_queued removeLastObject];
        _active++;
        job.attempts++;
        __weak typeof(self) weak = self;
        NSOperationQueue *work = _workQueue;
        job.task = [_fetcher fetch:[NSURLRequest requestWithURL:job.emote.url] limit:kMaxImageFileBytes completion:^(NSData *data, NSInteger status) {
            [work addOperationWithBlock:^{
                if (atomic_load(&job->cancelled)) return;
                TWEmoteImage *image = data ? DecodeImage(data) : nil;
                dispatch_async(dispatch_get_main_queue(), ^{ [weak finishJob:job image:image status:status]; });
            }];
        }];
    }
}

- (void)finishJob:(TWImageJob *)job image:(TWEmoteImage *)image status:(NSInteger)status {
    NSString *key = job.emote.key;
    if (_jobs[key] != job) return; // cancelled by a channel change
    _active--;
    job.task = nil;
    if (!image && IsTransient(status) && job.attempts < kMaxAttempts) {
        [self after:_retryDelay * job.attempts * job.attempts run:^(TWEmotes *me) {
            if (me->_jobs[key] != job) return;
            [me->_queued addObject:job];
            [me startLoads];
        }];
        [self startLoads];
        return;
    }
    [_jobs removeObjectForKey:key];
    if (image) {
        [self cacheImage:image forKey:key];
    } else {
        if (_failedUntil.count >= 1024) [_failedUntil removeAllObjects];
        _failedUntil[key] = @(NSProcessInfo.processInfo.systemUptime + (IsTransient(status) ? 60 : 600));
    }
    [self startLoads];
    if (image && self.onImageReady) self.onImageReady(key);
}

- (void)cancelImageLoads {
    for (TWImageJob *job in _jobs.allValues) {
        atomic_store(&job->cancelled, true);
        [job.task cancel];
    }
    [_jobs removeAllObjects];
    [_queued removeAllObjects];
    _active = 0;
}

- (void)cacheImage:(TWEmoteImage *)image forKey:(NSString *)key {
    TWCacheEntry *entry = [TWCacheEntry new];
    entry.image = image;
    entry.lastUse = ++_useCounter;
    _cache[key] = entry;
    _cacheBytes += image.cost;
    while (_cacheBytes > _cacheLimit && _cache.count > 1) {
        __block NSString *victim = nil;
        __block uint64_t oldest = UINT64_MAX;
        [_cache enumerateKeysAndObjectsUsingBlock:^(NSString *k, TWCacheEntry *e, __unused BOOL *stop) {
            if (e.lastUse < oldest) { oldest = e.lastUse; victim = k; }
        }];
        _cacheBytes -= _cache[victim].image.cost;
        [_cache removeObjectForKey:victim];
    }
}

@end
