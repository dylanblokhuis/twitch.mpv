#include "resolve_async.h"
#include "http.h"
#include "display.h"
#include <process.h>
#include <stdlib.h>
#include <string.h>

struct tw_resolver {
    HWND hwnd;
    UINT update;
    SRWLOCK lock;
    unsigned generation;
    LONG refs;
    unsigned workers;
    struct work *pending;
    tw_result *result;
    unsigned char *avatar;
    size_t size;
};

struct work {
    tw_resolver *resolver;
    unsigned generation;
    bool want_avatar;
    char login[26];
};

static void release(tw_resolver *r)
{
    if (!InterlockedDecrement(&r->refs)) free(r);
}

static void run_job(struct work *job)
{
    tw_resolver *r = job->resolver;
    tw_result *result = calloc(1, sizeof(*result));
    if (result) tw_resolve_playback(job->login, &result->stream, result->error,
                                    tw_display_has_hevc(), &result->retryable);
    char avatar[2048] = "";
    AcquireSRWLockExclusive(&r->lock);
    if (r->hwnd && job->generation == r->generation) {
        if (result && job->want_avatar) strcpy(avatar, result->stream.avatar_url);
        r->result = result;
        result = NULL;
        PostMessageW(r->hwnd, r->update, 0, 0);
    }
    ReleaseSRWLockExclusive(&r->lock);
    if (result) {
        tw_stream_free(&result->stream);
        free(result);
    }
    // Never hold up playback on an optional profile photo.
    static const char cdn[] = "https://static-cdn.jtvnw.net/";
    if (!strncmp(avatar, cdn, sizeof cdn-1)) {
        int status = 0;
        size_t length = 0;
        unsigned char *data = tw_http(avatar, NULL, NULL, 512*1024, &length, &status);
        AcquireSRWLockExclusive(&r->lock);
        if (data && status == 200 && r->hwnd && job->generation == r->generation) {
            r->avatar = data;
            r->size = length;
            data = NULL;
            PostMessageW(r->hwnd, r->update, 0, 0);
        }
        ReleaseSRWLockExclusive(&r->lock);
        free(data);
    }
}

// Synchronous WinHTTP handles belong to the thread in each request. When the
// user keeps changing channels, retain only the newest waiting job. The first
// available worker picks it up without cancelling a handle from another thread.
static unsigned __stdcall resolve(void *opaque)
{
    struct work *job = opaque;
    tw_resolver *r = job->resolver;
    while (job) {
        run_job(job);
        free(job);
        AcquireSRWLockExclusive(&r->lock);
        job = r->pending;
        r->pending = NULL;
        if (!job) --r->workers;
        ReleaseSRWLockExclusive(&r->lock);
    }
    release(r);
    return 0;
}

tw_resolver *resolver_create(HWND hwnd, UINT update)
{
    tw_resolver *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    r->hwnd = hwnd;
    r->update = update;
    r->refs = 1;
    InitializeSRWLock(&r->lock);
    return r;
}

void resolver_cancel(tw_resolver *r)
{
    if (!r) return;
    AcquireSRWLockExclusive(&r->lock);
    r->generation++;
    free(r->pending);
    r->pending = NULL;
    if (r->result) {
        tw_stream_free(&r->result->stream);
        free(r->result);
        r->result = NULL;
    }
    free(r->avatar);
    r->avatar = NULL;
    r->size = 0;
    ReleaseSRWLockExclusive(&r->lock);
}

bool resolver_start(tw_resolver *r, const char *login, bool avatar)
{
    if (!r) return false;
    resolver_cancel(r);
    struct work *job = calloc(1, sizeof(*job));
    if (!job) return false;
    if (!tw_login(login, job->login)) { free(job); return false; }
    job->want_avatar = avatar;
    job->resolver = r;
    AcquireSRWLockExclusive(&r->lock);
    job->generation = r->generation;
    if (r->workers >= 3) {
        r->pending = job;
        ReleaseSRWLockExclusive(&r->lock);
        return true;
    }
    ++r->workers;
    ReleaseSRWLockExclusive(&r->lock);
    InterlockedIncrement(&r->refs);
    HANDLE thread = (HANDLE)_beginthreadex(NULL, 0, resolve, job, 0, NULL);
    if (!thread) {
        AcquireSRWLockExclusive(&r->lock);
        --r->workers;
        ReleaseSRWLockExclusive(&r->lock);
        free(job);
        release(r);
        return false;
    }
    CloseHandle(thread);
    return true;
}

tw_result *resolver_take(tw_resolver *r)
{
    AcquireSRWLockExclusive(&r->lock);
    tw_result *result = r->result;
    r->result = NULL;
    ReleaseSRWLockExclusive(&r->lock);
    return result;
}

unsigned char *resolver_take_avatar(tw_resolver *r, size_t *length)
{
    AcquireSRWLockExclusive(&r->lock);
    unsigned char *bytes = r->avatar;
    *length = r->size;
    r->avatar = NULL;
    r->size = 0;
    ReleaseSRWLockExclusive(&r->lock);
    return bytes;
}

void resolver_close(tw_resolver *r)
{
    if (!r) return;
    AcquireSRWLockExclusive(&r->lock);
    r->hwnd = NULL;
    ReleaseSRWLockExclusive(&r->lock);
    resolver_cancel(r);
    release(r);
}
