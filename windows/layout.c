#include "app.h"
#include <commctrl.h>
#include <stdio.h>
#include <string.h>

void app_fonts(app *a, UINT dpi)
{
    DeleteObject(a->normal);
    DeleteObject(a->medium);
    DeleteObject(a->small);
    DeleteObject(a->bold);
    DeleteObject(a->heading);
    DeleteObject(a->brand);
    if (!dpi) return;
    a->dpi = dpi;
    a->normal = ui_font(dpi, 16, FW_NORMAL);
    a->medium = ui_font(dpi, 14, FW_SEMIBOLD);
    a->small = ui_font(dpi, 13, FW_NORMAL);
    a->bold = ui_font(dpi, 13, FW_BOLD);
    a->heading = ui_font(dpi, 16, FW_BOLD);
    a->brand = ui_font(dpi, 32, FW_BOLD);
    SendMessageW(a->field, WM_SETFONT, (WPARAM)a->normal, FALSE);
    transcript_dpi(a->chat, dpi);
}

static void child(HWND hwnd, RECT target, bool visible)
{
    if (!hwnd) return;
    if (!visible) {
        if (GetWindowLongW(hwnd, GWL_STYLE) & WS_VISIBLE) ShowWindow(hwnd, SW_HIDE);
        return;
    }
    RECT old;
    GetWindowRect(hwnd, &old);
    MapWindowPoints(NULL, GetParent(hwnd), (POINT *)&old, 2);
    if (!EqualRect(&old, &target) || !(GetWindowLongW(hwnd, GWL_STYLE) & WS_VISIBLE))
        SetWindowPos(hwnd, NULL, target.left, target.top, width(target), height(target),
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void entry_layout(app *a)
{
    int w = smaller(width(a->bounds)-DIP(42), DIP(526));
    int x = midx(a->bounds) - w/2;
    int y = midy(a->bounds) + DIP(7);
    int h = DIP(48), watch = DIP(110);
    a->input = box(x, y, w-watch-DIP(10), h);
    a->button[WATCH] = box(x+w-watch, y, watch, h);
    if (a->stream.count) a->button[CLOSE_ENTRY] = box(width(a->bounds)-DIP(52), DIP(12), DIP(38), DIP(38));
    HDC dc = GetDC(a->field);
    HFONT old = SelectObject(dc, a->normal);
    TEXTMETRICW fm;
    GetTextMetricsW(dc, &fm);
    SelectObject(dc, old);
    ReleaseDC(a->field, dc);
    RECT field = box(x+DIP(42), y+(h-fm.tmHeight)/2, width(a->input)-DIP(53), fm.tmHeight+DIP(2));
    child(a->field, field, true);
}

static void playback_layout(app *a)
{
    int side = sidebar_visible(a) ? clamp(width(a->bounds)*27/100, DIP(290), DIP(390)) : 0;
    int w = width(a->bounds)-side, h = height(a->bounds);
    bool show = !a->fullscreen || a->controls || a->info;
    int head = a->fullscreen ? 0 : DIP(62);
    int foot = show ? DIP(54) : 0;
    a->header = box(0,0,w,head);
    a->picture = box(0,head,w,larger(1,h-head-foot));
    a->footer = box(0,h-foot,w,foot);
    a->sidebar = box(w,0,side,h);
    if (head) a->button[OPEN] = box(w-DIP(98), (head-DIP(34))/2, DIP(82), DIP(34));
    if (side && a->info)
        a->button[CLOSE_INFO] = center(width(a->bounds)-DIP(25), DIP(24), DIP(32), DIP(32));
    if (foot) {
        int y = midy(a->footer), s = DIP(36);
        a->button[PLAY] = center(DIP(29), y, s, s);
        a->button[SOUND] = center(DIP(70), y, s, s);
        if (w >= DIP(490)) a->button[VOLUME] = center(DIP(139), y, DIP(86), s);
        a->button[FULL] = center(w-DIP(29), y, s, s);
        a->button[CHAT] = center(w-DIP(70), y, s, s);
        a->button[INFO] = center(w-DIP(111), y, s, s);
        HDC dc = GetDC(a->hwnd);
        int q = clamp(ui_measure(dc, a->medium, a->quality)+DIP(46), DIP(84), DIP(175));
        ReleaseDC(a->hwnd, dc);
        int x = w-DIP(140)-q;
        a->button[QUALITY] = box(x, y-DIP(17), q, DIP(34));
        int left = w >= DIP(490) ? DIP(200) : DIP(96);
        if (x-left > DIP(60))
            a->button[LIVE] = box(left, y-DIP(17), smaller(DIP(100),x-left-DIP(2)), DIP(34));
    }
    if (!a->looking_up && (a->state.phase == PLAY_ENDED || a->state.phase == PLAY_FAILED))
        a->button[RETRY] = center(w/2, midy(a->picture)+DIP(32), DIP(106), DIP(36));
    RECT r = a->picture;
    if (a->state.width > 0 && a->state.height > 0) {
        int video_height = MulDiv(w, (int)a->state.height, (int)a->state.width);
        if (video_height <= height(r)) r = center(w/2, midy(r), w, larger(1,video_height));
        else {
            int video_width = MulDiv(height(r), (int)a->state.width, (int)a->state.height);
            r = center(w/2, midy(r), larger(1,video_width), height(r));
        }
    }
    bool direct3d = atomic_load(&a->surface.d3d);
    child(a->video, r, video_visible(a) && direct3d);
    child(a->software.window, r, video_visible(a) && !direct3d);
    bool chat = side && !a->info;
    transcript_active(a->chat, chat && !a->minimized);
    child(a->chat, a->sidebar, chat);
}

void app_layout(app *a)
{
    atomic_store(&a->surface.hidden, a->minimized || a->entry);
    if (!a->field || a->closing || a->minimized) return;
    GetClientRect(a->hwnd, &a->bounds);
    memset(a->button, 0, sizeof(a->button));
    if (a->entry) {
        transcript_active(a->chat, false);
        ShowWindow(a->chat, SW_HIDE);
        ShowWindow(a->video, SW_HIDE);
        ShowWindow(a->software.window, SW_HIDE);
        entry_layout(a);
    } else {
        ShowWindow(a->field, SW_HIDE);
        playback_layout(a);
    }
    if (a->focus && IsRectEmpty(a->button+a->focus)) a->focus = NONE;
    if (a->hover && IsRectEmpty(a->button+a->hover)) a->hover = NONE;
    app_update_tips(a);
    InvalidateRect(a->hwnd, NULL, FALSE);
}

static bool hot(const app *a, button_id id)
{
    return a->hover == id || a->down == id || a->focus == id;
}

static void action_bg(app *a, HDC dc, button_id id, bool filled)
{
    RECT r = a->button[id];
    if (IsRectEmpty(&r)) return;
    if (a->focus == id) ui_round(dc, inset(r,-DIP(2),-DIP(2)), DIP(9), ACCENT);
    if (filled || hot(a,id))
        ui_round(dc, r, DIP(7), a->down == id ? RGB24(0x41414A) : hot(a,id) ? HOVER : FIELD);
}

static void icon(app *a, HDC dc, button_id id, ui_icon symbol, int size, COLORREF color)
{
    RECT r = a->button[id];
    if (IsRectEmpty(&r)) return;
    action_bg(a, dc, id, false);
    ui_symbol(dc, symbol, midx(r), midy(r), DIP(size), color);
}

static void text_button(app *a, HDC dc, button_id id, ui_icon symbol, const WCHAR *text)
{
    RECT r = a->button[id];
    if (IsRectEmpty(&r)) return;
    action_bg(a, dc, id, true);
    int x = midx(r) - (ui_measure(dc, a->medium, text) + DIP(24))/2;
    ui_symbol(dc, symbol, x+DIP(8), midy(r), DIP(17), FORE);
    r.left = x+DIP(24);
    ui_text(dc, r, a->medium, FORE, text, DT_LEFT);
}

static void paint_entry(app *a, HDC dc)
{
    ui_fill(dc, a->bounds, BG);
    int brand = ui_measure(dc, a->brand, L"twitch.mpv");
    int x = midx(a->bounds) - (brand+DIP(56))/2;
    int y = midy(a->bounds) - DIP(46);
    ui_symbol(dc, ICON_MARK, x+DIP(23), y+DIP(3), DIP(47), ACCENT);
    ui_text(dc, box(x+DIP(56), y-DIP(26), brand+DIP(3), DIP(52)), a->brand, FORE, L"twitch.mpv", DT_LEFT);
    COLORREF border = a->error[0] ? ERROR_COLOR :
        GetFocus() == a->field ? ACCENT : RGB24(0x494950);
    ui_round(dc, a->input, DIP(10), border);
    ui_round(dc, inset(a->input, DIP(1), DIP(1)), DIP(9), FIELD);
    ui_symbol(dc, ICON_LINK, a->input.left+DIP(22), midy(a->input), DIP(19), MUTED);
    RECT r = a->button[WATCH];
    if (a->focus == WATCH) ui_round(dc, inset(r,-DIP(3),-DIP(3)), DIP(12), FORE);
    COLORREF ink = RGB24(0x201534);
    ui_round(dc, r, DIP(10), a->looking_up ? RGB24(0x8B77B8) :
             a->down == WATCH ? RGB24(0xA186EF) : hot(a,WATCH) ? RGB24(0xC6B0FF) : ACCENT);
    if (a->looking_up) ui_text(dc, r, a->medium, ink, L"Opening…", DT_CENTER);
    else {
        ui_symbol(dc, ICON_PLAY, r.left+DIP(27), midy(r), DIP(16), ink);
        r.left += DIP(44);
        ui_text(dc, r, a->heading, ink, L"Watch", DT_LEFT);
    }
    if (a->error[0]) {
        RECT notice = {a->input.left, r.bottom+DIP(9), r.right, a->bounds.bottom-DIP(2)};
        HFONT old = SelectObject(dc, a->small);
        SetTextColor(dc, ERROR_COLOR);
        DrawTextW(dc, a->error, -1, &notice, DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, old);
    }
    icon(a, dc, CLOSE_ENTRY, ICON_CLOSE, 18, MUTED);
}

static void paint_header(app *a, HDC dc)
{
    RECT r = a->header;
    if (IsRectEmpty(&r)) return;
    ui_fill(dc, r, BG);
    ui_avatar_paint(dc, a->avatar, center(DIP(35), midy(r), DIP(38), DIP(38)));
    int x = DIP(66), right = a->button[OPEN].left - DIP(12);
    int name_w = smaller(right-x, ui_measure(dc, a->heading, a->display_name)+DIP(2));
    int y = a->title[0] || a->error[0] ? DIP(20) : midy(r);
    ui_text(dc, box(x,y-DIP(11),name_w,DIP(22)), a->heading, FORE, a->display_name, DT_LEFT);
    if (right-x-name_w > DIP(65))
        ui_text(dc, box(x+name_w+DIP(7),y-DIP(9),right-x-name_w-DIP(7),DIP(20)),
                a->small, ACCENT, a->game, DT_LEFT);
    ui_text(dc, box(x,DIP(32),right-x,DIP(19)), a->small, a->error[0] ? ERROR_COLOR : MUTED,
            a->error[0] ? a->error : a->title, DT_LEFT);
    text_button(a, dc, OPEN, ICON_LINK, L"Open");
}

static void paint_footer(app *a, HDC dc)
{
    if (IsRectEmpty(&a->footer)) return;
    ui_fill(dc, a->footer, BG);
    bool paused = a->state.paused || a->state.phase == PLAY_ENDED || a->state.phase == PLAY_FAILED;
    icon(a, dc, PLAY, paused ? ICON_PLAY : ICON_PAUSE, 21, FORE);
    bool silent = a->state.muted || a->state.volume <= 0;
    icon(a, dc, SOUND, silent ? ICON_MUTE : ICON_SOUND, 21, FORE);
    RECT r = a->button[VOLUME];
    if (!IsRectEmpty(&r)) {
        int x = r.left + MulDiv(width(r), clamp((int)a->state.volume,0,100), 100);
        int y = midy(r);
        COLORREF bar = silent ? MUTED : ACCENT;
        ui_round(dc, center(midx(r),y,width(r),DIP(4)), DIP(2), RGB24(0x4C4C55));
        ui_round(dc, box(r.left,y-DIP(2),x-r.left,DIP(4)), DIP(2), bar);
        ui_dot(dc, x, y, hot(a, VOLUME) ? DIP(14) : DIP(11), silent ? MUTED : FORE);
    }
    r = a->button[LIVE];
    if (!IsRectEmpty(&r)) {
        bool go = a->delayed || paused;
        bool live = !go && !a->looking_up && a->state.phase == PLAY_RUNNING && !a->state.buffering;
        const WCHAR *label = go ? L"Go live" : live ? L"LIVE" :
            a->state.buffering ? L"Buffering" : L"Loading";
        action_bg(a, dc, LIVE, false);
        ui_dot(dc, r.left+DIP(12), midy(r), DIP(8), live ? RGB24(0xFF515E) : MUTED);
        r.left += DIP(23);
        ui_text(dc, r, a->bold, go ? ACCENT : live ? FORE : MUTED, label, DT_LEFT);
    }
    if (a->fullscreen && a->error[0]) {
        RECT message = a->footer;
        message.left = larger(r.right, DIP(220)) + DIP(8);
        message.right = a->button[QUALITY].left - DIP(8);
        ui_text(dc,message,a->small,ERROR_COLOR,a->error,DT_LEFT);
    }
    r = a->button[QUALITY];
    action_bg(a, dc, QUALITY, true);
    ui_symbol(dc, ICON_CHEVRON, r.right-DIP(16), midy(r), DIP(14), MUTED);
    r.left += DIP(13);
    r.right -= DIP(29);
    ui_text(dc, r, a->medium, FORE, a->quality, DT_LEFT);
    icon(a, dc, INFO, ICON_INFO, 19, a->info ? ACCENT : MUTED);
    icon(a, dc, CHAT, ICON_CHAT, 21, sidebar_visible(a) && !a->info ? ACCENT : FORE);
    icon(a, dc, FULL, a->fullscreen ? ICON_WINDOW : ICON_FULLSCREEN, 22, FORE);
}

static void paint_picture(app *a, HDC dc)
{
    RECT r = a->picture;
    ui_fill(dc, r, RGB(0,0,0));
    if (video_visible(a)) return;
    int y = midy(r);
    if (a->state.phase == PLAY_RUNNING && audio_only(a)) {
        ui_avatar_paint(dc, a->avatar, center(midx(r),y-DIP(30),DIP(76),DIP(76)));
        ui_text(dc, box(0,y+DIP(22),width(r),DIP(24)), a->heading, FORE, a->display_name, DT_CENTER);
        ui_text(dc, box(0,y+DIP(46),width(r),DIP(21)), a->small, MUTED, L"Audio only", DT_CENTER);
        return;
    }
    bool retry = !IsRectEmpty(&a->button[RETRY]);
    RECT line = inset(center(midx(r),y-(retry ? DIP(18) : 0),width(r),DIP(30)),DIP(14),0);
    ui_text(dc, line, a->normal, FORE, a->status[0] ? a->status : L"Loading stream…", DT_CENTER);
    text_button(a, dc, RETRY, ICON_RETRY, L"Retry");
}

static void detail(app *a, HDC dc, int *y, const WCHAR *key, const WCHAR *value)
{
    RECT r = inset(a->sidebar, DIP(16), 0);
    r.top = *y;
    r.bottom = *y += DIP(34);
    ui_text(dc, r, a->small, MUTED, key, DT_LEFT);
    r.left += ui_measure(dc, a->small, key) + DIP(8);
    ui_text(dc, r, a->medium, FORE, value && *value ? value : L"—", DT_RIGHT);
}

static void paint_info(app *a, HDC dc)
{
    RECT r = a->sidebar;
    ui_fill(dc, r, SIDE);
    ui_fill(dc, box(r.left,0,1,height(r)), LINE);
    ui_fill(dc, box(r.left,DIP(48)-1,width(r),1), LINE);
    ui_text(dc, box(r.left+DIP(16),0,width(r)-DIP(60),DIP(48)), a->medium, FORE, L"Playback info", DT_LEFT);
    icon(a, dc, CLOSE_INFO, ICON_CLOSE, 16, MUTED);
    int y = DIP(60);
    WCHAR value[160];
    play_state s = a->state;
    if (!audio_only(a)) {
        swprintf(value, COUNT(value), L"%lld × %lld", (long long)s.width, (long long)s.height);
        detail(a, dc, &y, L"Resolution", s.width ? value : L"");
        WIDE(value, s.codec);
        detail(a, dc, &y, L"Video codec", value);
        WIDE(value, s.hwdec);
        if (!wcscmp(value, L"no")) wcscpy(value, L"Software");
        if (!wcscmp(value, L"d3d11va")) wcscpy(value, L"D3D11VA");
        detail(a, dc, &y, L"Decoder", value);
        detail(a, dc, &y, L"Renderer", s.width ? (atomic_load(&a->surface.d3d) ? L"Direct3D 11" : L"GDI") : L"");
        swprintf(value, COUNT(value), L"%lld", (long long)s.dropped);
        detail(a, dc, &y, L"Dropped frames", value);
    }
    WIDE(value, s.audio);
    detail(a, dc, &y, L"Audio codec", value);
    WIDE(value, s.ao);
    detail(a, dc, &y, L"Audio output", !wcscmp(value,L"wasapi") ? L"WASAPI" : value);
    if (y + DIP(125) < r.bottom) {
        y += DIP(16);
        ui_fill(dc, box(r.left+DIP(16),y,width(r)-DIP(32),1), LINE);
        y += DIP(14);
        detail(a, dc, &y, L"Frames shown", (swprintf(value, COUNT(value), L"%llu",
            (unsigned long long)atomic_load(&a->surface.frames)),value));
        detail(a, dc, &y, L"GPU decoded", (swprintf(value, COUNT(value), L"%llu",
            (unsigned long long)atomic_load(&a->surface.direct_frames)),value));
        ui_text(dc, box(r.left+DIP(16),y,width(r)-DIP(32),DIP(28)), a->small, MUTED, L"Totals for this session", DT_LEFT);
    }
}

static bool dirty(RECT bounds, RECT update)
{
    RECT tmp;
    return IntersectRect(&tmp, &bounds, &update);
}

void app_paint(app *a)
{
    PAINTSTRUCT ps;
    HDC dest = BeginPaint(a->hwnd, &ps);
    RECT r = ps.rcPaint;
    if (!IsRectEmpty(&r) && !a->minimized && !a->closing) {
        HDC dc = ui_buffer(&a->canvas, dest, width(a->bounds), height(a->bounds));
        int saved = SaveDC(dc);
        IntersectClipRect(dc, r.left, r.top, r.right, r.bottom);
        SetBkMode(dc, TRANSPARENT);
        if (a->entry) paint_entry(a,dc);
        else {
            if (dirty(a->header,r)) paint_header(a,dc);
            if (dirty(a->footer,r)) paint_footer(a,dc);
            if (dirty(a->picture,r)) paint_picture(a,dc);
            if (a->info && dirty(a->sidebar,r)) paint_info(a,dc);
        }
        RestoreDC(dc,saved);
        if (dest != dc) BitBlt(dest,r.left,r.top,width(r),height(r),dc,r.left,r.top,SRCCOPY);
    }
    EndPaint(a->hwnd, &ps);
}

void app_update_tips(app *a)
{
    static const WCHAR *const labels[NUM_BUTTONS] = {
        [WATCH] = L"Watch stream (Enter)", [CLOSE_ENTRY] = L"Back to stream (Esc)",
        [OPEN] = L"Open another channel (Ctrl+L)", [PLAY] = L"Play or pause (Space)",
        [SOUND] = L"Mute or unmute (M)", [VOLUME] = L"Volume (Up / Down)",
        [LIVE] = L"Jump to live (L)", [QUALITY] = L"Stream quality (Q)",
        [INFO] = L"Playback info (Ctrl+I)", [CHAT] = L"Toggle chat (C)",
        [FULL] = L"Full screen (F)", [CLOSE_INFO] = L"Close playback info (Esc)",
        [RETRY] = L"Reload stream (Ctrl+R)",
    };
    if (!a->tips) return;
    for (UINT i = 1; i < NUM_BUTTONS; ++i) {
        TOOLINFOW tip = {.cbSize = sizeof(tip), .uFlags = TTF_SUBCLASS, .hwnd = a->hwnd,
                         .uId = i, .rect = a->button[i], .lpszText = (WCHAR *)labels[i]};
        SendMessageW(a->tips, a->tools_added ? TTM_NEWTOOLRECTW : TTM_ADDTOOLW, 0, (LPARAM)&tip);
    }
    a->tools_added = true;
}

void app_quality_menu(app *a)
{
    if (!a->stream.count || a->menu || a->entry) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    WCHAR label[96];
    for (int i = 0; i < a->stream.count; ++i) {
        WIDE(label, a->stream.variants[i].label);
        AppendMenuW(menu, MF_STRING, QUALITY_FIRST+i, label);
    }
    CheckMenuRadioItem(menu, QUALITY_FIRST, QUALITY_FIRST+a->stream.count-1,
                       QUALITY_FIRST+a->selected, MF_BYCOMMAND);
    POINT p = {a->button[QUALITY].right, a->button[QUALITY].top - DIP(6)};
    ClientToScreen(a->hwnd, &p);
    a->menu = true;
    unsigned generation = (unsigned)a->loaded;
    int id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON,
                            p.x, p.y, 0, a->hwnd, NULL);
    DestroyMenu(menu);
    a->menu = false;
    if (!a->closing && id && generation == (unsigned)a->loaded) app_action(a, id);
}
