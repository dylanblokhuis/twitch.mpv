// Exercise the real chat layout with owned synthetic messages.
// Badge rows use fake catalogs and pixels, so they need no network. Everything
// else goes to the real implementation.
#include "../../windows/emotes.h"
static tw_emote *test_badge(tw_emotes *, const char *);
static tw_emote *test_lookup(tw_emotes *, const char *);
static tw_emote *test_twitch(tw_emotes *, const char *);
static tw_frame test_frame(tw_emotes *, tw_emote *, uint64_t);
static bool test_zero_width(const tw_emote *);
static double test_aspect(const tw_emote *);
static const char *test_title(const tw_emote *);
// Menus are modal and the clipboard belongs to whoever runs the tests.
static BOOL test_menu(HMENU, UINT, int, int, int, HWND, const RECT *);
static HANDLE test_clipboard(UINT, HANDLE);
static BOOL test_open(HWND);
static BOOL test_nothing(void);
#define tw_emotes_badge test_badge
#define tw_emotes_lookup test_lookup
#define tw_emotes_twitch test_twitch
#define tw_emote_frame test_frame
#define tw_emote_zero_width test_zero_width
#define tw_emote_aspect test_aspect
#define tw_emote_title test_title
#define TrackPopupMenu test_menu
#define SetClipboardData test_clipboard
#define OpenClipboard test_open
#define EmptyClipboard test_nothing
#define CloseClipboard test_nothing
#include "../../windows/transcript.c"
#undef tw_emotes_badge
#undef tw_emotes_lookup
#undef tw_emotes_twitch
#undef tw_emote_frame
#undef tw_emote_zero_width
#undef tw_emote_aspect
#undef tw_emote_title
#undef TrackPopupMenu
#undef SetClipboardData
#undef OpenClipboard
#undef EmptyClipboard
#undef CloseClipboard
#include <stdio.h>

static char fake_catalog, subscriber, gifter, loading, untitled;
// A square 7TV emote, a wide zero-width one, an animated one and a Twitch emote.
static char base_emote, wide_overlay, animated, native;
#define FAKE ((tw_emotes *)&fake_catalog)
static bool badges_loaded;

static tw_emote *test_badge(tw_emotes *e, const char *badge)
{
    if (e != FAKE) return tw_emotes_badge(e,badge);
    if (!badges_loaded) return NULL;
    if (!strcmp(badge,"subscriber/12")) return (tw_emote *)&subscriber;
    if (!strcmp(badge,"sub-gifter/50")) return (tw_emote *)&gifter;
    if (!strcmp(badge,"founder/9")) return (tw_emote *)&untitled;
    if (!strcmp(badge,"premium/1") || !strcmp(badge,"vip/1")) return (tw_emote *)&loading;
    return NULL;
}

static tw_emote *test_lookup(tw_emotes *e, const char *token)
{
    if (e != FAKE) return tw_emotes_lookup(e,token);
    if (!strcmp(token,"FeelsOkayMan")) return (tw_emote *)&base_emote;
    if (!strcmp(token,"SnowTime")) return (tw_emote *)&wide_overlay;
    if (!strcmp(token,"Clap")) return (tw_emote *)&animated;
    return NULL;
}

static tw_emote *test_twitch(tw_emotes *e, const char *id)
{
    return e == FAKE ? (tw_emote *)&native : tw_emotes_twitch(e,id);
}

static bool fake(const tw_emote *emote)
{
    const char *const all[] = {&subscriber,&gifter,&loading,&untitled,&base_emote,&wide_overlay,&animated,&native};
    for (size_t i=0; i<COUNT(all); ++i) if ((const char *)emote == all[i]) return true;
    return false;
}

static bool test_zero_width(const tw_emote *emote)
{
    return fake(emote) ? (const char *)emote == &wide_overlay : tw_emote_zero_width(emote);
}

static double test_aspect(const tw_emote *emote)
{
    return !fake(emote) ? tw_emote_aspect(emote) : (const char *)emote == &wide_overlay ? 3 : 1;
}

static const char *test_title(const tw_emote *emote)
{
    if (!fake(emote)) return tw_emote_title(emote);
    return (const char *)emote == &subscriber ? "1-Year Subscrib\xc3\xa9r" : (const char *)emote == &untitled ? "" :
        (const char *)emote == &native ? "25" : "Other";
}

static int menu_items, menu_choice;
static WCHAR menu_last[64], copied[512];

static BOOL test_menu(HMENU menu, UINT flags, int x, int y, int reserved, HWND hwnd, const RECT *rect)
{
    (void)flags; (void)x; (void)y; (void)reserved; (void)hwnd; (void)rect;
    menu_items = GetMenuItemCount(menu);
    GetMenuStringW(menu,(UINT)menu_items-1,menu_last,COUNT(menu_last),MF_BYPOSITION);
    return menu_choice;
}

static HANDLE test_clipboard(UINT format, HANDLE data)
{
    if (format != CF_UNICODETEXT) return NULL;
    wcscpy(copied,GlobalLock(data));
    GlobalUnlock(data);
    GlobalFree(data);
    return data;
}

static BOOL test_open(HWND hwnd) { return hwnd != NULL; }
static BOOL test_nothing(void) { return TRUE; }

static tw_frame test_frame(tw_emotes *e, tw_emote *emote, uint64_t now)
{
    if (e != FAKE) return tw_emote_frame(e,emote,now);
    static uint32_t pixels[2][36*36];
    if (emote == (tw_emote *)&loading) return (tw_frame){.retry_ms=500};
    if (emote == (tw_emote *)&animated) return (tw_frame){.bgra=(unsigned char *)pixels[0],.width=36,.height=36,.next_ms=1};
    int n = emote == (tw_emote *)&gifter;
    for (int i=0; i<36*36; ++i) pixels[n][i] = n ? 0xFF10C0E0 : 0xFFE08010;
    int size = n ? 18 : 36; // one that fits exactly and one to scale down
    return (tw_frame){.bgra=(unsigned char *)pixels[n],.width=size,.height=size};
}

static transcript *pane(HWND hwnd) { return (transcript *)GetWindowLongPtrW(hwnd,GWLP_USERDATA); }

bool test_chat_connected(HWND hwnd) { return pane(hwnd)->connected; }
int test_chat_count(HWND hwnd) { return pane(hwnd)->count; }
void *test_chat_worker(HWND hwnd) { return pane(hwnd)->chat; }
bool test_chat_emote(HWND hwnd) { return pane(hwnd)->image_w > 0; }
void test_panel_offline(HWND hwnd) { strcpy(pane(hwnd)->login,"fixture"); }
bool test_panel_has_no_network(HWND hwnd) { return !pane(hwnd)->chat && !pane(hwnd)->emotes; }

static void message(transcript *t, char *text, char *user)
{
    tw_chat_event *e = calloc(1,sizeof(*e));
    *e = (tw_chat_event){.kind=TW_CHAT_MESSAGE, .text=text, .name="Viewer", .user_id=user,
                         .message_id="", .badges="subscriber/8", .color="#0000FF"};
    accept(t,e);
}

static int count_pixels(HDC dc, RECT r, COLORREF color)
{
    int n = 0;
    for (int y=r.top; y<r.bottom; ++y)
        for (int x=r.left; x<r.right; ++x) n += GetPixel(dc,x,y) == color;
    return n;
}

#define EXPECT(cond) do { if (!(cond)) { ok = false; printf("FAIL %s:%d: %s\n",__func__,__LINE__,#cond); } } while (0)

static bool test_badge_rows(HWND hwnd)
{
    enum { Y = 55 };
    const COLORREF mod = RGB24(0x168958), star = RGB24(0x6844BF), vip = RGB24(0xBC357F),
        image = RGB24(0xE08010), gift = RGB24(0x10C0E0);
    bool ok = true;
    transcript sample = {.w=340,.h=160,.emotes=FAKE}, *t = &sample;
    latest(t);
    fonts(t,96);
    HDC screen = GetDC(hwnd), dc = ui_buffer(&t->canvas,screen,t->w,t->h);
    SetBkMode(dc,TRANSPARENT);
    message(t,"hello","0");
    row *r = at(t,0);
    unsigned delay = 0;
#define SLOT(i) box(t->padding+21*(i),cy-9,18,18)
#define SHOW(list) do { r->event->badges = (list); relayout(t); row_height(t,dc,0); delay = 0; \
        ui_fill(dc,box(0,0,t->w,t->h),SIDE); paint_row(t,dc,r,Y,1000,&delay); } while (0)

    // Before the catalogs arrive only the known sets have an icon.
    badges_loaded = false;
    SHOW("moderator/1,subscriber/12,sub-gifter/50");
    int cy = Y+r->runs[0].y+r->runs[0].h/2;
    EXPECT(r->count==2 && r->runs[0].style==NAME && r->runs[1].style==TEXT);
    EXPECT(r->badge_count==2 && !r->badges[0].emote && r->badges[0].fallback==ICON_MOD && r->badges[1].fallback==ICON_STAR);
    EXPECT(r->runs[0].x==t->padding+2*21+2 && !delay && !r->next_frame);
    EXPECT(count_pixels(dc,SLOT(0),mod)>60 && count_pixels(dc,SLOT(1),star)>60);

    // A layout after that picks up the images for the same message.
    badges_loaded = true;
    SHOW("moderator/1,subscriber/12,sub-gifter/50");
    EXPECT(r->count==2 && r->badge_count==3 && r->runs[0].x==t->padding+3*21+2);
    EXPECT(count_pixels(dc,SLOT(0),mod)>60);
    EXPECT(count_pixels(dc,SLOT(1),image)==18*18 && !count_pixels(dc,SLOT(1),star));
    EXPECT(count_pixels(dc,SLOT(2),gift)==18*18);
    EXPECT(count_pixels(dc,box(0,Y,t->w,60),image)==18*18 && count_pixels(dc,box(0,Y,t->w,60),gift)==18*18);

    // An image on its way shows the icon if there is one, else nothing at all.
    SHOW("premium/1,vip/1");
    EXPECT(r->badge_count==2 && delay==500 && r->next_frame==1500);
    EXPECT(count_pixels(dc,SLOT(0),SIDE)==18*18 && count_pixels(dc,SLOT(1),vip)>60);

    // Unknown and malformed entries take no space.
    SHOW("no_audio/1,vip,/1,vip/,vip/1/2,,xvip/1");
    EXPECT(!r->badge_count && r->runs[0].x==t->padding);
    SHOW("");
    EXPECT(!r->badge_count && r->runs[0].x==t->padding);
    SHOW("lead_moderator/1,founder/0,broadcaster/1");
    EXPECT(r->badge_count==3 && r->badges[0].fallback==ICON_MOD && r->badges[1].fallback==ICON_STAR &&
           r->badges[2].fallback==ICON_BROADCAST);

    // Bounded, and a narrow pane keeps room for the name.
    SHOW("vip/1,vip/1,vip/1,vip/1,vip/1,vip/1,vip/1,vip/1,vip/1,vip/1");
    EXPECT(r->badge_count==MAX_BADGES);
    t->w = 160;
    SHOW("vip/1,vip/1,vip/1,vip/1,vip/1,vip/1,vip/1,vip/1");
    EXPECT(r->badge_count==3 && r->runs[0].x+r->runs[0].w <= t->w-t->padding);
    // A name that does not fit after its badges must not be painted over by them.
    r->event->name = "AVeryLongViewerName";
    SHOW("subscriber/12,sub-gifter/50,subscriber/12");
    cy = Y+r->runs[0].h/2;
    EXPECT(r->runs[0].x==t->padding && r->runs[0].y>=r->runs[0].h);
    EXPECT(count_pixels(dc,SLOT(0),image)==18*18 && count_pixels(dc,SLOT(1),gift)==18*18);
    EXPECT(cy+9 <= Y+r->runs[0].y);

    clear_history(t);
    EXPECT(!r->badge_count);
    // Other pixel densities, from the same images.
    for (UINT dpi=120; dpi<=192; dpi+=24) {
        t->w = px(dpi,340);
        t->h = px(dpi,160);
        fonts(t,dpi);
        dc = ui_buffer(&t->canvas,screen,t->w,t->h);
        SetBkMode(dc,TRANSPARENT);
        message(t,"hello","0");
        r = at(t,0);
        t->top = 0;
        SHOW("subscriber/12,sub-gifter/50");
        int size = DIP(18);
        EXPECT(r->count==2 && count_pixels(dc,box(0,0,t->w,t->h),image)==size*size);
        EXPECT(r->runs[0].x==t->padding+2*DIP(21)+DIP(2));
        clear_history(t);
    }
#undef SLOT
#undef SHOW
    fonts(t,0);
    free_image(t);
    ui_free_canvas(&t->canvas);
    ReleaseDC(hwnd,screen);
    return ok;
}

static bool test_hover(HWND hwnd)
{
    const COLORREF border = RGB24(0x4A4A55);
    bool ok = true;
    transcript *t = pane(hwnd);
    int old_w = t->w, old_h = t->h;
    clear_history(t);
    latest(t);
    t->emotes = FAKE;
    badges_loaded = true;
    HDC dest = GetDC(hwnd);
    WCHAR shown[256];
    RECT pill;
#define PAINT() paint(t,dest,box(0,0,t->w,t->h))
#define MOVE(px,py) SendMessageW(hwnd,WM_MOUSEMOVE,0,MAKELPARAM(px,py))
#define LEAVE() SendMessageW(hwnd,WM_MOUSELEAVE,0,0)
#define TIP(s) (!wcscmp(t->tip,s))
#define RUN(r,i) box((r)->runs[i].x,(r)->screen_y+(r)->runs[i].y,(r)->runs[i].w,(r)->runs[i].h)
#define BORDER() count_pixels(t->canvas.dc,box(1,t->top,t->w-1,t->h-t->top),border)
    for (UINT dpi=96; dpi<=192; dpi+=24) {
        fonts(t,dpi);
        t->w = px(dpi,340);
        t->h = px(dpi,250); // full, so that new messages scroll the rest
        message(t,"plain words FeelsOkayMan","0");
        for (int i=0; i<4; ++i) message(t,"filler","0");
        message(t,"hello Kappa there","0");
        row *r = at(t,t->count-1);
        r->event->spans = calloc(1,sizeof(tw_span));
        r->event->spans[0] = (tw_span){.start=6,.end=11,.id="25"};
        r->event->span_count = 1;
        message(t,"FeelsOkayMan SnowTime FeelsOkayMan x","0");
        message(t,"Clap","0");
        PAINT();
        PAINT();
        EXPECT(!t->redraw && !BORDER());

        // The name typed in chat, not the id of a Twitch emote.
        r = at(t,5);
        EXPECT(r->count==4 && r->runs[2].style==EMOTE);
        RECT e = RUN(r,2), text = RUN(r,1);
        MOVE(midx(e),midy(e));
        EXPECT(TIP(L"Kappa") && EqualRect(&t->tip_target,&e) && t->redraw && t->has_mouse);
        PAINT();
        pill = tip_rect(t,t->canvas.dc);
        EXPECT(pill.bottom==e.top-DIP(5) && abs(midx(pill)-midx(e))<=1 && height(pill)==DIP(28));
        EXPECT(GetPixel(t->canvas.dc,midx(pill),pill.top)==border && GetPixel(t->canvas.dc,midx(pill),pill.bottom-1)==border);
        EXPECT(GetPixel(t->canvas.dc,pill.left+DIP(4),midy(pill))==FIELD);
        // Room for the whole name, without an ellipsis.
        EXPECT(width(inset(pill,DIP(10),0))>=ui_measure(t->canvas.dc,t->title,t->tip));
        // Moving within it is free. The edges are half open.
        MOVE(e.left,e.top);
        MOVE(e.right-1,e.bottom-1);
        EXPECT(TIP(L"Kappa") && !t->redraw);
        MOVE(e.right,midy(e));
        EXPECT(TIP(L"") && t->redraw);
        PAINT();
        EXPECT(!BORDER());
        for (int x=text.left; x<text.right; ++x) MOVE(x,midy(text));
        for (int y=text.top; y<text.bottom; ++y) MOVE(text.left+1,y);
        EXPECT(TIP(L"") && !t->redraw);
        MOVE(midx(e),midy(e));
        PAINT();
        EXPECT(BORDER());
        LEAVE();
        EXPECT(TIP(L"") && !t->has_mouse && t->redraw);
        PAINT();
        EXPECT(!BORDER());
        LEAVE();
        EXPECT(!t->redraw);

        // A stack, by its base and by the part of the overlay that sticks out.
        r = at(t,6);
        EXPECT(r->count==5 && r->runs[1].style==EMOTE && r->runs[2].style==OVERLAY && r->runs[3].style==EMOTE);
        e = RUN(r,1);
        RECT over = RUN(r,2), next = RUN(r,3), both;
        UnionRect(&both,&e,&over);
        EXPECT(over.left<e.left && over.right>next.left);
        MOVE(midx(e),midy(e));
        EXPECT(TIP(L"FeelsOkayMan + SnowTime") && EqualRect(&t->tip_target,&both));
        MOVE(over.left,midy(e));
        EXPECT(TIP(L"FeelsOkayMan + SnowTime") && EqualRect(&t->tip_target,&both));
        MOVE(next.left,midy(next)); // under the overlay, but an emote of its own
        EXPECT(TIP(L"FeelsOkayMan") && EqualRect(&t->tip_target,&next));
        PAINT();
        pill = tip_rect(t,t->canvas.dc);
        EXPECT(pill.left>=DIP(6) && pill.right<=t->w-DIP(6));

        // Animation frames behind a tip leave its blended corners alone.
        r = at(t,7);
        e = RUN(r,1);
        MOVE(midx(e),midy(e));
        PAINT();
        pill = tip_rect(t,t->canvas.dc);
        COLORREF corner[64];
        for (int i=0; i<64; ++i) corner[i] = GetPixel(t->canvas.dc,pill.left+i%8,pill.top+i/8);
        bool same = true;
        for (int n=0; n<4; ++n) {
            Sleep(16);
            EXPECT(r->next_frame && !t->redraw);
            PAINT();
            for (int i=0; i<64; ++i) same &= corner[i] == GetPixel(t->canvas.dc,pill.left+i%8,pill.top+i/8);
        }
        EXPECT(same && TIP(L"Clap"));

        // A new message pushes the emote away from a resting mouse.
        message(t,"plain","0");
        message(t,"plain","0");
        PAINT();
        EXPECT(!TIP(L"Clap") && t->has_mouse);
        r = at(t,t->count-3);
        e = RUN(r,1);
        MOVE(midx(e),midy(e));
        EXPECT(TIP(L"Clap"));
        SendMessageW(hwnd,WM_MOUSEWHEEL,MAKEWPARAM(0,(WORD)-120),0); // already at the end
        PAINT();
        EXPECT(TIP(L"Clap") && EqualRect(&t->tip_target,&e));
        LEAVE();
        PAINT();
        e = RUN(r,1);
        MOVE(midx(e),midy(e));
        PAINT();
        EXPECT(TIP(L"Clap"));
        t->offset += DIP(40);
        t->redraw = true;
        PAINT();
        EXPECT(!TIP(L"Clap") && !following(t));
        wcscpy(shown,t->tip);
        t->redraw = true;
        PAINT();
        EXPECT(TIP(shown));
        // Nothing is reachable through the header or the button over the last lines.
        MOVE(midx(t->jump),midy(t->jump));
        EXPECT(TIP(L"") && t->over_jump);
        LEAVE();
        EXPECT(!t->over_jump);
        clear_history(t);
        latest(t);

        // A line cut off by the header: the tip goes below, centered on the visible part.
        message(t,"FeelsOkayMan","0");
        message(t,"plain","0");
        t->redraw = true;
        PAINT();
        r = at(t,0);
        t->h -= r->screen_y+r->runs[1].y+DIP(10)-t->top;
        t->redraw = true;
        PAINT();
        e = RUN(r,1);
        MOVE(midx(e),t->top-1);
        EXPECT(TIP(L""));
        MOVE(midx(e),larger(e.top,t->top));
        EXPECT(TIP(L"FeelsOkayMan") && t->tip_target.top>=t->top);
        PAINT();
        pill = tip_rect(t,t->canvas.dc);
        EXPECT(pill.top==t->tip_target.bottom+DIP(5) && pill.left>=DIP(6));
        EXPECT(GetPixel(t->canvas.dc,midx(pill),pill.top)==border);
        LEAVE();
        clear_history(t);
        latest(t);
    }

    // Badges have titles too, but only emotes can be copied.
    fonts(t,96);
    t->w = 340;
    t->h = 420;
    message(t,"hello there FeelsOkayMan SnowTime","0");
    row *r = at(t,0);
    r->event->badges = "subscriber/12,founder/9,lead_moderator/1,broadcaster/1,moderator/1";
    PAINT();
    static const WCHAR *const titles[] = {L"1-Year Subscrib\u00e9r",L"Founder",L"Lead Moderator",L"Broadcaster",L"Moderator"};
    EXPECT(r->badge_count==COUNT(titles));
    int cy = r->screen_y+r->runs[0].y+r->runs[0].h/2;
    POINT badge = {t->padding+9,cy}, emote = {r->runs[2].x+14,cy}, word = {r->runs[1].x+2,cy};
    for (int i=0; i<(int)COUNT(titles); ++i) {
        MOVE(t->padding+21*i+9,cy);
        RECT slot = box(t->padding+21*i,cy-9,18,18);
        EXPECT(TIP(titles[i]) && EqualRect(&t->tip_target,&slot));
        MOVE(t->padding+21*i+19,cy); // between two of them
        EXPECT(TIP(L""));
    }
    EXPECT(!hit_test(t,badge).is_emote && hit_test(t,emote).is_emote && !hit_test(t,word).text[0]);
    // The tip and the clipboard format the same stack differently.
    MOVE(emote.x,emote.y);
    EXPECT(TIP(L"FeelsOkayMan + SnowTime") && !wcscmp(hit_test(t,emote).copy,L"FeelsOkayMan SnowTime"));
    const struct { POINT p; int items, choice; const WCHAR *copied; } menus[] = {
        {badge,1,1,L"hello there FeelsOkayMan SnowTime"}, {word,1,1,L"hello there FeelsOkayMan SnowTime"},
        {emote,2,1,L"hello there FeelsOkayMan SnowTime"}, {emote,2,2,L"FeelsOkayMan SnowTime"}, {emote,2,0,L""}};
    for (size_t i=0; i<COUNT(menus); ++i) {
        POINT p = menus[i].p;
        ClientToScreen(hwnd,&p);
        menu_items = 0;
        menu_choice = menus[i].choice;
        copied[0] = 0;
        SendMessageW(hwnd,WM_CONTEXTMENU,(WPARAM)hwnd,MAKELPARAM(p.x,p.y));
        EXPECT(menu_items==menus[i].items && !wcscmp(copied,menus[i].copied));
        EXPECT(!wcscmp(menu_last,menus[i].items==2 ? L"Copy emote name" : L"Copy message"));
    }
    // A name can be as wide as the pane, and longer than the tip can hold.
    char lengthy[1024] = "FeelsOkayMan";
    for (int i=0; i<40; ++i) strcat(lengthy," SnowTime");
    message(t,lengthy,"0");
    PAINT();
    r = at(t,1);
    MOVE(r->runs[1].x+14,r->screen_y+r->runs[1].y+14);
    PAINT();
    pill = tip_rect(t,t->canvas.dc);
    EXPECT(wcslen(t->tip)==COUNT(t->tip)-1 && pill.left==6 && pill.right==t->w-6);
    WCHAR all[1024];
    WIDE(all,lengthy);
    EXPECT(!wcscmp(hit_test(t,t->mouse).copy,all)); // the clipboard has room for all of them
    LEAVE();
#undef PAINT
#undef MOVE
#undef LEAVE
#undef TIP
#undef RUN
#undef BORDER
    ReleaseDC(hwnd,dest);
    clear_history(t);
    latest(t);
    t->emotes = NULL;
    t->w = old_w;
    t->h = old_h;
    fonts(t,GetDpiForWindow(hwnd));
    ui_free_canvas(&t->canvas);
    free_image(t);
    return ok;
}

// In the live test use the connected room's real catalog and downloader.
// Paint to a private canvas so the synthetic line never enters visible chat.
bool test_panel_animation(HWND hwnd)
{
    transcript *t = pane(hwnd);
    if (!t->emotes) return false;
    static char *names[] = {"PartyParrot","GuitarTime","Clap","AlienDance","PianoTime"};
    for (size_t i = 0; i < COUNT(names); ++i) {
        tw_emote *emote = tw_emotes_lookup(t->emotes, names[i]);
        if (!emote) continue;
        tw_frame f = tw_emote_frame(t->emotes,emote,0);
        if (!f.bgra || !f.next_ms) continue;
        transcript sample = {.w=340,.h=110,.emotes=t->emotes};
        latest(&sample);
        fonts(&sample,96);
        message(&sample,names[i],"0");
        HDC screen = GetDC(hwnd), dc = ui_buffer(&sample.canvas,screen,sample.w,sample.h);
        if (dc == screen) {
            ReleaseDC(hwnd,screen);
            clear_history(&sample);
            fonts(&sample,0);
            return false;
        }
        row_height(&sample,dc,0);
        row *r = at(&sample,0);
        unsigned delay = 0;
        bool changed = false;
        COLORREF pixels[28*28];
        for (int n=0; n<5 && r->count==2 && r->runs[1].emote==emote; ++n) {
            ui_fill(dc,box(0,0,sample.w,sample.h),SIDE);
            paint_row(&sample,dc,r,55,r->next_frame,&delay);
            if (!sample.image || !r->next_frame) break;
            run v=r->runs[1];
            for (int y=0; y<28; y+=2) for (int x=0; x<28; x+=2) {
                COLORREF c=GetPixel(dc,v.x+x*v.w/28,55+v.y+y);
                if (!n) pixels[y*28+x]=c;
                else if (c!=pixels[y*28+x]) changed=true;
            }
            if (changed) break;
        }
        clear_history(&sample);
        fonts(&sample,0);
        free_image(&sample);
        ui_free_canvas(&sample.canvas);
        ReleaseDC(hwnd,screen);
        if (changed) {
            printf("7TV %s animated in the chat renderer (%dx%d)\n",names[i],f.width,f.height);
            return true;
        }
    }
    return false;
}

bool test_panel(HWND hwnd)
{
    transcript *t = pane(hwnd);
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0,480), 0);
    HDC dc = GetDC(hwnd);
    viewport(t,dc);
    bool ok = following(t);
    latest(t);
    for (int i = 0; i < 500; ++i)
        message(t,"Every word should fit. 😊 漢字 🎉 and a verylongtextwithnospacesorpunctuation0123456789.", "1");
    ok &= t->count == HISTORY && following(t);
    t->offset += 190;
    viewport(t,dc);
    tw_chat_event *anchor = at(t,t->anchor)->event;
    for (int i = 0; i < 2000; ++i) message(t,"Incoming messages", "2");
    viewport(t,dc);
    ok &= !following(t) && at(t,t->anchor)->event == anchor;
    ok &= t->pending_count == HISTORY;
    tw_chat_event *clear = calloc(1,sizeof(*clear));
    *clear = (tw_chat_event){.kind=TW_CHAT_CLEAR,.user_id="2",.message_id=""};
    accept(t,clear);
    ok &= !t->pending_count;
    ok &= at(t,t->anchor)->event == anchor;
    for (UINT dpi = 96; dpi <= 192; dpi+=24) {
        fonts(t,dpi);
        t->w = px(dpi,300);
        row_height(t,dc,t->anchor);
        row *r = at(t,t->anchor);
        ok &= r->count > 1 && r->event == anchor;
        for (int j = 0; j < r->count; ++j) {
            run v = r->runs[j];
            ok &= (v.x >= t->padding && v.x+v.w <= t->w-t->padding);
            ok &= !IS_HIGH_SURROGATE(r->text[v.start+v.length-1]);
        }
    }
    fonts(t,GetDpiForWindow(hwnd));
    latest(t);
    message(t,"שלום עולם","3");
    row_height(t,dc,t->anchor);
    row *rtl = at(t,t->anchor);
    ok &= rtl->count==2 && rtl->runs[1].style==RTL_TEXT;
    if (rtl->count==2)
        ok &= !wcsncmp(rtl->text+rtl->runs[1].start,L"שלום עולם",rtl->runs[1].length);
    ReleaseDC(hwnd,dc);
    ok &= test_badge_rows(hwnd);
    return test_hover(hwnd) && ok;
}
