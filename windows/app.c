#include "app.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <locale.h>
#include <shellapi.h>
#include <stdlib.h>
#include <string.h>
#include <windowsx.h>

static RECT work_area(HWND hwnd, bool full)
{
    MONITORINFO info = {.cbSize = sizeof(info)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info);
    return full ? info.rcMonitor : info.rcWork;
}

static RECT fit_window(app *a, int w, int h, bool first)
{
    RECT room = work_area(a->hwnd, false);
    RECT prev;
    GetWindowRect(a->hwnd, &prev);
    RECT r = box(0,0,w,h);
    AdjustWindowRectExForDpi(&r, (DWORD)GetWindowLongW(a->hwnd, GWL_STYLE),
                             FALSE, 0, a->dpi);
    w = smaller(width(r),width(room));
    h = smaller(height(r),height(room));
    int x = clamp(midx(first ? room : prev)-w/2, room.left, room.right-w);
    int y = clamp(midy(first ? room : prev)-h/2, room.top, room.bottom-h);
    return box(x,y,w,h);
}

static void place(HWND hwnd, RECT r)
{
    SetWindowPos(hwnd,NULL,r.left,r.top,width(r),height(r),SWP_NOZORDER|SWP_NOACTIVATE);
}

void app_resize_for_stream(app *a)
{
    if (IsIconic(a->hwnd)) { a->expand_on_restore = true; return; }
    if (IsZoomed(a->hwnd) || a->fullscreen) return;
    RECT room = work_area(a->hwnd, false);
    int w = smaller(width(room)-DIP(48), DIP(1240));
    w = larger(w,width(a->bounds));
    int side = w >= DIP(718) ? clamp(w*27/100,DIP(290),DIP(390)) : 0;
    int h = larger(height(a->bounds),MulDiv(w-side,9,16)+DIP(116));
    place(a->hwnd, fit_window(a,w,h,false));
}

static void show_controls(app *a)
{
    if (!a->fullscreen || a->entry) return;
    if (!a->controls) {
        a->controls = true;
        SetCursor(LoadCursorW(NULL,IDC_ARROW));
        app_layout(a);
    }
    SetTimer(a->hwnd, TIMER_HIDE, 2300, NULL);
}

static void fullscreen(app *a)
{
    if (a->entry) return;
    a->hover = a->focus = NONE;
    if (!a->fullscreen) {
        a->saved_window.length = sizeof(a->saved_window);
        GetWindowPlacement(a->hwnd, &a->saved_window);
        a->saved_style = (DWORD)GetWindowLongW(a->hwnd, GWL_STYLE);
        RECT monitor = work_area(a->hwnd, true);
        a->fullscreen = true;
        a->controls = false;
        a->saved_chat = a->chat_open;
        a->chat_open = false;
        a->info = false;
        KillTimer(a->hwnd,TIMER_INFO);
        SetWindowLongW(a->hwnd, GWL_STYLE, (a->saved_style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(a->hwnd, HWND_TOP, monitor.left, monitor.top, width(monitor), height(monitor),
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        SetCursor(NULL);
    } else {
        KillTimer(a->hwnd, TIMER_HIDE);
        a->fullscreen = false;
        a->controls = true;
        a->chat_open = a->saved_chat;
        SetWindowLongW(a->hwnd, GWL_STYLE, a->saved_style);
        SetWindowPlacement(a->hwnd, &a->saved_window);
        SetWindowPos(a->hwnd,NULL,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_FRAMECHANGED);
        SetCursor(LoadCursorW(NULL, IDC_ARROW));
    }
    app_layout(a);
}

void app_open(app *a)
{
    if (a->closing) return;
    if (!a->entry) {
        if (a->fullscreen) fullscreen(a);
        KillTimer(a->hwnd, TIMER_RETRY);
        KillTimer(a->hwnd, TIMER_CLICK);
        if (a->looking_up) app_cancel_lookup(a);
        a->entry = true;
        a->hover = a->down = a->focus = NONE;
        a->error[0] = 0;
        WCHAR login[26];
        WIDE(login, a->stream.login);
        SetWindowTextW(a->field, login);
        app_layout(a);
    }
    SetFocus(a->field);
    SendMessageW(a->field, EM_SETSEL, 0, -1);
}

void app_close_entry(app *a)
{
    app_cancel_lookup(a);
    a->error[0] = 0;
    if (a->stream.count) {
        a->entry = false;
        a->hover = a->down = a->focus = NONE;
        SetFocus(a->hwnd);
    } else {
        SetFocus(a->field);
        SendMessageW(a->field, EM_SETSEL, 0, -1);
    }
    app_layout(a);
    if (a->stream.count && (a->state.phase == PLAY_FAILED || a->state.phase == PLAY_ENDED)) {
        a->retries = 0;
        app_refresh(a);
    }
}

static void submit(app *a)
{
    WCHAR field[4097];
    char input[16385] = "";
    GetWindowTextW(a->field, field, COUNT(field));
    WideCharToMultiByte(CP_UTF8, 0, field, -1, input, sizeof(input), NULL, NULL);
    app_lookup(a, input);
}

static void volume(app *a, int value)
{
    if (!a->mpv) return;
    a->state.volume = clamp(value,0,100);
    a->volume_until = GetTickCount64() + 300;
    player_volume(a->mpv,a->state.volume);
    if (a->state.muted && value > 0) {
        a->state.muted = false;
        player_mute(a->mpv,false);
    }
    InvalidateRect(a->hwnd,&a->footer,FALSE);
}

static void set_info(app *a, bool visible)
{
    a->info = visible;
    if (visible) SetTimer(a->hwnd,TIMER_INFO,1000,NULL);
    else KillTimer(a->hwnd,TIMER_INFO);
}

static void ensure_sidebar(app *a)
{
    if (!sidebar_visible(a) && !a->fullscreen && (a->chat_open || a->info)) {
        int w = larger(DIP(786),width(a->bounds)+DIP(300));
        place(a->hwnd,fit_window(a,w,height(a->bounds),false));
    }
}

void app_action(app *a, int id)
{
    if (a->closing) return;
    if (a->entry) {
        if (id == WATCH) submit(a);
        if (id == CLOSE_ENTRY) app_close_entry(a);
        return;
    }
    if (id >= QUALITY_FIRST && id <= QUALITY_LAST) {
        int idx = id - QUALITY_FIRST;
        if (idx != a->selected || a->state.phase != PLAY_RUNNING || a->delayed) app_select(a,idx,true);
        return;
    }
    switch (id) {
    case OPEN: app_open(a); break;
    case PLAY:
        if (a->state.phase == PLAY_FAILED || a->state.phase == PLAY_ENDED) {
            a->retries = 0;
            app_refresh(a);
        } else if (a->state.phase == PLAY_RUNNING) {
            player_pause(a->mpv, !a->state.paused);
        }
        break;
    case SOUND:
        if (!a->state.volume) volume(a, 50);
        else player_mute(a->mpv,!a->state.muted);
        break;
    case LIVE:
        if (a->state.phase == PLAY_RUNNING) app_select(a,a->selected,true);
        else if (a->state.phase != PLAY_OPENING) app_refresh(a);
        break;
    case RETRY:
        a->retries = 0;
        app_refresh(a);
        break;
    case QUALITY: show_controls(a); app_quality_menu(a); break;
    case INFO: case CLOSE_INFO:
        set_info(a, id == INFO && !a->info);
        ensure_sidebar(a);
        app_layout(a);
        break;
    case CHAT: case CMD_HIDE_CHAT:
        a->chat_open = id == CHAT && (a->info || !a->chat_open || !sidebar_visible(a));
        set_info(a,false);
        ensure_sidebar(a);
        app_layout(a);
        break;
    case FULL: fullscreen(a); break;
    }
}

static void tab(app *a, bool backward)
{
    show_controls(a);
    int i = a->focus;
    for (int n = 0; n < NUM_BUTTONS; ++n) {
        i = (i + NUM_BUTTONS + (backward ? -1 : 1)) % NUM_BUTTONS;
        if (!IsRectEmpty(a->button+i)) break;
        if (!i && a->entry) break;
    }
    a->focus = i;
    SetFocus(a->entry && !i ? a->field : a->hwnd);
    InvalidateRect(a->hwnd, NULL, FALSE);
}

static bool key(app *a, WPARAM vk, LPARAM bits)
{
    bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    bool alt = (bits & (1u<<29)) != 0;
    if (alt && vk != VK_RETURN) return false;
    if ((bits & (1u<<30)) && vk != VK_UP && vk != VK_DOWN &&
        vk != VK_PRIOR && vk != VK_NEXT && vk != VK_TAB) return true;
    if (ctrl && (vk == 'L' || vk == 'O')) { app_open(a); return true; }
    if (vk == VK_TAB) { tab(a, GetKeyState(VK_SHIFT) < 0); return true; }
    if (vk == VK_ESCAPE) {
        if (a->entry) app_close_entry(a);
        else if (a->info) app_action(a,CLOSE_INFO);
        else if (a->fullscreen) fullscreen(a);
        else if (a->focus) { a->focus = NONE; app_layout(a); }
        return true;
    }
    if ((vk == VK_RETURN || vk == VK_SPACE) && a->focus != NONE && !alt) {
        app_action(a, a->focus);
        return true;
    }
    if (a->entry) {
        if (vk == VK_RETURN) submit(a);
        return vk == VK_RETURN;
    }
    int id = NONE;
    if (ctrl) {
        if (vk == 'R') id = RETRY;
        if (vk == 'I') id = INFO;
    } else switch (vk) {
    case VK_SPACE: case 'K': id = PLAY; break;
    case VK_RETURN: id = alt ? FULL : NONE; break;
    case VK_F11: case 'F': id = FULL; break;
    case 'M': id = SOUND; break;
    case 'C': id = CHAT; break;
    case 'Q': id = QUALITY; break;
    case 'I': id = INFO; break;
    case 'L': id = LIVE; break;
    case VK_DOWN: case VK_UP:
        volume(a, (int)a->state.volume + (vk == VK_UP ? 5 : -5));
        show_controls(a);
        return true;
    case VK_PRIOR: case VK_NEXT: case VK_END:
        if (sidebar_visible(a) && !a->info) SendMessageW(a->chat, WM_KEYDOWN,vk,bits);
        return true;
    }
    if (!id) return false;
    if (id != FULL) show_controls(a);
    a->focus = NONE;
    app_action(a,id);
    return true;
}

static LRESULT CALLBACK edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data)
{
    app *a = (app *)data;
    switch (msg) {
    case WM_KEYDOWN:
        if (GetKeyState(VK_CONTROL) < 0 && (wp == 'A' || wp == 'L')) {
            SendMessageW(hwnd, EM_SETSEL, 0, -1);
            return 0;
        }
        if (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB) {
            key(a,wp,lp);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == VK_RETURN || wp == VK_ESCAPE || wp == VK_TAB || wp == 1 || wp == 12) return 0;
        break;
    case WM_PAINT: {
        LRESULT r = DefSubclassProc(hwnd,msg,wp,lp);
        if (!GetWindowTextLengthW(hwnd)) {
            HDC dc = GetDC(hwnd);
            RECT rect;
            GetClientRect(hwnd,&rect);
            rect.left += DIP(2);
            ui_text(dc,rect,a->normal,MUTED,L"twitch.tv/channel or channel name",DT_LEFT);
            ReleaseDC(hwnd,dc);
        }
        return r;
    }
    case WM_SETFOCUS:
        a->focus = NONE;
        // fall through
    case WM_KILLFOCUS: InvalidateRect(a->hwnd, &a->input, FALSE); break;
    case WM_NCDESTROY: RemoveWindowSubclass(hwnd,edit_proc,id); break;
    }
    return DefSubclassProc(hwnd,msg,wp,lp);
}

static button_id hit(app *a, POINT p)
{
    for (int i = 1; i < NUM_BUTTONS; ++i)
        if (PtInRect(a->button+i, p)) return (button_id)i;
    return NONE;
}

static void drag_volume(app *a, int x)
{
    RECT r = a->button[VOLUME];
    if (width(r) > 0) volume(a, MulDiv(x-r.left,100,width(r)));
}

static void hover(app *a, button_id button)
{
    if (a->hover == button) return;
    if (a->hover) InvalidateRect(a->hwnd, a->button+a->hover, FALSE);
    a->hover = button;
    if (button) {
        InvalidateRect(a->hwnd, a->button+button, FALSE);
        ui_leave(a->hwnd);
    }
}

static void wheel(app *a, WPARAM wp, LPARAM lp)
{
    if (a->entry) return;
    POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(a->hwnd,&p);
    if (sidebar_visible(a) && !a->info && PtInRect(&a->sidebar,p)) {
        SendMessageW(a->chat, WM_MOUSEWHEEL, wp, lp);
    } else {
        a->wheel += GET_WHEEL_DELTA_WPARAM(wp);
        int delta = a->wheel / WHEEL_DELTA;
        a->wheel %= WHEEL_DELTA;
        if (delta) volume(a,(int)a->state.volume + 5*delta);
        show_controls(a);
    }
}

static LRESULT CALLBACK picture_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND owner = GetParent(hwnd);
    app *a = owner ? (app *)GetWindowLongPtrW(owner, GWLP_USERDATA) : NULL;
    if (!a || a->closing) return DefWindowProcW(hwnd,msg,wp,lp);
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
        if (hwnd == a->software.window) { tw_software_paint(&a->software); return 0; }
        break;
    case WM_SIZE:
        if (hwnd == a->software.window) InvalidateRect(hwnd,NULL,FALSE);
        break;
    case WM_LBUTTONDOWN:
        SetFocus(owner);
        SetTimer(owner,TIMER_CLICK,GetDoubleClickTime(),NULL);
        return 0;
    case WM_LBUTTONDBLCLK:
        KillTimer(owner,TIMER_CLICK);
        app_action(a,FULL);
        return 0;
    case WM_MOUSEMOVE: SendMessageW(owner,VIDEO_MOVE,wp,lp); return 0;
    case WM_MOUSEWHEEL: wheel(a,wp,lp); return 0;
    case WM_SETCURSOR:
        if (a->fullscreen && !a->controls) { SetCursor(NULL); return TRUE; }
        break;
    case DISPLAY_FAILED: PostMessageW(owner,DISPLAY_FAILED,0,0); return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

static bool create_children(app *a, HINSTANCE instance)
{
    a->field_brush = CreateSolidBrush(FIELD);
    a->resolver = resolver_create(a->hwnd,RESOLVED);
    a->video = CreateWindowExW(0,L"TwitchMPVVideo",NULL,WS_CHILD|WS_CLIPSIBLINGS,
                               0,0,1,1,a->hwnd,NULL,instance,NULL);
    InitializeSRWLock(&a->software.lock);
    a->software.window = CreateWindowExW(0,L"TwitchMPVVideo",NULL,WS_CHILD|WS_CLIPSIBLINGS,
                                         0,0,1,1,a->hwnd,NULL,instance,NULL);
    a->surface.software = &a->software;
    a->chat = transcript_create(a->hwnd);
    a->field = CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_TABSTOP|ES_AUTOHSCROLL,
                               0,0,0,0,a->hwnd,(HMENU)(INT_PTR)EDIT_ID,instance,NULL);
    if (!a->resolver || !a->chat || !a->video || !a->software.window || !a->field || !a->field_brush) return false;
    SendMessageW(a->field, EM_SETLIMITTEXT, 4096, 0);
    SendMessageW(a->field, EM_SETMARGINS, EC_LEFTMARGIN|EC_RIGHTMARGIN, 0);
    if (!SetWindowSubclass(a->field, edit_proc, 1, (DWORD_PTR)a)) return false;
    a->tips = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP|TTS_ALWAYSTIP|TTS_NOPREFIX,
                              CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,a->hwnd,NULL,instance,NULL);
    app_fonts(a, GetDpiForWindow(a->hwnd));
    BOOL dark = TRUE;
    DwmSetWindowAttribute(a->hwnd,20,&dark,sizeof(dark));
    COLORREF caption = BG;
    DwmSetWindowAttribute(a->hwnd,35,&caption,sizeof(caption));
    return true;
}

static void timer(app *a, WPARAM id)
{
    switch (id) {
    case TIMER_INFO:
        if (!a->entry && !a->minimized && a->info) InvalidateRect(a->hwnd,&a->sidebar,FALSE);
        break;
    case TIMER_HIDE:
        if (a->menu || a->down || a->hover || a->focus || a->entry || a->info || a->state.paused) return;
        if (a->fullscreen && a->state.phase == PLAY_OPENING) return;
        KillTimer(a->hwnd,id);
        if (!a->fullscreen || a->state.phase != PLAY_RUNNING) return;
        a->controls = false;
        app_layout(a);
        POINT point;
        GetCursorPos(&point);
        HWND under = WindowFromPoint(point);
        if (under == a->video || under == a->software.window || under == a->hwnd) SetCursor(NULL);
        break;
    case TIMER_CLICK:
        KillTimer(a->hwnd,id);
        if (!a->entry) app_action(a,PLAY);
        break;
    default: app_timeout(a,id); break;
    }
}

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    app *a = (app *)GetWindowLongPtrW(hwnd,GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        a = ((CREATESTRUCTW *)lp)->lpCreateParams;
        a->hwnd = hwnd;
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,(LONG_PTR)a);
    }
    if (!a) return DefWindowProcW(hwnd,msg,wp,lp);
    if (a->closing && msg == WM_TIMER && wp == TIMER_SHUTDOWN) {
        app_stopped(a);
        return 0;
    }
    if (a->closing && msg != WM_DESTROY && msg != WM_CLOSE && msg != STOPPED &&
        msg != WM_NCDESTROY) return DefWindowProcW(hwnd,msg,wp,lp);
    POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (msg) {
    case WM_CREATE:
        return create_children(a,((CREATESTRUCTW *)lp)->hInstance) ? 0 : -1;
    case WM_GETMINMAXINFO:
        if (a->dpi && !a->fullscreen) {
            MINMAXINFO *limit = (MINMAXINFO *)lp;
            RECT room = work_area(hwnd,false);
            limit->ptMinTrackSize.x = smaller(width(room), DIP(a->stream.count ? 490 : 465));
            limit->ptMinTrackSize.y = smaller(height(room), DIP(a->stream.count ? 336 : 280));
            return 0;
        }
        break;
    case WM_SIZE:
        a->minimized = wp == SIZE_MINIMIZED;
        if (a->minimized) {
            atomic_store(&a->surface.hidden, true);
            transcript_active(a->chat,false);
            ui_free_canvas(&a->canvas);
        } else {
            if (a->expand_on_restore) {
                a->expand_on_restore = false;
                app_resize_for_stream(a);
            }
            app_layout(a);
        }
        return 0;
    case WM_DISPLAYCHANGE:
        if (a->fullscreen) place(hwnd,work_area(hwnd,true));
        break;
    case WM_DPICHANGED:
        app_fonts(a,HIWORD(wp));
        place(hwnd,a->fullscreen ? work_area(hwnd,true) : *(RECT *)lp);
        app_layout(a);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: app_paint(a); return 0;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetBkColor(dc,FIELD);
        SetTextColor(dc,FORE);
        return (LRESULT)a->field_brush;
    }
    case WM_SETFOCUS:
        if (a->entry && a->field && !a->focus) SetFocus(a->field);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && (HWND)wp == hwnd) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd,&pt);
            if (a->fullscreen && !a->controls && PtInRect(&a->picture,pt)) {
                SetCursor(NULL);
                return TRUE;
            }
            if (hit(a,pt)) { SetCursor(LoadCursorW(NULL,IDC_HAND)); return TRUE; }
            if (a->entry && PtInRect(&a->input,pt)) { SetCursor(LoadCursorW(NULL,IDC_IBEAM)); return TRUE; }
        }
        break;
    case WM_MOUSEMOVE: case VIDEO_MOVE: {
        POINT cursor;
        GetCursorPos(&cursor);
        if (!a->got_pointer || cursor.x != a->pointer.x || cursor.y != a->pointer.y) {
            a->pointer = cursor;
            a->got_pointer = true;
            show_controls(a);
        }
        if (msg == VIDEO_MOVE) return 0;
        hover(a,hit(a,p));
        if (a->down == VOLUME) drag_volume(a,p.x);
        return 0;
    }
    case WM_MOUSELEAVE: hover(a,NONE); return 0;
    case WM_LBUTTONDOWN:
        a->focus = NONE;
        a->down = hit(a,p);
        if (a->down) {
            SetCapture(hwnd);
            if (a->down == VOLUME) drag_volume(a,p.x);
            InvalidateRect(hwnd,a->button+a->down,FALSE);
        } else if (a->entry && PtInRect(&a->input,p)) SetFocus(a->field);
        else if (!a->entry) SetFocus(hwnd);
        return 0;
    case WM_CAPTURECHANGED:
        if (a->down) InvalidateRect(hwnd,a->button+a->down,FALSE);
        a->down = NONE;
        return 0;
    case WM_LBUTTONUP: {
        button_id pressed = a->down;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (pressed && pressed == hit(a,p)) app_action(a,pressed);
        return 0;
    }
    case WM_MOUSEWHEEL: wheel(a,wp,lp); return 0;
    case WM_SYSCHAR: if (wp == VK_RETURN) return 0; break;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (key(a,wp,lp)) return 0;
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == EDIT_ID) {
            if (HIWORD(wp) == EN_CHANGE && a->entry) {
                if (a->looking_up) app_cancel_lookup(a);
                a->error[0] = 0;
                InvalidateRect(hwnd,NULL,FALSE);
                InvalidateRect(a->field,NULL,TRUE);
            }
        } else app_action(a,LOWORD(wp));
        return 0;
    case WM_TIMER: timer(a,wp); return 0;
    case PLAYER_UPDATE: app_player_event(a); return 0;
    case RESOLVED: app_resolved(a); return 0;
    case DISPLAY_FAILED:
        if (a->mpv && !audio_only(a)) {
            a->state.phase = PLAY_OPENING;
            player_reset_video(a->mpv);
            app_select(a,a->selected,false);
        }
        return 0;
    case WM_CLOSE: app_stop(a); return 0;
    case STOPPED:
        app_stopped(a);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_NCDESTROY: SetWindowLongPtrW(hwnd,GWLP_USERDATA,0); break;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

static bool start(app *a, HINSTANCE instance, const WCHAR *input, int show)
{
    a->entry = a->chat_open = a->controls = true;
    a->state.volume = 100;
    HICON icon_handle = LoadIconW(instance, MAKEINTRESOURCEW(1));
    WNDCLASSEXW cls = {.cbSize=sizeof(cls), .lpfnWndProc=main_proc,
        .hInstance=instance, .hCursor=LoadCursorW(NULL,IDC_ARROW), .lpszClassName=APP_CLASS,
        .hIcon=icon_handle, .hIconSm=LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED)};
    RegisterClassExW(&cls);
    cls.lpfnWndProc = picture_proc;
    cls.lpszClassName = L"TwitchMPVVideo";
    cls.style = CS_DBLCLKS;
    RegisterClassExW(&cls);
    HWND hwnd = CreateWindowExW(0, APP_CLASS, L"twitch.mpv", WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
        CW_USEDEFAULT,CW_USEDEFAULT,600,300,NULL,NULL,instance,a);
    if (!hwnd) return false;
    place(hwnd,fit_window(a,DIP(610),DIP(258),true));
    app_layout(a);
    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);
    SetFocus(a->field);
    if (input && *input) {
        SetWindowTextW(a->field,input);
        submit(a);
    }
    return true;
}

static void finish(app *a)
{
    resolver_close(a->resolver);
    tw_stream_free(&a->stream);
    ui_avatar_free(a->avatar);
    ui_free_canvas(&a->canvas);
    app_fonts(a, 0);
    DeleteObject(a->field_brush);
}

#ifndef TW_APP_TEST
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR line, int show)
{
    (void)previous;
    (void)line;
    setlocale(LC_NUMERIC,"C");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HRESULT com = CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX init = {sizeof(init),ICC_STANDARD_CLASSES|ICC_WIN95_CLASSES};
    InitCommonControlsEx(&init);
    if (!ui_start()) return 1;

    app a = {0};
    int count = 0;
    WCHAR **args = CommandLineToArgvW(GetCommandLineW(),&count);
    const WCHAR *input = NULL;
    for (int i = 1; args && i < count; ++i) {
        if (!wcscmp(args[i],L"--mute")) a.mute_on_start = true;
        else if (!input) input = args[i];
    }
    bool ok = start(&a,instance,input,show);
    LocalFree(args);
    if (ok) {
        MSG m;
        while (GetMessageW(&m,NULL,0,0) > 0) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    } else {
        MessageBoxW(NULL,L"Couldn’t create the player window.",L"twitch.mpv",MB_OK|MB_ICONERROR);
    }
    finish(&a);
    ui_stop();
    if (SUCCEEDED(com)) CoUninitialize();
    return ok ? 0 : 1;
}
#endif
