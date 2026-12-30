#pragma once
#include "player.h"
#include "resolve_async.h"
#include "transcript.h"
#include "software.h"
#include "ui.h"

#define APP_CLASS L"TwitchMPV"
#define EDIT_ID 100
#define QUALITY_FIRST 500
#define QUALITY_LAST (QUALITY_FIRST+31)

enum { PLAYER_UPDATE = WM_APP+1, RESOLVED, DISPLAY_FAILED, STOPPED, VIDEO_MOVE };
enum { TIMER_OPEN = 1, TIMER_RETRY, TIMER_STABLE, TIMER_HIDE, TIMER_INFO, TIMER_LOOKUP, TIMER_CLICK, TIMER_BUFFER, TIMER_NOTICE, TIMER_SHUTDOWN };
typedef enum {
    NONE, WATCH, CLOSE_ENTRY, OPEN, PLAY, SOUND, VOLUME, LIVE, QUALITY, INFO, CHAT,
    FULL, CLOSE_INFO, RETRY, NUM_BUTTONS
} button_id;

typedef struct {
    HWND hwnd, video, chat, field, tips;
    HANDLE shutdown_thread;
    UINT dpi;
    ui_canvas canvas;
    ui_avatar *avatar;
    HBRUSH field_brush;
    HFONT normal, medium, bold, small, heading, brand;
    RECT bounds, picture, header, footer, sidebar, input, button[NUM_BUTTONS];
    WINDOWPLACEMENT saved_window;
    DWORD saved_style;
    POINT pointer;
    bool entry, chat_open, info, fullscreen, controls, minimized, closing;
    bool tools_added, expand_on_restore, switching;
    bool looking_up, delayed, mute_on_start, menu, got_pointer, saved_chat;
    button_id hover, down, focus;
    WCHAR error[300], status[300], display_name[256], title[2048], game[256], quality[96];
    tw_resolver *resolver;
    tw_stream stream;
    int selected, retries, wheel;
    ULONGLONG loaded, volume_until;
    tw_software software;
    player_surface surface;
    player *mpv;
    play_state state;
} app;

#define DIP(n) px(a->dpi, (n))

static inline bool audio_only(const app *a)
{
    return a->stream.count && a->stream.variants[a->selected].audio_only;
}

static inline bool video_visible(const app *a)
{
    return !a->entry && !a->closing && !audio_only(a) && (a->state.phase == PLAY_RUNNING || a->switching);
}

static inline bool sidebar_visible(const app *a)
{
    return !a->entry && (a->chat_open || a->info) && width(a->bounds) >= DIP(718);
}

void app_fonts(app *a, UINT dpi);
void app_layout(app *a);
void app_paint(app *a);
void app_update_tips(app *a);
void app_quality_menu(app *a);
void app_show_error(app *a, const WCHAR *description);
void app_action(app *a, int id);
void app_select(app *a, int index, bool manual);
void app_refresh(app *a);
void app_stop(app *a);
void app_lookup(app *a, const char *input);
void app_resolved(app *a);
void app_player_event(app *a);
void app_timeout(app *a, UINT_PTR id);
void app_resize_for_stream(app *a);
void app_open(app *a);
void app_close_entry(app *a);
void app_cancel_lookup(app *a);
void app_stopped(app *a);
