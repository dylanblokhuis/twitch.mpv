#include "ui.h"
#include <objidl.h>
#include <gdiplus.h>

static ULONG_PTR token;

bool ui_start(void)
{
    GdiplusStartupInput input = {.GdiplusVersion = 1};
    return GdiplusStartup(&token, &input, NULL) == Ok;
}

void ui_stop(void)
{
    if (token) GdiplusShutdown(token);
}

void ui_utf16(WCHAR *dst, int cap, const char *s)
{
    if (!s || !MultiByteToWideChar(CP_UTF8, 0, s, -1, dst, cap)) dst[0] = 0;
}

HFONT ui_font(UINT dpi, int pixels, int weight)
{
    return CreateFontW(-px(dpi, pixels), 0, 0, 0, weight, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
}

void ui_free_canvas(ui_canvas *c)
{
    if (c->dc) {
        SelectObject(c->dc, c->original);
        DeleteObject(c->bitmap);
        DeleteDC(c->dc);
    }
    *c = (ui_canvas){0};
}

HDC ui_buffer(ui_canvas *c, HDC dest, int w, int h)
{
    if (!w || !h) return dest;
    if (c->w != w || c->h != h) {
        ui_free_canvas(c);
        c->dc = CreateCompatibleDC(dest);
        c->bitmap = CreateCompatibleBitmap(dest, w, h);
        if (!c->dc || !c->bitmap) {
            if (c->bitmap) DeleteObject(c->bitmap);
            if (c->dc) DeleteDC(c->dc);
            *c = (ui_canvas){0};
            return dest;
        }
        c->original = SelectObject(c->dc, c->bitmap);
        c->w = w;
        c->h = h;
        SetBkMode(c->dc, TRANSPARENT);
    }
    return c->dc;
}

void ui_fill(HDC dc, RECT r, COLORREF color)
{
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, GetStockObject(DC_BRUSH));
}

static ARGB argb(COLORREF c)
{
    return 0xff000000u | ((unsigned)GetRValue(c) << 16) | (GetGValue(c) << 8) | GetBValue(c);
}

static GpGraphics *graphics(HDC dc)
{
    GpGraphics *g = NULL;
    if (GdipCreateFromHDC(dc, &g) != Ok) return NULL;
    GdipSetSmoothingMode(g, SmoothingModeAntiAlias);
    return g;
}

void ui_round(HDC dc, RECT r, int radius, COLORREF fill)
{
    int d = smaller(2 * radius, smaller(width(r), height(r)));
    if (d < 2) { ui_fill(dc, r, fill); return; }
    GpGraphics *g = graphics(dc);
    if (!g) { ui_fill(dc, r, fill); return; }
    GpSolidFill *ink = NULL;
    GpPath *p = NULL;
    GdipCreateSolidFill(argb(fill), &ink);
    GdipCreatePath(FillModeWinding, &p);
    GdipAddPathArcI(p, r.left, r.top, d, d, 180, 90);
    GdipAddPathArcI(p, r.right-d, r.top, d, d, -90, 90);
    GdipAddPathArcI(p, r.right-d, r.bottom-d, d, d, 0, 90);
    GdipAddPathArcI(p, r.left, r.bottom-d, d, d, 90, 90);
    GdipClosePathFigure(p);
    GdipFillPath(g, (GpBrush *)ink, p);
    GdipDeletePath(p);
    GdipDeleteBrush((GpBrush *)ink);
    GdipDeleteGraphics(g);
}

void ui_dot(HDC dc, int x, int y, int size, COLORREF color)
{
    GpGraphics *g = graphics(dc);
    if (!g) return;
    GpSolidFill *ink = NULL;
    GdipCreateSolidFill(argb(color), &ink);
    GdipFillEllipseI(g, (GpBrush *)ink, x-size/2, y-size/2, size, size);
    GdipDeleteBrush((GpBrush *)ink);
    GdipDeleteGraphics(g);
}

static void mark(GpGraphics *g)
{
    GpPath *p = NULL;
    GdipCreatePath(FillModeAlternate, &p);
    GdipAddPathLine(p, 25,77, 19,77);
    GdipAddPathBezier(p, 19,77, 10,77, 4,71, 4,62);
    GdipAddPathLine(p, 4,62, 4,22);
    GdipAddPathBezier(p, 4,22, 4,13, 10,7, 19,7);
    GdipAddPathLine(p, 19,7, 81,7);
    GdipAddPathBezier(p, 81,7, 90,7, 96,13, 96,22);
    GdipAddPathLine(p, 96,22, 96,62);
    GdipAddPathBezier(p, 96,62, 96,71, 90,77, 81,77);
    GdipAddPathLine(p, 81,77, 51,77);
    GdipAddPathLine(p, 51,77, 30,93);
    GdipAddPathBezier(p, 30,93, 27,95, 25,94, 25,90);
    GdipClosePathFigure(p);
    GdipAddPathBezier(p, 41,23, 38,21, 36,23, 36,26);
    GdipAddPathLine(p, 36,26, 36,58);
    GdipAddPathBezier(p, 36,58, 36,61, 38,63, 41,61);
    GdipAddPathLine(p, 41,61, 69,45);
    GdipAddPathBezier(p, 69,45, 72,43, 72,41, 69,39);
    GdipClosePathFigure(p);
    GpPointF a = {25, 4}, b = {61, 93};
    GpLineGradient *ink = NULL;
    GdipCreateLineBrush(&a, &b, 0xffcfb9ff, 0xff9362ff, WrapModeTileFlipXY, &ink);
    GdipFillPath(g, (GpBrush *)ink, p);
    GdipDeleteBrush((GpBrush *)ink);
    GdipDeletePath(p);
}

void ui_symbol(HDC dc, ui_icon id, int x, int y, int size, COLORREF color)
{
    GpGraphics *g = graphics(dc);
    if (!g) return;
    float scale = (float)size / (id == ICON_MARK ? 100 : 24);
    GdipTranslateWorldTransform(g, x - size * 0.5f, y - size * 0.5f, MatrixOrderPrepend);
    GdipScaleWorldTransform(g, scale, scale, MatrixOrderPrepend);
    GpPen *pen = NULL;
    GpSolidFill *ink = NULL;
    GdipCreatePen1(argb(color), 2, UnitWorld, &pen);
    GdipSetPenLineCap197819(pen, LineCapRound, LineCapRound, DashCapRound);
    GdipSetPenLineJoin(pen, LineJoinRound);
    GdipCreateSolidFill(argb(color), &ink);
    GpBrush *fill = (GpBrush *)ink;
#define L(...) GdipDrawLine(g, pen, __VA_ARGS__)
#define PATH(...) do { GpPointF pts[] = { __VA_ARGS__ }; GdipDrawLines(g, pen, pts, COUNT(pts)); } while (0)
#define POLY(...) do { GpPointF pts[] = { __VA_ARGS__ }; GdipFillPolygon(g, fill, pts, COUNT(pts), FillModeWinding); } while (0)
    switch (id) {
    case ICON_MARK: mark(g); break;
    case ICON_PLAY: POLY({5,2},{22,12},{5,22}); break;
    case ICON_PAUSE:
        GdipFillRectangle(g, fill, 5, 3, 5, 18);
        GdipFillRectangle(g, fill, 14, 3, 5, 18);
        break;
    case ICON_MUTE: case ICON_SOUND: case ICON_AUDIO:
        POLY({1,8},{6,8},{12,3},{12,21},{6,16},{1,16});
        if (id == ICON_MUTE) { L(16,9,22,15); L(22,9,16,15); }
        else {
            GdipDrawArc(g, pen, 7, 6, 10, 12, -42, 84);
            GdipDrawArc(g, pen, 2, 1, 20, 22, -42, 84);
        }
        break;
    case ICON_CHAT:
        PATH({3,4},{21,4},{21,17},{11,17},{6,21},{6,17},{3,17},{3,4});
        L(8,9,16,9); L(8,12.5f,13,12.5f);
        break;
    case ICON_FULLSCREEN: case ICON_WINDOW:
        for (int i = 0; i < 4; ++i) {
            if (id == ICON_FULLSCREEN) PATH({3,9},{3,4},{8,4});
            else PATH({3,9},{8,9},{8,4});
            GdipTranslateWorldTransform(g, 24, 0, MatrixOrderPrepend);
            GdipRotateWorldTransform(g, 90, MatrixOrderPrepend);
        }
        break;
    case ICON_CHEVRON: PATH({5,9},{12,16},{19,9}); break;
    case ICON_LINK:
        GdipDrawBezier(g, pen, 10,7, 20,-5, 29,7, 14,15);
        GdipDrawBezier(g, pen, 14,17, 4,29, -5,17, 10,9);
        L(9,15,15,9);
        break;
    case ICON_OPEN: L(4,12,20,12); L(12,4,12,20); break;
    case ICON_CLOSE: L(5,5,19,19); L(19,5,5,19); break;
    case ICON_INFO:
        GdipDrawEllipse(g, pen, 2,2,20,20);
        GdipFillEllipse(g, fill, 10.5,6,3,3);
        L(12,12,12,17);
        break;
    case ICON_RETRY:
        GdipDrawArc(g, pen, 3,3,18,18, -55, 295);
        PATH({15,1},{21,6},{15,7});
        break;
    case ICON_DOWN: L(12,3,12,20); PATH({5,13},{12,20},{19,13}); break;
    case ICON_MOD:
        POLY({4,19},{15,5},{22,2},{19,9},{6,21});
        L(3,12,12,21);
        break;
    case ICON_STAR: POLY({12,1},{15,8},{23,9},{17,15},{19,23},{12,19},{5,23},{7,15},{1,9},{9,8}); break;
    case ICON_VIP: POLY({2,9},{7,4},{17,4},{22,9},{12,21}); break;
    case ICON_BROADCAST: GdipFillEllipse(g, fill, 5,5,14,14); break;
    }
#undef POLY
#undef PATH
#undef L
    GdipDeletePen(pen);
    GdipDeleteBrush(fill);
    GdipDeleteGraphics(g);
}

int ui_measure(HDC dc, HFONT font, const WCHAR *text)
{
    HFONT old = SelectObject(dc, font);
    SIZE size = {0};
    GetTextExtentPoint32W(dc, text, (int)wcslen(text), &size);
    SelectObject(dc, old);
    return size.cx;
}

void ui_text(HDC dc, RECT r, HFONT font, COLORREF color, const WCHAR *text, UINT align)
{
    if (!text || !*text || r.right <= r.left) return;
    HFONT old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &r, align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, old);
}

void ui_leave(HWND hwnd)
{
    TRACKMOUSEEVENT event = {sizeof event, TME_LEAVE, hwnd, 0};
    TrackMouseEvent(&event);
}

#include <shlwapi.h>
struct ui_avatar {
    IStream *stream;
    GpImage *image;
};

void ui_avatar_free(ui_avatar *a)
{
    if (!a) return;
    if (a->image) GdipDisposeImage(a->image);
    if (a->stream) a->stream->lpVtbl->Release(a->stream);
    free(a);
}

ui_avatar *ui_avatar_load(const unsigned char *data, size_t length)
{
    if (!data || !length || length > 512*1024) return NULL;
    ui_avatar *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    a->stream = SHCreateMemStream(data, (UINT)length);
    UINT w, h;
    if (!a->stream || GdipLoadImageFromStream(a->stream, &a->image) != Ok ||
        GdipGetImageWidth(a->image, &w) != Ok || GdipGetImageHeight(a->image, &h) != Ok ||
        !w || !h || w > 512 || h > 512) {
        ui_avatar_free(a);
        return NULL;
    }
    return a;
}

void ui_avatar_paint(HDC dc, ui_avatar *a, RECT r)
{
    if (!a) { ui_symbol(dc, ICON_MARK, midx(r), midy(r), width(r), ACCENT); return; }
    GpGraphics *g = graphics(dc);
    if (!g) return;
    GpPath *clip = NULL;
    GdipCreatePath(FillModeWinding, &clip);
    GdipAddPathEllipseI(clip, r.left, r.top, width(r), height(r));
    GdipSetClipPath(g, clip, CombineModeIntersect);
    GdipSetInterpolationMode(g, InterpolationModeHighQualityBicubic);
    GdipDrawImageRectI(g, a->image, r.left, r.top, width(r), height(r));
    GdipDeletePath(clip);
    GdipDeleteGraphics(g);
}
