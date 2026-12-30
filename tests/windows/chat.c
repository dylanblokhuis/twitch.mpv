// x86_64-w64-mingw32-gcc -std=gnu17 -Wall -Wextra -D_WIN32_WINNT=0x0A00 -DUNICODE -D_UNICODE
//     tests/windows/chat.c -o build/win-chat/chat-tests.exe -lwinhttp -lws2_32 -lcrypt32 -ladvapi32
// chat-tests.exe [<test name> | --live <channel> [seconds] | --tls <host with a bad certificate>]
//
// Offline tests run the real client against a WebSocket server on localhost.
#include <winsock2.h>
#include <wincrypt.h>
#include <stdbool.h>
static const wchar_t *test_host = L"127.0.0.1";
static int test_port;
static bool test_tls;
static double test_scale = 1;
#define TW_CHAT_TEST
#define TW_CHAT_HOST test_host
#define TW_CHAT_PORT ((INTERNET_PORT)test_port)
#define TW_CHAT_TLS test_tls
#define TW_CHAT_SCALE test_scale
// Every connection and every chat owns an event, so this is 0 once all of them have been freed.
static LONG test_handles;
static HANDLE test_opened(HANDLE handle) { if (handle) InterlockedIncrement(&test_handles); return handle; }
static BOOL test_close(HANDLE handle) { InterlockedDecrement(&test_handles); return CloseHandle(handle); }
#define CreateEventW(...) test_opened(CreateEventW(__VA_ARGS__))
#define CreateThread(...) test_opened(CreateThread(__VA_ARGS__))
#define CloseHandle test_close
#include "../../windows/chat.c"
#undef CreateEventW
#undef CreateThread
#undef CloseHandle

static int checks, failures;
#define CHECK(condition) do { checks++; if (!(condition)) { failures++; \
    printf("FAIL %s:%d  %s\n", __func__, __LINE__, #condition); } } while (0)
#define WAIT(seconds, condition) ({ ULONGLONG limit_ = GetTickCount64() + (ULONGLONG)((seconds) * 1000); bool ok_; \
    while (!(ok_ = (condition)) && GetTickCount64() < limit_) { pump(5); } \
    ok_; })

#pragma region Local server

static struct {
    CRITICAL_SECTION lock;
    SOCKET listener, latest;
    int opened, live;
    bool auto_join, auto_pong;
    char received[1 << 18];  // every message, each followed by '\n'
} server;

static void send_all(SOCKET s, const void *data, size_t n) {
    for (const char *p = data; n;) {
        int sent = send(s, p, (int)n, 0);
        if (sent <= 0) return;
        p += sent, n -= (size_t)sent;
    }
}
static bool read_all(SOCKET s, void *data, int n) {
    for (char *p = data; n;) {
        int got = recv(s, p, n, 0);
        if (got <= 0) return false;
        p += got, n -= got;
    }
    return true;
}
static void send_frame(SOCKET s, int first, const char *data, size_t n) {
    unsigned char header[10] = { (unsigned char)first };
    int size = 2;
    if (n < 126) header[1] = (unsigned char)n;
    else if (n < 65536) header[1] = 126, header[2] = (unsigned char)(n >> 8), header[3] = (unsigned char)n, size = 4;
    else { header[1] = 127; for (int i = 0; i < 8; i++) header[2 + i] = (unsigned char)((unsigned long long)n >> (56 - 8 * i)); size = 10; }
    EnterCriticalSection(&server.lock);
    send_all(s, header, (size_t)size);
    send_all(s, data, n);
    LeaveCriticalSection(&server.lock);
}
static void say(const char *text) { send_frame(server.latest, 0x81, text, strlen(text)); }

static void drop(void) {
    EnterCriticalSection(&server.lock);
    if (server.latest != INVALID_SOCKET) shutdown(server.latest, SD_BOTH);
    LeaveCriticalSection(&server.lock);
}

static bool handshake(SOCKET s) {
    char request[4096] = "", key[128], sum[64], response[256];
    int n = 0;
    while (!strstr(request, "\r\n\r\n")) {
        if (n >= (int)sizeof request - 1 || !read_all(s, request + n, 1)) return false;
        request[++n] = 0;
    }
    char *at = strstr(request, "Sec-WebSocket-Key: ");
    if (!at || sscanf(at + 19, "%60s", key) != 1) return false;
    strcat(key, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    HCRYPTPROV provider;
    HCRYPTHASH hash;
    BYTE digest[20];
    DWORD size = sizeof digest, length = sizeof sum;
    CryptAcquireContextW(&provider, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT);
    CryptCreateHash(provider, CALG_SHA1, 0, 0, &hash);
    CryptHashData(hash, (BYTE *)key, (DWORD)strlen(key), 0);
    CryptGetHashParam(hash, HP_HASHVAL, digest, &size, 0);
    CryptDestroyHash(hash);
    CryptReleaseContext(provider, 0);
    CryptBinaryToStringA(digest, size, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, sum, &length);
    n = snprintf(response, sizeof response, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                 "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", sum);
    send_all(s, response, (size_t)n);
    return true;
}

static DWORD WINAPI serve(LPVOID context) {
    SOCKET s = (SOCKET)context;
    if (handshake(s)) for (;;) {
        unsigned char header[2], wide[2], mask[4];
        char text[4200], reply[4300];
        if (!read_all(s, header, 2) || (header[0] & 15) == 8) break;
        int n = header[1] & 127;
        if (n == 126) { if (!read_all(s, wide, 2)) break; n = wide[0] << 8 | wide[1]; }
        if (n > 4096 || !read_all(s, mask, 4) || !read_all(s, text, n)) break;
        for (int i = 0; i < n; i++) text[i] ^= mask[i & 3];
        text[n] = 0;
        if ((header[0] & 15) != 1) continue;
        EnterCriticalSection(&server.lock);
        strcat(strcat(server.received, text), "\n");
        LeaveCriticalSection(&server.lock);
        *reply = 0;
        if (server.auto_join && !strncmp(text, "JOIN ", 5))
            snprintf(reply, sizeof reply, "@room-id=123;slow=0 :tmi.twitch.tv ROOMSTATE %s\r\n", text + 5);
        if (server.auto_pong && !strncmp(text, "PING", 4)) strcpy(reply, ":tmi.twitch.tv PONG tmi.twitch.tv :keepalive\r\n");
        if (*reply) send_frame(s, 0x81, reply, strlen(reply));
    }
    EnterCriticalSection(&server.lock);
    closesocket(s);
    if (server.latest == s) server.latest = INVALID_SOCKET;
    server.live--;
    LeaveCriticalSection(&server.lock);
    return 0;
}

static DWORD WINAPI accept_loop(LPVOID context) {
    SOCKET listener = (SOCKET)context;
    for (SOCKET s; (s = accept(listener, NULL, NULL)) != INVALID_SOCKET;) {
        EnterCriticalSection(&server.lock);
        server.latest = s;
        server.opened++;
        server.live++;
        LeaveCriticalSection(&server.lock);
        CloseHandle(CreateThread(NULL, 0, serve, (LPVOID)s, 0, NULL));
    }
    return 0;
}

static void start_server(void) {
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int size = sizeof address;
    server.listener = socket(AF_INET, SOCK_STREAM, 0);
    bind(server.listener, (struct sockaddr *)&address, size);
    listen(server.listener, 64);
    getsockname(server.listener, (struct sockaddr *)&address, &size);
    test_port = ntohs(address.sin_port);
    server.opened = server.live = 0;
    server.auto_join = server.auto_pong = true;
    *server.received = 0;
    CloseHandle(CreateThread(NULL, 0, accept_loop, (LPVOID)server.listener, 0, NULL));
}

static int count_received(const char *prefix) {
    int count = 0;
    EnterCriticalSection(&server.lock);
    for (char *s = server.received; *s; s = strchr(s, '\n') + 1) count += !strncmp(s, prefix, strlen(prefix));
    LeaveCriticalSection(&server.lock);
    return count;
}

#pragma endregion
#pragma region Recording client

enum { NOTIFY = WM_APP + 7 };
static HWND window;
static tw_chat *chat;
static tw_chat_event *seen[40000];
static int seen_count, notifications;
static bool connected, close_on_message;

static void forget(void) { while (seen_count) tw_chat_free_event(seen[--seen_count]); notifications = 0; }
static void leave(void) { tw_chat_close(chat); chat = NULL; }

static void drain(void) {
    for (tw_chat_event *event; (event = tw_chat_pop(chat));) {
        seen[seen_count++] = event;
        if (event->kind == TW_CHAT_STATE) connected = event->connected;
        if (event->kind == TW_CHAT_MESSAGE && close_on_message) leave();
    }
}
static LRESULT CALLBACK on_message(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (message != NOTIFY) return DefWindowProcW(hwnd, message, w, l);
    notifications++;
    drain();
    return 0;
}
static void pump(DWORD wait) {
    MSG message;
    MsgWaitForMultipleObjects(0, NULL, FALSE, wait, QS_ALLINPUT);
    while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
}
static void rest(double seconds) { WAIT(seconds, false); }

static bool join(const char *channel) {
    leave();
    connected = false;
    chat = tw_chat_join(channel, window, NOTIFY);
    return WAIT(10, connected);
}
static int count(tw_chat_kind kind) {
    int n = 0;
    for (int i = 0; i < seen_count; i++) n += seen[i]->kind == kind;
    return n;
}
static tw_chat_event *nth(tw_chat_kind kind, int n) {  // negative counts from the end
    if (n < 0) n += count(kind);
    for (int i = 0; i < seen_count; i++) if (seen[i]->kind == kind && !n--) return seen[i];
    static tw_chat_event none = { .text = "", .name = "", .user_id = "", .message_id = "", .color = "", .badges = "" };
    return &none;
}
static bool said(const char *part) {
    for (int i = 0; i < seen_count; i++) if (seen[i]->kind == TW_CHAT_STATE && strstr(seen[i]->text, part)) return true;
    return false;
}
static bool ends(const char *s, const char *end) { return strlen(s) >= strlen(end) && !strcmp(s + strlen(s) - strlen(end), end); }
static const char *emotes(const tw_chat_event *event) {  // "id=text,id=text"
    static char out[1024];
    size_t last = 0;
    *out = 0;
    for (int i = 0; i < event->span_count; i++) {
        tw_span *s = &event->spans[i];
        if (s->start < last || s->end <= s->start || s->end > strlen(event->text)) return "bad spans";
        last = s->end;
        sprintf(out + strlen(out), "%s%s=%.*s", i ? "," : "", s->id, (int)(s->end - s->start), event->text + s->start);
    }
    return out;
}

#pragma endregion
#pragma region Tests

#define MSG(tags, text) "@" tags " :bob!bob@bob.tmi.twitch.tv PRIVMSG #chan :" text "\r\n"
#define SAME(a, b) (!strcmp((a), (b)))

static void test_parsing(void) {
    start_server();
    CHECK(join(" #Chan "));
    CHECK(WAIT(5, count_received("JOIN #chan") == 1));
    CHECK(count_received("NICK justinfan") == 1 && count_received("PASS") == 0);
    CHECK(count_received("CAP REQ :twitch.tv/tags twitch.tv/commands") == 1);
    say(MSG("badge-info=subscriber/14;badges=moderator/1,subscriber/12,vip/1;color=#1E90FF;"
            "display-name=Bob\\sX;emotes=;id=m-1;tmi-sent-ts=1700000000123;user-id=42", "hello : world ")
        MSG("emotes=25:0-4,9-13/emotesv2_ab:6-7", "Kappa hi Kappa")
        MSG("emotes=25:3-7,12-16", "😀👍 Kappa é🎉 Kappa")
        MSG("emotes=25:0-4;color=#FFF", "\001ACTION Kappa waves\001")
        MSG("emotes=1:0-99,3-1,x-2,-1-2,5/2:/:0-1/3:99999999999999999999-5/a.b:2-2/4:0-1,1-2;color=;display-name=", "abc")
        MSG("id=combining", "\xCC\x81x")
        MSG("display-name=a\\:b\\\\c\\", "\001ACTION \xCC\x81\001")
        "@msg-id=announcement;login=amy;display-name=Amy;id=u-1;user-id=7;emotes=25:0-4 :tmi.twitch.tv USERNOTICE #chan :Kappa news\r\n"
        "@msg-id=sub;login=amy :tmi.twitch.tv USERNOTICE #chan\r\n"
        "@broken\r\n:x\r\n\r\n \r\n@a=b :c\r\n:tmi.twitch.tv 001 justinfan1 :Welcome\r\nPRIVMSG\r\n"
        MSG("id=end", "end"));
    CHECK(WAIT(5, SAME(nth(TW_CHAT_MESSAGE, -1)->message_id, "end")));
    CHECK(count(TW_CHAT_MESSAGE) == 10);  // includes the bare PRIVMSG, as an empty message
    tw_chat_event *m = nth(TW_CHAT_MESSAGE, 0);
    CHECK(SAME(m->name, "Bob X") && SAME(m->text, "hello : world "));
    CHECK(SAME(m->user_id, "42") && SAME(m->message_id, "m-1") && SAME(m->color, "#1E90FF"));
    CHECK(SAME(m->badges, "moderator/1,subscriber/12,vip/1") && !m->action && !m->span_count);
    CHECK(SAME(emotes(nth(TW_CHAT_MESSAGE, 1)), "25=Kappa,emotesv2_ab=hi,25=Kappa"));
    CHECK(SAME(emotes(nth(TW_CHAT_MESSAGE, 2)), "25=Kappa,25=Kappa"));
    CHECK(nth(TW_CHAT_MESSAGE, 2)->span_count == 2 && nth(TW_CHAT_MESSAGE, 2)->spans[0].start == 9);
    m = nth(TW_CHAT_MESSAGE, 3);
    CHECK(m->action && SAME(m->text, "Kappa waves") && SAME(emotes(m), "25=Kappa") && SAME(m->color, ""));
    m = nth(TW_CHAT_MESSAGE, 4);
    CHECK(SAME(m->name, "bob") && SAME(m->color, "") && SAME(m->user_id, "") && SAME(m->badges, ""));
    CHECK(SAME(emotes(m), "4=ab"));
    CHECK(SAME(nth(TW_CHAT_MESSAGE, 5)->text, "\xCC\x81x"));
    m = nth(TW_CHAT_MESSAGE, 6);
    CHECK(SAME(m->name, "a;b\\c") && m->action && SAME(m->text, "\xCC\x81"));
    m = nth(TW_CHAT_MESSAGE, 7);
    CHECK(SAME(m->name, "Amy") && SAME(emotes(m), "25=Kappa"));

    forget();
    say(MSG("emotes=25:4-8", "👩\U000E0002💻 Kappa\U000E0000"));
    CHECK(WAIT(5,count(TW_CHAT_MESSAGE)==1));
    m = nth(TW_CHAT_MESSAGE,0);
    CHECK(SAME(m->text,"👩‍💻 Kappa") && SAME(emotes(m),"25=Kappa"));

    forget();
    // WebSocket ping, answered by WinHTTP. Wine 7.7 never reads the payload of a ping, nor accepts one
    // between fragments, and fails the connection (ERROR_WINHTTP_INVALID_SERVER_RESPONSE).
    bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != NULL;
    send_frame(server.latest, 0x89, "ping", wine ? 0 : 4);
    say(MSG("id=after", "after ping"));
    CHECK(WAIT(5, count(TW_CHAT_MESSAGE) == 1) && server.opened == 1);

    // One message split over frames, in the middle of a character, with a ping in between.
    forget();
    const char *split = MSG("id=split;emotes=25:2-6", "😀 Kappa");
    size_t at = (size_t)(strstr(split, "\xF0\x9F") - split) + 2;
    send_frame(server.latest, 0x01, split, at);
    if (!wine) send_frame(server.latest, 0x89, "x", 1);
    send_frame(server.latest, 0x80, split + at, strlen(split) - at);
    CHECK(WAIT(5, count(TW_CHAT_MESSAGE) == 1));
    CHECK(SAME(nth(TW_CHAT_MESSAGE, 0)->text, "😀 Kappa") && SAME(emotes(nth(TW_CHAT_MESSAGE, 0)), "25=Kappa"));

    // Larger than the receive buffer.
    forget();
    static char big[60000];
    strcpy(big, "@id=big :b!b@b PRIVMSG #chan :");
    size_t head = strlen(big);
    memset(big + head, 'a', 50000);
    say(big);
    CHECK(WAIT(5, count(TW_CHAT_MESSAGE) == 1) && strlen(nth(TW_CHAT_MESSAGE, 0)->text) == 50000);
    leave();
    closesocket(server.listener);

    char bad[] = "ok\0\x80\xC0\xAF\xE0\x80\x80\xED\xA0\x80\xF4\x90\x80\x80\xE2\x82\xAC\xF0\x9F";
    sanitize(bad, sizeof bad - 1);
    CHECK(SAME(bad, "ok??????????????" "€??") || (printf("  got %s\n", bad), 0));
}

static void test_moderation(void) {
    forget();
    start_server();
    CHECK(join("chan"));
    say(MSG("id=1", "a") "@ban-duration=5;target-user-id=42 :tmi.twitch.tv CLEARCHAT #chan :bob\r\n" MSG("id=2", "b")
        "@login=bob;target-msg-id=2 :tmi.twitch.tv CLEARMSG #chan :b\r\n"
        "@room-id=123 :tmi.twitch.tv CLEARCHAT #chan :bob\r\n@login=bob :tmi.twitch.tv CLEARMSG #chan :b\r\n"
        "@room-id=123 :tmi.twitch.tv CLEARCHAT #chan\r\n"
        "@room-id=123;slow=10 :tmi.twitch.tv ROOMSTATE #chan\r\nPING :tmi.twitch.tv\r\n");
    CHECK(WAIT(5, count_received("PONG :tmi.twitch.tv") == 1 && count(TW_CHAT_CLEAR) == 3));
    char order[256] = "";
    for (int i = 0; i < seen_count; i++) {
        tw_chat_event *e = seen[i];
        if (e->kind == TW_CHAT_MESSAGE) strcat(strcat(order, e->text), " ");
        if (e->kind == TW_CHAT_CLEAR) sprintf(order + strlen(order), "%s|%s ", e->user_id, e->message_id);
    }
    CHECK(SAME(order, "a 42| b |2 | "));
    CHECK(count(TW_CHAT_ROOM) == 1 && SAME(nth(TW_CHAT_ROOM, 0)->text, "123"));
    CHECK(count(TW_CHAT_STATE) == 2 && SAME(nth(TW_CHAT_STATE, 0)->text, "Connecting…") && SAME(nth(TW_CHAT_STATE, 1)->text, "Connected"));

    say("@msg-id=msg_channel_suspended :tmi.twitch.tv NOTICE #chan :Suspended.\r\n");
    CHECK(WAIT(5, SAME(nth(TW_CHAT_STATE, -1)->text, "Suspended.") && !server.live));
    CHECK(!connected && server.opened == 1);
    leave();
    closesocket(server.listener);
}

static void test_reconnect(void) {
    forget();
    start_server();
    test_scale = 0.02;
    CHECK(join("chan"));
    connected = false;
    drop();
    CHECK(WAIT(5, connected));
    connected = false;
    say(":tmi.twitch.tv RECONNECT\r\n");
    CHECK(WAIT(5, connected));
    CHECK(server.opened == 3 && count_received("JOIN #chan") == 3);
    CHECK(count(TW_CHAT_ROOM) == 1);
    CHECK(count(TW_CHAT_STATE) == 6 && ends(nth(TW_CHAT_STATE, 2)->text, "in 1s…") && ends(nth(TW_CHAT_STATE, 4)->text, "in 2s…"));

    // A quiet but healthy link is pinged and kept (idle ping is due every 0.3s here).
    int opened = server.opened;
    rest(1.2);
    CHECK(count_received("PING") >= 2 && server.opened == opened && connected);
    // A dead one is replaced.
    server.auto_pong = false;
    CHECK(WAIT(5, server.opened > opened && connected) && said("timed out"));
    // A server that never confirms the join is retried as well.
    forget();
    server.auto_join = false;
    drop();
    CHECK(WAIT(5, said("Could not connect")) && WAIT(5, server.opened > opened + 2));
    leave();
    CHECK(WAIT(5, !server.live));
    opened = server.opened;
    int states = count(TW_CHAT_STATE);
    rest(1);
    CHECK(server.opened == opened && count(TW_CHAT_STATE) == states);  // close cancels a pending retry
    closesocket(server.listener);

    // Nothing listening: delays double, then stay at the cap.
    forget();
    test_scale = 0.005;
    chat = tw_chat_join("chan", window, NOTIFY);
    CHECK(WAIT(40, count(TW_CHAT_STATE) >= 9));
    static const char *delays[] = { "in 1s…", "in 2s…", "in 4s…", "in 8s…", "in 16s…", "in 30s…", "in 30s…", "in 30s…" };
    for (int i = 0; i < 8; i++) CHECK(ends(nth(TW_CHAT_STATE, i + 1)->text, delays[i]));
    leave();
    test_scale = 1;
}

static void test_switch_and_close(void) {
    forget();
    start_server();
    CHECK(join("one"));
    static char burst[60000];
    *burst = 0;
    for (int i = 0; i < 500; i++) strcat(burst, MSG("id=old", "old"));

    // Events already queued when the channel changes must not surface.
    forget();
    say(burst);
    Sleep(200);
    CHECK(join("two"));
    CHECK(!count(TW_CHAT_MESSAGE) && count(TW_CHAT_STATE) == 2);
    CHECK(WAIT(5, server.live == 1));

    // Leaving while draining stops the rest.
    close_on_message = true;
    say(burst);
    CHECK(WAIT(5, count(TW_CHAT_MESSAGE)));
    rest(0.2);
    CHECK(count(TW_CHAT_MESSAGE) == 1 && WAIT(5, !server.live));
    close_on_message = false;

    // Rapid switching never blocks and ends on one socket, in the last channel.
    LARGE_INTEGER start, end, frequency;
    QueryPerformanceFrequency(&frequency);
    double slowest = 0;
    connected = false;
    for (int i = 0; i < 30; i++) {
        char name[8];
        sprintf(name, "c%d", i);
        if (i % 3 == 0) Sleep(5);  // close at different stages of the connection
        QueryPerformanceCounter(&start);
        leave();
        chat = tw_chat_join(name, window, NOTIFY);
        QueryPerformanceCounter(&end);
        double ms = (double)(end.QuadPart - start.QuadPart) * 1000 / (double)frequency.QuadPart;
        if (ms > slowest) slowest = ms;
    }
    printf("  slowest close + join: %.2f ms\n", slowest);
    CHECK(slowest < 50);
    CHECK(WAIT(10, connected) && WAIT(10, server.live == 1));
    CHECK(count_received("JOIN #c29") == 1);

    // Invalid names never reach the network.
    int opened = server.opened;
    static const char *bad[] = { NULL, "", "a b", "a-b", "x\r\nQUIT", "ünï", "abcdefghijklmnopqrstuvwxyz" };
    for (int i = 0; i < 7; i++) {
        leave();
        forget();
        chat = tw_chat_join(bad[i], window, NOTIFY);
        CHECK(!seen_count);
        rest(0.05);
        CHECK(seen_count == 1 && SAME(nth(TW_CHAT_STATE, 0)->text, "Invalid channel name"));
    }
    CHECK(server.opened == opened);
    leave();
    CHECK(WAIT(5, !server.live));
    CHECK(!tw_chat_pop(NULL));
    closesocket(server.listener);
}

static void test_stress(void) {  // servers drop and clients leave at every stage of a connection
    forget();
    start_server();
    test_scale = 0.02;
    srand(GetTickCount());
    for (int i = 0; i < 150; i++) {
        leave();
        chat = tw_chat_join("chan", window, NOTIFY);
        for (int k = rand() % 4; k--;) {
            rest(rand() % 12 / 1000.0);
            if (rand() % 2) drop();
        }
        forget();
    }
    leave();
    CHECK(WAIT(5, !server.live));
    closesocket(server.listener);
    test_scale = 1;
}

static bool blocked_until(const char *pong) {  // the UI thread does not pump here
    ULONGLONG limit = GetTickCount64() + 20000;
    while (!count_received(pong) && GetTickCount64() < limit) Sleep(5);
    return count_received(pong) == 1;
}

static void test_stalled_ui(void) {
    forget();
    start_server();
    CHECK(join("chan"));
    rest(0.05);
    forget();
    static char frame[200000];
    enum { TOTAL = 20000 };
    say("@target-user-id=9 :tmi.twitch.tv CLEARCHAT #chan :x\r\n");
    ULONGLONG start = GetTickCount64();
    for (int i = 0; i < TOTAL;) {
        char *at = frame;
        for (int j = 0; j < 100; j++, i++) at += sprintf(at, "@id=%d;emotes=25:3-7 :bob!b@b PRIVMSG #chan :😀👍 Kappa\r\n", i);
        say(frame);
    }
    say("PING :parsed\r\n");
    CHECK(blocked_until("PONG :parsed"));  // still answers PING while the UI is blocked
    printf("  %d messages received and parsed in %llu ms\n", TOTAL, GetTickCount64() - start);
    CHECK(WAIT(5, atoi(nth(TW_CHAT_MESSAGE, -1)->message_id) == TOTAL - 1));
    int messages = count(TW_CHAT_MESSAGE), previous = -1;
    CHECK(messages >= 400 && messages <= 1000);
    CHECK(count(TW_CHAT_CLEAR) == 1 && SAME(nth(TW_CHAT_CLEAR, 0)->user_id, "9"));
    bool ordered = true;
    for (int i = 0; i < seen_count; i++) if (seen[i]->kind == TW_CHAT_MESSAGE) {
        ordered &= atoi(seen[i]->message_id) > previous;
        previous = atoi(seen[i]->message_id);
    }
    CHECK(ordered);
    CHECK(notifications <= 2);  // coalesced

    // Moderation alone overflowing becomes a full clear.
    forget();
    char *at = frame;
    for (int i = 0; i < 1500; i++) at += sprintf(at, "@target-user-id=%d :tmi.twitch.tv CLEARCHAT #chan :x\r\n", i);
    strcpy(at, "PING :flood\r\n");
    say(frame);
    CHECK(blocked_until("PONG :flood"));
    CHECK(WAIT(5, SAME(nth(TW_CHAT_CLEAR, -1)->user_id, "1499")));
    CHECK(SAME(nth(TW_CHAT_CLEAR, 0)->user_id, "") && count(TW_CHAT_CLEAR) <= 1000);
    leave();
    closesocket(server.listener);
}

static int live(const char *channel, double seconds) {
    test_host = L"irc-ws.chat.twitch.tv";
    test_port = 443;
    test_tls = true;
    chat = tw_chat_join(channel, window, NOTIFY);
    int shown = 0, with_emotes = 0;
    ULONGLONG end = GetTickCount64() + (ULONGLONG)(seconds * 1000), start = GetTickCount64();
    while (GetTickCount64() < end) {
        pump(20);
        for (; shown < seen_count; shown++) {
            tw_chat_event *e = seen[shown];
            with_emotes += e->span_count > 0;
            if (e->kind == TW_CHAT_STATE) printf("[%5llu ms] state: %s (%d)\n", GetTickCount64() - start, e->text, e->connected);
            if (e->kind == TW_CHAT_ROOM) printf("[%5llu ms] room: %s\n", GetTickCount64() - start, e->text);
            if (e->kind == TW_CHAT_MESSAGE && count(TW_CHAT_MESSAGE) <= 5)
                printf("[%5llu ms] message: badges=%s color=%s emotes=%s length=%u\n", GetTickCount64() - start, e->badges,
                       e->color, emotes(e), (unsigned)strlen(e->text));
        }
    }
    printf("%d messages, %d with emotes, %d clears, %d notifications in %.0fs\n", count(TW_CHAT_MESSAGE), with_emotes,
           count(TW_CHAT_CLEAR), notifications, seconds);
    bool ok = connected && count(TW_CHAT_ROOM) == 1 && count(TW_CHAT_MESSAGE);
    leave();
    int before = seen_count;
    rest(1);
    printf("%s\n", ok && seen_count == before ? "PASS" : "FAIL");
    return ok && seen_count == before ? 0 : 1;
}

static int tls(const char *host) {
    static wchar_t wide[256];
    MultiByteToWideChar(CP_UTF8, 0, host, -1, wide, 256);
    test_host = wide;
    test_port = 443;
    test_tls = true;
    chat = tw_chat_join("chan", window, NOTIFY);
    WAIT(20, count(TW_CHAT_STATE) >= 2);
    printf("%s: %s\n", host, nth(TW_CHAT_STATE, 1)->text);
    bool refused = said("Secure connection failed");
    leave();
    return refused ? 0 : 1;
}

int main(int argc, char **argv) {
    WSADATA data;
    setvbuf(stdout, NULL, _IONBF, 0);
    WSAStartup(MAKEWORD(2, 2), &data);
    InitializeCriticalSection(&server.lock);
    WNDCLASSW class = { .lpfnWndProc = on_message, .lpszClassName = L"chat-tests" };
    RegisterClassW(&class);
    window = CreateWindowW(class.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    if (argc >= 3 && !strcmp(argv[1], "--live")) return live(argv[2], argc > 3 ? atof(argv[3]) : 15);
    if (argc >= 3 && !strcmp(argv[1], "--tls")) return tls(argv[2]);
    static const struct { const char *name; void (*run)(void); } tests[] = {
        { "parsing", test_parsing }, { "moderation", test_moderation }, { "reconnect", test_reconnect },
        { "switch", test_switch_and_close }, { "stalled", test_stalled_ui }, { "stress", test_stress },
    };
    for (int i = 0; i < 6; i++) {
        if (argc > 1 && strcmp(argv[1], tests[i].name)) continue;
        printf("%s\n", tests[i].name);
        tests[i].run();
        // Nothing leaked, not even by abandoned connections. Wine sometimes misses that a connection was
        // refused and holds on to it until the 15s connect timeout.
        CHECK(WAIT(20, !test_handles));
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
