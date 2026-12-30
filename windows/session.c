// Stream selection is separate from the lifetime of the mpv core and chat.
// A re-resolution replaces the signed URLs as a group. No network or player
// shutdown operation is allowed to hold the Win32 window procedure.
#include "app.h"
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void wakeup(void *hwnd)
{
    PostMessageW(hwnd, PLAYER_UPDATE, 0, 0);
}

static void display_failed(void *surface)
{
    PostMessageW(surface, DISPLAY_FAILED, 0, 0);
}

void app_show_error(app *a, const WCHAR *description)
{
    if (a->entry) {
        swprintf(a->error, COUNT(a->error), L"%ls", description);
        SetFocus(a->field);
        SendMessageW(a->field, EM_SETSEL, 0, -1);
        InvalidateRect(a->hwnd, NULL, FALSE);
        return;
    }
    swprintf(a->status, COUNT(a->status), L"%ls", description);
    if (a->state.phase == PLAY_RUNNING) {
        // Refresh failure should never interrupt a playable stream.
        a->status[0] = 0;
        swprintf(a->error, COUNT(a->error), L"%ls", description);
        SetTimer(a->hwnd, TIMER_NOTICE, 5000, NULL);
        InvalidateRect(a->hwnd, &a->header, FALSE);
        InvalidateRect(a->hwnd, &a->footer, FALSE);
    } else {
        a->state.phase = PLAY_FAILED;
        app_layout(a);
    }
}

static void failed(app *a, const WCHAR *message);

static void lookup_failed(app *a, const WCHAR *description, bool retryable)
{
    if (retryable && !a->entry &&
        (a->state.phase == PLAY_FAILED || a->state.phase == PLAY_ENDED))
        failed(a, description);
    else app_show_error(a, description);
}

void app_cancel_lookup(app *a)
{
    resolver_cancel(a->resolver);
    KillTimer(a->hwnd, TIMER_LOOKUP);
    a->looking_up = false;
}

void app_lookup(app *a, const char *input)
{
    char login[26];
    if (a->closing || a->looking_up) return;
    if (!tw_login(input, login)) {
        app_show_error(a, L"Enter a Twitch channel link or name, such as twitch.tv/twitch.");
        return;
    }
    KillTimer(a->hwnd, TIMER_RETRY);
    if (!resolver_start(a->resolver, login, !a->avatar || strcmp(login, a->stream.login))) {
        lookup_failed(a, L"Couldn’t open this channel. Try again in a moment.", true);
        return;
    }
    a->looking_up = true;
    a->error[0] = 0;
    if (!a->entry) wcscpy(a->status, L"Refreshing stream…");
    SetTimer(a->hwnd, TIMER_LOOKUP, 30000, NULL);
    app_layout(a);
}

void app_refresh(app *a)
{
    if (a->stream.count && !a->entry) app_lookup(a, a->stream.login);
}

static int match_quality(const app *a, const tw_stream *next)
{
    if (!a->stream.count) return 0;
    const tw_variant *last = &a->stream.variants[a->selected];
    for (int i = 0; i < next->count; i++) {
        const tw_variant *v = next->variants+i;
        if ((last->source && v->source) || (last->audio_only && v->audio_only) ||
            !strcmp(last->label,v->label)) return i;
    }
    if (!last->audio_only && !last->source && last->height)
        for (int i = 0; i < next->count; ++i)
            if (next->variants[i].height > 0 && next->variants[i].height <= last->height) return i;
    return 0;
}

static void adopt_stream(app *a, tw_stream *stream)
{
    bool first = !a->stream.count;
    bool changed = first || strcmp(stream->login, a->stream.login);
    int index = match_quality(a, stream);
    if (!a->mpv) {
        int error;
        a->surface.renderer = a->video;
        a->surface.on_failure = display_failed;
        a->mpv = player_create(&a->surface, &error);
        if (!a->mpv) {
            app_show_error(a, L"Couldn’t start mpv. Check that your audio and graphics drivers are available.");
            return;
        }
        player_set_wakeup(a->mpv, wakeup, a->hwnd);
        if (a->mute_on_start) player_mute(a->mpv,true);
    }
    if (changed) {
        // A new channel may have a different codec, or the user's GPU may
        // have recovered. Try it once here, never on a timed re-resolution.
        if (!first && atomic_exchange(&a->surface.fallback,OUTPUT_AUTO)!=OUTPUT_AUTO) {
            player_reset_video(a->mpv);
            atomic_store(&a->surface.device_resets,0);
        }
        ui_avatar_free(a->avatar);
        a->avatar = NULL;
        a->retries = 0;
        a->info = false;
        KillTimer(a->hwnd, TIMER_INFO);
    }
    tw_stream_free(&a->stream);
    a->stream = *stream;
    *stream = (tw_stream){0};
    WIDE(a->display_name, a->stream.display_name);
    WIDE(a->game, a->stream.game);
    WIDE(a->title, a->stream.title);
    WCHAR caption[320];
    swprintf(caption, COUNT(caption), L"%ls — twitch.mpv", a->display_name);
    SetWindowTextW(a->hwnd, caption);
    a->entry = false;
    if (changed) a->state.phase = PLAY_IDLE;
    a->error[0] = 0;
    a->hover = a->down = a->focus = NONE;
    SetFocus(a->hwnd);
    if (changed) transcript_join(a->chat, a->stream.login, a->stream.channel_id);
    if (first) app_resize_for_stream(a);
    app_select(a, index, false);
}

void app_resolved(app *a)
{
    tw_result *result = resolver_take(a->resolver);
    if (result) {
        KillTimer(a->hwnd, TIMER_LOOKUP);
        a->looking_up = false;
        if (result->stream.count) adopt_stream(a, &result->stream);
        else {
            WCHAR error[256];
            WIDE(error, result->error);
            lookup_failed(a, error[0] ? error : L"Couldn’t load the stream. Please try again.", result->retryable);
        }
        tw_stream_free(&result->stream);
        free(result);
    }
    size_t size;
    unsigned char *data = resolver_take_avatar(a->resolver, &size);
    if (data) {
        ui_avatar *photo = ui_avatar_load(data, size);
        free(data);
        if (photo) {
            ui_avatar_free(a->avatar);
            a->avatar = photo;
            InvalidateRect(a->hwnd, &a->header, FALSE);
            if (audio_only(a)) InvalidateRect(a->hwnd, &a->picture, FALSE);
        }
    }
}

void app_select(app *a, int index, bool manual)
{
    if (!a->mpv || index < 0 || index >= a->stream.count || a->closing) return;
    if (manual) {
        a->retries = 0;
        if (a->looking_up) app_cancel_lookup(a);
    }
    a->switching = a->state.phase == PLAY_RUNNING && !audio_only(a)
        && !a->stream.variants[index].audio_only && atomic_load(&a->surface.d3d);
    a->selected = index;
    tw_variant *v = a->stream.variants+index;
    WIDE(a->quality, v->label);
    WCHAR *source = wcsstr(a->quality, L" (Source)");
    if (source) *source = 0;
    if (!a->quality[0]) wcscpy(a->quality, L"Source");
    a->loaded = GetTickCount64();
    a->delayed = false;
    a->status[0] = 0;
    KillTimer(a->hwnd, TIMER_STABLE);
    KillTimer(a->hwnd, TIMER_RETRY);
    KillTimer(a->hwnd, TIMER_BUFFER);
    SetTimer(a->hwnd, TIMER_OPEN, 25000, NULL);
    a->state.phase = PLAY_OPENING;
    if (!a->switching) a->state.width = a->state.height = 0;
    a->state.dropped = 0;
    a->state.paused = a->state.buffering = false;
    a->state.codec[0] = a->state.hwdec[0] = 0;
    player_load(a->mpv, v->url, v->audio_only);
    app_layout(a);
    // Also covers the rare case where mpv rejected the command synchronously.
    PostMessageW(a->hwnd, PLAYER_UPDATE, 0, 0);
}

static void failed(app *a, const WCHAR *message)
{
    KillTimer(a->hwnd, TIMER_OPEN);
    KillTimer(a->hwnd, TIMER_STABLE);
    KillTimer(a->hwnd, TIMER_BUFFER);
    static const UINT delays[] = {1500, 5000, 15000, 30000};
    a->switching = false;
    bool again = !a->entry && !a->looking_up && a->retries < (int)COUNT(delays);
    swprintf(a->status, COUNT(a->status), L"%.256ls%ls", message, again ? L" Reconnecting…" : L"");
    if (again) SetTimer(a->hwnd, TIMER_RETRY, delays[a->retries++], NULL);
    app_layout(a);
}

void app_player_event(app *a)
{
    if (!a->mpv || a->closing) return;
    play_state old = a->state;
    play_state s = player_drain(a->mpv);
    // A timeout may already have stopped this generation.
    if (s.phase == PLAY_IDLE && old.phase == PLAY_FAILED) return;
    if (GetTickCount64() < a->volume_until && s.volume != old.volume) s.volume = old.volume;
    if (a->switching && s.phase == PLAY_OPENING && !s.width) {
        s.width = old.width;
        s.height = old.height;
    }
    a->state = s;
    if (s.paused && s.phase == PLAY_RUNNING) a->delayed = true;
    if (s.phase == PLAY_RUNNING && old.phase != PLAY_RUNNING) {
        a->switching = false;
        a->status[0] = 0;
        KillTimer(a->hwnd, TIMER_OPEN);
        SetTimer(a->hwnd, TIMER_STABLE, 45000, NULL);
    }
    if (s.buffering && !s.paused && (!old.buffering || old.paused))
        SetTimer(a->hwnd, TIMER_BUFFER, 25000, NULL);
    else if (!s.buffering || s.paused) KillTimer(a->hwnd, TIMER_BUFFER);
    if (s.phase != old.phase && (s.phase == PLAY_FAILED || s.phase == PLAY_ENDED)) {
        failed(a, s.phase == PLAY_FAILED ? L"Playback stopped." : L"The stream ended.");
    } else if (s.phase != old.phase || old.width != s.width || old.height != s.height) {
        app_layout(a);
    } else if (!a->entry && (old.paused != s.paused || old.muted != s.muted ||
               old.buffering != s.buffering || old.volume != s.volume)) {
        InvalidateRect(a->hwnd, &a->footer, FALSE);
    }
}

void app_timeout(app *a, UINT_PTR id)
{
    KillTimer(a->hwnd, id);
    switch (id) {
    case TIMER_LOOKUP:
        if (a->looking_up) {
            app_cancel_lookup(a);
            lookup_failed(a, L"Twitch took too long to respond. Try again.", true);
        }
        break;
    case TIMER_NOTICE:
        if (!a->entry) {
            a->error[0] = 0;
            InvalidateRect(a->hwnd, &a->header, FALSE);
            InvalidateRect(a->hwnd, &a->footer, FALSE);
        }
        break;
    case TIMER_RETRY: app_refresh(a); break;
    case TIMER_STABLE:
        a->retries = 0;
        atomic_store(&a->surface.device_resets,0);
        break;
    case TIMER_OPEN: case TIMER_BUFFER:
        if (a->mpv && ((id == TIMER_OPEN && a->state.phase == PLAY_OPENING) ||
            (id == TIMER_BUFFER && a->state.buffering && !a->state.paused))) {
            player_stop(a->mpv);
            a->state.phase = PLAY_FAILED;
            failed(a, L"The stream timed out.");
        }
        break;
    }
}

static unsigned __stdcall shutdown_player(void *opaque)
{
    app *a = opaque;
    player_destroy(a->mpv);
    PostMessageW(a->hwnd, STOPPED, 0, 0);
    return 0;
}

void app_stop(app *a)
{
    if (a->closing) return;
    a->closing = true;
    for (int i = TIMER_OPEN; i <= TIMER_NOTICE; ++i) KillTimer(a->hwnd, i);
    ShowWindow(a->hwnd, SW_HIDE);
    resolver_close(a->resolver);
    a->resolver = NULL;
    transcript_active(a->chat, false);
    if (!a->mpv) { app_stopped(a); return; }
    // DXGI can send window messages from its render thread during teardown.
    // Keep pumping until mpv has released the video HWND and our surface.
    a->shutdown_thread = (HANDLE)_beginthreadex(NULL, 0, shutdown_player, a, 0, NULL);
    if (!a->shutdown_thread) shutdown_player(a);
}

void app_stopped(app *a)
{
    if (!a->closing) return;
    if (a->shutdown_thread) {
        // STOPPED can be delivered before the CRT has detached the thread.
        if (WaitForSingleObject(a->shutdown_thread, 0) == WAIT_TIMEOUT) {
            SetTimer(a->hwnd, TIMER_SHUTDOWN, 15, NULL);
            return;
        }
        KillTimer(a->hwnd, TIMER_SHUTDOWN);
        CloseHandle(a->shutdown_thread);
        a->shutdown_thread = NULL;
    }
    a->mpv = NULL;
    struct transcript *pane = transcript_detach(a->chat);
    DestroyWindow(a->hwnd);
    transcript_release(pane);
}
