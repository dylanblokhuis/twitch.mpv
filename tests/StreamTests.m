// Offline: clang -fobjc-arc -fblocks -mmacosx-version-min=14.0 -Isrc src/TWStream.m tests/StreamTests.m
//          -framework Foundation -o /tmp/StreamTests && /tmp/StreamTests
// Live:    /tmp/StreamTests --live <channel>   (never prints URLs or tokens)
#import "TWStream.h"

@interface TWStreamResolver (Testing)
- (instancetype)initWithConfiguration:(NSURLSessionConfiguration *)configuration;
@end

static int failures, checks;
#define CHECK(condition) do { checks++; if (!(condition)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

static BOOL Wait(NSTimeInterval seconds, BOOL (^done)(void)) {
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (!done() && end.timeIntervalSinceNow > 0)
        [NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
    return done();
}

#pragma mark - Stub transport

/// Each reply is @[status, body] or an NSError, used in order. Requests are recorded.
static NSMutableArray *replies;
static NSMutableArray<NSURLRequest *> *requests;

@interface StubProtocol : NSURLProtocol
@end
@implementation StubProtocol
+ (BOOL)canInitWithRequest:(NSURLRequest *)request { return YES; }
+ (NSURLRequest *)canonicalRequestForRequest:(NSURLRequest *)request { return request; }
- (void)stopLoading {}
- (void)startLoading {
    id reply;
    @synchronized (StubProtocol.class) {
        [requests addObject:self.request];
        reply = replies.firstObject;
        if (reply) [replies removeObjectAtIndex:0];
    }
    if (!reply) return; // Hangs until cancelled.
    if ([reply isKindOfClass:NSError.class]) return [self.client URLProtocol:self didFailWithError:reply];
    NSHTTPURLResponse *response = [[NSHTTPURLResponse alloc] initWithURL:self.request.URL
        statusCode:[reply[0] integerValue] HTTPVersion:@"HTTP/1.1" headerFields:nil];
    [self.client URLProtocol:self didReceiveResponse:response cacheStoragePolicy:NSURLCacheStorageNotAllowed];
    [self.client URLProtocol:self didLoadData:[reply[1] dataUsingEncoding:NSUTF8StringEncoding]];
    [self.client URLProtocolDidFinishLoading:self];
}
@end

static TWStreamResolver *Resolver(NSArray *stubs) {
    @synchronized (StubProtocol.class) {
        replies = [stubs mutableCopy];
        requests = [NSMutableArray array];
    }
    NSURLSessionConfiguration *configuration = NSURLSessionConfiguration.ephemeralSessionConfiguration;
    configuration.protocolClasses = @[StubProtocol.class];
    return [[TWStreamResolver alloc] initWithConfiguration:configuration];
}

static TWStream *Resolve(NSArray *stubs, NSError **error) {
    TWStreamResolver *resolver = Resolver(stubs);
    __block TWStream *result;
    __block NSError *failure;
    __block int calls = 0;
    [resolver resolveLogin:@"SomeOne" completion:^(TWStream *stream, NSError *e) {
        CHECK(NSThread.isMainThread);
        result = stream; failure = e; calls++;
    }];
    CHECK(calls == 0);
    CHECK(Wait(5, ^{ return (BOOL)(calls > 0); }));
    CHECK(calls == 1 && !result != !failure);
    if (error) *error = failure;
    return result;
}

static void ExpectError(NSArray *stubs, TWStreamErrorCode code) {
    NSError *error;
    Resolve(stubs, &error);
    if (error.code != code) fprintf(stderr, "expected code %ld, got %ld\n", (long)code, (long)error.code);
    CHECK([error.domain isEqual:TWStreamErrorDomain] && error.code == code);
    CHECK(error.localizedDescription.length > 0);
    CHECK(![error.userInfo.description containsString:@"SECRET"] && ![error.userInfo.description containsString:@"://"]);
}

/// Blocks (without running the main queue) until the stub has seen a request, so that a request which
/// starts late cannot consume a reply meant for the next resolver.
static void AwaitRequest(void) {
    for (int i = 0; i < 500; i++) {
        @synchronized (StubProtocol.class) { if (requests.count) return; }
        [NSThread sleepForTimeInterval:0.01];
    }
    CHECK(!"request never started");
}

#pragma mark - Fixtures

static NSString *const kToken =
    @"\"streamPlaybackAccessToken\":{\"value\":\"{\\\"channel_id\\\":42,\\\"x\\\":\\\"SECRET+&=\\\"}\",\"signature\":\"SECRETSIG\"}";

static NSArray *GQL(NSString *user, NSString *token) {
    return @[@200, [NSString stringWithFormat:@"{\"data\":{\"user\":%@,%@}}", user, token]];
}
static NSArray *LiveGQL(void) {
    return GQL(@"{\"id\":\"42\",\"displayName\":\"SomeOne\",\"profileImageURL\":\"https://cdn.example/a.png\","
                "\"broadcastSettings\":{\"title\":\"old\",\"game\":null},"
                "\"stream\":{\"viewersCount\":7,\"title\":\"Hello\",\"game\":{\"displayName\":\"Chess\"}}}", kToken);
}
static NSArray *Playlist(void) {
    NSString *body =
        @"#EXTM3U\r\n#EXT-X-TWITCH-INFO:NODE=\"x\"\r\n"
         "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"audio_only\",NAME=\"audio_only\"\r\n"
         "#EXT-X-STREAM-INF:BANDWIDTH=160000,CODECS=\"mp4a.40.2\",VIDEO=\"audio_only\"\r\nhttps://v.example/audio\r\n"
         "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"480p30\",NAME=\"480p\"\r\n"
         "#EXT-X-STREAM-INF:BANDWIDTH=1400000,RESOLUTION=852x480,CODECS=\"avc1.4D401F,mp4a.40.2\",VIDEO=\"480p30\",FRAME-RATE=30.000\r\nhttps://v.example/480\r\n"
         "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"720p60\",NAME=\"720p60\"\r\n"
         "#EXT-X-STREAM-INF:BANDWIDTH=3400000,RESOLUTION=1280x720,CODECS=\"avc1.4D4020,mp4a.40.2\",VIDEO=\"720p60\",FRAME-RATE=59.940\r\nhttps://v.example/720\r\n"
         "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"bad\",NAME=\"999p\"\r\n"
         "#EXT-X-STREAM-INF:BANDWIDTH=1,VIDEO=\"bad\"\r\nfile:///etc/passwd\r\n"
         "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"chunked\",NAME=\"1080p60 (source)\"\r\n"
         "#EXT-X-STREAM-INF:BANDWIDTH=8300000,RESOLUTION=1920x1080,CODECS=\"avc1.64002A,mp4a.40.2\",VIDEO=\"chunked\",FRAME-RATE=60.000\r\nhttps://v.example/source\r\n";
    return @[@200, body];
}

#pragma mark - Tests

static void TestLogin(void) {
    NSDictionary *valid = @{
        @"monstercat": @"monstercat", @"  Some_One1\n": @"some_one1", @"xqc": @"xqc",
        @"https://www.twitch.tv/Monstercat": @"monstercat", @"http://twitch.tv/a_b/": @"a_b",
        @"twitch.tv/foo?ref=x#y": @"foo", @"m.twitch.tv/foo": @"foo", @"HTTPS://GO.TWITCH.TV/foo": @"foo",
        @"https://player.twitch.tv/?channel=Foo&parent=x": @"foo",
    };
    for (NSString *input in valid) {
        BOOL ok = [TWChannelLogin(input) isEqual:valid[input]];
        if (!ok) fprintf(stderr, "input: %s\n", input.UTF8String);
        CHECK(ok);
    }
    for (NSString *input in @[
        @"", @"  ", @"_foo", @"foo bar", @"foo-bar", @"abcdefghijklmnopqrstuvwxyz", @"directory", @"foo\nbar",
        @"https://twitch.tv", @"https://twitch.tv/", @"https://twitch.tv/directory", @"https://twitch.tv/Videos",
        @"https://twitch.tv/videos/123", @"https://twitch.tv/foo/clip/Bar", @"https://twitch.tv/foo/videos",
        @"https://twitch.tv//foo", @"https://twitch.tv/foo//", @"https://twitch.tv/fo%6f", @"https://twitch.tv/foo%2Fbar",
        @"https://clips.twitch.tv/foo", @"https://twitch.tv.evil.com/foo", @"https://eviltwitch.tv/foo",
        @"https://twitch.tv@evil.com/foo", @"https://evil.com@twitch.tv/foo", @"https://twitch.tv:8443/foo",
        @"https://twitch.com/foo", @"https://evil.com/twitch.tv/foo", @"ftp://twitch.tv/foo", @"javascript:foo",
        @"https://tw\u0456tch.tv/foo", @"https://\uFF54witch.tv/foo", @"\u212Aelvin", @"f\u00F6o",
        @"https://player.twitch.tv/?video=v123", @"https://player.twitch.tv/?channel=a&channel=b",
        @"https://player.twitch.tv/?channel=../x", @"https://twitch.tv\\@evil.com/foo",
    ]) {
        if (TWChannelLogin(input)) fprintf(stderr, "input: %s\n", input.UTF8String);
        CHECK(TWChannelLogin(input) == nil);
    }
}

static void TestSuccess(void) {
    TWStream *stream = Resolve(@[LiveGQL(), Playlist()], NULL);
    CHECK([stream.login isEqual:@"someone"] && [stream.displayName isEqual:@"SomeOne"]);
    CHECK([stream.channelID isEqual:@"42"] && [stream.viewerCount isEqual:@7]);
    CHECK([stream.title isEqual:@"Hello"] && [stream.game isEqual:@"Chess"]);
    CHECK([stream.avatarURL.absoluteString isEqual:@"https://cdn.example/a.png"]);
    NSArray *labels = @[@"1080p60 (Source)", @"720p60", @"480p", @"Audio only"];
    CHECK([[stream.variants valueForKey:@"label"] isEqual:labels]);
    CHECK([[stream.variants valueForKey:@"height"] isEqual:(@[@1080, @720, @480, @0])]);
    CHECK([[stream.variants valueForKey:@"frameRate"] isEqual:(@[@60, @60, @30, @0])]);
    CHECK([[stream.variants valueForKey:@"source"] isEqual:(@[@YES, @NO, @NO, @NO])]);
    CHECK([[stream.variants valueForKey:@"audioOnly"] isEqual:(@[@NO, @NO, @NO, @YES])]);
    CHECK([stream.variants.firstObject.url.path isEqual:@"/source"]);

    CHECK(requests.count == 2);
    NSURL *usher = requests.lastObject.URL;
    CHECK([usher.host isEqual:@"usher.ttvnw.net"] && [usher.path hasSuffix:@"/someone.m3u8"]);
    CHECK([usher.query containsString:@"SECRET%2B%26%3D"]);
}

static void TestMissingMetadata(void) {
    // Metadata fields null or of the wrong type.
    TWStream *stream = Resolve(@[GQL(@"{\"id\":null,\"displayName\":3,\"stream\":{\"viewersCount\":\"x\",\"game\":[]}}", kToken),
                                 Playlist()], NULL);
    CHECK(stream.variants.count == 4 && [stream.displayName isEqual:@"someone"]);
    CHECK([stream.channelID isEqual:@"42"]); // From the token.
    CHECK(!stream.title && !stream.game && !stream.viewerCount && !stream.avatarURL);

    // Full query rejected: falls back to the token-only query.
    NSArray *tokenOnly = @[@200, [NSString stringWithFormat:@"{\"data\":{%@}}", kToken]];
    stream = Resolve(@[@[@200, @"{\"errors\":[{\"message\":\"no field\"}]}"], tokenOnly, Playlist()], NULL);
    CHECK(stream.variants.count == 4 && requests.count == 3);

    // User lookup failed but the token arrived.
    NSString *partial = [NSString stringWithFormat:@"{\"errors\":[{}],\"data\":{\"user\":null,%@}}", kToken];
    CHECK(Resolve(@[@[@200, partial], Playlist()], NULL).variants.count == 4);

    // A bare manifest without names, resolution or frame rate.
    NSString *bare = @"#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1,VIDEO=\"720p60\"\nhttps://v.example/a\n"
                      "#EXT-X-STREAM-INF:BANDWIDTH=2,VIDEO=\"chunked\"\nhttps://v.example/b\n";
    stream = Resolve(@[LiveGQL(), @[@200, bare]], NULL);
    CHECK([[stream.variants valueForKey:@"label"] isEqual:(@[@"Source", @"720p60"])]);
    CHECK(stream.variants.lastObject.height == 720 && stream.variants.lastObject.frameRate == 60);
}

static void TestErrors(void) {
    NSString *forbidden = @"[{\"url\":\"https://x/?token=SECRET\",\"error\":\"SECRET\",\"error_code\":\"%@\"}]";
    NSArray *(^denied)(NSString *) = ^(NSString *code) {
        return @[LiveGQL(), @[@403, [NSString stringWithFormat:forbidden, code]]];
    };
    ExpectError(@[GQL(@"null", @"\"streamPlaybackAccessToken\":null")], TWStreamErrorNotFound);
    ExpectError(@[GQL(@"{\"displayName\":\"SomeOne\",\"stream\":null}", kToken)], TWStreamErrorOffline);
    ExpectError(@[LiveGQL(), @[@404, @"[{\"error\":\"Can not find channel\"}]"]], TWStreamErrorOffline);
    ExpectError(denied(@"unauthorized_entitlements"), TWStreamErrorRestricted);
    ExpectError(denied(@"content_geoblocked"), TWStreamErrorRestricted);
    ExpectError(denied(@"nauth_sig_invalid"), TWStreamErrorService);
    ExpectError(@[LiveGQL(), @[@403, @"<html>SECRET</html>"]], TWStreamErrorRestricted);
    ExpectError(@[LiveGQL(), @[@200, @"<html>"]], TWStreamErrorService);
    ExpectError(@[LiveGQL(), @[@200, @"#EXTM3U\n"]], TWStreamErrorService);
    ExpectError(@[LiveGQL(), @[@500, @""]], TWStreamErrorService);
    ExpectError(@[@[@429, @""]], TWStreamErrorService);
    ExpectError(@[@[@200, @"not json"]], TWStreamErrorService);
    ExpectError(@[@[@200, @"[]"]], TWStreamErrorService);
    ExpectError(@[@[@200, @"{\"errors\":[]}"], @[@200, @"{\"errors\":[]}"]], TWStreamErrorService);
    NSDictionary *leaky = @{NSURLErrorFailingURLErrorKey: [NSURL URLWithString:@"https://x/?token=SECRET"]};
    ExpectError(@[LiveGQL(), [NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorTimedOut userInfo:leaky]],
                TWStreamErrorNetwork);
}

static void TestCancellation(void) {
    __block int stale = 0, fresh = 0;
    void (^staleBlock)(TWStream *, NSError *) = ^(TWStream *s, NSError *e) { stale++; };

    TWStreamResolver *resolver = Resolver(@[]); // Hangs.
    [resolver resolveLogin:@"one" completion:staleBlock];
    CHECK(Wait(5, ^{ @synchronized (StubProtocol.class) { return (BOOL)(requests.count == 1); } }));
    [resolver cancel];
    [resolver cancel];

    // Superseded, including a pending invalid-input callback; the resolver stays usable.
    @synchronized (StubProtocol.class) { replies = [@[LiveGQL(), Playlist()] mutableCopy]; }
    [resolver resolveLogin:@"not valid" completion:staleBlock];
    [resolver resolveLogin:@"two" completion:^(TWStream *s, NSError *e) { fresh += [s.login isEqual:@"two"]; }];
    CHECK(Wait(5, ^{ return (BOOL)(fresh == 1); }));

    // Cancelled after the response was ready but before the main queue delivered it.
    resolver = Resolver(@[@[@500, @""]]);
    [resolver resolveLogin:@"one" completion:staleBlock];
    AwaitRequest();
    [NSThread sleepForTimeInterval:0.1];
    [resolver cancel];

    // Released while pending.
    @autoreleasepool {
        resolver = Resolver(@[]);
        [resolver resolveLogin:@"one" completion:staleBlock];
        AwaitRequest();
        resolver = nil;
    }

    // Restarting from inside a completion.
    __block BOOL nested = NO;
    resolver = Resolver(@[@[@500, @""], LiveGQL(), Playlist()]);
    [resolver resolveLogin:@"one" completion:^(TWStream *s, NSError *e) {
        [resolver resolveLogin:@"two" completion:^(TWStream *s2, NSError *e2) { nested = s2 != nil; }];
    }];
    CHECK(Wait(5, ^{ return nested; }));

    __block NSError *invalid;
    [resolver resolveLogin:@"https://evil.com/x" completion:^(TWStream *s, NSError *e) { invalid = e; }];
    CHECK(!invalid && Wait(5, ^{ return (BOOL)(invalid != nil); }));
    CHECK(invalid.code == TWStreamErrorInvalidChannel);
    CHECK(stale == 0);
}

#pragma mark - Live smoke test

static NSData *Fetch(NSURL *url) {
    __block NSData *body;
    __block BOOL done = NO;
    NSURLSession *session = [NSURLSession sessionWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration];
    [[session dataTaskWithURL:url completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        NSInteger status = [(NSHTTPURLResponse *)response statusCode];
        dispatch_async(dispatch_get_main_queue(), ^{ body = status == 200 ? data : nil; done = YES; });
    }] resume];
    Wait(20, ^{ return done; });
    [session finishTasksAndInvalidate];
    return body;
}

static int Live(NSString *channel) {
    TWStreamResolver *resolver = [TWStreamResolver new];
    __block TWStream *stream;
    __block NSError *failure;
    NSDate *start = NSDate.date;
    [resolver resolveLogin:channel completion:^(TWStream *s, NSError *e) { stream = s; failure = e; }];
    Wait(40, ^{ return (BOOL)(stream || failure); });
    if (!stream) {
        printf("error %ld: %s\n", (long)failure.code, failure.localizedDescription.UTF8String ?: "no callback");
        return 1;
    }
    printf("%s (%s) id=%s viewers=%s game=%s avatar=%s, %.2fs\n  %s\n", stream.displayName.UTF8String,
           stream.login.UTF8String, stream.channelID.UTF8String ?: "-", stream.viewerCount.stringValue.UTF8String ?: "-",
           stream.game.UTF8String ?: "-", stream.avatarURL ? "yes" : "no", -start.timeIntervalSinceNow,
           stream.title.UTF8String ?: "-");
    int bad = 0;
    for (TWVariant *variant in stream.variants) {
        NSData *data = Fetch(variant.url);
        NSString *playlist = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
        NSURL *segment;
        for (NSString *line in [playlist componentsSeparatedByString:@"\n"])
            if (line.length && ![line hasPrefix:@"#"]) segment = [NSURL URLWithString:line relativeToURL:variant.url];
        NSUInteger bytes = segment ? Fetch(segment).length : 0;
        bad += bytes == 0;
        printf("  %-18s height=%-4ld fps=%-2ld source=%d audio=%d  segment=%lu bytes\n", variant.label.UTF8String,
               (long)variant.height, (long)variant.frameRate, variant.source, variant.audioOnly, (unsigned long)bytes);
    }
    return bad != 0;
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        if (argc == 3 && !strcmp(argv[1], "--live")) return Live(@(argv[2]));
        TestLogin();
        TestSuccess();
        TestMissingMetadata();
        TestErrors();
        TestCancellation();
        printf("%d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
}
