// Build:   x86_64-w64-mingw32-gcc -std=gnu17 -Wall -Wextra -D_WIN32_WINNT=0x0A00 -DUNICODE -D_UNICODE -Iwindows
//          -Ivendor/cjson tests/windows/stream.c windows/http.c vendor/cjson/cJSON.c -lwinhttp
//          -o build/win-resolver/stream-tests.exe
// Offline: stream-tests.exe
// Live:    stream-tests.exe --live <channel>   (never prints URLs or tokens)
// Probe:   stream-tests.exe --get <https url>  (prints only status, size and time)
#include "http.h"

static unsigned char *stub_http(const char *url, const char *post_json, const char *headers,
                                size_t max_bytes, size_t *length, int *status);
#define tw_http stub_http
#include "../../windows/stream.c"
#undef tw_http

static int failures, checks;
#define CHECK(condition) do { checks++; if (!(condition)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)
#define COUNT(array) (int)(sizeof(array) / sizeof *(array))

// MARK: Stub transport

/// status 0 fails with last error `error`.
typedef struct { int status; const char *body; DWORD error; } reply;

static bool live_mode;
static const reply *replies;
static int reply_count, request_count;
static char urls[4][8192], posts[4][2048];

static unsigned char *stub_http(const char *url, const char *post_json, const char *headers,
                                size_t max_bytes, size_t *length, int *status) {
    if (live_mode) return tw_http(url, post_json, headers, max_bytes, length, status);
    CHECK(request_count < reply_count);
    CHECK(!post_json == !headers);
    if (headers) CHECK(!strcmp(headers, CLIENT_ID));
    snprintf(urls[request_count], sizeof *urls, "%s", url);
    snprintf(posts[request_count], sizeof *posts, "%s", post_json ? post_json : "");
    reply next = replies[request_count++];
    *length = 0, *status = next.status;
    if (!next.status) { SetLastError(next.error); return NULL; }
    *length = strlen(next.body);
    return (unsigned char *)_strdup(next.body);
}

static tw_stream stream;
static char error[256];

static bool resolve(const reply *list, int count) {
    tw_stream_free(&stream);
    memset(&stream, 0, sizeof stream);
    replies = list, reply_count = count, request_count = 0;
    bool ok = tw_resolve("SomeOne", &stream, error);
    CHECK(request_count == count);
    CHECK(ok == !error[0] && ok == (stream.count > 0));
    CHECK(!strstr(error, "SECRET") && !strstr(error, "://"));
    if (!ok) {
        static const tw_stream zero;
        CHECK(!memcmp(&stream, &zero, sizeof zero));
    }
    return ok;
}
#define RESOLVE(...) resolve((const reply[]){__VA_ARGS__}, COUNT(((const reply[]){__VA_ARGS__})))
#define EXPECT_ERROR(expected, ...) do { \
    CHECK(!RESOLVE(__VA_ARGS__)); \
    if (!strstr(error, expected)) fprintf(stderr, "got: %s\n", error); \
    CHECK(strstr(error, expected)); } while (0)

// MARK: Fixtures

#define TOKEN "\"streamPlaybackAccessToken\":{\"value\":" \
    "\"{\\\"channel_id\\\":42,\\\"x\\\":\\\"SECRET+&=\\\"}\",\"signature\":\"SECRETSIG\"}"
#define GQL(user, token) {200, "{\"data\":{\"user\":" user "," token "}}", 0}
#define LIVE GQL("{\"id\":\"42\",\"displayName\":\"SomeOne\",\"profileImageURL\":\"https://cdn.example/a.png\"," \
    "\"broadcastSettings\":{\"title\":\"old\",\"game\":null}," \
    "\"stream\":{\"viewersCount\":7,\"title\":\"Hello\",\"game\":{\"displayName\":\"Chess\"}}}", TOKEN)
#define MEDIA(group, name) "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"" group "\",NAME=\"" name "\"\r\n"
#define PLAYLIST {200, "#EXTM3U\r\n#EXT-X-TWITCH-INFO:NODE=\"x\"\r\n" \
    MEDIA("audio_only", "audio_only") \
    "#EXT-X-STREAM-INF:BANDWIDTH=160000,CODECS=\"mp4a.40.2\",VIDEO=\"audio_only\"\r\nhttps://v.example/audio\r\n" \
    MEDIA("480p30", "480p") \
    "#EXT-X-STREAM-INF:BANDWIDTH=1400000,RESOLUTION=852x480,CODECS=\"avc1.4D401F,mp4a.40.2\",VIDEO=\"480p30\",FRAME-RATE=30.000\r\nhttps://v.example/480\r\n" \
    MEDIA("720p60", "720p60") \
    "#EXT-X-STREAM-INF:BANDWIDTH=3400000,RESOLUTION=1280x720,CODECS=\"avc1.4D4020,mp4a.40.2\",VIDEO=\"720p60\",FRAME-RATE=59.940\r\nhttps://v.example/720\r\n" \
    MEDIA("bad", "999p") \
    "#EXT-X-STREAM-INF:BANDWIDTH=1,VIDEO=\"bad\"\r\nfile:///etc/passwd\r\n" \
    MEDIA("chunked", "1080p60 (source)") \
    "#EXT-X-STREAM-INF:BANDWIDTH=8300000,RESOLUTION=1920x1080,CODECS=\"avc1.64002A,mp4a.40.2\",VIDEO=\"chunked\",FRAME-RATE=60.000\r\nhttps://v.example/source\r\n", 0}

// MARK: Tests

static void test_login(void) {
    static const char *const valid[][2] = {
        {"monstercat", "monstercat"}, {"  Some_One1\n", "some_one1"}, {"xqc", "xqc"},
        {"abcdefghijklmnopqrstuvwxy", "abcdefghijklmnopqrstuvwxy"},
        {"https://www.twitch.tv/Monstercat", "monstercat"}, {"http://twitch.tv/a_b/", "a_b"},
        {"twitch.tv/foo?ref=x#y", "foo"}, {"m.twitch.tv/foo", "foo"}, {"HTTPS://GO.TWITCH.TV/foo", "foo"},
        {"https://player.twitch.tv/?channel=Foo&parent=x", "foo"},
        {"https://player.twitch.tv?parent=x&channel=fo%6f#z", "foo"},
    };
    static const char *const invalid[] = {
        "", "  ", "_foo", "foo bar", "foo-bar", "abcdefghijklmnopqrstuvwxyz", "directory", "foo\nbar",
        "https://twitch.tv", "https://twitch.tv/", "https://twitch.tv/directory", "https://twitch.tv/Videos",
        "https://twitch.tv/videos/123", "https://twitch.tv/foo/clip/Bar", "https://twitch.tv/foo/videos",
        "https://twitch.tv//foo", "https://twitch.tv/foo//", "https://twitch.tv/fo%6f", "https://twitch.tv/foo%2Fbar",
        "https://clips.twitch.tv/foo", "https://twitch.tv.evil.com/foo", "https://eviltwitch.tv/foo",
        "https://twitch.tv@evil.com/foo", "https://evil.com@twitch.tv/foo", "https://twitch.tv:8443/foo",
        "https://twitch.com/foo", "https://evil.com/twitch.tv/foo", "ftp://twitch.tv/foo", "javascript:foo",
        "https://tw\u0456tch.tv/foo", "https://\uFF54witch.tv/foo", "\u212Aelvin", "f\u00F6o",
        "https://player.twitch.tv/?video=v123", "https://player.twitch.tv/?channel=a&channel=b",
        "https://player.twitch.tv/?channel=../x", "https://twitch.tv\\@evil.com/foo",
        "https://player.twitch.tv/?channel", "https://player.twitch.tv/?channel=", "https://player.twitch.tv/x?channel=a",
        "https://player.twitch.tv/?channel=a%00b", "https://player.twitch.tv/?channel=%", "https://player.twitch.tv/?channel=%4",
        "https://player.twitch.tv/?channel=abcdefghijklmnopqrstuvwxyz", "https://", "://", "/", "twitch.tv/foo?u=https://x",
        "https://twitch.tv/abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz",
    };
    char login[26];
    for (int i = 0; i < COUNT(valid); i++) {
        bool ok = tw_login(valid[i][0], login) && !strcmp(login, valid[i][1]);
        if (!ok) fprintf(stderr, "input: %s\n", valid[i][0]);
        CHECK(ok);
    }
    for (int i = 0; i < COUNT(invalid); i++) {
        bool ok = !tw_login(invalid[i], login) && !login[0];
        if (!ok) fprintf(stderr, "input: %s\n", invalid[i]);
        CHECK(ok);
    }
    CHECK(!tw_login(NULL, login));
    char *huge = malloc(100001);
    memset(huge, 'a', 100000), huge[100000] = 0;
    CHECK(!tw_login(huge, login));
    free(huge);
}

static void check_query(const char *body, const char *start) {
    cJSON *json = cJSON_Parse(body);
    const char *query = text(get(json, "query")), *login = text(get(get(json, "variables"), "login"));
    CHECK(query && !strncmp(query, start, strlen(start)));
    CHECK(query && strstr(query, "streamPlaybackAccessToken(channelName:$login,params:{platform:\"web\","
        "playerBackend:\"mediaplayer\",playerType:\"site\"}){value signature}}"));
    CHECK(login && !strcmp(login, "someone"));
    cJSON_Delete(json);
}

static void test_success(void) {
    CHECK(RESOLVE(LIVE, PLAYLIST));
    CHECK(!strcmp(stream.login, "someone") && !strcmp(stream.display_name, "SomeOne"));
    CHECK(!strcmp(stream.channel_id, "42") && stream.viewers == 7);
    CHECK(!strcmp(stream.title, "Hello") && !strcmp(stream.game, "Chess"));
    CHECK(!strcmp(stream.avatar_url, "https://cdn.example/a.png"));
    static const tw_variant expected[] = {
        {"1080p60 (Source)", "https://v.example/source", 1080, 60, true, false},
        {"720p60", "https://v.example/720", 720, 60, false, false},
        {"480p", "https://v.example/480", 480, 30, false, false},
        {"Audio only", "https://v.example/audio", 0, 0, false, true},
    };
    CHECK(stream.count == COUNT(expected));
    for (int i = 0; i < stream.count && i < COUNT(expected); i++) {
        const tw_variant *a = &stream.variants[i], *b = &expected[i];
        CHECK(!strcmp(a->label, b->label) && !strcmp(a->url, b->url) && a->height == b->height
              && a->fps == b->fps && a->source == b->source && a->audio_only == b->audio_only);
    }

    CHECK(!strcmp(urls[0], "https://gql.twitch.tv/gql"));
    check_query(posts[0], "query($login:String!){user(login:$login){id displayName profileImageURL(width:150) "
        "broadcastSettings{title game{displayName}} stream{viewersCount title game{displayName}}} ");
    CHECK(!strncmp(urls[1], "https://usher.ttvnw.net/api/channel/hls/someone.m3u8?", 53));
    CHECK(strstr(urls[1], "allow_source=true&allow_audio_only=true&playlist_include_framerate=true"
        "&supported_codecs=h265%2Ch264&platform=web&player=twitchweb&p="));
    CHECK(strstr(urls[1], "&sig=SECRETSIG&token=%7B%22channel_id%22%3A42%2C%22x%22%3A%22SECRET%2B%26%3D%22%7D"));

    tw_stream_free(&stream);
    CHECK(!stream.count && !stream.variants[0].url);
    tw_stream_free(&stream);
}

static void test_missing_metadata(void) {
    // Metadata fields null or of the wrong type.
    CHECK(RESOLVE(GQL("{\"id\":null,\"displayName\":3,\"stream\":{\"viewersCount\":\"x\",\"game\":[]}}", TOKEN), PLAYLIST));
    CHECK(stream.count == 4 && !strcmp(stream.display_name, "someone"));
    CHECK(!strcmp(stream.channel_id, "42")); // From the token.
    CHECK(!stream.title[0] && !stream.game[0] && !stream.viewers && !stream.avatar_url[0]);

    // Offline-page settings stand in for missing stream fields.
    CHECK(RESOLVE(GQL("{\"id\":7,\"broadcastSettings\":{\"title\":\"old\",\"game\":{\"displayName\":\"Go\"}},"
                      "\"stream\":{\"title\":\"\",\"viewersCount\":-5}}", TOKEN), PLAYLIST));
    CHECK(!strcmp(stream.title, "old") && !strcmp(stream.game, "Go") && !strcmp(stream.channel_id, "7") && !stream.viewers);

    // Full query rejected: falls back to the token-only query.
    CHECK(RESOLVE({200, "{\"errors\":[{\"message\":\"no field\"}]}", 0}, {200, "{\"data\":{" TOKEN "}}", 0}, PLAYLIST));
    CHECK(stream.count == 4);
    check_query(posts[1], "query($login:String!){streamPlaybackAccessToken(");

    // User lookup failed but the token arrived.
    CHECK(RESOLVE({200, "{\"errors\":[{}],\"data\":{\"user\":null," TOKEN "}}", 0}, PLAYLIST));

    // A bare manifest without names, resolution or frame rate.
    CHECK(RESOLVE(LIVE, {200, "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1,VIDEO=\"720p60\"\nhttps://v.example/a\n"
                              "#EXT-X-STREAM-INF:BANDWIDTH=2,VIDEO=\"chunked\"\nhttps://v.example/b", 0}));
    CHECK(stream.count == 2 && !strcmp(stream.variants[0].label, "Source") && !strcmp(stream.variants[1].label, "720p60"));
    CHECK(stream.variants[1].height == 720 && stream.variants[1].fps == 60);

    // Labels made from the resolution, and audio recognised by codec alone.
    CHECK(RESOLVE(LIVE, {200, "#EXTM3U\n#EXT-X-STREAM-INF:CODECS=\"mp4a.40.2\"\nhttps://v.example/a\n"
                              "#EXT-X-STREAM-INF:BANDWIDTH=1\nhttps://v.example/b\n"
                              "#EXT-X-STREAM-INF:RESOLUTION=640x360,FRAME-RATE=30\nhttps://v.example/c\n"
                              "#EXT-X-STREAM-INF:RESOLUTION=640x360,FRAME-RATE=50\nhttps://v.example/d\n", 0}));
    CHECK(stream.count == 4 && !strcmp(stream.variants[0].label, "360p50") && !strcmp(stream.variants[1].label, "360p"));
    CHECK(!strcmp(stream.variants[2].label, "Video") && stream.variants[3].audio_only);
}

static void test_bounds(void) {
    // Long text is cut between characters.
    static char body[20000];
    char *end = body + sprintf(body, "{\"data\":{\"user\":{\"displayName\":\"a");
    for (int i = 0; i < 200; i++) end += sprintf(end, "\u20AC");
    end += sprintf(end, "\",\"stream\":{\"title\":\"");
    for (int i = 0; i < 1500; i++) end += sprintf(end, "\u00E9");
    sprintf(end, "\"}}," TOKEN "}}");
    CHECK(RESOLVE({200, body, 0}, PLAYLIST));
    CHECK(strlen(stream.display_name) == 253 && valid_utf8(stream.display_name, 253));
    CHECK(strlen(stream.title) == 2046 && valid_utf8(stream.title, 2046));

    // Only the best 32 variants are kept, and long names fit.
    end = body + sprintf(body, "#EXTM3U\n");
    for (int i = 1; i <= 100; i++)
        end += sprintf(end, "#EXT-X-STREAM-INF:RESOLUTION=%dx%d\nhttps://v.example/%d\n", i * 2, i, i);
    end += sprintf(end, "#EXT-X-MEDIA:GROUP-ID=\"g\",NAME=\"%0300d\"\n#EXT-X-STREAM-INF:VIDEO=\"g\",RESOLUTION=9999x9999\nhttps://v.example/g\n", 0);
    CHECK(RESOLVE(LIVE, {200, body, 0}));
    CHECK(stream.count == 32 && stream.variants[0].height == 9999 && stream.variants[1].height == 100 && stream.variants[31].height == 70);

    // Malformed attributes and URLs.
    EXPECT_ERROR("playable", LIVE, {200, "#EXTM3U\n#EXT-X-STREAM-INF:\nhttps://\n#EXT-X-STREAM-INF:=,=,\"\nhttps:///x\n"
        "#EXT-X-STREAM-INF:A=\"b\nhttp://v.example/a\n#EXT-X-STREAM-INF:A\nrelative\nhttps://v.example/orphan\n", 0});
    CHECK(RESOLVE(LIVE, {200, "#EXTM3U\n#EXT-X-STREAM-INF:X-RESOLUTION=1x1,Q=\"a,RESOLUTION=2x2\",RESOLUTION=3x300,"
        "FRAME-RATE=nan,BANDWIDTH=99999999999999999999999\n  https://v.example/a \n", 0}));
    CHECK(stream.count == 1 && stream.variants[0].height == 300 && !stream.variants[0].fps);
    CHECK(!strcmp(stream.variants[0].url, "https://v.example/a"));
}

static void test_errors(void) {
#define DENIED(code) {403, "[{\"url\":\"https://x/?token=SECRET\",\"error\":\"SECRET\",\"error_code\":\"" code "\"}]", 0}
    EXPECT_ERROR("no Twitch channel named “someone”", GQL("null", "\"streamPlaybackAccessToken\":null"));
    EXPECT_ERROR("no Twitch channel", {200, "{\"data\":{\"streamPlaybackAccessToken\":null}}", 0});
    EXPECT_ERROR("SomeOne is offline.", GQL("{\"displayName\":\"SomeOne\",\"stream\":null}", TOKEN));
    EXPECT_ERROR("SomeOne is offline.", LIVE, {404, "[{\"error\":\"Can not find channel\"}]", 0});
    EXPECT_ERROR("restricted", LIVE, DENIED("unauthorized_entitlements"));
    EXPECT_ERROR("region", LIVE, DENIED("content_geoblocked"));
    EXPECT_ERROR("playable", LIVE, DENIED("nauth_sig_invalid"));
    EXPECT_ERROR("restricted", LIVE, {403, "<html>SECRET</html>", 0});
    EXPECT_ERROR("playable", LIVE, {200, "<html>", 0});
    EXPECT_ERROR("playable", LIVE, {200, "", 0});
    EXPECT_ERROR("playable", LIVE, {200, "#EXTM3U\n", 0});
    EXPECT_ERROR("playable", LIVE, {200, "#EXTM3U\n#EXT-X-STREAM-INF:X=\"\xFF\"\nhttps://v.example/a\n", 0});
    EXPECT_ERROR("playable", LIVE, {500, "", 0});
    EXPECT_ERROR("limiting", {429, "", 0});
    EXPECT_ERROR("playable", {200, "not json", 0});
    EXPECT_ERROR("playable", {200, "[]", 0});
    EXPECT_ERROR("playable", {200, "{\"errors\":[]}", 0}, {200, "{\"errors\":[]}", 0});
    EXPECT_ERROR("too long", LIVE, {0, NULL, ERROR_WINHTTP_TIMEOUT});
    EXPECT_ERROR("Check your connection", {0, NULL, ERROR_WINHTTP_NAME_NOT_RESOLVED});

    replies = NULL, reply_count = request_count = 0;
    CHECK(!tw_resolve("https://evil.com/x", &stream, error) && strstr(error, "Enter a Twitch channel"));
    CHECK(!stream.login[0]);
}

static void test_http_urls(void) {
    static const char *const invalid[] = {
        "", "x", "https://", "http://example.com/", "ftp://example.com/", "https://user@example.com/",
        "https://a:b@example.com/", "https:///path", "https://example.com/a b", "https://example.com/\r\nX: y",
        "https://example.com/\u00E9", "file:///etc/passwd",
    };
    for (int i = 0; i < COUNT(invalid); i++) {
        size_t length = 9;
        int status = 9;
        unsigned char *body = tw_http(invalid[i], NULL, NULL, 100, &length, &status);
        CHECK(!body && !length && !status && GetLastError());
        free(body);
    }
}

// MARK: Live smoke test

static int probe(const char *url) {
    size_t length;
    int status;
    ULONGLONG start = GetTickCount64();
    unsigned char *body = tw_http(url, NULL, NULL, MAX_REPLY, &length, &status);
    DWORD code = GetLastError();
    printf("status=%d length=%u error=%lu, %llu ms\n", status, (unsigned)length, code, GetTickCount64() - start);
    free(body);
    return !body;
}

static DWORD WINAPI fetch_worker(void *parameter) {
    size_t length;
    int status;
    (void)parameter;
    unsigned char *body = tw_http("https://gql.twitch.tv/gql", "{\"query\":\"{__typename}\"}", CLIENT_ID,
                                  MAX_REPLY, &length, &status);
    bool ok = body && status == 200 && strstr((char *)body, "__typename");
    free(body);
    return !ok;
}

static int live(const char *channel) {
    live_mode = true;
    ULONGLONG start = GetTickCount64();
    if (!tw_resolve(channel, &stream, error)) {
        printf("error: %s\n", error);
        return 1;
    }
    printf("%s (%s) id=%s viewers=%u game=%s avatar=%s, %llu ms\n  %s\n", stream.display_name, stream.login,
           stream.channel_id, stream.viewers, stream.game, stream.avatar_url[0] ? "yes" : "no",
           GetTickCount64() - start, stream.title);
    int bad = 0;
    for (int i = 0; i < stream.count; i++) {
        const tw_variant *variant = &stream.variants[i];
        size_t length = 0, bytes = 0;
        int status = 0, segment_status = 0;
        char *playlist = (char *)tw_http(variant->url, NULL, NULL, MAX_REPLY, &length, &status), *segment = NULL;
        if (playlist && status == 200)
            for (char *line = strtok(playlist, "\r\n"); line; line = strtok(NULL, "\r\n"))
                if (*line != '#') segment = line;
        if (segment) free(tw_http(segment, NULL, NULL, 64 << 20, &bytes, &segment_status));
        free(playlist);
        bad += segment_status != 200 || !bytes;
        printf("  %-18s height=%-4d fps=%-2d source=%d audio=%d  playlist=%d segment=%d, %u bytes\n", variant->label,
               variant->height, variant->fps, variant->source, variant->audio_only, status, segment_status, (unsigned)bytes);
    }
    tw_stream_free(&stream);

    HANDLE threads[8];
    int broken = 0;
    start = GetTickCount64();
    for (int i = 0; i < COUNT(threads); i++) threads[i] = CreateThread(NULL, 0, fetch_worker, NULL, 0, NULL);
    for (int i = 0; i < COUNT(threads); i++) {
        DWORD result = 1;
        if (WaitForSingleObject(threads[i], 40000) != WAIT_OBJECT_0) {
            printf("parallel request timed out\n");
            return 1;
        }
        GetExitCodeThread(threads[i], &result);
        CloseHandle(threads[i]);
        broken += result != 0;
    }
    printf("  %d parallel requests, %d failed, %llu ms\n", COUNT(threads), broken, GetTickCount64() - start);
    return bad || broken;
}

int main(int argc, char **argv) {
    SetConsoleOutputCP(CP_UTF8);
    if (argc == 3 && !strcmp(argv[1], "--live")) return live(argv[2]);
    if (argc == 3 && !strcmp(argv[1], "--get")) return probe(argv[2]);
    test_login();
    test_success();
    test_missing_metadata();
    test_bounds();
    test_errors();
    test_http_urls();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
