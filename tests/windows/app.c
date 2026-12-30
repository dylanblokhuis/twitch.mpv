// Exercise the same win32 entry points, callbacks and mpv binary as the player.
// The offline test redirects Twitch resolution to a local clip and injects
// DXGI faults at link time. No test hooks are present in twitch.mpv.exe.
#define TW_APP_TEST
#include "../../windows/app.c"
#include "display.h"
#include <stdio.h>

bool test_panel(HWND hwnd);
void test_panel_offline(HWND hwnd);
bool test_panel_has_no_network(HWND hwnd);
bool test_panel_animation(HWND hwnd);
bool test_chat_connected(HWND hwnd);
int test_chat_count(HWND hwnd);
void *test_chat_worker(HWND hwnd);
bool test_chat_emote(HWND hwnd);

static bool live, gpu, visible, quit, diagnostic;
static _Atomic int bad_lookups, fault, lost, lookups;
static HANDLE stalled;
static _Atomic int held;
static int checks, failures;
#define CHECK(test) do { checks++; if (!(test)) { printf("FAIL line %d: %s\n",__LINE__,#test); ++failures; } } while (0)
#define WAIT(ms, expr) do { \
    ULONGLONG end_time = GetTickCount64()+(ms); \
    while (!quit && !(expr) && GetTickCount64()<end_time) pump(10); \
    CHECK(expr); \
} while(0)

bool __real_tw_resolve_playback(const char *,tw_stream *,char *,bool,bool *);
bool __wrap_tw_resolve_playback(const char *input,tw_stream *s,char *error,bool hevc,bool *temporary)
{
    atomic_fetch_add(&lookups,1);
    if (live) return __real_tw_resolve_playback(input,s,error,hevc,temporary);
    if (!strcmp(input,"stall")) {
        atomic_fetch_add(&held,1);
        WaitForSingleObject(stalled,3000);
    }
    if (atomic_load(&bad_lookups) > 0) {
        atomic_fetch_sub(&bad_lookups,1);
        *temporary = true;
        strcpy(error,"Test network interruption");
        return false;
    }
    if (strcmp(input,"fixture")) {
        *temporary = false;
        strcpy(error,"Offline");
        return false;
    }
    strcpy(s->login,"fixture");
    strcpy(s->display_name,"Fixture");
    strcpy(s->title,"Local H.264 and AAC");
    s->count = 3;
    s->variants[0] = (tw_variant){.source=true,.height=720,.label="720p (Source)"};
    s->variants[1] = (tw_variant){.height=480,.label="480p"};
    s->variants[2] = (tw_variant){.audio_only=true,.label="Audio only"};
    for (int i = 0; i < s->count; ++i)
        s->variants[i].url = _strdup(i==1 ? "tests/fixtures/low.mp4" : "tests/fixtures/bars.mp4");
    return true;
}

// Diagnostic only. Read one scanline of the local test card before presenting.
// Check the RGB bars and two alternating patches, so an all-black, swapped or
// frozen picture cannot pass just by incrementing the decoder counters.
static _Atomic unsigned probe_height, patches;
static unsigned read_test_card(tw_display *d)
{
    D3D11_TEXTURE2D_DESC desc = {
        .Width=d->width, .Height=1, .ArraySize=1, .MipLevels=1,
        .Format=DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc={1,0},
        .Usage=D3D11_USAGE_STAGING, .CPUAccessFlags=D3D11_CPU_ACCESS_READ,
    };
    ID3D11Texture2D *row = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(d->device,&desc,NULL,&row))) return 0;
    UINT y = d->height*46/100;
    D3D11_BOX strip = {0,y,0,d->width,y+1,1};
    ID3D11Resource *dst = (ID3D11Resource *)row;
    ID3D11DeviceContext_CopySubresourceRegion(d->context,dst,0,0,0,0,(ID3D11Resource *)d->back,0,&strip);
    D3D11_MAPPED_SUBRESOURCE mapped;
    unsigned result = 0;
    if (SUCCEEDED(ID3D11DeviceContext_Map(d->context,dst,0,D3D11_MAP_READ,0,&mapped))) {
        const unsigned char *p = mapped.pData;
        const unsigned char *red = p+4*(d->width*78/100), *green = p+4*(d->width*51/100);
        const unsigned char *blue = p+4*(d->width*93/100);
        const unsigned char *left = p+4*(d->width*32/100), *right = p+4*(d->width*68/100);
        if (red[2]>130 && red[1]<80 && red[0]<80 &&
            green[1]>130 && green[0]<80 && green[2]<80 &&
            blue[0]>130 && blue[1]<80 && blue[2]<80) {
            if (left[1]<60 && right[1]<80) result = 1;
            if (left[1]>130 && right[1]>190) result = 2;
        }
        ID3D11DeviceContext_Unmap(d->context,dst,0);
    }
    ID3D11Texture2D_Release(row);
    return result;
}

bool __real_tw_display_present(tw_display *);
bool __wrap_tw_display_present(tw_display *d)
{
    int simulate = atomic_exchange(&fault,0);
    if (simulate) { atomic_store(&lost,simulate==2); return false; }
    if (atomic_load(&probe_height)==d->height && atomic_load(&patches)!=3) {
        static ULONGLONG next;
        ULONGLONG now = GetTickCount64();
        if (now >= next) {
            next = now + 100;
            atomic_fetch_or(&patches, read_test_card(d));
        }
    }
    return __real_tw_display_present(d);
}
bool __real_tw_display_lost(const tw_display *);
bool __wrap_tw_display_lost(const tw_display *d)
{
    return atomic_exchange(&lost,0) || __real_tw_display_lost(d);
}

static void pump(unsigned ms)
{
    ULONGLONG end = GetTickCount64()+ms;
    do {
        MSG m;
        while (PeekMessageW(&m,NULL,0,0,PM_REMOVE)) {
            if (m.message==WM_QUIT) { quit=true; return; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
            if (GetTickCount64() >= end) return;
        }
        ULONGLONG now = GetTickCount64();
        if (now >= end) break;
        MsgWaitForMultipleObjectsEx(0,NULL,(DWORD)(end-now),QS_ALLINPUT,MWMO_INPUTAVAILABLE);
    } while(!quit);
}

static void click_button(app *a, button_id id)
{
    RECT b = a->button[id];
    CHECK(!IsRectEmpty(&b));
    LPARAM p = MAKELPARAM(midx(b),midy(b));
    SendMessageW(a->hwnd,WM_LBUTTONDOWN,MK_LBUTTON,p);
    SendMessageW(a->hwnd,WM_LBUTTONUP,0,p);
}

static void summary(app *a)
{
    play_state s=a->state;
    printf("%s %lldx%lld video=%s hwdec=%s output=%s ao=%s audio=%s shown=%llu direct=%llu dropped=%lld\n",
           a->stream.variants[a->selected].label,(long long)s.width,(long long)s.height,s.codec,s.hwdec,
           audio_only(a) ? "off" : atomic_load(&a->surface.d3d) ? "d3d11" : "gdi",s.ao,s.audio,
           (unsigned long long)atomic_load(&a->surface.frames),
           (unsigned long long)atomic_load(&a->surface.direct_frames),(long long)s.dropped);
}

static void running(app *a)
{
    uint64_t before = atomic_load(&a->surface.frames);
    WAIT(21000, a->state.phase == PLAY_RUNNING && !a->looking_up);
    if (!audio_only(a)) {
        WAIT(5000,atomic_load(&a->surface.frames) >= before+6);
        CHECK(a->state.width > 0 && a->state.height > 0);
        if (!live) {
            CHECK(a->state.height == a->stream.variants[a->selected].height);
            if (atomic_load(&a->surface.d3d)) {
                atomic_store(&patches,0);
                atomic_store(&probe_height,(unsigned)a->state.height);
                WAIT(2000,atomic_load(&patches)==3);
                atomic_store(&probe_height,0);
                if (diagnostic) printf("Test card colors and motion: %s\n",
                    atomic_load(&patches)==3 ? "pass" : "failed");
            }
        }
    }
    CHECK(a->state.muted);
    if (!diagnostic) CHECK(a->state.audio[0] && a->state.ao[0]);
    summary(a);
}

static void recovery(app *a)
{
    atomic_store(&bad_lookups,1);
    unsigned before = atomic_load(&lookups);
    app_refresh(a);
    WAIT(2000, !a->looking_up);
    CHECK(a->error[0] && !a->entry && video_visible(a));
    CHECK((unsigned)atomic_load(&lookups) == before+1);
    a->error[0] = 0;

    // A real invalid playlist, one transient lookup, then a good replacement.
    tw_variant *v = a->stream.variants+a->selected;
    free(v->url);
    v->url = _strdup("tests/fixtures/no-such-playlist.m3u8");
    atomic_store(&bad_lookups,1);
    before = atomic_load(&lookups);
    app_select(a,a->selected,true);
    WAIT(14000,a->state.phase == PLAY_RUNNING);
    CHECK((unsigned)atomic_load(&lookups) == before+2);
    if (a->state.phase != PLAY_RUNNING) return;
    running(a);

    if (atomic_load(&a->surface.d3d)) {
        puts("simulate device reset");
        atomic_store(&fault,2);
        WAIT(6000,atomic_load(&a->surface.device_resets)>0 &&
                  a->state.phase==PLAY_RUNNING && a->state.width>0);
        running(a);
        CHECK(atomic_load(&a->surface.fallback)==OUTPUT_AUTO);
        for (int i=0; i<2 && atomic_load(&a->surface.d3d); ++i) {
            puts("simulate failed presentation");
            int prev = atomic_load(&a->surface.fallback);
            atomic_store(&fault,1);
            WAIT(6000,atomic_load(&a->surface.fallback)>prev && a->state.phase==PLAY_RUNNING);
            running(a);
        }
        CHECK(atomic_load(&a->surface.fallback)==OUTPUT_GDI);
        CHECK(!atomic_load(&a->surface.d3d));
        CHECK(GetWindowLongW(a->software.window,GWL_STYLE) & WS_VISIBLE);
        SendMessageW(a->software.window,WM_PAINT,0,0);

        // A switch to a different channel should try a recovered adapter
        // once. The "fixture" room remains a local stub for the entire test.
        strcpy(a->stream.login,"oldfixture");
        app_open(a);
        SetWindowTextW(a->field,L"fixture");
        click_button(a,WATCH);
        WAIT(3000,!a->looking_up);
        running(a);
        CHECK(atomic_load(&a->surface.fallback)==OUTPUT_AUTO);
        CHECK(atomic_load(&a->surface.d3d));
    }
}

static void exercise(app *a, const WCHAR *input)
{
    CHECK(a->entry && !a->mpv);
    if (!live) test_panel_offline(a->chat);
    if (diagnostic) {
        SetWindowTextW(a->field,input);
        click_button(a,WATCH);
        WAIT(10000,a->stream.count);
        if (!a->stream.count) return;
        bool accelerated = true;
        for (int i=0; i<3; ++i) {
            uint64_t before=atomic_load(&a->surface.direct_frames);
            if (i) SendMessageW(a->hwnd,WM_COMMAND,QUALITY_FIRST+(i%2),0);
            running(a);
            pump(1400);
            summary(a);
            accelerated &= !strcmp(a->state.hwdec,"d3d11va") && atomic_load(&a->surface.d3d) &&
                atomic_load(&a->surface.direct_frames) > before+30;
            CHECK(a->state.phase==PLAY_RUNNING);
        }
        CHECK(test_panel_has_no_network(a->chat));
        ++checks;
        if (!accelerated) {
            puts("Direct hardware frames were unavailable. The player can fall back to software.");
            ++failures;
        }
        return;
    }
    SetWindowTextW(a->field,L"https://www.twitch.tv/videos/123");
    SendMessageW(a->field,WM_KEYDOWN,VK_RETURN,0);
    CHECK(a->entry && a->error[0] && !a->looking_up);
    if (!live) {
        CHECK(test_panel(a->chat));
        stalled = CreateEventW(NULL,TRUE,FALSE,NULL);
        for(int i=0; i<3; ++i) CHECK(resolver_start(a->resolver,"stall",false));
        WAIT(3000,atomic_load(&held)==3);
        for(int i=0; i<20; ++i) CHECK(resolver_start(a->resolver,"offline",false));
    }
    SetWindowTextW(a->field,input);
    click_button(a,WATCH);
    if (!live) SetEvent(stalled);
    WAIT(35000,!a->looking_up);
    if (!a->stream.count) {
        char error[1024] = "";
        WideCharToMultiByte(CP_UTF8,0,a->error,-1,error,1024,NULL,NULL);
        printf("Open failed: %s\n",error);
        CHECK(a->stream.count);
        return;
    }
    CHECK(!a->entry && a->stream.count>0);
    running(a);
    if (gpu) CHECK(atomic_load(&a->surface.direct_frames)>0 && !strcmp(a->state.hwdec,"d3d11va"));
    if (!live) {
        SendMessageW(a->hwnd,WM_SIZE,SIZE_MINIMIZED,0);
        pump(120); // allow a pending DXGI flip to complete
        uint64_t before = atomic_load(&a->surface.frames);
        pump(300);
        CHECK(atomic_load(&a->surface.frames)==before);
        CHECK(a->state.phase==PLAY_RUNNING && !a->state.paused && a->state.ao[0]);
        SendMessageW(a->hwnd,WM_SIZE,SIZE_RESTORED,0);
        WAIT(3000,atomic_load(&a->surface.frames)>=before+5);
    }
    int tools = (int)SendMessageW(a->tips,TTM_GETTOOLCOUNT,0,0);
    for (int i = 0; i < 100; ++i) app_layout(a);
    CHECK(tools == NUM_BUTTONS-1 && tools == (int)SendMessageW(a->tips,TTM_GETTOOLCOUNT,0,0));
    click_button(a,PLAY);
    WAIT(2000,a->state.paused);
    CHECK(a->delayed);
    SendMessageW(a->hwnd,WM_KEYDOWN,VK_SPACE,0);
    WAIT(2000,!a->state.paused);
    click_button(a,INFO);
    CHECK(a->info);
    a->focus=CLOSE_INFO;
    SendMessageW(a->hwnd,WM_KEYDOWN,VK_RETURN,0);
    CHECK(!a->info && !a->focus);
    click_button(a,CHAT);
    CHECK(!a->chat_open);
    click_button(a,CHAT);
    CHECK(a->chat_open);
    void *chat = test_chat_worker(a->chat);
    player *core = a->mpv;
    int second=-1,audio=-1;
    for (int i=1; i < a->stream.count; ++i) {
        if (a->stream.variants[i].audio_only) audio=i;
        else if (second<0 || a->stream.variants[i].height==480) second=i;
    }
    int choices[] = {second,audio,0};
    for (size_t i=0; i<COUNT(choices); ++i) {
        if (choices[i]<0) continue;
        SendMessageW(a->hwnd,WM_COMMAND,QUALITY_FIRST+choices[i],0);
        running(a);
        CHECK(a->selected==choices[i]);
        CHECK(test_chat_worker(a->chat)==chat && a->mpv==core);
        if (audio_only(a)) CHECK(!a->state.width && !video_visible(a));
    }
    click_button(a,OPEN);
    CHECK(a->entry && atomic_load(&a->surface.hidden));
    if (!live) {
        CHECK(atomic_load(&lookups) == 4);
        CloseHandle(stalled);
        SetWindowTextW(a->field,L"offline");
        SendMessageW(a->field,WM_KEYDOWN,VK_RETURN,0);
        WAIT(2000,!a->looking_up);
        CHECK(a->entry && a->error[0]);
    }
    SendMessageW(a->field,WM_KEYDOWN,VK_ESCAPE,0);
    CHECK(!a->entry && !atomic_load(&a->surface.hidden) && a->state.phase == PLAY_RUNNING);
    if (!live) recovery(a);
    else {
        WAIT(12000,test_chat_connected(a->chat));
        bool animated = false;
        for(int i=0; i<80 && !animated; ++i) {
            pump(150);
            animated = test_panel_animation(a->chat);
        }
        CHECK(animated);
        pump(2500);
        printf("chat connected=%d rows=%d loaded inline pixels=%d\n",
               test_chat_connected(a->chat),test_chat_count(a->chat),test_chat_emote(a->chat));
        summary(a);
    }
    if (!live) CHECK(test_panel_has_no_network(a->chat));
}

int main(int argc, char **argv)
{
    setvbuf(stdout,NULL,_IONBF,0);
    WCHAR input[2048]=L"https://www.twitch.tv/fixture/";
    for(int i=1; i<argc; ++i) {
        if (!strcmp(argv[i],"--live") && i+1<argc) { live=true; WIDE(input,argv[++i]); }
        else if (!strcmp(argv[i],"--show")) visible=true;
        else if (!strcmp(argv[i],"--require-gpu")) gpu=true;
        else if (!strcmp(argv[i],"--check-gpu")) diagnostic=true;
        else return 2;
    }
    if (diagnostic && live) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX init={sizeof(init),ICC_STANDARD_CLASSES|ICC_WIN95_CLASSES};
    InitCommonControlsEx(&init);
    app a = {.mute_on_start=true};
    if (!ui_start() || !start(&a,GetModuleHandleW(NULL),NULL,visible?SW_SHOWNOACTIVATE:SW_HIDE)) return 3;
    if (!visible) { SetActiveWindow(a.hwnd); SetFocus(a.field); }
    exercise(&a,input);
    ULONGLONG closing=GetTickCount64();
    SendMessageW(a.hwnd,WM_CLOSE,0,0);
    WAIT(10000,quit);
    if (!quit) return 4;
    finish(&a);
    ui_stop();
    CoUninitialize();
    printf("shutdown in %llums, %d checks, %d failures\n", GetTickCount64()-closing,checks,failures);
    return failures ? 1 : 0;
}
