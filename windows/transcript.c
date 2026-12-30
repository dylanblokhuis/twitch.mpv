// The viewport is anchored at the last visible message. Receiving or deleting
// other messages never moves the line being read. Layout and downloads are lazy.
#include "transcript.h"
#include "chat.h"
#include "emotes.h"
#include "ui.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <windowsx.h>

enum { CHAT_READY = WM_APP + 10, ART_READY, ANIMATE = 1, RETRY_CATALOG, HISTORY = 350, MAX_BADGES = 8 };
enum style { NAME, TEXT, EMOTE, OVERLAY, RTL_TEXT };

typedef struct {
    int x, y, w, h, start, length;
    enum style style;
    tw_emote *emote;
} run;

// At least one is set. The vector icon stands in until the image is there.
typedef struct {
    tw_emote *emote;
    ui_icon fallback;
    const WCHAR *title; // goes with the icon
} row_badge;

typedef struct {
    tw_chat_event *event;
    run *runs;
    WCHAR *text;
    int count, capacity, height, screen_y;
    ULONGLONG next_frame;
    COLORREF color;
    row_badge badges[MAX_BADGES];
    int badge_count;
} row;

// An emote with the zero-width ones drawn on it, or a badge. Empty text for neither.
typedef struct {
    WCHAR text[256];
    WCHAR copy[512]; // emote names as typed in chat, where messages have up to 500 characters
    RECT target;
    bool is_emote;
} hit;

typedef struct transcript {
    HWND hwnd;
    UINT dpi;
    ui_canvas canvas;
    HDC image_dc;
    HBITMAP image, original;
    unsigned char *bits;
    int image_w, image_h;
    HFONT normal, name, title, small;
    tw_chat *chat;
    tw_emotes *emotes;
    row rows[HISTORY];
    int count, anchor, offset, w, h, top, padding, wheel;
    int first;
    // Freeze the displayed rows on scroll. New arrivals use their own bounded
    // ring, so even a flood can't evict a line someone is currently reading.
    tw_chat_event *pending[HISTORY];
    int pending_first, pending_count;
    bool connected, active, hover, over_jump, redraw;
    RECT close, jump;
    POINT mouse;
    bool has_mouse;
    WCHAR tip[256]; // what is under the mouse; empty for nothing
    RECT tip_target;
    WCHAR status[256];
    char login[26], room[32];
} transcript;

#define DIP(n) px(t->dpi, (n))

static void clear_layout(row *r)
{
    free(r->runs);
    free(r->text);
    r->runs = NULL;
    r->text = NULL;
    r->count = r->capacity = r->height = r->badge_count = 0;
    r->screen_y = INT_MIN;
    r->next_frame = 0;
}

static row *at(transcript *t, int index)
{
    return &t->rows[(t->first+index) % HISTORY];
}

static void relayout(transcript *t)
{
    for (int i = 0; i < t->count; i++) clear_layout(at(t,i));
    t->redraw = true;
}

static void invalidate(transcript *t)
{
    t->redraw = true;
    if (t->active) InvalidateRect(t->hwnd, NULL, FALSE);
}

static void drop_row(transcript *t, int index)
{
    row *r = at(t,index);
    clear_layout(r);
    tw_chat_free_event(r->event);
    if (t->anchor >= index) t->anchor--;
    --t->count;
    if (!index) t->first = (t->first+1) % HISTORY;
    else for (int i = index; i < t->count; ++i) *at(t,i) = *at(t,i+1);
    if (t->anchor < 0 && t->count) t->anchor = t->offset = 0;
}

static tw_chat_event *pop_pending(transcript *t)
{
    tw_chat_event *e = t->pending[t->pending_first];
    t->pending_first = (t->pending_first+1) % HISTORY;
    --t->pending_count;
    return e;
}

static void push_pending(transcript *t, tw_chat_event *e)
{
    if (t->pending_count == HISTORY) tw_chat_free_event(pop_pending(t));
    t->pending[(t->pending_first+t->pending_count++) % HISTORY] = e;
}

static void clear_history(transcript *t)
{
    while (t->pending_count) tw_chat_free_event(pop_pending(t));
    while (t->count) drop_row(t,t->count-1);
    t->first = t->offset = t->wheel = 0;
    t->anchor = -1;
}

static bool following(transcript *t)
{
    return t->anchor == t->count - 1 && t->offset == 0;
}

static COLORREF name_color(const tw_chat_event *e)
{
    static const COLORREF palette[] = {
        RGB24(0xCAA2FF), RGB24(0x7ACEFF), RGB24(0x68D8AA), RGB24(0xFFAB98),
        RGB24(0xF09AC6), RGB24(0xA6B6FF), RGB24(0xF5C27C), RGB24(0x8ED6E0),
    };
    if (!e->color[0]) {
        unsigned hash = 0;
        for (const char *s = e->name; *s; ++s) hash = hash * 31 + (unsigned char)*s;
        return palette[hash % COUNT(palette)];
    }
    unsigned rgb = (unsigned)strtoul(e->color+1, NULL, 16);
    int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    // Keep dark Twitch colors legible without washing out bright saturated names.
    int light = (r*3 + g*6 + b) / 10;
    if (light < 145) {
        r += (255-r)*(145-light)/(255-light);
        g += (255-g)*(145-light)/(255-light);
        b += (255-b)*(145-light)/(255-light);
    }
    return RGB(r, g, b);
}

static row_badge fallback_badge(const char *set, size_t length)
{
    static const struct { const char *set; ui_icon icon; const WCHAR *title; } known[] = {
        {"broadcaster",ICON_BROADCAST,L"Broadcaster"}, {"moderator",ICON_MOD,L"Moderator"},
        {"lead_moderator",ICON_MOD,L"Lead Moderator"}, {"vip",ICON_VIP,L"VIP"},
        {"subscriber",ICON_STAR,L"Subscriber"}, {"founder",ICON_STAR,L"Founder"},
    };
    for (size_t i = 0; i < COUNT(known); ++i)
        if (strlen(known[i].set) == length && !memcmp(known[i].set,set,length))
            return (row_badge){.fallback=known[i].icon, .title=known[i].title};
    return (row_badge){0};
}

static void add_row(transcript *t, tw_chat_event *e)
{
    if (t->count == HISTORY) drop_row(t, 0);
    row *r = at(t,t->count++);
    *r = (row){.event=e, .color=name_color(e), .screen_y=INT_MIN};
}

static void latest(transcript *t)
{
    while (t->pending_count) add_row(t,pop_pending(t));
    t->anchor = t->count-1;
    t->offset = 0;
    SetRectEmpty(&t->jump);
}

static bool removed(const tw_chat_event *clear, const tw_chat_event *msg)
{
    if (clear->message_id[0]) return !strcmp(clear->message_id,msg->message_id);
    return !clear->user_id[0] || !strcmp(clear->user_id,msg->user_id);
}

static void accept(transcript *t, tw_chat_event *e)
{
    switch (e->kind) {
    case TW_CHAT_MESSAGE:
        if (!following(t) || t->pending_count) push_pending(t,e);
        else {
            add_row(t,e);
            latest(t);
            t->redraw = true;
        }
        return;
    case TW_CHAT_STATE:
        t->connected = e->connected;
        WIDE(t->status, e->text);
        break;
    case TW_CHAT_ROOM:
        snprintf(t->room,sizeof(t->room),"%s",e->text);
        if (t->emotes) tw_emotes_room(t->emotes, t->room);
        break;
    case TW_CHAT_CLEAR:
        for (int i = t->pending_count; i; --i) {
            tw_chat_event *msg = pop_pending(t);
            if (removed(e,msg)) tw_chat_free_event(msg);
            else push_pending(t,msg);
        }
        for (int i = t->count-1; i >= 0; --i)
            if (removed(e,at(t,i)->event)) drop_row(t,i);
        if (!t->count) latest(t);
        break;
    }
    t->redraw = true;
    tw_chat_free_event(e);
}

static void fonts(transcript *t, UINT dpi)
{
    DeleteObject(t->normal);
    DeleteObject(t->name);
    DeleteObject(t->title);
    DeleteObject(t->small);
    if (!dpi) return;
    t->dpi = dpi;
    t->normal = ui_font(dpi, 15, FW_NORMAL);
    t->name = ui_font(dpi, 15, FW_SEMIBOLD);
    t->title = ui_font(dpi, 14, FW_SEMIBOLD);
    t->small = ui_font(dpi, 13, FW_NORMAL);
    t->padding = DIP(15);
    t->top = DIP(48);
    relayout(t);
}

typedef struct {
    transcript *t;
    row *r;
    HDC dc;
    int x, y, right, gap, used, first, line, prev_emote;
    int space, normal, image;
} layout;

static bool append(layout *a, run item)
{
    row *r = a->r;
    if (r->count >= r->capacity) {
        int cap = r->capacity ? r->capacity * 2 : 16;
        run *items = realloc(r->runs, (size_t)cap * sizeof(run));
        if (!items) return false;
        r->capacity = cap;
        r->runs = items;
    }
    r->runs[r->count++] = item;
    return true;
}

static bool right_to_left(const WCHAR *text, int length)
{
    // Let Uniscribe in DrawText handle mixed scripts within the whole run.
    // Only the first strong character establishes its base direction.
    for (int i=0; i<length; ++i) {
        WCHAR c = text[i];
        if ((c>='a' && c<='z') || (c>='A' && c<='Z')) return false;
        if (c<128 || IS_HIGH_SURROGATE(c) || IS_LOW_SURROGATE(c)) continue;
        WORD type;
        if (!GetStringTypeW(CT_CTYPE2,&c,1,&type)) continue;
        if (type==C2_RIGHTTOLEFT) return true;
        if (type==C2_LEFTTORIGHT) return false;
    }
    return false;
}

static void break_line(layout *a)
{
    int lead = a->line;
    for (int i = a->first; i < a->r->count; ++i) {
        run *item = a->r->runs + i;
        item->y = a->y + (lead-item->h) / 2;
        if (item->style==TEXT && right_to_left(a->r->text+item->start,item->length))
            item->style = RTL_TEXT;
    }
    a->first = a->r->count;
    a->y += lead;
    a->line = a->normal;
    a->prev_emote = -1;
    a->gap = 0;
    a->x = a->t->padding;
}

static void add_text(layout *a, int start, int count, enum style style)
{
    transcript *t = a->t;
    a->prev_emote = -1;
    HFONT old = SelectObject(a->dc, style == NAME ? t->name : t->normal);
    while (count > 0) {
        int fit = 0;
        SIZE size;
        WCHAR *text = a->r->text + start;
        int available = a->right-a->x-a->gap;
        if (available < 1 && a->x > t->padding) { break_line(a); continue; }
        GetTextExtentPoint32W(a->dc, text, count, &size);
        fit = count;
        if (size.cx > available) {
            if (a->x > t->padding) { break_line(a); continue; }
            GetTextExtentExPointW(a->dc, text, count, larger(1, available), &fit, NULL, &size);
        }
        if (fit && fit < count && IS_HIGH_SURROGATE(text[fit-1])) --fit;
        if (fit == 0) fit = count >= 2 && IS_HIGH_SURROGATE(text[0]) ? 2 : 1;
        if (fit != count) GetTextExtentPoint32W(a->dc, text, fit, &size);
        a->x += a->gap;
        a->gap = 0;
        run *prev = a->r->count>a->first ? &a->r->runs[a->r->count-1] : NULL;
        if (style==TEXT && prev && prev->style==TEXT) {
            // Draw whole phrases together, including spaces, for bidirectional
            // shaping and fewer GDI operations per message.
            prev->length = start+fit-prev->start;
            prev->w = a->x+size.cx-prev->x;
        } else if (!append(a, (run){a->x,0,size.cx,a->normal,start,fit,style,NULL})) break;
        a->x += size.cx;
        start += fit;
        count -= fit;
        if (count) break_line(a);
    }
    SelectObject(a->dc, old);
}

static void add_emote(layout *a, tw_emote *emote, int start, int length)
{
    transcript *t = a->t;
    int w = clamp((int)(a->image * tw_emote_aspect(emote) + 0.5), DIP(9), DIP(110));
    if (a->prev_emote >= 0 && tw_emote_zero_width(emote)) {
        run base = a->r->runs[a->prev_emote];
        append(a, (run){base.x + (base.w-w)/2,0,w,a->image,start,length,OVERLAY,emote});
        return;
    }
    if (a->x+a->gap+w > a->right && a->x > t->padding) break_line(a);
    a->x += a->gap;
    a->gap = 0;
    if (append(a, (run){a->x,0,w,a->image,start,length,EMOTE,emote})) {
        a->prev_emote = a->r->count-1;
        a->line = larger(a->line, a->image + DIP(2));
        a->x += w;
    }
}

// The catalogs can arrive after the message, so this runs on every layout.
static void add_badges(layout *a)
{
    transcript *t = a->t;
    row *r = a->r;
    r->badge_count = 0;
    for (const char *s = a->r->event->badges; *s && r->badge_count < MAX_BADGES;) {
        size_t length = strcspn(s, ","), set = strcspn(s, "/,");
        const char *start = s;
        s += length + (s[length] == ',');
        char token[129];
        if (!set || set+1 >= length || length >= sizeof(token)) continue;
        memcpy(token, start, length);
        token[length] = 0;
        if (strchr(token+set+1, '/')) continue;
        row_badge b = fallback_badge(token, set);
        if (t->emotes) b.emote = tw_emotes_badge(t->emotes, token);
        if (!b.emote && !b.fallback) continue;
        if (a->x + DIP(22) > a->right - DIP(60)) break; // leave room for the name
        r->badges[r->badge_count++] = b;
        a->x += DIP(21);
    }
    if (r->badge_count) a->x += DIP(2);
}

static int row_height(transcript *t, HDC dc, int i)
{
    row *r = at(t,i);
    if (r->height) return r->height;
    tw_chat_event *e = r->event;
    const char *body = e->text;
    int length = (int)strlen(body);
    int cap = length + (int)strlen(e->name) + 4;
    r->text = calloc((size_t)cap, sizeof(WCHAR));
    if (!r->text) return DIP(22);
    layout a = {.t=t, .r=r, .dc=dc, .x=t->padding, .right=t->w-t->padding, .prev_emote=-1,
                .normal=DIP(21), .line=DIP(21), .space=ui_measure(dc, t->normal, L" "), .image=DIP(28)};
    add_badges(&a);
    a.used = MultiByteToWideChar(CP_UTF8, 0, e->name, (int)strlen(e->name), r->text, cap);
    if (!e->action) r->text[a.used++] = L':';
    add_text(&a, 0, a.used, NAME);
    a.gap = a.space;
    int span = 0;
    for (int pos = 0; pos < length;) {
        while (span < e->span_count && e->spans[span].start < (size_t)pos) ++span;
        if (body[pos] == ' ' || body[pos] == '\t') {
            if (a.gap < 3*a.space) r->text[a.used++] = L' ';
            a.gap = smaller(a.gap + a.space, 3 * a.space);
            ++pos;
            continue;
        }
        tw_emote *emote = NULL;
        int end = pos;
        if (span < e->span_count && e->spans[span].start == (size_t)pos) {
            if (t->emotes) emote = tw_emotes_twitch(t->emotes, e->spans[span].id);
            end = (int)e->spans[span++].end;
        } else {
            int limit = span < e->span_count ? (int)e->spans[span].start : length;
            while (end < limit && body[end] != ' ' && body[end] != '\t') ++end;
            if (t->emotes && end-pos < 256) {
                char word[256];
                memcpy(word, body+pos, (size_t)(end-pos));
                word[end-pos] = 0;
                emote = tw_emotes_lookup(t->emotes, word);
            }
        }
        if (end <= pos || end > length) break;
        int n = MultiByteToWideChar(CP_UTF8, 0, body+pos, end-pos, r->text+a.used, cap-a.used);
        if (emote) add_emote(&a, emote, a.used, n);
        else add_text(&a, a.used, n, TEXT);
        a.used += n;
        pos = end;
    }
    break_line(&a);
    return r->height = a.y + DIP(7);
}

static void free_image(transcript *t)
{
    if (!t->image_dc) return;
    SelectObject(t->image_dc, t->original);
    DeleteObject(t->image);
    DeleteDC(t->image_dc);
    t->image_dc = NULL;
    t->image = NULL;
    t->bits = NULL;
    t->image_w = t->image_h = 0;
}

static bool paint_image(transcript *t, HDC dest, RECT target, tw_frame f)
{
    if (!f.bgra) return false;
    if (t->image_w < f.width || t->image_h < f.height) {
        int w = larger(t->image_w, f.width), h = larger(t->image_h, f.height);
        free_image(t);
        BITMAPINFO info = {.bmiHeader = {
            .biSize = sizeof(BITMAPINFOHEADER), .biPlanes = 1, .biBitCount = 32,
            .biWidth = w, .biHeight = -h, .biCompression = BI_RGB,
        }};
        t->image_dc = CreateCompatibleDC(dest);
        if (!t->image_dc) return false;
        t->image = CreateDIBSection(dest, &info, DIB_RGB_COLORS, (void **)&t->bits, NULL, 0);
        if (!t->image) { free_image(t); return false; }
        t->original = SelectObject(t->image_dc, t->image);
        t->image_w = w;
        t->image_h = h;
    }
    // A single scratch DIB for the entire pane. Never retain a pointer into
    // the evictable decoded image cache.
    GdiFlush();
    for (int i = 0; i < f.height; ++i)
        memcpy(t->bits + i*t->image_w*4, f.bgra + i*f.width*4, (size_t)f.width*4);
    int w = smaller(width(target), MulDiv(f.width, height(target), f.height));
    int h = smaller(height(target), MulDiv(f.height, width(target), f.width));
    return AlphaBlend(dest, midx(target)-w/2, midy(target)-h/2, w, h, t->image_dc,
                      0, 0, f.width, f.height, (BLENDFUNCTION){AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
}

// Wakes the row for its next frame, or to retry a failed download.
static void schedule(row *r, tw_frame f, ULONGLONG now, unsigned *delay)
{
    unsigned next = f.next_ms ? f.next_ms : f.retry_ms;
    if (!next) return;
    if (!*delay || next < *delay) *delay = next;
    if (!r->next_frame || now+next < r->next_frame) r->next_frame = now+next;
}

static RECT badge_rect(transcript *t, row *r, int y, int i)
{
    // A name too long to fit next to its badges starts on the second line.
    bool wrapped = r->runs[0].x == t->padding;
    int cy = y + (wrapped ? 0 : r->runs[0].y) + r->runs[0].h/2;
    return box(t->padding + i*DIP(21), cy-DIP(9), DIP(18), DIP(18));
}

static void paint_badges(transcript *t, HDC dc, row *r, int y, ULONGLONG now, unsigned *delay)
{
    for (int i = 0; i < r->badge_count; ++i) {
        row_badge slot = r->badges[i];
        RECT rect = badge_rect(t, r, y, i);
        if (rect.bottom < t->top || rect.top >= t->h) return;
        if (slot.emote) {
            tw_frame f = tw_emote_frame(t->emotes, slot.emote, now);
            schedule(r, f, now, delay);
            if (paint_image(t, dc, rect, f)) continue;
        }
        if (!slot.fallback) continue;
        COLORREF color = slot.fallback == ICON_BROADCAST ? RGB24(0xDB3343) :
            slot.fallback == ICON_MOD ? RGB24(0x168958) :
            slot.fallback == ICON_VIP ? RGB24(0xBC357F) : RGB24(0x6844BF);
        ui_round(dc, center(midx(rect), midy(rect), DIP(16), DIP(16)), DIP(3), color);
        ui_symbol(dc, slot.fallback, midx(rect), midy(rect), DIP(14), FORE);
    }
}

static void paint_row(transcript *t, HDC dc, row *r, int y, ULONGLONG now, unsigned *delay)
{
    r->next_frame = 0;
    if (r->badge_count && r->count) paint_badges(t, dc, r, y, now, delay);
    for (int i = 0; i < r->count; ++i) {
        run *item = r->runs+i;
        RECT rect = box(item->x, y+item->y, item->w, item->h);
        if (rect.bottom < t->top || rect.top >= t->h) continue;
        if (item->emote) {
            tw_frame f = tw_emote_frame(t->emotes, item->emote, now);
            schedule(r, f, now, delay);
            if (paint_image(t, dc, rect, f) || item->style == OVERLAY) continue;
        }
        bool name = item->style == NAME;
        HFONT old = SelectObject(dc, name ? t->name : t->normal);
        SetTextColor(dc, name || r->event->action ? r->color : item->emote ? MUTED : FORE);
        DrawTextW(dc, r->text+item->start, item->length, &rect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                  (item->style==RTL_TEXT ? DT_RTLREADING : 0));
        SelectObject(dc, old);
    }
}

// Positive offsets move the visible history toward older messages. Clamp
// using only the rows that could fit in this window, even on a catalog change.
static int viewport(transcript *t, HDC dc)
{
    int bottom = t->h-DIP(8), top = t->top+DIP(10);
    if (!t->count) { latest(t); return bottom; }
    int *i = &t->anchor, *offset = &t->offset;
    while (*i > 0 && *offset >= row_height(t, dc, *i))
        *offset -= row_height(t, dc, (*i)--);
    while (*i+1 < t->count && *offset < 0)
        *offset += row_height(t, dc, ++*i);
    *offset = larger(0, *offset);
    int y = bottom + *offset;
    for (int j = *i; j >= 0 && y > top; j--) y -= row_height(t, dc, j);
    if (y > top) {
        *offset -= y-top;
        while (*i+1 < t->count && *offset < 0)
            *offset += row_height(t, dc, ++*i);
    }
    y = bottom + *offset;
    *offset = larger(0, *offset);
    if (following(t) && t->pending_count) {
        latest(t);
        return viewport(t,dc);
    }
    return y;
}

static RECT jump_rect(transcript *t)
{
    return following(t) ? (RECT){0} : center(t->w/2, t->h-DIP(30), DIP(150), DIP(34));
}

// The buffer has to start out zeroed: a full one keeps its last terminator.
static void append_name(WCHAR *names, size_t size, const WCHAR *separator, const WCHAR *text, int length)
{
    size_t used = wcslen(names);
    _snwprintf(names+used, size-used-1, L"%ls%.*ls", used ? separator : L"", length, text);
}

static void badge_title(hit *h, row_badge badge)
{
    const char *title = tw_emote_title(badge.emote);
    size_t n = strlen(title);
    if (n >= COUNT(h->text)) // UTF-16 never needs more units than UTF-8 has bytes
        for (n = COUNT(h->text)-1; n && (title[n] & 0xC0) == 0x80;) --n;
    if (n) h->text[MultiByteToWideChar(CP_UTF8, 0, title, (int)n, h->text, COUNT(h->text)-1)] = 0;
    else if (badge.title) wcscpy(h->text, badge.title);
}

// Uses the positions of the last full paint, so it matches what is on screen.
static hit hit_test(transcript *t, POINT p)
{
    hit found = {0};
    RECT view = box(0, t->top, t->w, t->h-t->top), jump = jump_rect(t);
    if (!PtInRect(&view, p) || PtInRect(&jump, p)) return found;
    row *r = NULL;
    for (int i = 0; i < t->count && !r; ++i) {
        row *candidate = at(t,i);
        if (candidate->screen_y != INT_MIN && p.y >= candidate->screen_y &&
            p.y < candidate->screen_y+candidate->height) r = candidate;
    }
    if (!r || !r->count) return found;
    for (int i = 0; i < r->badge_count; ++i) {
        RECT rect = badge_rect(t, r, r->screen_y, i);
        if (!PtInRect(&rect, p)) continue;
        badge_title(&found, r->badges[i]);
        IntersectRect(&found.target, &rect, &view);
        return found;
    }
    for (int i = 0, end; i < r->count; i = end) {
        end = i+1;
        if (r->runs[i].style != EMOTE) continue;
        hit stack = {.is_emote=true};
        bool base = false, inside = false;
        for (end = i; end < r->count && (end == i || r->runs[end].style == OVERLAY); ++end) {
            run *item = r->runs+end;
            RECT rect = box(item->x, r->screen_y+item->y, item->w, item->h);
            append_name(stack.text, COUNT(stack.text), L" + ", r->text+item->start, item->length);
            append_name(stack.copy, COUNT(stack.copy), L" ", r->text+item->start, item->length);
            UnionRect(&stack.target, &stack.target, &rect);
            if (!PtInRect(&rect, p)) continue;
            inside = true;
            base |= end == i;
        }
        // A wide overlay can cover the next emote, which has to stay reachable.
        if (!base && (!inside || found.text[0])) continue;
        found = stack;
        IntersectRect(&found.target, &found.target, &view);
        if (base) break;
    }
    return found;
}

static bool update_tip(transcript *t)
{
    hit h = {0};
    if (t->has_mouse) h = hit_test(t, t->mouse);
    if (!wcscmp(h.text, t->tip) && EqualRect(&h.target, &t->tip_target)) return false;
    wcscpy(t->tip, h.text);
    t->tip_target = h.target;
    return true;
}

static RECT tip_rect(transcript *t, HDC dc)
{
    int w = clamp(ui_measure(dc, t->title, t->tip) + 2*DIP(10), DIP(36), larger(DIP(36), t->w-DIP(12)));
    int h = DIP(28), y = t->tip_target.top-h-DIP(5);
    if (y < t->top+DIP(4)) y = t->tip_target.bottom+DIP(5);
    return box(clamp(midx(t->tip_target)-w/2, DIP(6), t->w-w-DIP(6)), y, w, h);
}

static void paint(transcript *t, HDC dest, RECT dirty)
{
    // The rounded corners of a tip can't be blended again over an older frame.
    bool full = t->redraw || t->tip[0] || !t->canvas.dc || t->canvas.w != t->w || t->canvas.h != t->h;
    HDC dc = ui_buffer(&t->canvas, dest, t->w, t->h);
    t->redraw = false;
    ULONGLONG now = GetTickCount64();
    unsigned delay = 0;
    if (!full && dc != dest) {
        // Only redraw the lines whose animation deadline has passed.
        int saved = SaveDC(dc);
        IntersectClipRect(dc,1,t->top,t->w,t->h);
        for (int i = t->anchor; i >= 0; --i) {
            row *r = at(t,i);
            if (r->screen_y == INT_MIN) break;
            if (!r->next_frame) continue;
            if (r->next_frame <= now) {
                RECT area = box(1,r->screen_y,t->w-1,r->height);
                if (!RectVisible(dest,&area)) {
                    delay = 1;
                    continue;
                }
                ui_fill(dc,area,SIDE);
                paint_row(t,dc,r,r->screen_y,now,&delay);
            } else if (!delay || r->next_frame-now < delay)
                delay = (unsigned)(r->next_frame-now);
        }
        RestoreDC(dc,saved);
        goto overlay;
    }
    SetBkMode(dc, TRANSPARENT);
    ui_fill(dc, box(0,0,t->w,t->h), SIDE);
    ui_fill(dc, box(0,0,1,t->h), LINE);
    ui_fill(dc, box(0,t->top-1,t->w,1), LINE);
    ui_text(dc, box(t->padding,0,t->w-DIP(95),t->top), t->title, FORE, L"Stream chat", DT_LEFT);
    t->close = center(t->w-DIP(25), t->top/2, DIP(32), DIP(32));
    if (t->hover) ui_round(dc, t->close, DIP(6), HOVER);
    ui_symbol(dc, ICON_CLOSE, midx(t->close), midy(t->close), DIP(16), MUTED);
    if (!t->connected && t->count)
        ui_text(dc, box(DIP(112),0,t->w-DIP(155),t->top), t->small, MUTED, t->status, DT_RIGHT);
    if (!t->count)
        ui_text(dc, box(t->padding,t->top+DIP(8),t->w-2*t->padding,DIP(44)),
                t->small, MUTED, t->connected ? L"Waiting for messages…" : t->status, DT_LEFT);
    int y = viewport(t, dc);
    int saved = SaveDC(dc);
    IntersectClipRect(dc, 1, t->top, t->w, t->h);
    for (int i = 0; i < t->count; ++i) at(t,i)->screen_y = INT_MIN;
    for (int i = t->anchor; i >= 0 && y > t->top; --i) {
        y -= row_height(t, dc, i);
        row *r = at(t,i);
        r->screen_y = y;
        paint_row(t, dc, r, y, now, &delay);
    }
    RestoreDC(dc, saved);
    update_tip(t); // the rows can have moved under a resting mouse
overlay:
    t->jump = jump_rect(t);
    if (!following(t)) {
        ui_round(dc, t->jump, DIP(9), t->over_jump ? RGB24(0xCBB8FF) : ACCENT);
        ui_symbol(dc, ICON_DOWN, t->jump.left+DIP(20), midy(t->jump), DIP(16), SIDE);
        ui_text(dc, box(t->jump.left+DIP(23), t->jump.top, width(t->jump)-DIP(26), height(t->jump)),
                t->title, SIDE, L"Jump to latest", DT_CENTER);
    }
    if (t->tip[0]) {
        RECT pill = tip_rect(t, dc);
        ui_round(dc, pill, DIP(7), RGB24(0x4A4A55));
        ui_round(dc, inset(pill, 1, 1), DIP(6), FIELD);
        ui_text(dc, inset(pill, DIP(10), 0), t->title, FORE, t->tip, DT_CENTER);
    }
    if (dest != dc)
        BitBlt(dest, dirty.left, dirty.top, width(dirty), height(dirty), dc, dirty.left, dirty.top, SRCCOPY);
    KillTimer(t->hwnd, ANIMATE);
    if (t->active && delay) SetTimer(t->hwnd, ANIMATE, larger(33, (int)delay), NULL);
}

static void copy_text(HWND hwnd, const WCHAR *text)
{
    size_t size = (wcslen(text)+1) * sizeof(WCHAR);
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, size);
    void *copy = data ? GlobalLock(data) : NULL;
    if (!copy) { GlobalFree(data); return; }
    memcpy(copy, text, size);
    GlobalUnlock(data);
    if (OpenClipboard(hwnd)) {
        EmptyClipboard();
        if (SetClipboardData(CF_UNICODETEXT, data)) data = NULL;
        CloseClipboard();
    }
    GlobalFree(data);
}

static void copy_row(transcript *t, POINT point)
{
    POINT local = point;
    ScreenToClient(t->hwnd, &local);
    if (local.y < t->top) return;
    row *r = NULL;
    for (int i = 0; i < t->count; ++i) {
        int y = at(t,i)->screen_y;
        if (y != INT_MIN && local.y >= y && local.y < y+at(t,i)->height) {
            r = at(t,i);
            break;
        }
    }
    if (!r) return;
    // The menu pumps messages and can receive moderation events during tracking.
    int n = MultiByteToWideChar(CP_UTF8, 0, r->event->text, -1, NULL, 0);
    WCHAR *message = calloc((size_t)larger(n, 1), sizeof(WCHAR));
    if (!message) return;
    ui_utf16(message, n, r->event->text);
    hit h = hit_test(t, local);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 1, L"Copy message");
    if (h.is_emote) AppendMenuW(menu, MF_STRING, 2, L"Copy emote name");
    int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, t->hwnd, NULL);
    DestroyMenu(menu);
    if (cmd) copy_text(t->hwnd, cmd == 2 ? h.copy : message);
    free(message);
}

static LRESULT CALLBACK transcript_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    transcript *t = (transcript *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_CREATE) {
        t = calloc(1, sizeof(*t));
        if (!t) return -1;
        t->hwnd = hwnd;
        latest(t);
        fonts(t, GetDpiForWindow(hwnd));
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)t);
        return 0;
    }
    if (!t) return DefWindowProcW(hwnd, msg, wp, lp);
    POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (msg) {
    case CHAT_READY: {
        tw_chat_event *e;
        int n = 0;
        while ((e = tw_chat_pop(t->chat))) {
            accept(t, e);
            if (++n >= 100) { PostMessageW(hwnd, CHAT_READY, 0, 0); break; }
        }
        if (t->redraw) invalidate(t);
        return 0;
    }
    case ART_READY:
        if (t->emotes && tw_emotes_pump(t->emotes)) relayout(t);
        if (t->active && tw_emotes_need_retry(t->emotes)) SetTimer(hwnd, RETRY_CATALOG, 60000, NULL);
        invalidate(t);
        return 0;
    case WM_TIMER:
        KillTimer(hwnd, wp);
        if (wp == RETRY_CATALOG) {
            if (t->active && tw_emotes_need_retry(t->emotes)) tw_emotes_room(t->emotes,t->room);
        } else if (t->active) {
            ULONGLONG now = GetTickCount64();
            bool due = false;
            for (int i = t->anchor; i >= 0; --i) {
                row *r = at(t,i);
                if (r->screen_y == INT_MIN) break;
                if (!r->next_frame || r->next_frame > now) continue;
                RECT rect = box(1,r->screen_y,t->w-1,r->height);
                // A tip redraws every row, so all their frames have to reach the screen.
                InvalidateRect(hwnd,t->tip[0] ? NULL : &rect,FALSE);
                due = true;
            }
            if (!due) InvalidateRect(hwnd,&t->close,FALSE);
        }
        return 0;
    case WM_SIZE:
        if (t->w != LOWORD(lp)) relayout(t);
        t->w = LOWORD(lp);
        t->h = HIWORD(lp);
        invalidate(t);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dest = BeginPaint(hwnd, &ps);
        if (t->active && t->w && t->h) paint(t, dest, ps.rcPaint);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (!t->count) return 0;
        t->wheel += GET_WHEEL_DELTA_WPARAM(wp) * DIP(60);
        t->offset += t->wheel / WHEEL_DELTA;
        t->wheel %= WHEEL_DELTA;
        invalidate(t);
        return 0;
    case WM_KEYDOWN:
        if (!t->count) return 0;
        if (wp == VK_END) latest(t);
        else if (wp == VK_PRIOR || wp == VK_NEXT)
            t->offset += (wp == VK_PRIOR ? 1 : -1) * (t->h-t->top-DIP(20));
        else return DefWindowProcW(hwnd, msg, wp, lp);
        invalidate(t);
        return 0;
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: {
        bool close = msg == WM_MOUSEMOVE && PtInRect(&t->close, p);
        bool jump = msg == WM_MOUSEMOVE && PtInRect(&t->jump, p);
        if (close || jump) SetCursor(LoadCursorW(NULL, IDC_HAND));
        if (msg == WM_MOUSEMOVE && !t->has_mouse) ui_leave(hwnd);
        t->has_mouse = msg == WM_MOUSEMOVE;
        t->mouse = p;
        bool tip = update_tip(t);
        if (tip || close != t->hover || jump != t->over_jump) {
            t->hover = close;
            t->over_jump = jump;
            invalidate(t);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (PtInRect(&t->close,p)) PostMessageW(GetParent(hwnd), WM_COMMAND, CMD_HIDE_CHAT, 0);
        if (PtInRect(&t->jump,p)) { latest(t); invalidate(t); }
        return 0;
    case WM_CONTEXTMENU:
        copy_row(t, p);
        return 0;
    case WM_DESTROY:
        transcript_release(transcript_detach(hwnd));
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND transcript_create(HWND owner)
{
    WNDCLASSW cls = {.lpfnWndProc = transcript_proc, .hInstance = GetModuleHandleW(NULL),
                     .hCursor = LoadCursorW(NULL, IDC_ARROW), .lpszClassName = L"TwitchMPVChat"};
    RegisterClassW(&cls);
    return CreateWindowExW(0, cls.lpszClassName, L"Stream chat", WS_CHILD | WS_CLIPSIBLINGS,
                           0,0,0,0,owner,NULL,cls.hInstance,NULL);
}

void transcript_join(HWND hwnd, const char *login, const char *room)
{
    transcript *t = (transcript *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!t || !strcmp(t->login, login)) return;
    tw_chat_close(t->chat);
    clear_history(t);
    latest(t);
    strcpy(t->login, login);
    t->connected = false;
    wcscpy(t->status, L"Connecting…");
    snprintf(t->room,sizeof(t->room),"%s",room ? room : "");
    if (t->emotes) tw_emotes_room(t->emotes, t->room);
    else t->emotes = tw_emotes_scaled(t->room, hwnd, ART_READY, DIP(28));
    t->chat = tw_chat_join(login, hwnd, CHAT_READY);
    if (!t->chat) wcscpy(t->status, L"Could not start chat");
    invalidate(t);
}

void transcript_active(HWND hwnd, bool visible)
{
    transcript *t = (transcript *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!t || t->active == visible) return;
    t->active = visible;
    if (visible) {
        invalidate(t);
        if (tw_emotes_need_retry(t->emotes)) tw_emotes_room(t->emotes,t->room);
    } else {
        KillTimer(hwnd, ANIMATE);
        KillTimer(hwnd, RETRY_CATALOG);
        t->has_mouse = false;
        update_tip(t);
        ui_free_canvas(&t->canvas);
        free_image(t);
    }
}

void transcript_dpi(HWND hwnd, UINT dpi)
{
    transcript *t = (transcript *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!t || dpi == t->dpi) return;
    // Decoded frames are prefiltered to the exact physical row height.
    // Two monitors can need different pixels even within the same CDN tier.
    bool rescale = DIP(28) != px(dpi,28);
    fonts(t, dpi);
    if (rescale && t->emotes) {
        tw_emotes_close(t->emotes);
        t->emotes = tw_emotes_scaled(t->room, hwnd, ART_READY, DIP(28));
    }
    invalidate(t);
}

struct transcript *transcript_detach(HWND hwnd)
{
    if (!hwnd) return NULL;
    KillTimer(hwnd, ANIMATE);
    KillTimer(hwnd, RETRY_CATALOG);
    return (transcript *)SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
}

void transcript_release(transcript *t)
{
    if (!t) return;
    tw_chat_close(t->chat);
    tw_emotes_close(t->emotes);
    clear_history(t);
    fonts(t, 0);
    ui_free_canvas(&t->canvas);
    free_image(t);
    free(t);
}
