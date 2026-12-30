// Exercise the real chat layout with owned synthetic messages.
#include "../../windows/transcript.c"
#include <stdio.h>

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
    return ok;
}
