#include "player.h"

#include <mpv/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct player {
    mpv_handle *mpv;
    player_surface *surface;
    uint64_t generation;
    bool awaiting_reply, active;
    play_state state;
};

static const char *const options[][2] = {
    {"config", "no"}, {"terminal", "no"}, {"vo", "twitch"},
#ifdef _WIN32
    {"hwdec", "d3d11va"},
#else
    {"hwdec", "videotoolbox,videotoolbox-copy"},
#endif
    {"idle", "yes"}, {"keep-open", "no"}, {"osd-level", "0"},
    {"input-default-bindings", "no"}, {"input-vo-keyboard", "no"},
    {"audio-display", "no"}, {"sub-auto", "no"}, {"audio-file-auto", "no"},
    {"tls-verify", "yes"}, {"network-timeout", "10"},
    {"cache", "yes"}, {"cache-secs", "6"}, {"cache-pause-wait", "0.5"},
    {"demuxer-max-bytes", "16MiB"}, {"demuxer-max-back-bytes", "2MiB"},
    {"demuxer-lavf-o", "live_start_index=-2"},
    {"demuxer-lavf-analyzeduration", "0.6"},
};

enum observation { PAUSE = 1, BUFFERING, MUTE, VOLUME, WIDTH, HEIGHT, DROPPED, HWDEC, CODEC, AUDIO, AO };

player *player_create(player_surface *surface, int *error)
{
    player *p = calloc(1, sizeof(*p));
    *error = MPV_ERROR_NOMEM;
    if (!p) return NULL;
    p->surface = surface;
    p->mpv = mpv_create();
    if (!p->mpv) goto fail;
    for (size_t i = 0; i < sizeof(options) / sizeof(*options); ++i) {
        *error = mpv_set_option_string(p->mpv, options[i][0], options[i][1]);
        if (*error < 0) {
            fprintf(stderr, "mpv option %s: %s\n", options[i][0], mpv_error_string(*error));
            goto fail;
        }
    }
    int64_t wid = (intptr_t)surface;
    *error = mpv_set_option(p->mpv, "wid", MPV_FORMAT_INT64, &wid);
    if (*error < 0) goto fail;
    *error = mpv_initialize(p->mpv);
    if (*error < 0) goto fail;
    mpv_observe_property(p->mpv, PAUSE, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(p->mpv, BUFFERING, "paused-for-cache", MPV_FORMAT_FLAG);
    mpv_observe_property(p->mpv, MUTE, "mute", MPV_FORMAT_FLAG);
    mpv_observe_property(p->mpv, VOLUME, "volume", MPV_FORMAT_DOUBLE);
    mpv_observe_property(p->mpv, WIDTH, "width", MPV_FORMAT_INT64);
    mpv_observe_property(p->mpv, HEIGHT, "height", MPV_FORMAT_INT64);
    mpv_observe_property(p->mpv, DROPPED, "frame-drop-count", MPV_FORMAT_INT64);
    mpv_observe_property(p->mpv, HWDEC, "hwdec-current", MPV_FORMAT_STRING);
    mpv_observe_property(p->mpv, CODEC, "video-format", MPV_FORMAT_STRING);
    mpv_observe_property(p->mpv, AUDIO, "audio-codec-name", MPV_FORMAT_STRING);
    mpv_observe_property(p->mpv, AO, "current-ao", MPV_FORMAT_STRING);
    return p;
fail:
    if (p->mpv) mpv_terminate_destroy(p->mpv);
    free(p);
    return NULL;
}

void player_set_wakeup(player *p, player_wakeup wake, void *ctx)
{
    mpv_set_wakeup_callback(p->mpv, wake, ctx);
}

void player_pause(player *p, bool pause)
{
    int flag = pause;
    mpv_set_property_async(p->mpv, 0, "pause", MPV_FORMAT_FLAG, &flag);
}

void player_mute(player *p, bool mute)
{
    int flag = mute;
    mpv_set_property_async(p->mpv, 0, "mute", MPV_FORMAT_FLAG, &flag);
}

void player_volume(player *p, double volume)
{
    mpv_set_property_async(p->mpv, 0, "volume", MPV_FORMAT_DOUBLE, &volume);
}

void player_load(player *p, const char *url, bool audio_only)
{
    const char *local = audio_only ? "vid=no" : "vid=auto";
#ifdef _WIN32
    if (!audio_only && atomic_load(&p->surface->fallback) != OUTPUT_AUTO)
        local = "vid=auto,hwdec=no";
#endif
    const char *cmd[] = {"loadfile", url, "replace", "-1", local, NULL};
    p->active = false;
    p->state.phase = PLAY_OPENING;
    p->state.error = 0;
    p->state.buffering = false;
    player_pause(p, false);
    int rc = mpv_command_async(p->mpv, ++p->generation, cmd);
    p->awaiting_reply = rc >= 0;
    if (rc < 0) {
        p->state.phase = PLAY_FAILED;
        p->state.error = rc;
    }
}

#ifdef _WIN32
void player_reset_video(player *p)
{
    // loadfile alone reuses a failed VO. Disable the old video track first.
    // mpv dispatches the next async load in order, and that load explicitly
    // restores vid=auto. This keeps the UI free to service DXGI messages.
    const char *cmd[] = {"set", "vid", "no", NULL};
    mpv_command_async(p->mpv, 0, cmd);
}
#endif

void player_stop(player *p)
{
    const char *cmd[] = {"stop", NULL};
    ++p->generation;
    p->active = p->awaiting_reply = false;
    p->state.phase = PLAY_IDLE;
    mpv_command_async(p->mpv, 0, cmd);
}

static void observe(play_state *s, uint64_t id, const mpv_event_property *prop)
{
    const void *value = prop->data;
    switch (id) {
    case PAUSE: s->paused = value && *(const int *)value; break;
    case BUFFERING: s->buffering = value && *(const int *)value; break;
    case MUTE: s->muted = value && *(const int *)value; break;
    case VOLUME: if (value) s->volume = *(const double *)value; break;
    case WIDTH: s->width = value ? *(const int64_t *)value : 0; break;
    case HEIGHT: s->height = value ? *(const int64_t *)value : 0; break;
    case DROPPED: s->dropped = value ? *(const int64_t *)value : 0; break;
    case HWDEC: case CODEC: case AUDIO: case AO:
        snprintf(id == HWDEC ? s->hwdec : id == CODEC ? s->codec : id == AUDIO ? s->audio : s->ao,
                 sizeof(s->hwdec), "%s",
                 value ? *(const char *const *)value : "");
        break;
    }
}

play_state player_drain(player *p)
{
    play_state *s = &p->state;
    for (;;) {
        const mpv_event *e = mpv_wait_event(p->mpv, 0);
        switch (e->event_id) {
        case MPV_EVENT_NONE: return *s;
        case MPV_EVENT_PROPERTY_CHANGE:
            observe(s, e->reply_userdata, e->data);
            break;
        case MPV_EVENT_COMMAND_REPLY:
            if (e->reply_userdata == p->generation && p->awaiting_reply) {
                p->awaiting_reply = false;
                if (e->error < 0) {
                    s->phase = PLAY_FAILED;
                    s->error = e->error;
                }
            }
            break;
        case MPV_EVENT_START_FILE:
            // A replace can leave the previous stream's events in the queue.
            // Accept playback changes only after the new load command and start.
            if (!p->awaiting_reply && s->phase == PLAY_OPENING) p->active = true;
            break;
        case MPV_EVENT_PLAYBACK_RESTART:
            if (p->active) s->phase = PLAY_RUNNING;
            break;
        case MPV_EVENT_END_FILE: {
            const mpv_event_end_file *end = e->data;
            if (!p->active || end->reason == MPV_END_FILE_REASON_STOP) break;
            if (end->reason == MPV_END_FILE_REASON_REDIRECT) break;
            p->active = false;
            s->phase = end->reason == MPV_END_FILE_REASON_ERROR ? PLAY_FAILED : PLAY_ENDED;
            s->error = end->error;
            break;
        }
        default: break;
        }
    }
}

void player_destroy(player *p)
{
    if (!p) return;
    mpv_set_wakeup_callback(p->mpv, NULL, NULL);
    mpv_terminate_destroy(p->mpv);
    free(p);
}
