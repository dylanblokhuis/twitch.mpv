// Offline by default. Build all tests with make windows-tests.
// One test: emotes-test.exe <map|decode|catalog|failures|switch|bounds>
// Live: emotes-test.exe --live <twitch user id>
#include "http.h"
static unsigned char *test_http(const char *, const char *, const char *, size_t, size_t *, int *);
#define tw_http test_http
#include "../../windows/emotes.c" // for internals: cache_limit, retry_ms, queue and cache state
#undef tw_http

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __func__, __LINE__, #cond); } } while (0)

#pragma region Fixtures

static const unsigned char png_half_red[] = {
    137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,4,0,0,0,2,
    8,6,0,0,0,127,168,125,99,0,0,0,17,73,68,65,84,120,156,99,248,207,192,208,
    128,140,25,208,5,0,209,142,11,249,46,202,90,28,0,0,0,0,73,69,78,68,174,66,
    96,130,
};
static const unsigned char gif_anim[] = {
    71,73,70,56,57,97,4,0,4,0,145,0,0,0,0,0,255,0,0,0,255,0,0,0,
    255,33,249,4,5,10,0,0,0,44,0,0,0,0,4,0,4,0,0,2,10,76,152,48,
    97,194,132,9,19,38,5,0,33,249,4,9,0,0,0,0,44,1,0,1,0,2,0,2,
    0,0,2,3,20,40,21,0,33,249,4,13,5,0,0,0,44,0,0,0,0,1,0,1,
    0,0,2,2,92,1,0,33,249,4,5,7,0,0,0,44,3,0,3,0,2,0,1,0,
    0,2,2,220,10,0,59,
};
static const unsigned char webp_anim[] = {
    82,73,70,70,180,0,0,0,87,69,66,80,86,80,56,88,10,0,0,0,18,0,0,0,
    7,0,0,3,0,0,65,78,73,77,6,0,0,0,255,255,255,255,0,0,65,78,77,70,
    40,0,0,0,0,0,0,0,0,0,7,0,0,3,0,0,40,0,0,2,86,80,56,76,
    15,0,0,0,47,7,192,0,0,7,16,253,143,254,7,34,162,255,1,0,65,78,77,70,
    40,0,0,0,0,0,0,0,0,0,7,0,0,3,0,0,5,0,0,0,86,80,56,76,
    15,0,0,0,47,7,192,0,0,7,208,255,136,254,7,34,162,255,1,0,65,78,77,70,
    40,0,0,0,0,0,0,0,0,0,7,0,0,3,0,0,60,0,0,2,86,80,56,76,
    15,0,0,0,47,7,192,0,16,7,16,209,255,2,6,34,162,255,1,0,
};
static const unsigned char webp_still[] = {
    82,73,70,70,28,0,0,0,87,69,66,80,86,80,56,76,15,0,0,0,47,7,192,0,
    16,7,16,209,255,2,6,34,162,255,1,0,
};

#pragma endregion
#pragma region HTTP stub

typedef struct {
    char url[128];
    const void *body;
    size_t length;
    int status, hits;
    bool held;
} route;

static SRWLOCK stub_lock = SRWLOCK_INIT;
static route routes[1024];
static int route_count, in_flight, peak;
static bool live;

static route *find(const char *url) { // lock held; creates a 404
    for (int i = 0; i < route_count; i++)
        if (!strcmp(routes[i].url, url)) return &routes[i];
    route *r = &routes[route_count++];
    *r = (route){.status = 404};
    snprintf(r->url, sizeof r->url, "%s", url);
    return r;
}

static unsigned char *test_http(const char *url, const char *post, const char *headers, size_t max, size_t *length, int *status) {
    if (live) return tw_http(url, post, headers, max, length, status);
    AcquireSRWLockExclusive(&stub_lock);
    route *r = find(url);
    r->hits++;
    in_flight++;
    if (in_flight > peak) peak = in_flight;
    while (r->held) {
        ReleaseSRWLockExclusive(&stub_lock);
        Sleep(2);
        AcquireSRWLockExclusive(&stub_lock);
    }
    in_flight--;
    *status = r->status;
    *length = r->length;
    bool large = r->length > max;
    unsigned char *copy = NULL;
    if (r->status && !large) {
        copy = malloc(r->length + 1);
        if (r->length) memcpy(copy, r->body, r->length);
        copy[r->length] = 0;
    } else {
        *status = 0;
        *length = 0;
    }
    ReleaseSRWLockExclusive(&stub_lock);
    SetLastError(large ? ERROR_FILE_TOO_LARGE : 0);
    return copy;
}

static void serve(const char *url, const void *body, size_t length, int status) {
    AcquireSRWLockExclusive(&stub_lock);
    route *r = find(url);
    r->body = body;
    r->length = length;
    r->status = status;
    ReleaseSRWLockExclusive(&stub_lock);
}
static void hold(const char *url, bool held) {
    AcquireSRWLockExclusive(&stub_lock);
    find(url)->held = held;
    ReleaseSRWLockExclusive(&stub_lock);
}
static int hits(const char *url) {
    AcquireSRWLockExclusive(&stub_lock);
    int n = find(url)->hits;
    ReleaseSRWLockExclusive(&stub_lock);
    return n;
}
static void reset(void) {
    AcquireSRWLockExclusive(&stub_lock);
    route_count = peak = 0;
    ReleaseSRWLockExclusive(&stub_lock);
}

#pragma endregion
#pragma region Helpers

#define GLOBAL_URL "https://7tv.io/v3/emote-sets/global"
#define USER_URL "https://7tv.io/v3/users/twitch/"
#define IMAGE_URL(id) "https://cdn.7tv.app/emote/" id "/2x.webp"
enum { NOTIFY = WM_APP + 7 };

static HWND window;
static int catalog_changes, messages;

// Pumps only when told to, like the app does.
static void turn(tw_emotes *e) {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        if (msg.message == NOTIFY) {
            messages++;
            if (e) catalog_changes += tw_emotes_pump(e);
        }
    Sleep(1);
}
#define WAIT(e, cond) do { ULONGLONG end = GetTickCount64() + 5000; \
    while (!(cond) && GetTickCount64() < end) { turn(e); } CHECK(cond); } while (0)
static void settle(tw_emotes *e, unsigned ms) {
    for (ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end;) turn(e);
}

static const char *entry(const char *id, const char *name, int active_flags, const char *listed, int flags, int width) {
    static char out[8][1024];
    static int next;
    char *s = out[next++ % 8];
    snprintf(s, sizeof *out,
        "{\"id\":\"%s\",\"name\":\"%s\",\"flags\":%d,\"data\":{\"name\":\"original\",\"flags\":%d,\"listed\":%s,"
        "\"host\":{\"url\":\"//cdn.7tv.app/emote/%s\",\"files\":["
        "{\"name\":\"1x.avif\",\"width\":%d,\"height\":32,\"format\":\"AVIF\"},"
        "{\"name\":\"1x.webp\",\"width\":%d,\"height\":32,\"format\":\"WEBP\"},"
        "{\"name\":\"4x.webp\",\"width\":%d,\"height\":128,\"format\":\"WEBP\"},"
        "{\"name\":\"2x.webp\",\"width\":%d,\"height\":64,\"format\":\"WEBP\"}]}}}",
        id, name, active_flags, flags, listed, id, width, width, width * 4, width * 2);
    return s;
}

static uint32_t pixel(tw_frame f, int x, int y) { // 0xAARRGGBB
    uint32_t p = 0;
    if (f.bgra) memcpy(&p, f.bgra + (y * f.width + x) * 4, 4);
    return p;
}

static tw_frame at(const tw_image *image, int i) {
    return (tw_frame){.bgra=image->pixels + (size_t)i * image->width * image->height * 4,
                      .width=image->width, .height=image->height};
}

static tw_emotes *open_with(const char *global, const char *channel) {
    reset();
    static char bodies[2][65536];
    snprintf(bodies[0], sizeof *bodies, "{\"emotes\":[%s]}", global);
    snprintf(bodies[1], sizeof *bodies, "{\"emote_set\":{\"emotes\":[%s]}}", channel);
    serve(GLOBAL_URL, bodies[0], strlen(bodies[0]), 200);
    serve(USER_URL "1", bodies[1], strlen(bodies[1]), 200);
    turn(NULL);
    catalog_changes = messages = 0;
    tw_emotes *e = tw_emotes_open("1", window, NOTIFY);
    AcquireSRWLockExclusive(&e->shared->lock);
    e->shared->retry_ms = 10;
    ReleaseSRWLockExclusive(&e->shared->lock);
    WAIT(e, e->global_loaded && e->channel_loaded);
    return e;
}

#pragma endregion
#pragma region Tests

static void test_map(void) {
    static char keys[2000][8];
    map m = {0};
    for (int i = 0; i < 2000; i++) {
        snprintf(keys[i], sizeof keys[i], "k%d", i);
        CHECK(map_set(&m, keys[i], keys[i], NULL));
    }
    for (int i = 0; i < 2000; i += 3) map_remove(&m, keys[i]);
    int wrong = 0;
    for (int i = 0; i < 2000; i++) wrong += map_get(&m, keys[i]) != (i % 3 ? keys[i] : NULL);
    CHECK(!wrong && m.count == 1333);
    free(m.slots);
}

static void test_decode(void) {
    tw_image i;
    CHECK(tw_image_decode(png_half_red, sizeof png_half_red, &i));
    CHECK(i.width == 4 && i.height == 2 && i.count == 1 && pixel(at(&i, 0), 3, 1) == 0x80800000);
    tw_image_free(&i);

    CHECK(tw_image_decode(webp_still, sizeof webp_still, &i));
    CHECK(i.width == 8 && i.height == 4 && i.count == 1 && pixel(at(&i, 0), 7, 3) == 0x80000080);
    tw_image_free(&i);

    CHECK(tw_image_decode(webp_anim, sizeof webp_anim, &i));
    CHECK(i.count == 3 && i.ends[0] == 40 && i.ends[1] == 140 && i.ends[2] == 200); // 5 ms means unspecified
    CHECK(i.count == 3 && pixel(at(&i, 0), 0, 0) == 0xffff0000 && pixel(at(&i, 1), 0, 0) == 0xff00ff00 &&
          pixel(at(&i, 2), 7, 3) == 0x80000080);
    tw_image_fit(&i,3);
    CHECK(i.width==6 && i.height==3 && i.count==3 && i.ends[2]==200);
    CHECK(pixel(at(&i,0),0,0)==0xffff0000 && pixel(at(&i,2),5,2)==0x80000080);
    tw_image_fit(&i,40);
    CHECK(i.width==6 && i.height==3);
    tw_image_free(&i);

    // Fractional filtering of a transparent edge stays premultiplied.
    i=(tw_image){.pixels=calloc(9,4),.width=3,.height=3,.count=1};
    ((uint32_t *)i.pixels)[4]=0xffff0000;
    tw_image_fit(&i,2);
    CHECK(i.width==2 && i.height==2 && pixel(at(&i,0),0,0)==0x1c1c0000 &&
          pixel(at(&i,0),1,1)==0x1c1c0000);
    tw_image_free(&i);

    CHECK(tw_image_decode(gif_anim, sizeof gif_anim, &i));
    CHECK(i.width == 4 && i.height == 4 && i.count == 4);
    if (i.count == 4) {
        const uint32_t red = 0xffff0000, green = 0xff00ff00, blue = 0xff0000ff;
        CHECK(i.ends[0] == 100 && i.ends[1] == 200 && i.ends[2] == 250 && i.ends[3] == 320);
        CHECK(pixel(at(&i, 0), 0, 0) == red && pixel(at(&i, 0), 3, 3) == red);
        // Offset 2x2 with one transparent pixel, over what was there.
        CHECK(pixel(at(&i, 1), 1, 1) == green && pixel(at(&i, 1), 2, 1) == red && pixel(at(&i, 1), 3, 3) == red);
        // That rectangle was disposed to transparent.
        CHECK(pixel(at(&i, 2), 0, 0) == blue && pixel(at(&i, 2), 1, 1) == 0 && pixel(at(&i, 2), 2, 1) == 0);
        // Dispose to previous, and a frame clipped by the canvas.
        CHECK(pixel(at(&i, 3), 0, 0) == red && pixel(at(&i, 3), 3, 3) == blue && pixel(at(&i, 3), 2, 2) == 0);
    }
    tw_image_free(&i);

    const struct { const unsigned char *data; size_t length; } all[] = {
        {png_half_red, sizeof png_half_red}, {webp_still, sizeof webp_still},
        {webp_anim, sizeof webp_anim}, {gif_anim, sizeof gif_anim}};
    for (int f = 0; f < 4; f++) {
        unsigned char *copy = malloc(all[f].length);
        for (size_t n = 0; n < all[f].length; n++) { // truncated, then damaged
            memcpy(copy, all[f].data, all[f].length);
            tw_image_decode(copy, n, &i);
            tw_image_free(&i);
            copy[n] ^= 0xff;
            tw_image_decode(copy, all[f].length, &i);
            tw_image_free(&i);
        }
        free(copy);
    }
    CHECK(!tw_image_decode((const unsigned char *)"<html>not an image", 18, &i));
}

static void test_catalog(void) {
    char global[4096], channel[8192];
    snprintf(global, sizeof global, "%s,%s,null,7,{}", entry("G1", "Shared", 0, "true", 0, 32),
             entry("G2", "Overlay", 1, "true", 0, 32));
    snprintf(channel, sizeof channel, "%s,%s,%s,%s,%s,%s,{\"id\":\"X\",\"name\":\"Evil\",\"data\":{\"listed\":true,\"host\":"
             "{\"url\":\"https://evil.com?.7tv.app\",\"files\":[{\"name\":\"2x.webp\",\"width\":1,\"height\":64,\"format\":\"WEBP\"}]}}}",
             entry("C1", "Shared", 0, "true", 0, 96), entry("C2", "alias\\u00e9", 0, "true", 0, 32),
             entry("C2", "second", 0, "true", 0, 32), entry("C3", "Unlisted", 0, "false", 0, 32),
             entry("C4", "Banned", 0, "true", 1 << 24, 32), entry("C5", "NotZero", 0, "true", 1 << 8, 32));
    tw_emotes *e = open_with(global, channel);
    CHECK(catalog_changes >= 1 && catalog_changes <= 2);
    tw_emote *shared_name = tw_emotes_lookup(e, "Shared");
    CHECK(shared_name && !strcmp(shared_name->key, "7tv:C1") && tw_emote_aspect(shared_name) == 3);
    CHECK(shared_name && !strcmp(shared_name->url, IMAGE_URL("C1")));
    CHECK(tw_emotes_lookup(e, "alias\xc3\xa9") && !tw_emotes_lookup(e, "original") && !tw_emotes_lookup(e, "shared"));
    CHECK(!tw_emotes_lookup(e, "Unlisted") && !tw_emotes_lookup(e, "Banned") && !tw_emotes_lookup(e, "Evil"));
    CHECK(tw_emote_zero_width(tw_emotes_lookup(e, "Overlay")) && !tw_emote_zero_width(tw_emotes_lookup(e, "NotZero")));

    // Lazy: nothing fetched until drawn, and aliases share one load.
    settle(e, 30);
    CHECK(!hits(IMAGE_URL("C2")));
    serve(IMAGE_URL("C2"), webp_anim, sizeof webp_anim, 200);
    tw_emote *a = tw_emotes_lookup(e, "alias\xc3\xa9"), *b = tw_emotes_lookup(e, "second");
    int before = catalog_changes;
    CHECK(a != b && !tw_emote_frame(e, a, 0).bgra && !tw_emote_frame(e, b, 0).bgra);
    WAIT(e, tw_emote_frame(e, a, 0).bgra);
    CHECK(hits(IMAGE_URL("C2")) == 1 && catalog_changes == before);
    CHECK(tw_emote_frame(e, a, 0).bgra == tw_emote_frame(e, b, 0).bgra);
    tw_frame f = tw_emote_frame(e, a, 200 * 1000000000ull + 39);
    CHECK(pixel(f, 0, 0) == 0xffff0000 && f.next_ms == 1);
    f = tw_emote_frame(e, a, 40);
    CHECK(pixel(f, 0, 0) == 0xff00ff00 && f.next_ms == 100);

    // Twitch
    CHECK(!tw_emotes_twitch(e, "") && !tw_emotes_twitch(e, "../x") && !tw_emotes_twitch(e, NULL));
    tw_emote *t = tw_emotes_twitch(e, "emotesv2_a");
    const char *url = "https://static-cdn.jtvnw.net/emoticons/v2/emotesv2_a/default/dark/2.0";
    serve(url, png_half_red, sizeof png_half_red, 200);
    CHECK(t && t == tw_emotes_twitch(e, "emotesv2_a") && !tw_emote_zero_width(t) && tw_emote_aspect(t) == 1);
    WAIT(e, tw_emote_frame(e, t, 0).bgra);
    CHECK(tw_emote_frame(e, t, 5).next_ms == 0 && tw_emote_frame(e, t, 5).width == 4);
    tw_emotes_close(e);
}

static void test_failures(void) {
    tw_emotes *e = open_with(entry("G1", "A", 0, "true", 0, 32), "");
    tw_emote *gone = tw_emotes_twitch(e, "404"), *flaky = tw_emotes_twitch(e, "503"), *bad = tw_emotes_lookup(e, "A");
    const char *gone_url = gone->url, *flaky_url = flaky->url;
    serve(flaky_url, "", 0, 503);
    serve(IMAGE_URL("G1"), "junk that is no image", 21, 200);
    tw_emote_frame(e, gone, 0), tw_emote_frame(e, flaky, 0), tw_emote_frame(e, bad, 0);
    WAIT(e, e->failed == 3);
    for (int i = 0; i < 20; i++) tw_emote_frame(e, gone, 0), tw_emote_frame(e, flaky, 0), tw_emote_frame(e, bad, 0);
    settle(e, 50);
    CHECK(hits(gone_url) == 1 && hits(flaky_url) == 3 && hits(IMAGE_URL("G1")) == 1); // negative cache holds
    // A later expiry tries again.
    serve(flaky_url, webp_still, sizeof webp_still, 200);
    ((cached *)map_get(&e->cache, flaky->key))->failed_until = 1;
    WAIT(e, tw_emote_frame(e, flaky, 0).bgra);
    CHECK(e->failed == 2);
    // Oversized bodies are final.
    tw_emote *huge = tw_emotes_twitch(e, "huge");
    serve(huge->url, NULL, MAX_FILE_BYTES + 1, 200);
    tw_emote_frame(e, huge, 0);
    WAIT(e, e->failed == 3);
    CHECK(hits(huge->url) == 1);
    tw_emotes_close(e);

    // Catalogs retry, then wait for the next room call. 404 is an empty set.
    e = open_with("", "");
    serve(USER_URL "2", "", 0, 0);
    tw_emotes_room(e, "2");
    WAIT(e, hits(USER_URL "2") == 3 && !e->channel_loading);
    serve(USER_URL "2", "{\"emote_set\":null}", 18, 200);
    tw_emotes_room(e, "2");
    WAIT(e, e->channel_loaded);
    tw_emotes_room(e, "3");
    WAIT(e, e->channel_loaded);
    CHECK(hits(USER_URL "3") == 1 && !catalog_changes);
    tw_emotes_room(e, "1/../2");
    settle(e, 20);
    CHECK(!*e->channel && !e->channel_loading);
    tw_emotes_close(e);
}

static void test_switch(void) {
    char channel[4096];
    snprintf(channel, sizeof channel, "%s", entry("C1", "Old", 0, "true", 0, 32));
    tw_emotes *e = open_with(entry("G1", "Everywhere", 0, "true", 0, 32), channel);
    // Occupy every worker and leave one request queued.
    char id[16], url[128];
    for (int i = 0; i < WORKERS + 1; i++) {
        snprintf(id, sizeof id, "s%d", i);
        tw_emote *t = tw_emotes_twitch(e, id);
        snprintf(url, sizeof url, "%s", t->url);
        serve(url, webp_still, sizeof webp_still, 200);
        hold(url, true);
        tw_emote_frame(e, t, 0);
        if (i < WORKERS) WAIT(e, hits(url));
    }
    CHECK(e->shared->queued == 1);
    tw_emote *old = tw_emotes_lookup(e, "Old");
    static char body[2048];
    snprintf(body, sizeof body, "{\"emote_set\":{\"emotes\":[%s]}}", entry("N1", "New", 0, "true", 0, 32));
    serve(USER_URL "2", body, strlen(body), 200);
    int before = catalog_changes;
    tw_emotes_room(e, "2");
    CHECK(!tw_emotes_lookup(e, "Old") && tw_emotes_lookup(e, "Everywhere"));
    CHECK(!strcmp(old->name, "Old")); // still readable before the pump
    WAIT(e, tw_emotes_lookup(e, "New")); // though all old workers are stuck
    CHECK(catalog_changes > before && !hits(url));
    AcquireSRWLockExclusive(&e->shared->lock);
    CHECK(e->shared->workers <= 2 * WORKERS);
    ReleaseSRWLockExclusive(&e->shared->lock);

    // Quick hops: a late answer for a room we left is ignored.
    hold(USER_URL "1", true);
    tw_emotes_room(e, "1");
    WAIT(e, hits(USER_URL "1") == 2);
    tw_emotes_room(e, "2");
    WAIT(e, tw_emotes_lookup(e, "New"));
    hold(USER_URL "1", false);
    for (int i = 0; i < WORKERS; i++) {
        snprintf(url, sizeof url, "https://static-cdn.jtvnw.net/emoticons/v2/s%d/default/dark/2.0", i);
        hold(url, false);
    }
    WAIT(e, e->cache.count == WORKERS && e->cache_bytes == WORKERS * 8 * 4 * 4); // finished loads are kept
    settle(e, 30);
    CHECK(!tw_emotes_lookup(e, "Old") && tw_emotes_lookup(e, "New"));
    WAIT(e, e->shared->workers == WORKERS); // the extra threads left

    // Close with requests in flight returns at once, and nobody posts afterwards.
    tw_emote *t = tw_emotes_twitch(e, "slow");
    snprintf(url, sizeof url, "%s", t->url);
    serve(url, webp_still, sizeof webp_still, 200);
    hold(url, true);
    tw_emote_frame(e, t, 0);
    WAIT(e, hits(url));
    shared *s = e->shared;
    InterlockedIncrement(&s->references); // keep it to watch the workers leave
    ULONGLONG start = GetTickCount64();
    tw_emotes_close(e);
    CHECK(GetTickCount64() - start < 100);
    turn(NULL);
    messages = 0;
    WAIT(NULL, s->references == 2);
    hold(url, false);
    WAIT(NULL, s->references == 1);
    settle(NULL, 20);
    CHECK(!messages);
    free(s);
}

static void test_bounds(void) {
    tw_emotes *e = open_with("", "");
    tw_emote *all[400];
    char id[16];
    for (int i = 0; i < 400; i++) {
        snprintf(id, sizeof id, "b%d", i);
        all[i] = tw_emotes_twitch(e, id);
        serve(all[i]->url, webp_anim, sizeof webp_anim, 200);
        hold(all[i]->url, true);
    }
    const size_t anim = 8 * 4 * 4 * 3, still = 8 * 4 * 4;
    e->cache_limit = 10 * anim;
    for (int i = 0; i < 400; i++) tw_emote_frame(e, all[i], 0);
    CHECK(e->shared->queued <= MAX_QUEUED_IMAGES && e->cache.count <= MAX_QUEUED_IMAGES + WORKERS);
    tw_emote_frame(e, all[399 - 200], 0); // wanted again, so served first
    settle(e, 20);
    messages = 0;
    for (int i = 0; i < 400; i++) hold(all[i]->url, false);
    WAIT(e, !e->shared->queued && !e->shared->busy && !e->shared->finished);
    settle(e, 10);
    CHECK(peak <= WORKERS && hits(all[199]->url) == 1);
    CHECK(e->cache_bytes <= e->cache_limit && e->cache_bytes >= e->cache_limit - anim);
    CHECK(messages <= 260);

    // Everything on screen exceeds the cache: keep what is there, no eviction loop.
    size_t before = 0;
    for (int i = 0; i < 400; i++) before += (size_t)hits(all[i]->url);
    for (int round = 0; round < 50; round++) {
        for (int i = 0; i < 12; i++) tw_emote_frame(e, all[i], 0);
        settle(e, 2);
    }
    size_t after = 0;
    for (int i = 0; i < 400; i++) after += (size_t)hits(all[i]->url);
    CHECK(after - before <= 12);

    // Once idle, old images make room, least recently used first.
    for (size_t i = 0; i < e->cache.capacity; i++) {
        cached *c = e->cache.slots[i].value;
        if (c) c->last_drawn = 0;
    }
    tw_emote *fresh = tw_emotes_twitch(e, "fresh");
    serve(fresh->url, webp_anim, sizeof webp_anim, 200);
    WAIT(e, tw_emote_frame(e, fresh, 0).next_ms);
    CHECK(e->cache_bytes <= e->cache_limit);
    // With the rest in use, a new animation degrades to a still that fits.
    for (size_t i = 0; i < e->cache.capacity; i++) {
        cached *c = e->cache.slots[i].value;
        if (c) c->last_drawn = GetTickCount64();
    }
    e->cache_limit = e->cache_bytes + still;
    tw_emote *extra = tw_emotes_twitch(e, "extra");
    serve(extra->url, webp_anim, sizeof webp_anim, 200);
    WAIT(e, tw_emote_frame(e, extra, 0).bgra);
    CHECK(!tw_emote_frame(e, extra, 0).next_ms && e->cache_bytes <= e->cache_limit);
    cached *degraded=map_get(&e->cache,extra->key);
    CHECK(degraded && degraded->restore_at && degraded->animation_bytes==anim);
    if (degraded) {
        degraded->restore_at=1;
        tw_frame f = tw_emote_frame(e,extra,0);
        CHECK(f.bgra && f.retry_ms && !degraded->job && hits(extra->url)==1);
        e->cache_limit += anim;
        hold(extra->url,true);
        degraded->restore_at=1;
        f = tw_emote_frame(e,extra,0);
        CHECK(f.bgra && !f.next_ms && degraded->job);
        WAIT(e,hits(extra->url)==2);
        CHECK(tw_emote_frame(e,extra,100).bgra);
        hold(extra->url,false);
        WAIT(e,tw_emote_frame(e,extra,100).next_ms);
        CHECK(!degraded->restore_at && !degraded->job && hits(extra->url)==2);
    }
    size_t sum = 0;
    for (size_t i = 0; i < e->cache.capacity; i++) {
        cached *c = e->cache.slots[i].value;
        if (c) sum += tw_image_bytes(&c->image);
    }
    CHECK(sum == e->cache_bytes);
    tw_emotes_close(e);
}

#pragma endregion

static int run_live(const char *channel) {
    live = true;
    ULONGLONG start = GetTickCount64();
    tw_emotes *e = tw_emotes_open(channel, window, NOTIFY);
    while ((e->global_loading || e->channel_loading) && GetTickCount64() - start < 40000) turn(e);
    printf("catalogs: %llu ms, global %zu (loaded %d), channel %zu (loaded %d)\n", GetTickCount64() - start,
           e->global.count, e->global_loaded, e->channel_emotes.count, e->channel_loaded);
    CHECK(e->global.count && e->channel_loaded);
    tw_emote *wanted[64];
    int count = 0, zero_width = 0;
    const map *maps[] = {&e->channel_emotes, &e->global};
    for (int m = 0; m < 2; m++)
        for (size_t i = 0, n = 0; i < maps[m]->capacity; i++) {
            tw_emote *emote = maps[m]->slots[i].value;
            if (!emote) continue;
            zero_width += emote->zero_width;
            if (n++ < 30) wanted[count++] = emote;
        }
    wanted[count++] = tw_emotes_twitch(e, "25");     // Kappa, PNG
    wanted[count++] = tw_emotes_twitch(e, "emotesv2_dcd06b30a5c24f6eb871e8f5edbd44f7"); // animated GIF
    start = GetTickCount64();
    int done;
    do {
        turn(e);
        done = (int)e->failed;
        for (int i = 0; i < count; i++) done += tw_emote_frame(e, wanted[i], 0).bgra != NULL;
    } while (done < count && GetTickCount64() - start < 60000);
    int shown = 0, animated = 0, sharp = 0;
    for (int i = 0; i < count; i++) {
        tw_frame f = tw_emote_frame(e, wanted[i], 0);
        shown += f.bgra != NULL;
        animated += f.next_ms > 0;
        sharp += f.height >= TARGET_HEIGHT;
        if (!f.bgra) printf("no image: %s %s\n", wanted[i]->name, wanted[i]->url);
        if (i >= count - 2) {
            cached *c = map_get(&e->cache, wanted[i]->key);
            printf("twitch %s: %dx%d, %d frames, next %u ms\n", wanted[i]->name, f.width, f.height, c ? c->image.count : 0, f.next_ms);
        }
    }
    printf("images: %d of %d in %llu ms, %d animated, %d sharp, %.1f MB, %d zero-width in catalogs\n", shown, count,
           GetTickCount64() - start, animated, sharp, (double)e->cache_bytes / (1 << 20), zero_width);
    CHECK(shown == count && animated);
    start = GetTickCount64();
    tw_emotes_close(e);
    CHECK(GetTickCount64() - start < 100);
    return failures != 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    if (argc == 3 && !strcmp(argv[1], "--live")) return run_live(argv[2]);
    const struct { const char *name; void (*run)(void); } tests[] = {
        {"map", test_map}, {"decode", test_decode}, {"catalog", test_catalog},
        {"failures", test_failures}, {"switch", test_switch}, {"bounds", test_bounds}};
    for (size_t i = 0; i < ARRAYSIZE(tests); i++)
        if (argc < 2 || !strcmp(argv[1], tests[i].name)) tests[i].run();
    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
