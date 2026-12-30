#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

// The client and the display surface live for the whole playback session, including
// quality and channel changes. No signed playlist URL is kept in application logs.
typedef struct player player;
#ifdef _WIN32
enum { OUTPUT_AUTO, OUTPUT_UPLOAD, OUTPUT_GDI };
#endif
typedef void (*player_wakeup)(void *);

typedef enum {
    PLAY_IDLE, PLAY_OPENING, PLAY_RUNNING, PLAY_ENDED, PLAY_FAILED
} play_phase;

typedef struct {
    play_phase phase;
    bool paused, buffering, muted;
    double volume;
    int64_t width, height, dropped;
    char hwdec[48], codec[48], audio[48], ao[48];
    int error;
} play_state;

// The app owns the video window (or macOS sample buffer renderer) and this surface
// until player_destroy returns.
// The mpv output thread updates these counters without visiting the main queue.
typedef struct {
    void *renderer;
#ifdef _WIN32
    // A failed hardware path requests a reload on the UI thread. The next
    // decoder instance skips that path, and a second failure falls back to GDI.
    _Atomic int fallback;
    _Atomic bool d3d, hidden;
    _Atomic unsigned device_resets;
    struct tw_software *software;
    player_wakeup on_failure;
#endif
    _Atomic uint64_t frames, direct_frames, skipped;
} player_surface;

player *player_create(player_surface *surface, int *error);
void player_set_wakeup(player *p, player_wakeup wake, void *ctx);
void player_load(player *p, const char *url, bool audio_only);
void player_stop(player *p);
#ifdef _WIN32
void player_reset_video(player *p);
#endif
void player_pause(player *p, bool pause);
void player_mute(player *p, bool mute);
void player_volume(player *p, double volume);
play_state player_drain(player *p);

void player_destroy(player *p);
