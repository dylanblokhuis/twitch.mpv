#include "emotes.h"
#include "emote_decode.h"
#include "http.h"
#include <cJSON.h>
#include <objbase.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The pane supplies its physical row height. Tests can use a fixed size.
enum {
    TARGET_HEIGHT = 52,
    MAX_CATALOG_BYTES = 32 << 20,
    MAX_FILE_BYTES = 8 << 20,
    MAX_CATALOG_EMOTES = 10000,
    MAX_TWITCH_EMOTES = 16384,
    MAX_FAILED = 1024,
    MAX_URL = 512,
    CACHE_BYTES = 96 << 20,
    READY_BYTES = 24 << 20, // decoded but not pumped; workers pause above this
    WORKERS = 4,
    MAX_WORKERS = 12,       // while old requests time out after quick channel changes
    MAX_QUEUED_IMAGES = 256,
    MAX_ATTEMPTS = 3,
    RETRY_MS = 2000,
    IN_USE_MS = 2000,       // an image drawn this recently is not evicted
};

struct tw_emote {
    char *name, *key, *url; // key identifies the image; aliases share it
    double aspect;
    bool zero_width;
    char text[];
};

#pragma region String map

// Open addressing with linear probing. Keys are owned by the values.
typedef struct {
    struct slot { const char *key; void *value; uint32_t hash; } *slots;
    size_t capacity, count; // capacity is 0 or a power of two
} map;

static uint32_t hash_string(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

static struct slot *map_slot(const map *m, const char *key, uint32_t hash) {
    size_t i = hash & (m->capacity - 1);
    while (m->slots[i].key && (m->slots[i].hash != hash || strcmp(m->slots[i].key, key)))
        i = (i + 1) & (m->capacity - 1);
    return &m->slots[i];
}

static void *map_get(const map *m, const char *key) {
    return m->count ? map_slot(m, key, hash_string(key))->value : NULL;
}

// Returns the value it replaced; the slot then points at the new value's key.
static bool map_set(map *m, const char *key, void *value, void **replaced) {
    if (replaced) *replaced = NULL;
    if ((m->count + 1) * 4 > m->capacity * 3) {
        map grown = {.capacity = m->capacity ? m->capacity * 2 : 64, .count = m->count};
        if (!(grown.slots = calloc(grown.capacity, sizeof *grown.slots))) return false;
        for (size_t i = 0; i < m->capacity; i++)
            if (m->slots[i].key) *map_slot(&grown, m->slots[i].key, m->slots[i].hash) = m->slots[i];
        free(m->slots);
        *m = grown;
    }
    uint32_t hash = hash_string(key);
    struct slot *slot = map_slot(m, key, hash);
    if (!slot->key) m->count++;
    else if (replaced) *replaced = slot->value;
    *slot = (struct slot){key, value, hash};
    return true;
}

static void map_remove(map *m, const char *key) {
    if (!m->count) return;
    struct slot *slot = map_slot(m, key, hash_string(key));
    if (!slot->key) return;
    size_t mask = m->capacity - 1, hole = (size_t)(slot - m->slots);
    for (size_t i = (hole + 1) & mask; m->slots[i].key; i = (i + 1) & mask) {
        size_t home = m->slots[i].hash & mask;
        if (((i - home) & mask) < ((i - hole) & mask)) continue; // reachable without the hole
        m->slots[hole] = m->slots[i];
        hole = i;
    }
    m->slots[hole] = (struct slot){0};
    m->count--;
}

static void map_free(map *m, void (*free_value)(void *)) {
    for (size_t i = 0; i < m->capacity; i++)
        if (m->slots[i].key) free_value(m->slots[i].value);
    free(m->slots);
    *m = (map){0};
}

#pragma endregion
#pragma region Catalog parsing (worker)

static tw_emote *emote_new(const char *name, const char *prefix, const char *id, const char *url,
                           double aspect, bool zero_width) {
    size_t name_size = strlen(name) + 1, key_size = strlen(prefix) + strlen(id) + 1, url_size = strlen(url) + 1;
    tw_emote *emote = malloc(sizeof *emote + name_size + key_size + url_size);
    if (!emote) return NULL;
    *emote = (tw_emote){.aspect = aspect, .zero_width = zero_width};
    emote->name = memcpy(emote->text, name, name_size);
    emote->key = emote->name + name_size;
    snprintf(emote->key, key_size, "%s%s", prefix, id);
    emote->url = memcpy(emote->key + key_size, url, url_size);
    return emote;
}

static const cJSON *field(const cJSON *object, const char *name) {
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

static const char *string_field(const cJSON *object, const char *name) {
    const char *value = cJSON_GetStringValue(field(object, name));
    return value ? value : "";
}

static int int_field(const cJSON *object, const char *name) {
    const cJSON *item = field(object, name);
    return cJSON_IsNumber(item) ? item->valueint : cJSON_IsTrue(item); // valueint saturates
}

// Smallest file that is sharp at the target height, else the largest there is.
static const char *pick_file(const cJSON *files, int target) {
    // AVIF is skipped like in Chatterino; every 7TV emote also has WebP.
    static const char *const formats[] = {"WEBP", "GIF", "PNG"};
    for (int i = 0; i < 3; i++) {
        const char *best = NULL;
        int best_height = 0;
        const cJSON *file;
        cJSON_ArrayForEach(file, files) {
            const char *name = string_field(file, "name");
            int height = int_field(file, "height");
            if (!*name || strchr(name, '/') || height <= 0 || strcmp(string_field(file, "format"), formats[i])) continue;
            bool better = best_height < target ? height > best_height
                                                      : height >= target && height < best_height;
            if (!best || better) {
                best = name;
                best_height = height;
            }
        }
        if (best) return best;
    }
    return NULL;
}

static bool ends_with(const char *s, size_t length, const char *tail) {
    size_t n = strlen(tail);
    return length > n && !_strnicmp(s + length - n, tail, n);
}

static bool allowed_url(const char *url) {
    if (strncmp(url, "https://", 8)) return false;
    const char *host = url + 8;
    size_t length = strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-");
    return host[length] == '/' && (ends_with(host, length, ".7tv.app") || ends_with(host, length, ".7tv.io"));
}

static void parse_emotes(const cJSON *entries, map *out, int target) {
    const cJSON *active;
    cJSON_ArrayForEach(active, entries) {
        if (out->count >= MAX_CATALOG_EMOTES) break;
        const cJSON *data = field(active, "data"), *host = field(data, "host"), *files = field(host, "files");
        const char *id = string_field(active, "id"), *name = string_field(active, "name");
        // Chatterino's default policy: no unlisted emotes, none banned on Twitch (1 << 24).
        if (!*id || !*name || !int_field(data, "listed") || (int_field(data, "flags") & (1 << 24))) continue;
        const char *file = pick_file(files, target), *base = string_field(host, "url");
        char url[MAX_URL];
        int length = snprintf(url, sizeof url, "%s%s/%s", strncmp(base, "//", 2) ? "" : "https:", base, file ? file : "");
        if (!file || length < 0 || length >= (int)sizeof url || !allowed_url(url)) continue;
        double aspect = 1;
        const cJSON *item;
        cJSON_ArrayForEach(item, files) {
            int w = int_field(item, "width"), h = int_field(item, "height");
            if (w > 0 && h > 0) {
                aspect = (double)w / h;
                break;
            }
        }
        // The set entry's flag is authoritative; data.flags (1 << 8) is only a recommendation.
        tw_emote *emote = emote_new(name, "7tv:", id, url, aspect, int_field(active, "flags") & 1);
        void *duplicate = NULL;
        if (emote && !map_set(out, emote->name, emote, &duplicate)) free(emote);
        free(duplicate);
    }
}

#pragma endregion
#pragma region Workers

typedef enum { GLOBAL, CHANNEL, IMAGE } job_kind;

// Owned by the queue, then one worker, then the finished list, then the UI thread.
typedef struct job {
    struct job *next; // finished list
    job_kind kind;
    unsigned generation, attempts;
    uint64_t wanted;  // higher is served first
    ULONGLONG due;
    char url[MAX_URL];
    char *key;        // IMAGE: points into the cache entry, UI thread only
    // Result
    bool ok, cancelled;
    int status;
    map emotes;
    tw_image image;
} job;

// Outlives tw_emotes while a worker is inside a blocking request.
typedef struct {
    SRWLOCK lock;
    CONDITION_VARIABLE wake;
    volatile LONG references; // the UI and each worker
    HWND hwnd;           // NULL once closed
    UINT message;
    bool closed, notified;
    unsigned generation; // bumped by every channel change
    unsigned retry_ms;
    int target_height;
    int workers, busy;
    job *queue[MAX_QUEUED_IMAGES + MAX_WORKERS + 8];
    int queued;
    job *finished, **finished_tail;
    size_t ready_bytes;
} shared;

static void job_free(job *j) {
    map_free(&j->emotes, free);
    tw_image_free(&j->image);
    free(j);
}

// Call with the lock held; releases it.
static void shared_release(shared *s) {
    ReleaseSRWLockExclusive(&s->lock);
    if (!InterlockedDecrement(&s->references)) free(s);
}

static void notify(shared *s) {
    if (s->hwnd && !s->notified) s->notified = PostMessageW(s->hwnd, s->message, 0, 0);
}

static job *unqueue(shared *s, int index) {
    job *j = s->queue[index];
    s->queue[index] = s->queue[--s->queued];
    return j;
}

// Catalogs first, then the most recently wanted image. Sets *wait when nothing is ready.
static job *next_job(shared *s, DWORD *wait) {
    ULONGLONG now = GetTickCount64(), soonest = ULLONG_MAX;
    int best = -1;
    for (int i = 0; i < s->queued; i++) {
        job *j = s->queue[i];
        if (j->kind == IMAGE && s->ready_bytes >= READY_BYTES) continue; // the pump wakes us
        if (j->due > now) soonest = (soonest < j->due ? soonest : j->due);
        else if (best < 0 || j->wanted > s->queue[best]->wanted) best = i;
    }
    *wait = soonest == ULLONG_MAX ? INFINITE : (DWORD)(soonest - now);
    return best < 0 ? NULL : unqueue(s, best);
}

static bool is_transient(int status) {
    return status == 0 || status == 408 || status == 429 || status >= 500;
}

static bool is_stale(shared *s, const job *j) {
    AcquireSRWLockShared(&s->lock);
    bool stale = s->closed || (j->kind == CHANNEL && j->generation != s->generation);
    ReleaseSRWLockShared(&s->lock);
    return stale;
}

static void run_job(shared *s, job *j) {
    size_t length = 0;
    j->attempts++;
    j->status = 0;
    unsigned char *body = tw_http(j->url, NULL, NULL, j->kind == IMAGE ? MAX_FILE_BYTES : MAX_CATALOG_BYTES,
                                  &length, &j->status);
    if (!body && GetLastError() == ERROR_FILE_TOO_LARGE) j->status = 413;
    bool success = body && j->status / 100 == 2;
    if (is_stale(s, j)) {
        // Nobody wants it; skip the parsing.
    } else if (j->kind == IMAGE) {
        j->ok = success && tw_image_decode(body, length, &j->image);
        if (j->ok) tw_image_fit(&j->image, s->target_height);
    } else if (success) {
        cJSON *root = cJSON_ParseWithLength((const char *)body, length);
        j->ok = cJSON_IsObject(root);
        if (j->ok) parse_emotes(field(j->kind == CHANNEL ? field(root, "emote_set") : root, "emotes"), &j->emotes, s->target_height);
        cJSON_Delete(root);
    } else {
        j->ok = j->kind == CHANNEL && j->status == 404; // no 7TV account: an empty set
    }
    free(body);
}

static unsigned __stdcall worker(void *context) {
    shared *s = context;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    AcquireSRWLockExclusive(&s->lock);
    while (!s->closed && s->workers <= WORKERS + s->busy) {
        DWORD wait;
        job *j = next_job(s, &wait);
        if (!j) {
            SleepConditionVariableSRW(&s->wake, &s->lock, wait, 0);
            continue;
        }
        s->busy++;
        ReleaseSRWLockExclusive(&s->lock);
        run_job(s, j);
        AcquireSRWLockExclusive(&s->lock);
        s->busy--;
        if (s->closed) {
            ReleaseSRWLockExclusive(&s->lock);
            job_free(j);
            AcquireSRWLockExclusive(&s->lock);
            break;
        }
        bool retry = !j->ok && is_transient(j->status) && j->attempts < MAX_ATTEMPTS;
        j->cancelled = retry && j->kind != GLOBAL && j->generation != s->generation;
        if (retry && !j->cancelled && s->queued < (int)ARRAYSIZE(s->queue)) {
            j->due = GetTickCount64() + (ULONGLONG)s->retry_ms * j->attempts * j->attempts;
            s->queue[s->queued++] = j;
            WakeConditionVariable(&s->wake); // someone has to adopt the new deadline
            continue;
        }
        s->ready_bytes += tw_image_bytes(&j->image);
        j->next = NULL;
        *s->finished_tail = j;
        s->finished_tail = &j->next;
        notify(s);
    }
    s->workers--;
    shared_release(s);
    if (SUCCEEDED(com)) CoUninitialize();
    return 0;
}

// Keeps WORKERS threads available besides those stuck in requests nobody wants anymore.
static void start_workers(shared *s, int wanted) {
    while (s->workers < (wanted < MAX_WORKERS ? wanted : MAX_WORKERS)) {
        s->workers++;
        InterlockedIncrement(&s->references);
        HANDLE thread = (HANDLE)_beginthreadex(NULL, 0, worker, s, 0, NULL);
        if (!thread) {
            s->workers--;
            InterlockedDecrement(&s->references);
            break;
        }
        CloseHandle(thread);
    }
}

#pragma endregion
#pragma region UI thread

// A temporarily degraded animation keeps its still while being refreshed.
typedef struct {
    job *job;
    tw_image image;
    ULONGLONG failed_until, last_drawn;
    ULONGLONG restore_at;
    size_t animation_bytes;
    uint64_t last_use;
    char key[];
} cached;

struct tw_emotes {
    shared *shared;
    char channel[24];
    map global, channel_emotes, twitch;
    // Catalogs replaced since the last pump, and those the last pump told the caller about.
    struct retired { struct retired *next; map emotes; } *retired, *condemned;
    bool global_loaded, global_loading, channel_loaded, channel_loading;
    bool changed;
    map cache; // key -> cached
    size_t cache_bytes, cache_limit, failed;
    uint64_t use;
};

static void free_retired(struct retired **list) {
    while (*list) {
        struct retired *next = (*list)->next;
        map_free(&(*list)->emotes, free);
        free(*list);
        *list = next;
    }
}

static void retire(tw_emotes *e, map *emotes) {
    if (emotes->count) {
        struct retired *r = malloc(sizeof *r);
        if (r) { // else leak it: handles may still be on screen
            *r = (struct retired){e->retired, *emotes};
            e->retired = r;
        }
        e->changed = true;
    } else {
        free(emotes->slots);
    }
    *emotes = (map){0};
}

static job *job_new(job_kind kind, const char *url) {
    job *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->kind = kind;
    j->wanted = UINT64_MAX;
    snprintf(j->url, sizeof j->url, "%s", url);
    return j;
}

static bool enqueue(shared *s, job *j) {
    if (!j) return false;
    AcquireSRWLockExclusive(&s->lock);
    bool room = s->queued < (int)ARRAYSIZE(s->queue);
    if (room) {
        j->generation = s->generation;
        s->queue[s->queued++] = j;
        WakeConditionVariable(&s->wake);
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (!room) job_free(j);
    return room;
}

static void load_global(tw_emotes *e) {
    if (!e->global_loaded && !e->global_loading)
        e->global_loading = enqueue(e->shared, job_new(GLOBAL, "https://7tv.io/v3/emote-sets/global"));
}

static void load_channel(tw_emotes *e) {
    char url[96];
    snprintf(url, sizeof url, "https://7tv.io/v3/users/twitch/%s", e->channel);
    if (*e->channel && !e->channel_loaded && !e->channel_loading)
        e->channel_loading = enqueue(e->shared, job_new(CHANNEL, url));
}

static void forget(tw_emotes *e, cached *c) {
    map_remove(&e->cache, c->key);
    e->cache_bytes -= tw_image_bytes(&c->image);
    e->failed -= c->failed_until != 0;
    tw_image_free(&c->image);
    free(c);
}

static void free_cached(void *value) {
    cached *c = value;
    tw_image_free(&c->image);
    free(c);
}

tw_emotes *tw_emotes_open(const char *channel_id, HWND hwnd, UINT notify_message) {
    return tw_emotes_scaled(channel_id, hwnd, notify_message, TARGET_HEIGHT);
}

tw_emotes *tw_emotes_scaled(const char *channel_id, HWND hwnd, UINT notify_message, int height) {
    tw_emotes *e = calloc(1, sizeof *e);
    shared *s = calloc(1, sizeof *s);
    if (!e || !s) {
        free(e);
        free(s);
        return NULL;
    }
    InitializeSRWLock(&s->lock);
    InitializeConditionVariable(&s->wake);
    s->references = 1;
    s->hwnd = hwnd;
    s->message = notify_message;
    s->retry_ms = RETRY_MS;
    s->target_height = height;
    s->finished_tail = &s->finished;
    e->shared = s;
    e->cache_limit = height <= 32 ? 32 << 20 : CACHE_BYTES;
    AcquireSRWLockExclusive(&s->lock);
    start_workers(s, WORKERS);
    ReleaseSRWLockExclusive(&s->lock);
    tw_emotes_room(e, channel_id);
    return e;
}

void tw_emotes_close(tw_emotes *e) {
    if (!e) return;
    shared *s = e->shared;
    AcquireSRWLockExclusive(&s->lock);
    s->closed = true;
    s->hwnd = NULL;
    while (s->queued) job_free(unqueue(s, 0));
    for (job *j = s->finished, *next; j; j = next) {
        next = j->next;
        job_free(j);
    }
    WakeAllConditionVariable(&s->wake);
    shared_release(s);
    map_free(&e->global, free);
    map_free(&e->channel_emotes, free);
    map_free(&e->twitch, free);
    free_retired(&e->retired);
    free_retired(&e->condemned);
    map_free(&e->cache, free_cached);
    free(e);
}

bool tw_emotes_need_retry(const tw_emotes *e) {
    return e && ((!e->global_loaded && !e->global_loading) ||
        (e->channel[0] && !e->channel_loaded && !e->channel_loading));
}

void tw_emotes_room(tw_emotes *e, const char *channel_id) {
    shared *s = e->shared;
    if (!channel_id || strlen(channel_id) > 20 || channel_id[strspn(channel_id, "0123456789")]) channel_id = "";
    load_global(e);
    if (strcmp(channel_id, e->channel)) {
        snprintf(e->channel, sizeof e->channel, "%s", channel_id);
        e->channel_loaded = e->channel_loading = false;
        retire(e, &e->channel_emotes);
        retire(e, &e->twitch);
        AcquireSRWLockExclusive(&s->lock);
        s->generation++;
        for (int i = s->queued; i-- > 0;) {
            if (s->queue[i]->kind == GLOBAL) continue;
            job *j = unqueue(s, i);
            if (j->kind == IMAGE) forget(e, map_get(&e->cache, j->key));
            job_free(j);
        }
        // Requests in flight can't be aborted. Their images are still good for the cache.
        start_workers(s, WORKERS + s->busy);
        if (e->changed) notify(s);
        ReleaseSRWLockExclusive(&s->lock);
    }
    load_channel(e);
}

static void fail(tw_emotes *e, cached *c, ULONGLONG until) {
    if (e->failed >= MAX_FAILED)
        for (size_t i = 0; i < e->cache.capacity;) {
            cached *old = e->cache.slots[i].value;
            if (old && old->failed_until) forget(e, old); // may move another entry into this slot
            else i++;
        }
    c->failed_until = until;
    e->failed++;
}

// Evicts least recently used images. What is on screen stays, or a view that needs more than
// the whole cache would reload forever; then new animations become stills instead.
static void store_image(tw_emotes *e, cached *c, tw_image *image) {
    ULONGLONG now = GetTickCount64();
    size_t frame = (size_t)image->width * image->height * 4;
    e->cache_bytes -= tw_image_bytes(&c->image);
    tw_image_free(&c->image);
    c->restore_at = 0;
    c->animation_bytes = 0;
    while (e->cache_bytes + tw_image_bytes(image) > e->cache_limit) {
        cached *victim = NULL;
        for (size_t i = 0; i < e->cache.capacity; i++) {
            cached *old = e->cache.slots[i].value;
            if (old && !old->job && old->image.count && now - old->last_drawn >= IN_USE_MS &&
                (!victim || old->last_use < victim->last_use)) victim = old;
        }
        if (victim) {
            forget(e, victim);
        } else if (image->count > 1) {
            c->animation_bytes = tw_image_bytes(image);
            c->restore_at = now + 10000;
            void *smaller = realloc(image->pixels, frame);
            if (!smaller) {
                tw_image_free(image);
                fail(e,c,now + 10000);
                return;
            }
            image->pixels = smaller;
            image->count = 1;
        } else {
            tw_image_free(image);
            fail(e, c, now + 5000);
            return;
        }
    }
    c->image = *image;
    *image = (tw_image){0};
    c->last_drawn = now; // it was asked for, so give it a chance to be drawn
    c->last_use = ++e->use;
    e->cache_bytes += tw_image_bytes(&c->image);
}

static void apply(tw_emotes *e, job *j, unsigned generation) {
    if (j->kind == GLOBAL) {
        e->global_loading = false;
        if (!j->ok) return; // the next tw_emotes_room tries again
        e->global_loaded = true;
        e->global = j->emotes;
        e->changed |= j->emotes.count > 0;
        j->emotes = (map){0};
    } else if (j->kind == CHANNEL) {
        if (j->generation != generation) return;
        e->channel_loading = false;
        if (!j->ok) return;
        e->channel_loaded = true;
        e->channel_emotes = j->emotes;
        e->changed |= j->emotes.count > 0;
        j->emotes = (map){0};
    } else {
        cached *c = map_get(&e->cache, j->key);
        c->job = NULL;
        if (j->ok) store_image(e, c, &j->image);
        else if (c->image.count) c->restore_at = GetTickCount64() + 60000;
        else if (j->cancelled) forget(e, c);
        else fail(e, c, GetTickCount64() + (is_transient(j->status) ? 60000 : 600000));
    }
}

bool tw_emotes_pump(tw_emotes *e) {
    shared *s = e->shared;
    AcquireSRWLockExclusive(&s->lock);
    job *finished = s->finished;
    s->finished = NULL;
    s->finished_tail = &s->finished;
    s->notified = false;
    if (s->ready_bytes >= READY_BYTES) WakeAllConditionVariable(&s->wake);
    s->ready_bytes = 0;
    ReleaseSRWLockExclusive(&s->lock);

    free_retired(&e->condemned);
    while (finished) {
        job *j = finished;
        finished = j->next;
        apply(e, j, s->generation); // written only by this thread
        job_free(j);
    }
    e->condemned = e->retired;
    e->retired = NULL;
    bool changed = e->changed;
    e->changed = false;
    return changed;
}

tw_emote *tw_emotes_lookup(tw_emotes *e, const char *token) {
    if (!token) return NULL;
    tw_emote *emote = map_get(&e->channel_emotes, token);
    return emote ? emote : map_get(&e->global, token);
}

tw_emote *tw_emotes_twitch(tw_emotes *e, const char *id) {
    size_t length = id ? strlen(id) : 0;
    if (!length || length > 128 ||
        id[strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")]) return NULL;
    tw_emote *emote = map_get(&e->twitch, id);
    if (emote || e->twitch.count >= MAX_TWITCH_EMOTES) return emote;
    char url[MAX_URL];
    // "default" serves a GIF for animated emotes and a PNG otherwise.
    snprintf(url, sizeof url, "https://static-cdn.jtvnw.net/emoticons/v2/%s/default/dark/%s", id,
             e->shared->target_height <= 28 ? "1.0" : "2.0");
    emote = emote_new(id, "twitch:", id, url, 1, false);
    if (emote && !map_set(&e->twitch, emote->name, emote, NULL)) {
        free(emote);
        emote = NULL;
    }
    return emote;
}

bool tw_emote_zero_width(const tw_emote *emote) { return emote && emote->zero_width; }
double tw_emote_aspect(const tw_emote *emote) { return emote ? emote->aspect : 1; }

static void request_image(tw_emotes *e, const tw_emote *emote) {
    shared *s = e->shared;
    size_t size = strlen(emote->key) + 1;
    cached *c = calloc(1, sizeof *c + size);
    job *j = job_new(IMAGE, emote->url), *dropped = NULL;
    if (!c || !j) {
        free(c);
        free(j);
        return;
    }
    j->key = memcpy(c->key, emote->key, size);
    j->wanted = ++e->use;

    AcquireSRWLockExclusive(&s->lock);
    if (s->queued >= MAX_QUEUED_IMAGES) {
        // The longest unwanted request has most likely scrolled away.
        int oldest = -1;
        for (int i = 0; i < s->queued; i++)
            if (s->queue[i]->kind == IMAGE && (oldest < 0 || s->queue[i]->wanted < s->queue[oldest]->wanted)) oldest = i;
        if (oldest >= 0) dropped = unqueue(s, oldest);
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (dropped) {
        cached *old = map_get(&e->cache, dropped->key);
        if (old->image.count) {
            old->job = NULL;
            old->restore_at = GetTickCount64()+10000;
        } else forget(e, old);
        job_free(dropped);
    }
    if (!map_set(&e->cache, c->key, c, NULL)) {
        free(c);
        free(j);
    } else if (enqueue(s, j)) {
        c->job = j;
    } else {
        forget(e, c);
    }
}

static void restore_animation(tw_emotes *e, const tw_emote *emote, cached *c, ULONGLONG now) {
    // Test the eviction budget first. Never re-download an animation in a
    // loop when the visible rows alone still exceed the cache.
    c->restore_at = now+10000;
    size_t needed = e->cache_bytes - tw_image_bytes(&c->image) + c->animation_bytes;
    for (size_t i=0; needed > e->cache_limit && i<e->cache.capacity; ++i) {
        cached *other = e->cache.slots[i].value;
        if (other && other!=c && !other->job && now-other->last_drawn >= IN_USE_MS)
            needed -= tw_image_bytes(&other->image);
    }
    if (needed > e->cache_limit) return;
    job *j = job_new(IMAGE,emote->url);
    if (!j) return;
    j->key = c->key;
    j->wanted = ++e->use;
    if (enqueue(e->shared,j)) c->job = j;
}

tw_frame tw_emote_frame(tw_emotes *e, tw_emote *emote, uint64_t time_ms) {
    if (!emote) return (tw_frame){0};
    ULONGLONG now = GetTickCount64();
    cached *c = map_get(&e->cache, emote->key);
    if (c && c->failed_until) {
        if (now < c->failed_until) return (tw_frame){.retry_ms=(unsigned)(c->failed_until-now)};
        forget(e, c);
        c = NULL;
    }
    if (!c) {
        request_image(e, emote);
        return (tw_frame){0};
    }
    if (c->job) {
        AcquireSRWLockExclusive(&e->shared->lock);
        c->job->wanted = ++e->use; // still visible, so ahead of what scrolled away
        ReleaseSRWLockExclusive(&e->shared->lock);
    }
    if (!c->image.count) return (tw_frame){0};
    c->last_use = ++e->use;
    c->last_drawn = now;
    const tw_image *image = &c->image;
    tw_frame frame = {.bgra=image->pixels, .width=image->width, .height=image->height};
    if (c->restore_at && !c->job) {
        if (now >= c->restore_at) restore_animation(e,emote,c,now);
        frame.retry_ms = (unsigned)(c->restore_at - now);
    }
    if (image->count > 1) {
        uint32_t t = (uint32_t)(time_ms % image->ends[image->count - 1]);
        int low = 0, high = image->count - 1;
        while (low < high) {
            int middle = (low + high) / 2;
            if (t < image->ends[middle]) high = middle;
            else low = middle + 1;
        }
        frame.bgra += (size_t)image->width * image->height * 4 * low;
        frame.next_ms = image->ends[low] - t;
    }
    return frame;
}

#pragma endregion
