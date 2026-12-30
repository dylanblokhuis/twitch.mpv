#pragma once
#include <windows.h>
#include <stdbool.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define RGB24(c) RGB((c) >> 16, ((c) >> 8) & 255, (c) & 255)
#define BG RGB24(0x16161A)
#define SIDE RGB24(0x121216)
#define FIELD RGB24(0x23232A)
#define HOVER RGB24(0x303036)
#define FORE RGB24(0xF5F5F8)
#define MUTED RGB24(0xA8A8B5)
#define LINE RGB24(0x313137)
#define ACCENT RGB24(0xB49AFF)
#define ERROR_COLOR RGB24(0xFF969C)

static inline int px(UINT dpi, int value) { return MulDiv(value, dpi, 96); }
static inline int smaller(int a, int b) { return a < b ? a : b; }
static inline int larger(int a, int b) { return a > b ? a : b; }
static inline int clamp(int x, int lo, int hi) { return smaller(larger(x, lo), hi); }
static inline int width(RECT r) { return r.right - r.left; }
static inline int height(RECT r) { return r.bottom - r.top; }
static inline int midx(RECT r) { return (r.left + r.right) / 2; }
static inline int midy(RECT r) { return (r.top + r.bottom) / 2; }
static inline RECT box(int x, int y, int w, int h) { return (RECT){x, y, x + w, y + h}; }
static inline RECT center(int x, int y, int w, int h) { return box(x-w/2, y-h/2, w, h); }
static inline RECT inset(RECT r, int x, int y) { InflateRect(&r, -x, -y); return r; }

typedef struct {
    HDC dc;
    HBITMAP bitmap, original;
    int w, h;
} ui_canvas;

typedef enum {
    ICON_MARK, ICON_LINK, ICON_PLAY, ICON_PAUSE, ICON_MUTE, ICON_SOUND,
    ICON_CHAT, ICON_FULLSCREEN, ICON_WINDOW, ICON_CHEVRON, ICON_OPEN,
    ICON_CLOSE, ICON_INFO, ICON_RETRY, ICON_AUDIO, ICON_DOWN, ICON_MOD,
    ICON_STAR, ICON_VIP, ICON_BROADCAST
} ui_icon;

bool ui_start(void);
void ui_stop(void);
void ui_utf16(WCHAR *dst, int cap, const char *s);
#define WIDE(dst, s) ui_utf16(dst, (int)COUNT(dst), s)
HFONT ui_font(UINT dpi, int pixels, int weight);
void ui_free_canvas(ui_canvas *c);
HDC ui_buffer(ui_canvas *c, HDC dest, int w, int h);
void ui_fill(HDC dc, RECT r, COLORREF color);
void ui_round(HDC dc, RECT r, int radius, COLORREF fill);
void ui_dot(HDC dc, int x, int y, int size, COLORREF color);
void ui_symbol(HDC dc, ui_icon id, int x, int y, int size, COLORREF color);
int ui_measure(HDC dc, HFONT font, const WCHAR *text);
void ui_text(HDC dc, RECT r, HFONT font, COLORREF color, const WCHAR *text, UINT align);
void ui_leave(HWND hwnd);
typedef struct ui_avatar ui_avatar;
ui_avatar *ui_avatar_load(const unsigned char *data, size_t length);
void ui_avatar_free(ui_avatar *);
void ui_avatar_paint(HDC dc, ui_avatar *, RECT target);
