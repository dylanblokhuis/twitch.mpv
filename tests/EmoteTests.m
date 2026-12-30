// Offline by default (all HTTP is stubbed). Build and run:
//   clang -fobjc-arc -fblocks -Wall -Wextra -Isrc $(pkg-config --cflags --libs libwebpdemux libwebpmux libwebp)
//     -framework AppKit -framework ImageIO src/TWEmotes.m tests/EmoteTests.m -o /tmp/EmoteTests && /tmp/EmoteTests
// Live: /tmp/EmoteTests --live <twitch user id> [contact-sheet.png]
// libwebpmux is needed only here, to encode fixtures.
#import "TWEmotes.h"
#import <ImageIO/ImageIO.h>
#import <webp/encode.h>
#import <webp/mux.h>

@interface TWEmotes (Testing)
- (instancetype)initWithSessionConfiguration:(NSURLSessionConfiguration *)configuration;
@property (nonatomic) NSUInteger cacheLimit;
@property (nonatomic, readonly) NSUInteger cacheBytes;
@property (nonatomic) NSTimeInterval retryDelay;
@property (nonatomic) NSTimeInterval catalogRetryDelay;
@end

static int gFailures, gChecks;
#define CHECK(cond) do { gChecks++; if (!(cond)) { gFailures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #cond); } } while (0)

static BOOL WaitFor(NSTimeInterval timeout, BOOL (^done)(void)) {
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:timeout];
    while (!done()) {
        if (end.timeIntervalSinceNow < 0) return NO;
        @autoreleasepool { [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]]; }
    }
    return YES;
}
static void Settle(void) { WaitFor(0.15, ^{ return NO; }); }

#pragma mark - HTTP stub

@interface Stub : NSURLProtocol
@end
static NSMutableDictionary<NSString *, id> *gBodies;       // URL -> NSData, or NSNumber status
static NSMutableDictionary<NSString *, NSNumber *> *gHits;
static NSMutableSet<NSString *> *gHeld;                    // URLs that don't answer until released
static NSMutableSet<NSString *> *gNoLength;
static NSInteger gInFlight, gPeak;
static NSString *const kGQL = @"https://gql.twitch.tv/gql", *const kGlobalBadges = @"https://gql.twitch.tv/gql#badges";
static NSString *UserBadges(NSString *channel) { return [@"https://gql.twitch.tv/gql#user:" stringByAppendingString:channel]; }

/// NSURLSession hands a protocol the body as a stream.
static NSData *Body(NSURLRequest *request) {
    NSInputStream *stream = request.HTTPBodyStream;
    if (request.HTTPBody || !stream) return request.HTTPBody;
    NSMutableData *data = [NSMutableData data];
    uint8_t buffer[1024];
    NSInteger n;
    [stream open];
    while ((n = [stream read:buffer maxLength:sizeof buffer]) > 0) [data appendBytes:buffer length:(NSUInteger)n];
    [stream close];
    return data;
}

/// Every GraphQL query shares one URL, so those are told apart by their body.
static NSString *Route(NSURLRequest *request) {
    NSString *url = request.URL.absoluteString;
    if (![url isEqual:kGQL]) return url;
    NSData *data = Body(request);
    NSDictionary *body = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL] : nil;
    NSString *query = body[@"query"], *channel = body[@"variables"][@"id"];
    if (![request.HTTPMethod isEqual:@"POST"] ||
        ![[request valueForHTTPHeaderField:@"Client-ID"] isEqual:@"kimne78kx3ncx6brgo4mv6wki5h1ko"] ||
        ![[request valueForHTTPHeaderField:@"Content-Type"] isEqual:@"application/json"]) return @"bad GraphQL request";
    if ([query hasPrefix:@"{badges{setID "] && !channel) return kGlobalBadges;
    if ([query hasPrefix:@"query($id:ID!){user(id:$id){broadcastBadges{setID "] && channel) return UserBadges(channel);
    return @"bad GraphQL request";
}

@implementation Stub { BOOL _done; NSString *_route; }
+ (BOOL)canInitWithRequest:(NSURLRequest *)request { (void)request; return YES; }
+ (NSURLRequest *)canonicalRequestForRequest:(NSURLRequest *)request { return request; }
- (void)startLoading {
    NSString *url = _route = Route(self.request);
    @synchronized (gHits) {
        gHits[url] = @(gHits[url].integerValue + 1);
        gPeak = MAX(gPeak, ++gInFlight);
    }
    [self poll];
}
- (void)poll {
    NSString *url = _route;
    id body; BOOL held, noLength;
    @synchronized (gHits) { held = [gHeld containsObject:url]; body = gBodies[url] ?: [url hasPrefix:kGQL] ? gBodies[kGQL] : nil; noLength = [gNoLength containsObject:url]; }
    if (_done) return;
    if (held) { [self performSelector:@selector(poll) withObject:nil afterDelay:0.005]; return; }
    [self finish];
    NSInteger status = [body isKindOfClass:NSNumber.class] ? [body integerValue] : body ? 200 : 404;
    NSData *data = [body isKindOfClass:NSData.class] ? body : NSData.data;
    NSDictionary *headers = noLength ? @{} : @{@"Content-Length": @(data.length).stringValue};
    [self.client URLProtocol:self didReceiveResponse:[[NSHTTPURLResponse alloc] initWithURL:self.request.URL
        statusCode:status HTTPVersion:@"HTTP/1.1" headerFields:headers] cacheStoragePolicy:NSURLCacheStorageNotAllowed];
    [self.client URLProtocol:self didLoadData:data];
    [self.client URLProtocolDidFinishLoading:self];
}
- (void)finish { if (!_done) { _done = YES; @synchronized (gHits) { gInFlight--; } } }
- (void)stopLoading { [self finish]; }
@end

static void Serve(NSString *url, id body) { @synchronized (gHits) { gBodies[url] = body; } }
static void Hold(NSString *url) { @synchronized (gHits) { [gHeld addObject:url]; } }
static void Release(NSString *url) { @synchronized (gHits) { [gHeld removeObject:url]; } }
static NSInteger Hits(NSString *url) { @synchronized (gHits) { return gHits[url].integerValue; } }
static NSInteger InFlight(void) { @synchronized (gHits) { return gInFlight; } }

#pragma mark - Fixtures

/// Solid frames, 0xAARRGGBB.
static NSData *MakeWebP(int w, int h, const uint32_t *colors, const int *ms, int count) {
    WebPAnimEncoderOptions options;
    WebPAnimEncoderOptionsInit(&options);
    WebPAnimEncoder *encoder = WebPAnimEncoderNew(w, h, &options);
    WebPConfig config;
    WebPConfigInit(&config);
    config.lossless = 1; config.exact = 1; config.method = 0;
    int t = 0;
    for (int i = 0; i < count; i++) {
        WebPPicture picture;
        WebPPictureInit(&picture);
        picture.use_argb = 1; picture.width = w; picture.height = h;
        WebPPictureAlloc(&picture);
        for (int p = 0; p < w * h; p++) picture.argb[p] = colors[i];
        WebPAnimEncoderAdd(encoder, &picture, t, &config);
        WebPPictureFree(&picture);
        t += ms[i];
    }
    WebPAnimEncoderAdd(encoder, NULL, t, NULL);
    WebPData out;
    WebPDataInit(&out);
    WebPAnimEncoderAssemble(encoder, &out);
    NSData *data = [NSData dataWithBytes:out.bytes length:out.size];
    WebPDataClear(&out);
    WebPAnimEncoderDelete(encoder);
    return data;
}
static NSData *Still(int w, int h, uint32_t color) { int ms = 100; return MakeWebP(w, h, &color, &ms, 1); }

static NSData *MakeImageIO(CFStringRef type, int w, int h, NSArray<NSColor *> *colors, NSArray<NSNumber *> *delays) {
    NSMutableData *data = [NSMutableData data];
    CGImageDestinationRef dest = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)data, type, colors.count, NULL);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    for (NSUInteger i = 0; i < colors.count; i++) {
        CGContextRef ctx = CGBitmapContextCreate(NULL, w, h, 8, 0, space, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
        CGContextSetFillColorWithColor(ctx, colors[i].CGColor);
        CGContextFillRect(ctx, CGRectMake(0, 0, w, h));
        CGImageRef image = CGBitmapContextCreateImage(ctx);
        NSDictionary *props = delays ? @{(__bridge id)kCGImagePropertyGIFDictionary: @{(__bridge id)kCGImagePropertyGIFDelayTime: delays[i]}} : nil;
        CGImageDestinationAddImage(dest, image, (__bridge CFDictionaryRef)props);
        CGImageRelease(image);
        CGContextRelease(ctx);
    }
    CGColorSpaceRelease(space);
    CGImageDestinationFinalize(dest);
    CFRelease(dest);
    return data;
}

/// First pixel as drawn, 0xAARRGGBB premultiplied.
static uint32_t Pixel(NSImage *image) {
    uint32_t pixel = 0;
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(&pixel, 1, 1, 8, 4, space,
        kCGBitmapByteOrder32Little | (CGBitmapInfo)kCGImageAlphaPremultipliedFirst);
    CGImageRef cg = [image CGImageForProposedRect:NULL context:nil hints:nil];
    CGContextDrawImage(ctx, CGRectMake(0, 0, CGImageGetWidth(cg), CGImageGetHeight(cg)), cg);
    CGContextRelease(ctx);
    CGColorSpaceRelease(space);
    return pixel;
}

static NSMutableDictionary *Entry(NSString *emoteID, NSString *name) {
    NSMutableArray *files = [NSMutableArray array];
    for (NSString *format in @[@"AVIF", @"WEBP"]) for (int s = 1; s <= 4; s++)
        [files addObject:@{@"name": [NSString stringWithFormat:@"%dx.%@", s, format.lowercaseString],
                           @"width": @(32 * s), @"height": @(32 * s), @"format": format}];
    return [@{@"id": emoteID, @"name": name, @"flags": @0, @"data": [@{
        @"name": name, @"flags": @0, @"listed": @YES,
        @"host": @{@"url": [@"//cdn.7tv.app/emote/" stringByAppendingString:emoteID], @"files": files}} mutableCopy]} mutableCopy];
}
static NSData *JSON(id object) { return [NSJSONSerialization dataWithJSONObject:object options:0 error:NULL]; }
static NSString *const kGlobal = @"https://7tv.io/v3/emote-sets/global";
static NSString *User(NSString *channel) { return [@"https://7tv.io/v3/users/twitch/" stringByAppendingString:channel]; }
static NSString *File(NSString *emoteID) { return [NSString stringWithFormat:@"https://cdn.7tv.app/emote/%@/2x.webp", emoteID]; }
static NSString *Twitch(NSString *emoteID) { return [NSString stringWithFormat:@"https://static-cdn.jtvnw.net/emoticons/v2/%@/default/dark/2.0", emoteID]; }
static void ServeGlobal(NSArray *entries) { Serve(kGlobal, JSON(@{@"emotes": entries})); }
static void ServeUser(NSString *channel, NSArray *entries) { Serve(User(channel), JSON(@{@"emote_set": @{@"emotes": entries}})); }

static NSString *BadgeFile(NSString *image, int size) {
    return [NSString stringWithFormat:@"https://static-cdn.jtvnw.net/badges/v1/%@/%d", image, size];
}
static NSMutableDictionary *Badge(NSString *setID, NSString *version, NSString *title, NSString *image) {
    return [@{@"setID": setID, @"version": version, @"title": title, @"image1x": BadgeFile(image, 1),
              @"image2x": BadgeFile(image, 2), @"image4x": BadgeFile(image, 3)} mutableCopy];
}
static NSData *UserBadgesJSON(NSArray *badges) { return JSON(@{@"data": @{@"user": @{@"broadcastBadges": badges}}}); }
static void ServeGlobalBadges(NSArray *badges) { Serve(kGlobalBadges, JSON(@{@"data": @{@"badges": badges}})); }
static void ServeUserBadges(NSString *channel, NSArray *badges) { Serve(UserBadges(channel), UserBadgesJSON(badges)); }

static TWEmotes *Make(void) {
    NSURLSessionConfiguration *configuration = NSURLSessionConfiguration.ephemeralSessionConfiguration;
    configuration.protocolClasses = @[Stub.class];
    configuration.URLCache = nil;
    TWEmotes *emotes = [[TWEmotes alloc] initWithSessionConfiguration:configuration];
    emotes.retryDelay = 0.01;
    return emotes;
}
static TWEmoteImage *Load(TWEmotes *emotes, TWEmote *emote) {
    __block TWEmoteImage *image = nil;
    WaitFor(3, ^BOOL { return (image = [emotes imageForEmote:emote]) != nil; });
    return image;
}
static void Reset(void) {
    @synchronized (gHits) {
        [gBodies removeAllObjects]; [gHits removeAllObjects]; [gHeld removeAllObjects]; [gNoLength removeAllObjects];
        gInFlight = gPeak = 0;
    }
    ServeGlobal(@[]);
    ServeGlobalBadges(@[]);
    Serve(kGQL, UserBadgesJSON(@[])); // any channel without its own entry
}

#pragma mark - Tests

static void TestCatalog(void) {
    NSMutableDictionary *alias = Entry(@"A", @"MyAlias"), *zw = Entry(@"Z", @"Overlay"), *recommended = Entry(@"R", @"NotOverlay");
    alias[@"data"][@"name"] = @"Original";
    zw[@"flags"] = @1;
    recommended[@"data"][@"flags"] = @256;
    NSMutableDictionary *banned = Entry(@"B", @"Banned"), *unlisted = Entry(@"U", @"Unlisted"), *evil = Entry(@"E", @"Evil");
    banned[@"data"][@"flags"] = @(1 << 24);
    unlisted[@"data"][@"listed"] = @NO;
    evil[@"data"][@"host"] = @{@"url": @"//evil.example/x", @"files": evil[@"data"][@"host"][@"files"]};
    ServeGlobal(@[Entry(@"G", @"Shared"), Entry(@"G2", @"OnlyGlobal"), Entry(@"A", @"Original")]);
    ServeUser(@"1", @[alias, zw, recommended, banned, unlisted, evil, Entry(@"C", @"Shared"),
                      @"junk", NSNull.null, @{@"id": @5, @"name": NSNull.null}, @{@"id": @"x", @"name": @"x", @"data": @[]}]);
    TWEmotes *emotes = Make();
    __block int changes = 0;
    emotes.onCatalogChanged = ^{ changes++; CHECK(NSThread.isMainThread); };
    [emotes setChannelID:@"1"];
    CHECK(changes == 0);
    CHECK(WaitFor(3, ^BOOL { return changes == 2; }));
    CHECK([[emotes emoteForToken:@"MyAlias"].name isEqual:@"MyAlias"]);
    CHECK([[emotes emoteForToken:@"MyAlias"].key isEqual:[emotes emoteForToken:@"Original"].key]);
    CHECK(![emotes emoteForToken:@"myalias"] && ![emotes emoteForToken:@"MyAlias "] && ![emotes emoteForToken:@""]);
    CHECK([emotes emoteForToken:@"Overlay"].zeroWidth);
    CHECK(![emotes emoteForToken:@"NotOverlay"].zeroWidth);
    CHECK(![emotes emoteForToken:@"Banned"] && ![emotes emoteForToken:@"Unlisted"] && ![emotes emoteForToken:@"Evil"]);
    CHECK([[emotes emoteForToken:@"Shared"].key isEqual:@"7tv:C"]);
    [emotes setChannelID:nil];
    CHECK([[emotes emoteForToken:@"Shared"].key isEqual:@"7tv:G"] && ![emotes emoteForToken:@"MyAlias"]);
    CHECK(WaitFor(3, ^BOOL { return changes == 3; }));
    [emotes setChannelID:@"../../x"]; // rejected, not requested
    Settle();
    CHECK(changes == 3 && Hits(kGlobal) == 1);
    CHECK(Hits(kGlobalBadges) == 1 && Hits(UserBadges(@"1")) == 1 && gHits.count == 4);
}

static void TestWebPAndDedup(void) {
    ServeGlobal(@[Entry(@"W", @"One"), Entry(@"W", @"Two")]);
    uint32_t colors[] = {0xffff0000, 0xff00ff00, 0x800000ff};
    int ms[] = {50, 200, 5}; // 5ms is played as 100ms
    Serve(File(@"W"), MakeWebP(64, 48, colors, ms, 3));
    TWEmotes *emotes = Make();
    CHECK(WaitFor(3, ^BOOL { return [emotes emoteForToken:@"One"] != nil; }));
    CHECK(Hits(File(@"W")) == 0); // lazy
    NSMutableArray *ready = [NSMutableArray array];
    emotes.onImageReady = ^(NSString *key) { [ready addObject:key]; CHECK(NSThread.isMainThread); };
    for (int i = 0; i < 50; i++) CHECK(![emotes imageForEmote:[emotes emoteForToken:i % 2 ? @"One" : @"Two"]]);
    CHECK(WaitFor(3, ^BOOL { return ready.count > 0; }));
    Settle();
    CHECK([ready isEqual:@[@"7tv:W"]] && Hits(File(@"W")) == 1);
    TWEmoteImage *image = [emotes imageForEmote:[emotes emoteForToken:@"Two"]];
    CHECK(image.animated && NSEqualSizes(image.size, NSMakeSize(64, 48)));
    CHECK(Pixel([image frameAtTime:0]) == 0xffff0000);
    CHECK(Pixel([image frameAtTime:0.049]) == 0xffff0000);
    CHECK(Pixel([image frameAtTime:0.051]) == 0xff00ff00);
    CHECK(Pixel([image frameAtTime:0.251]) == 0x80000080); // premultiplied half-transparent blue
    CHECK(Pixel([image frameAtTime:0.34]) == 0x80000080);
    CHECK([image frameAtTime:0.36] == [image frameAtTime:0.01]); // loops, same object
    CHECK([image frameAtTime:-0.35 * 1000 + 0.06] == [image frameAtTime:0.06]);
    CHECK([image frameAtTime:NAN] && [image frameAtTime:INFINITY] && [image frameAtTime:1e9]);
}

static void TestTwitch(void) {
    Serve(Twitch(@"emotesv2_ab"), MakeImageIO(CFSTR("com.compuserve.gif"), 56, 56, @[NSColor.redColor, NSColor.blueColor], @[@0.1, @0.3]));
    Serve(Twitch(@"25"), MakeImageIO(CFSTR("public.png"), 50, 56, @[[NSColor colorWithSRGBRed:0 green:1 blue:0 alpha:1]], nil));
    TWEmotes *emotes = Make();
    TWEmote *animated = [emotes twitchEmoteWithID:@"emotesv2_ab" name:@"abHi"];
    CHECK([animated.name isEqual:@"abHi"] && [animated.key isEqual:@"twitch:emotesv2_ab"] && !animated.zeroWidth);
    TWEmoteImage *gif = Load(emotes, animated);
    CHECK(gif.animated && NSEqualSizes(gif.size, NSMakeSize(56, 56)));
    CHECK([gif frameAtTime:0.05] != [gif frameAtTime:0.15] && [gif frameAtTime:0.15] == [gif frameAtTime:0.39]);
    CHECK([gif frameAtTime:0.45] == [gif frameAtTime:0.05]);
    CHECK((Pixel([gif frameAtTime:0]) & 0xff0000) > (Pixel([gif frameAtTime:0]) & 0xff) << 16);
    TWEmoteImage *png = Load(emotes, [emotes twitchEmoteWithID:@"25" name:@"Kappa"]);
    CHECK(png && !png.animated && png.size.width == 50 && Pixel([png frameAtTime:3]) == 0xff00ff00);
    CHECK(![emotes imageForEmote:[emotes twitchEmoteWithID:@"../x?y" name:@"bad"]]);
    Settle();
    CHECK(gHits.count == 4); // two images and both global catalogs
}

static void TestChannelSwitch(void) {
    ServeUser(@"1", @[Entry(@"A", @"FromOne")]);
    ServeUser(@"2", @[Entry(@"B", @"FromTwo")]);
    Serve(File(@"A"), Still(64, 64, 0xffffffff));
    TWEmotes *emotes = Make();
    NSMutableArray *ready = [NSMutableArray array];
    emotes.onImageReady = ^(NSString *key) { [ready addObject:key]; };
    // Catalog of channel 1 arrives after switching to 2.
    Hold(User(@"1"));
    [emotes setChannelID:@"1"];
    CHECK(WaitFor(3, ^BOOL { return Hits(User(@"1")) == 1; }));
    [emotes setChannelID:@"2"];
    Release(User(@"1"));
    CHECK(WaitFor(3, ^BOOL { return [emotes emoteForToken:@"FromTwo"] != nil; }));
    Settle();
    CHECK(![emotes emoteForToken:@"FromOne"]);
    // Image load outstanding across a switch.
    [emotes setChannelID:@"1"];
    CHECK(WaitFor(3, ^BOOL { return [emotes emoteForToken:@"FromOne"] != nil; }));
    Hold(File(@"A"));
    TWEmote *old = [emotes emoteForToken:@"FromOne"];
    [emotes imageForEmote:old];
    CHECK(WaitFor(3, ^BOOL { return Hits(File(@"A")) == 1; }));
    [emotes setChannelID:@"2"];
    Release(File(@"A"));
    Settle();
    CHECK(ready.count == 0 && gInFlight == 0);
    CHECK(Load(emotes, old) && ready.count == 1); // an explicit new request still works
}

static void TestConcurrency(void) {
    TWEmotes *emotes = Make();
    NSData *body = Still(8, 8, 0xff123456);
    __block int ready = 0;
    emotes.onImageReady = ^(NSString *key) { (void)key; ready++; };
    for (int i = 0; i < 400; i++) {
        NSString *emoteID = @(i).stringValue;
        Serve(Twitch(emoteID), body);
        Hold(Twitch(emoteID));
        [emotes imageForEmote:[emotes twitchEmoteWithID:emoteID name:@"x"]];
    }
    Settle();
    CHECK(gPeak <= 8 && gInFlight == 6); // six images, plus both global catalogs at startup
    @synchronized (gHits) { [gHeld removeAllObjects]; }
    CHECK(WaitFor(5, ^BOOL { return ready == 256; }));
    Settle();
    CHECK(ready == 256 && gPeak <= 8);
    CHECK([emotes imageForEmote:[emotes twitchEmoteWithID:@"399" name:@"x"]]); // newest kept
    CHECK(Hits(Twitch(@"100")) == 0);                                          // oldest waiting dropped
}

static void TestLimits(void) {
    TWEmotes *emotes = Make();
    NSMutableData *huge = [NSMutableData dataWithLength:9 << 20];
    Serve(Twitch(@"declared"), huge);
    Serve(Twitch(@"streamed"), huge);
    [gNoLength addObject:Twitch(@"streamed")];
    Serve(Twitch(@"garbage"), [@"<html>nope</html>" dataUsingEncoding:NSUTF8StringEncoding]);
    Serve(Twitch(@"canvas"), Still(4000, 40, 0xffffffff));
    Serve(Twitch(@"pngcanvas"), MakeImageIO(CFSTR("public.png"), 40, 4000, @[NSColor.redColor], nil));
    NSData *good = Still(64, 64, 0xffffffff);
    Serve(Twitch(@"truncated"), [good subdataWithRange:NSMakeRange(0, good.length / 2)]);
    NSArray *bad = @[@"declared", @"streamed", @"garbage", @"canvas", @"pngcanvas", @"truncated", @"missing"];
    for (NSString *emoteID in bad) [emotes imageForEmote:[emotes twitchEmoteWithID:emoteID name:@"x"]];
    WaitFor(3, ^BOOL { for (NSString *emoteID in bad) if (!Hits(Twitch(emoteID))) return NO; return YES; });
    Settle();
    for (NSString *emoteID in bad) {
        CHECK(![emotes imageForEmote:[emotes twitchEmoteWithID:emoteID name:@"x"]]);
    }
    Settle();
    for (NSString *emoteID in bad) CHECK(Hits(Twitch(emoteID)) == 1); // not hammered
    // 40 frames of 512x512 is 40MB raw: thinned to fit, duration intact.
    uint32_t colors[40]; int ms[40];
    for (int i = 0; i < 40; i++) { colors[i] = 0xff000000 | (uint32_t)i * 5; ms[i] = 100; }
    Serve(Twitch(@"long"), MakeWebP(512, 512, colors, ms, 40));
    TWEmoteImage *image = Load(emotes, [emotes twitchEmoteWithID:@"long" name:@"x"]);
    CHECK(image.animated && emotes.cacheBytes > 0 && emotes.cacheBytes <= 12 << 20);
    CHECK([image frameAtTime:3.95] != [image frameAtTime:0] && [image frameAtTime:4.01] == [image frameAtTime:0]);
    CHECK((Pixel([image frameAtTime:2.05]) & 0xff) == 100);
}

static void TestCacheEviction(void) {
    TWEmotes *emotes = Make();
    emotes.cacheLimit = 5 * 64 * 64 * 4;
    TWEmote *all[8];
    for (int i = 0; i < 8; i++) {
        NSString *emoteID = @(i).stringValue;
        Serve(Twitch(emoteID), Still(64, 64, 0xff000000 | (uint32_t)i));
        all[i] = [emotes twitchEmoteWithID:emoteID name:@"x"];
        CHECK(Load(emotes, all[i]));
        CHECK([emotes imageForEmote:all[0]]); // keep the first one hot
        CHECK(emotes.cacheBytes <= emotes.cacheLimit);
    }
    CHECK(emotes.cacheBytes == emotes.cacheLimit && Hits(Twitch(@"0")) == 1);
    CHECK(![emotes imageForEmote:all[1]]);
    CHECK(Load(emotes, all[1]) && Hits(Twitch(@"1")) == 2);
}

static void TestRetryAndLifetime(void) {
    Serve(kGlobal, @503);
    Serve(User(@"1"), @503);
    Serve(Twitch(@"9"), @500);
    TWEmotes *emotes = Make();
    emotes.catalogRetryDelay = 0.6;
    [emotes setChannelID:@"1"];
    [emotes imageForEmote:[emotes twitchEmoteWithID:@"9" name:@"x"]];
    WaitFor(3, ^BOOL { return Hits(kGlobal) == 3 && Hits(User(@"1")) == 3 && Hits(Twitch(@"9")) == 3; });
    Settle();
    CHECK(Hits(kGlobal) == 3 && Hits(User(@"1")) == 3 && Hits(Twitch(@"9")) == 3); // bounded
    ServeGlobal(@[Entry(@"G", @"Hi")]);
    ServeUser(@"1", @[Entry(@"C", @"There")]);
    // Both 7TV catalogs must recover even if the user never switches rooms.
    CHECK(WaitFor(3, ^BOOL { return [emotes emoteForToken:@"Hi"] && [emotes emoteForToken:@"There"]; }));

    __weak TWEmotes *weak;
    @autoreleasepool {
        TWEmotes *doomed = Make();
        weak = doomed;
        doomed.onImageReady = ^(NSString *key) { (void)key; CHECK(NO); };
        Serve(Twitch(@"5"), Still(8, 8, 0xffffffff));
        Hold(Twitch(@"5"));
        [doomed imageForEmote:[doomed twitchEmoteWithID:@"5" name:@"x"]];
        WaitFor(3, ^BOOL { return Hits(Twitch(@"5")) == 1; });
    }
    CHECK(WaitFor(3, ^BOOL { return weak == nil; })); // outstanding work doesn't keep it alive
    Release(Twitch(@"5"));
    Settle();
    CHECK(gInFlight == 0);
}

static void TestGlobalBadges(void) {
    NSMutableDictionary *untitled = Badge(@"turbo", @"1", @"", @"turbo"), *nullTitle = Badge(@"partner", @"1", @"", @"partner");
    nullTitle[@"title"] = NSNull.null;
    NSMutableDictionary *only4x = Badge(@"no_audio", @"1", @"Watching without audio", @"mute");
    only4x[@"image2x"] = NSNull.null;
    NSMutableDictionary *only1x = Badge(@"no_video", @"1", @"Listening only", @"listen");
    only1x[@"image2x"] = @""; only1x[@"image4x"] = @7;
    ServeGlobalBadges(@[Badge(@"premium", @"1", @"Prime Gaming", @"prime"), Badge(@"H1Z1_1", @"1", @"H1Z1", @"h1"),
        Badge(@"crimson-desert---crest", @"1", @"Crest", @"crest"), Badge(@"predictions", @"blue-1", @"Blue", @"blue"),
        untitled, nullTitle, only4x, only1x, Badge(@"bad set", @"1", @"x", @"x"), Badge(@"a/b", @"1", @"x", @"x"),
        Badge(@"empty", @"", @"x", @"x"), @"junk", NSNull.null, @{@"setID": @5}, @{@"version": @"1"}]);
    Serve(BadgeFile(@"prime", 2), MakeImageIO(CFSTR("public.png"), 36, 36, @[[NSColor colorWithSRGBRed:0 green:0 blue:1 alpha:1]], nil));
    TWEmotes *emotes = Make();
    __block int changes = 0;
    emotes.onCatalogChanged = ^{ changes++; CHECK(NSThread.isMainThread); };
    CHECK(![emotes badgeForToken:@"premium/1"]);
    CHECK(WaitFor(3, ^BOOL { return changes == 1; }));
    TWEmote *prime = [emotes badgeForToken:@"premium/1"];
    CHECK([prime.name isEqual:@"Prime Gaming"] && prime.aspectRatio == 1 && !prime.zeroWidth);
    CHECK([prime.key isEqual:[@"badge:" stringByAppendingString:BadgeFile(@"prime", 2)]]);
    for (NSString *token in @[@"H1Z1_1/1", @"crimson-desert---crest/1", @"predictions/blue-1"]) CHECK([emotes badgeForToken:token]);
    CHECK([[emotes badgeForToken:@"turbo/1"].name isEqual:@"turbo"] && [[emotes badgeForToken:@"partner/1"].name isEqual:@"partner"]);
    CHECK([[emotes badgeForToken:@"no_audio/1"].key hasSuffix:@"/mute/3"] && [[emotes badgeForToken:@"no_video/1"].key hasSuffix:@"/listen/1"]);
    for (NSString *token in @[@"", @"/", @"premium", @"premium/", @"/1", @"premium/2", @"Premium/1", @"premium/1/1", @"premium/1 ",
                              @"bad set/1", @"a/b/1", @"empty/"]) CHECK(![emotes badgeForToken:token]);
    CHECK(![emotes emoteForToken:@"premium/1"]); // not something to type in chat
    TWEmoteImage *image = Load(emotes, prime);
    CHECK(NSEqualSizes(image.size, NSMakeSize(36, 36)) && Pixel([image frameAtTime:0]) == 0xff0000ff);
    CHECK(Hits(kGlobalBadges) == 1 && Hits(@"bad GraphQL request") == 0);
}

static void TestChannelBadges(void) {
    ServeGlobalBadges(@[Badge(@"subscriber", @"0", @"Subscriber", @"plain"), Badge(@"bits", @"100", @"cheer 100", @"bits"),
                        Badge(@"moderator", @"1", @"Moderator", @"mod")]);
    ServeUserBadges(@"1", @[Badge(@"subscriber", @"0", @"Subscriber", @"one"), Badge(@"subscriber", @"3012", @"1-Year Subscriber", @"year"),
                            Badge(@"bits", @"100", @"cheer 100", @"mybits")]);
    ServeUserBadges(@"2", @[Badge(@"subscriber", @"0", @"Subscriber", @"two"), Badge(@"same", @"1", @"Shared picture", @"one")]);
    Serve(UserBadges(@"4"), JSON(@{@"data": @{@"user": NSNull.null}}));
    Serve(BadgeFile(@"one", 2), Still(36, 36, 0xffff0000));
    Serve(BadgeFile(@"two", 2), Still(36, 36, 0xff00ff00));
    TWEmotes *emotes = Make();
    __block int changes = 0;
    emotes.onCatalogChanged = ^{ changes++; };
    [emotes setChannelID:@"1"];
    CHECK(WaitFor(3, ^BOOL { return changes == 2; }));
    CHECK([[emotes badgeForToken:@"subscriber/3012"].name isEqual:@"1-Year Subscriber"]);
    CHECK([[emotes badgeForToken:@"bits/100"].key hasSuffix:@"/mybits/2"] && [[emotes badgeForToken:@"moderator/1"].key hasSuffix:@"/mod/2"]);
    TWEmote *first = [emotes badgeForToken:@"subscriber/0"];
    CHECK([first.key hasSuffix:@"/one/2"] && Pixel([Load(emotes, first) frameAtTime:0]) == 0xffff0000);

    // The same token is another picture in the next channel, while an equal URL is not downloaded twice.
    [emotes setChannelID:@"2"];
    CHECK([[emotes badgeForToken:@"subscriber/0"].key hasSuffix:@"/plain/2"] && ![emotes badgeForToken:@"subscriber/3012"]);
    CHECK(WaitFor(3, ^BOOL { return [emotes badgeForToken:@"same/1"] != nil; }));
    CHECK(changes == 4); // dropped, then loaded
    TWEmote *second = [emotes badgeForToken:@"subscriber/0"];
    CHECK(![second.key isEqual:first.key] && ![emotes imageForEmote:second]);
    CHECK(Pixel([Load(emotes, second) frameAtTime:0]) == 0xff00ff00);
    TWEmote *same = [emotes badgeForToken:@"same/1"];
    CHECK([emotes imageForEmote:same] && [emotes imageForEmote:same] == [emotes imageForEmote:first] && Hits(BadgeFile(@"one", 2)) == 1);

    // Neither a channel without its own badges nor an unknown user is an error.
    for (NSString *channel in @[@"3", @"4"]) {
        [emotes setChannelID:channel];
        CHECK(WaitFor(3, ^BOOL { return Hits(UserBadges(channel)) == 1; }));
        Settle();
        CHECK([[emotes badgeForToken:@"subscriber/0"].key hasSuffix:@"/plain/2"]);
        [emotes setChannelID:channel];
        Settle();
        CHECK(Hits(UserBadges(channel)) == 1); // loaded, not failed
    }

    // An answer for a channel that was left is ignored.
    Hold(UserBadges(@"1"));
    [emotes setChannelID:@"1"];
    CHECK(WaitFor(3, ^BOOL { return Hits(UserBadges(@"1")) == 2; }));
    [emotes setChannelID:nil];
    Settle(); // past the notification for leaving, if any
    int settled = changes;
    Release(UserBadges(@"1"));
    CHECK(WaitFor(3, ^BOOL { return InFlight() == 0; }));
    Settle();
    CHECK(changes == settled && Hits(UserBadges(@"1")) == 2); // neither announced nor retried
    CHECK([[emotes badgeForToken:@"subscriber/0"].key hasSuffix:@"/plain/2"] && Hits(kGlobalBadges) == 1);
}

static void TestBadgeRetry(void) {
    NSArray *errors = @[@{@"message": @"service timeout"}];
    Serve(kGlobalBadges, JSON(@{@"errors": errors, @"data": @{@"badges": NSNull.null}})); // all with HTTP 200
    Serve(UserBadges(@"1"), JSON(@{@"errors": errors, @"data": @{@"user": @{@"broadcastBadges": NSNull.null}}}));
    Serve(UserBadges(@"2"), JSON(@{@"errors": errors, @"data": @{@"user": NSNull.null}}));
    TWEmotes *emotes = Make();
    emotes.catalogRetryDelay = 0.6;
    [emotes setChannelID:@"1"];
    WaitFor(3, ^BOOL { return Hits(kGlobalBadges) == 3 && Hits(UserBadges(@"1")) == 3; });
    Settle();
    CHECK(Hits(kGlobalBadges) == 3 && Hits(UserBadges(@"1")) == 3); // bounded
    CHECK(Hits(kGlobal) == 1);                                      // 7TV is independent
    ServeGlobalBadges(@[Badge(@"premium", @"1", @"Prime Gaming", @"prime")]);
    ServeUserBadges(@"1", @[Badge(@"subscriber", @"0", @"Subscriber", @"one")]);
    CHECK(WaitFor(3, ^BOOL { return [emotes badgeForToken:@"premium/1"] && [emotes badgeForToken:@"subscriber/0"]; }));
    // A quick retry recovers too, also when the error hides the whole user.
    emotes.retryDelay = 0.1;
    [emotes setChannelID:@"2"];
    CHECK(WaitFor(3, ^BOOL { return Hits(UserBadges(@"2")) == 1; }));
    ServeUserBadges(@"2", @[Badge(@"subscriber", @"0", @"Subscriber", @"two")]);
    CHECK(WaitFor(3, ^BOOL { return [[emotes badgeForToken:@"subscriber/0"].key hasSuffix:@"/two/2"]; }));

    // Errors next to usable badges: both sets are kept, without a retry.
    Serve(kGlobalBadges, JSON(@{@"errors": errors, @"data": @{@"badges": @[Badge(@"vip", @"1", @"VIP", @"vip")]}}));
    Serve(UserBadges(@"3"), JSON(@{@"errors": errors, @"data": @{@"user": @{@"broadcastBadges":
        @[Badge(@"subscriber", @"0", @"Subscriber", @"three")]}}}));
    NSInteger before = Hits(kGlobalBadges);
    TWEmotes *partial = Make();
    [partial setChannelID:@"3"];
    CHECK(WaitFor(3, ^BOOL { return [partial badgeForToken:@"vip/1"] && [partial badgeForToken:@"subscriber/0"]; }));
    Settle();
    CHECK(Hits(kGlobalBadges) == before + 1 && Hits(UserBadges(@"3")) == 1);
}

static void TestBadgeHosts(void) {
    NSMutableArray *badges = [NSMutableArray array];
    NSArray *bad = @[@"http://static-cdn.jtvnw.net/x", @"https://evil.example/x", @"https://eviljtvnw.net/x", @"https://jtvnw.net.evil.example/x",
                     @"https://static-cdn.jtvnw.net@evil.example/x", @"file:///etc/passwd", @"//static-cdn.jtvnw.net/x", @"", @"https://"];
    for (NSString *url in bad) {
        NSMutableDictionary *badge = Badge(@"bad", @(badges.count).stringValue, @"x", @"x");
        badge[@"image1x"] = badge[@"image2x"] = badge[@"image4x"] = url;
        [badges addObject:badge];
    }
    NSMutableDictionary *mixed = Badge(@"mixed", @"1", @"x", @"safe"), *cdn = Badge(@"cdn", @"1", @"x", @"x");
    mixed[@"image2x"] = @"https://evil.example/x"; // skipped in favour of the next size
    cdn[@"image2x"] = @"https://assets.twitchcdn.net/x";
    ServeGlobalBadges([badges arrayByAddingObjectsFromArray:@[mixed, cdn]]);
    TWEmotes *emotes = Make();
    CHECK(WaitFor(3, ^BOOL { return [emotes badgeForToken:@"cdn/1"] != nil; }));
    CHECK([[emotes badgeForToken:@"mixed/1"].key isEqual:[@"badge:" stringByAppendingString:BadgeFile(@"safe", 3)]]);
    for (NSUInteger i = 0; i < bad.count; i++) CHECK(![emotes badgeForToken:[@"bad/" stringByAppendingString:@(i).stringValue]]);
}

#pragma mark - Live

static int Live(NSString *channel, NSString *sheet) {
    TWEmotes *emotes = [TWEmotes new];
    emotes.cacheLimit = 256 << 20; // the sample is held all at once; long animations can exceed the default
    __block int changes = 0;
    emotes.onCatalogChanged = ^{ changes++; };
    [emotes setChannelID:channel];
    NSDictionary<NSString *, TWEmote *> *(^entries)(NSString *) = ^(NSString *catalog) {
        return [emotes valueForKeyPath:[catalog stringByAppendingString:@".entries"]];
    };
    CHECK(WaitFor(30, ^BOOL {
        return entries(@"_global") && entries(@"_channel") && entries(@"_globalBadges") && entries(@"_channelBadges");
    }));
    NSDictionary *global = entries(@"_global"), *own = entries(@"_channel");
    NSDictionary<NSString *, TWEmote *> *globalBadges = entries(@"_globalBadges"), *ownBadges = entries(@"_channelBadges");
    CHECK(changes == !!global.count + !!own.count + !!globalBadges.count + !!ownBadges.count);
    printf("7TV: %lu global, %lu channel emotes\n", (unsigned long)global.count, (unsigned long)own.count);
    CHECK(global.count && own.count && [emotes emoteForToken:@"SnowTime"].zeroWidth);

    NSMutableArray<TWEmote *> *wanted = [NSMutableArray array];
    for (NSString *token in @[@"SnowTime", @"PETPET", @"7Cinema", @"RareParrot", @"EZ", @"FeelsOkayMan"])
        if ([emotes emoteForToken:token]) [wanted addObject:[emotes emoteForToken:token]];
    [wanted addObject:[emotes twitchEmoteWithID:@"25" name:@"Kappa"]];
    [wanted addObject:[emotes twitchEmoteWithID:@"emotesv2_dcd06b30a5c24f6eb871e8f5edbd44f7" name:@"DinoDance"]];
    NSArray *names = [own.allKeys sortedArrayUsingSelector:@selector(compare:)];
    for (NSUInteger i = 0; i < MIN(names.count, 52u); i++) [wanted addObject:own[names[i * names.count / MIN(names.count, 52u)]]];

    NSDate *start = NSDate.date;
    BOOL (^allLoaded)(void) = ^BOOL {
        BOOL all = YES;
        for (TWEmote *emote in wanted) if (![emotes imageForEmote:emote]) all = NO;
        return all;
    };
    CHECK(WaitFor(60, allLoaded));
    int animated = 0;
    for (TWEmote *emote in wanted) {
        TWEmoteImage *image = [emotes imageForEmote:emote];
        animated += image.animated;
        if (!image) printf("  MISSING %s\n", emote.name.UTF8String);
        else if ([wanted indexOfObject:emote] < 8)
            printf("  %-14s %3.0fx%-3.0f frames=%lu %s\n", emote.name.UTF8String, image.size.width, image.size.height,
                   (unsigned long)[[image valueForKey:@"_frames"] count], emote.zeroWidth ? "zero-width" : "");
    }
    printf("%lu images (%d animated) in %.2fs, %.1f MB decoded\n", (unsigned long)wanted.count, animated,
           -start.timeIntervalSinceNow, emotes.cacheBytes / 1048576.0);
    CHECK(animated > 0 && [emotes imageForEmote:wanted[wanted.count > 7 ? 7 : 0]].animated);

    printf("Twitch: %lu global, %lu channel badges\n", (unsigned long)globalBadges.count, (unsigned long)ownBadges.count);
    CHECK(globalBadges.count && ownBadges.count);
    NSMutableArray<NSString *> *tokens = [NSMutableArray arrayWithObjects:@"moderator/1", @"vip/1", @"premium/1", @"turbo/1",
        @"partner/1", @"no_audio/1", @"sub-gifter/50", @"touch-grass/1", nil];
    for (NSString *token in tokens) CHECK(globalBadges[token]);
    [tokens addObjectsFromArray:[ownBadges.allKeys sortedArrayUsingSelector:@selector(compare:)]];
    CHECK(WaitFor(60, ^BOOL {
        BOOL all = YES;
        for (NSString *token in tokens) {
            TWEmote *badge = [emotes badgeForToken:token];
            if (badge && ![emotes imageForEmote:badge]) all = NO;
        }
        return all;
    }));
    NSUInteger decoded = 0;
    for (NSString *token in tokens) {
        TWEmote *badge = [emotes badgeForToken:token];
        TWEmoteImage *image = badge ? [emotes imageForEmote:badge] : nil;
        CHECK(!ownBadges[token] || badge == ownBadges[token]);
        CHECK(NSEqualSizes(image.size, NSMakeSize(36, 36)));
        decoded += image != nil;
        printf("  %-20s %3.0fx%-3.0f %s\n", token.UTF8String, image.size.width, image.size.height, badge.name.UTF8String);
    }
    printf("%lu of %lu badge images decoded\n%d checks, %d failures\n", (unsigned long)decoded, (unsigned long)tokens.count, gChecks, gFailures);

    if (sheet) { // each emote at t=0 above the same emote at t=0.4s
        const int columns = 12, cell = 90;
        int rows = (int)(wanted.count + columns - 1) / columns;
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:columns * cell pixelsHigh:rows * 130
            bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
        NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
        [[NSColor colorWithWhite:0.1 alpha:1] setFill];
        NSRectFill(NSMakeRect(0, 0, columns * cell, rows * 130));
        for (NSUInteger i = 0; i < wanted.count; i++) {
            TWEmoteImage *image = [emotes imageForEmote:wanted[i]];
            if (!image) continue;
            double scale = MIN(52 / image.size.height, (cell - 4) / image.size.width);
            for (int f = 0; f < 2; f++)
                [[image frameAtTime:f * 0.4] drawInRect:NSMakeRect((i % columns) * cell, (rows - 1 - i / columns) * 130 + (1 - f) * 60,
                                                                   image.size.width * scale, image.size.height * scale)];
        }
        [NSGraphicsContext.currentContext flushGraphics];
        [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:sheet atomically:YES];
    }
    return gFailures != 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc >= 3 && !strcmp(argv[1], "--live")) return Live(@(argv[2]), argc > 3 ? @(argv[3]) : nil);
        gBodies = [NSMutableDictionary dictionary];
        gHits = [NSMutableDictionary dictionary];
        gHeld = [NSMutableSet set];
        gNoLength = [NSMutableSet set];
        struct { const char *name; void (*run)(void); } tests[] = {
            {"catalog", TestCatalog}, {"webp + dedup", TestWebPAndDedup}, {"twitch gif/png", TestTwitch},
            {"channel switch", TestChannelSwitch}, {"concurrency", TestConcurrency}, {"limits", TestLimits},
            {"cache eviction", TestCacheEviction}, {"retry + lifetime", TestRetryAndLifetime},
            {"global badges", TestGlobalBadges}, {"channel badges", TestChannelBadges},
            {"badge retry", TestBadgeRetry}, {"badge hosts", TestBadgeHosts},
        };
        for (size_t i = 0; i < sizeof tests / sizeof *tests; i++) {
            Reset();
            int before = gFailures;
            @autoreleasepool { tests[i].run(); }
            printf("%s %s\n", gFailures == before ? "ok  " : "FAIL", tests[i].name);
        }
        printf("%d checks, %d failures\n", gChecks, gFailures);
        return gFailures != 0;
    }
}
