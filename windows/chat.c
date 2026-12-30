#include "chat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winhttp.h>

#ifndef TW_CHAT_TEST  // tests include this file and point it at a local server
#define TW_CHAT_HOST L"irc-ws.chat.twitch.tv"
#define TW_CHAT_PORT 443
#define TW_CHAT_TLS true
#define TW_CHAT_SCALE 1.0
#endif

enum { MAX_PENDING = 1000, MAX_FRAME = 1 << 20, MAX_BACKOFF = 30 };
// Seconds. An idle link sees traffic at least every IDLE_BEFORE_PING + PONG_TIMEOUT, which has to stay
// below RECEIVE_TIMEOUT.
enum { JOIN_TIMEOUT = 15, IDLE_BEFORE_PING = 15, PONG_TIMEOUT = 10, RECEIVE_TIMEOUT = 30, HEALTHY_UPTIME = 30 };

static ULONGLONG scaled(unsigned seconds) { return (ULONGLONG)(seconds * 1000 * TW_CHAT_SCALE); }

#pragma region Events

typedef struct { const char *p; size_t n; } slice;
static slice str(const char *s) { return (slice){ s ? s : "", s ? strlen(s) : 0 }; }

typedef struct item {
    tw_chat_event event;  // first, so an event pointer is an item pointer
    struct item *next;
    char data[];
} item;

static char *put(char **at, slice s) {
    char *start = *at;
    memcpy(start, s.p, s.n);
    start[s.n] = 0;
    *at += s.n + 1;
    return start;
}

static item *new_event(tw_chat_kind kind, slice text, slice name, slice user, slice message, slice color, slice badges) {
    item *it = malloc(sizeof *it + text.n + name.n + user.n + message.n + color.n + badges.n + 6);
    if (!it) return NULL;
    memset(it, 0, sizeof *it);
    char *at = it->data;
    it->event.kind = kind;
    it->event.text = put(&at, text);
    it->event.name = put(&at, name);
    it->event.user_id = put(&at, user);
    it->event.message_id = put(&at, message);
    it->event.color = put(&at, color);
    it->event.badges = put(&at, badges);
    return it;
}

void tw_chat_free_event(tw_chat_event *event) {
    if (!event) return;
    free(event->spans);
    free(event);
}

struct tw_chat {
    LONG refs;    // the caller and the worker
    HANDLE stop;  // set by tw_chat_close
    char channel[26];
    bool sent_room;  // worker only

    SRWLOCK lock;  // guards the rest
    HWND hwnd;
    UINT message;
    bool closed, notified;
    item *head, *tail;
    int count;
};

static void append(tw_chat *c, item *it) {
    it->next = NULL;
    if (c->tail) c->tail->next = it; else c->head = it;
    c->tail = it;
    c->count++;
}

// The UI is stalled. Drop the oldest messages, but never lose a moderation event: if those alone
// overflow, collapse them into one full clear.
static void trim(tw_chat *c) {
    item *old = c->head, *room = NULL, *state = NULL;
    int excess = c->count - MAX_PENDING / 2;
    c->head = c->tail = NULL;
    c->count = 0;
    for (item *next; old; old = next) {
        next = old->next;
        if (old->event.kind == TW_CHAT_MESSAGE && excess > 0) {
            excess--;
            tw_chat_free_event(&old->event);
        } else append(c, old);
    }
    if (c->count <= MAX_PENDING) return;
    item *clear = new_event(TW_CHAT_CLEAR, str(""), str(""), str(""), str(""), str(""), str(""));
    if (!clear) return;
    old = c->head;
    c->head = c->tail = NULL;
    c->count = 0;
    for (item *next; old; old = next) {
        next = old->next;
        item **keep = old->event.kind == TW_CHAT_ROOM ? &room : old->event.kind == TW_CHAT_STATE ? &state : NULL;
        item *drop = old;
        if (keep) { drop = *keep; *keep = old; }
        if (drop) tw_chat_free_event(&drop->event);
    }
    append(c, clear);
    if (room) append(c, room);
    if (state) append(c, state);
}

static void notify_locked(tw_chat *c) {  // stays unset if the message queue is full, to try again later
    if (!c->closed && !c->notified && c->head && c->hwnd)
        c->notified = PostMessageW(c->hwnd, c->message, 0, 0);
}

static void emit(tw_chat *c, item *it) {
    if (!it) return;
    AcquireSRWLockExclusive(&c->lock);
    if (c->closed) tw_chat_free_event(&it->event);
    else {
        append(c, it);
        if (c->count > MAX_PENDING) trim(c);
        notify_locked(c);
    }
    ReleaseSRWLockExclusive(&c->lock);
}

static void emit_state(tw_chat *c, const char *status, bool connected) {
    item *it = new_event(TW_CHAT_STATE, str(status), str(""), str(""), str(""), str(""), str(""));
    if (it) it->event.connected = connected;
    emit(c, it);
}

#pragma endregion
#pragma region IRC parsing

// Replaces NUL and every byte that is not part of well-formed UTF-8.
static void sanitize(char *text, size_t n) {
    unsigned char *s = (unsigned char *)text;
    for (size_t i = 0; i < n;) {
        unsigned c = s[i], low = 0x80, high = 0xBF;
        size_t more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : n;
        bool ok = c && more < n - i;
        if (c == 0xE0) low = 0xA0;  // overlong
        if (c == 0xED) high = 0x9F;  // surrogates
        if (c == 0xF0) low = 0x90;
        if (c == 0xF4) high = 0x8F;  // above U+10FFFF
        for (size_t k = 1; ok && k <= more; k++, low = 0x80, high = 0xBF) ok = s[i + k] >= low && s[i + k] <= high;
        if (ok) i += more + 1;
        else s[i++] = '?';
    }
}

typedef struct { char *tags, *login, *command, *target, *trailing; } irc_line;  // NULL if absent

static bool parse_line(char *s, irc_line *line) {  // splits s in place
    *line = (irc_line){ 0 };
    if (*s == '@') {
        line->tags = s + 1;
        if (!(s = strchr(s, ' '))) return false;
        *s++ = 0;
    }
    if (*s == ':') {
        char *prefix = s + 1;
        if (!(s = strchr(s, ' '))) return false;
        *s++ = 0;
        char *bang = strchr(prefix, '!');
        if (bang) { *bang = 0; line->login = prefix; }
    }
    for (int index = 0; *s; index++) {
        if (index && *s == ':') { line->trailing = s + 1; break; }
        char *word = s, *space = strchr(s, ' ');
        if (space) { *space = 0; s = space + 1; } else s += strlen(s);
        if (index == 0) line->command = word;
        else if (index == 1) line->target = word;
        else line->trailing = word;  // a last parameter may omit its colon
    }
    return line->command && *line->command;
}

static slice tag(const irc_line *line, const char *key) {  // still escaped
    size_t n = strlen(key);
    for (const char *s = line->tags; s && *s;) {
        size_t length = strcspn(s, ";");
        if (length > n && s[n] == '=' && !memcmp(s, key, n)) return (slice){ s + n + 1, length - n - 1 };
        s += length + (s[length] == ';');
    }
    return str("");
}

static slice unescape(slice in) {  // in place, so other tags must be read first
    char *out = (char *)in.p;
    size_t n = 0;
    for (size_t i = 0; i < in.n; i++) {
        char c = in.p[i];
        if (c == '\\') {
            if (++i == in.n) break;
            c = in.p[i];
            c = c == ':' ? ';' : c == 's' ? ' ' : c == 'r' ? '\r' : c == 'n' ? '\n' : c;
        }
        out[n++] = c;
    }
    return (slice){ out, n };
}

static slice trimmed(slice s) {
    while (s.n && (*s.p == ' ' || *s.p == '\t')) s.p++, s.n--;
    while (s.n && (s.p[s.n - 1] == ' ' || s.p[s.n - 1] == '\t')) s.n--;
    return s;
}

static bool only(slice s, const char *allowed) {
    for (size_t i = 0; i < s.n; i++) if (!s.p[i] || !strchr(allowed, s.p[i])) return false;
    return s.n > 0;
}
#define DIGITS "0123456789"
#define ID_CHARS DIGITS "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-"

static slice cut(slice *rest, char separator) {  // takes the part before the separator
    const char *at = memchr(rest->p, separator, rest->n);
    slice part = { rest->p, at ? (size_t)(at - rest->p) : rest->n };
    rest->p += part.n + (at != NULL);
    rest->n -= part.n + (at != NULL);
    return part;
}

static bool number(slice s, size_t *value) {
    if (s.n > 9 || !only(s, DIGITS)) return false;
    *value = 0;
    for (size_t i = 0; i < s.n; i++) *value = *value * 10 + (size_t)(s.p[i] - '0');
    return true;
}

// "25:0-4,6-10/emotesv2_x:12-15", counted in code points and inclusive.
static void parse_emotes(tw_chat_event *event, slice emotes) {
    size_t length = strlen(event->text), points = 0;
    if (!emotes.n || !length) return;
    size_t *offsets = malloc((length + 1) * sizeof *offsets);
    if (!offsets) return;
    for (size_t i = 0; i < length; i++) if ((event->text[i] & 0xC0) != 0x80) offsets[points++] = i;
    offsets[points] = length;

    int capacity = 0;
    while (emotes.n) {
        slice ranges = cut(&emotes, '/'), id = cut(&ranges, ':');
        if (id.n >= sizeof event->spans->id || !only(id, ID_CHARS)) continue;  // IDs end up in URLs and paths
        while (ranges.n) {
            slice to = cut(&ranges, ','), from = cut(&to, '-');
            size_t first, last;
            if (!number(from, &first) || !number(to, &last) || first > last || last >= points) continue;
            tw_span span = { .start = offsets[first], .end = offsets[last + 1] };
            memcpy(span.id, id.p, id.n);
            int at = event->span_count;
            while (at && event->spans[at - 1].start >= span.end) at--;
            if (at && event->spans[at - 1].end > span.start) continue;  // overlaps
            if (event->span_count == capacity) {
                int grown = capacity ? capacity * 2 : 4;
                tw_span *spans = realloc(event->spans, (size_t)grown * sizeof *spans);
                if (!spans) goto done;
                event->spans = spans;
                capacity = grown;
            }
            memmove(event->spans + at + 1, event->spans + at, (size_t)(event->span_count - at) * sizeof span);
            event->spans[at] = span;
            event->span_count++;
        }
    }
done:
    free(offsets);
}

// Some IRC clients escape emoji joiners as U+E0002 and append an invisible
// U+E0000 to a duplicate message. Normalize before mapping code points to
// byte offsets so a later Twitch emote still starts at the correct byte.
static void normalize_chat_text(char *text) {
    char *start = strchr(text, 0xF3);
    if (!start) return;
    char *out = start;
    for (char *p = start; *p;) {
        if (!strncmp(p,"\U000E0002",4)) {
            memcpy(out,"\u200D",3);
            p += 4;
            out += 3;
        } else if (!strncmp(p,"\U000E0000",4) && !p[4]) break;
        else *out++ = *p++;
    }
    *out = 0;
}

static item *parse_message(const irc_line *line) {
    slice text = str(line->trailing), color = tag(line, "color"), login = tag(line, "login"), emotes = tag(line, "emotes");
    bool action = text.n >= 8 && !memcmp(text.p, "\001ACTION ", 8);
    if (action) {
        text.p += 8, text.n -= 8;
        if (text.n && text.p[text.n - 1] == 1) text.n--;
    }
    if (color.n != 7 || *color.p != '#' || !only((slice){ color.p + 1, 6 }, DIGITS "abcdefABCDEF")) color = str("");
    slice user = tag(line, "user-id"), id = tag(line, "id"), badges = tag(line, "badges"), name = tag(line, "display-name");
    char *copy = malloc(name.n + 1);  // keeps the tags readable
    if (!copy) return NULL;
    memcpy(copy, name.p, name.n);
    name = trimmed(unescape((slice){ copy, name.n }));
    if (!name.n) name = login.n ? login : str(line->login);
    item *it = new_event(TW_CHAT_MESSAGE, text, name, user, id, color, badges);
    free(copy);
    if (!it) return NULL;
    it->event.action = action;
    normalize_chat_text(it->event.text);
    parse_emotes(&it->event, emotes);
    return it;
}

#pragma endregion
#pragma region Connection

enum { SENT_REQUEST = 1, GOT_HEADERS = 2, WROTE = 4, READ = 8, FAILED = 16 };

// One connection attempt. WinHTTP writes into it from its own threads until each handle reports
// HANDLE_CLOSING, so every handle holds a reference. The callback only records what happened; the
// worker thread does everything else.
typedef struct {
    LONG refs;
    HANDLE wake;
    LONG happened;  // bits above
    DWORD error, read_size;
    WINHTTP_WEB_SOCKET_BUFFER_TYPE read_type;
    char in[16384], sending[1024];
    // Worker only.
    tw_chat *chat;
    HINTERNET connect, request, socket;
    char *frame;  // message so far
    size_t frame_size, frame_capacity;
    char out[4096];  // lines waiting to be sent, each ending in '\n'
    size_t out_size;
    bool writing;
    ULONGLONG opened, joined, received, pinged;  // 0 if not yet
    const char *lost;  // why this connection is over
    bool finished;     // retrying cannot help
} conn;

static void conn_release(conn *k) {
    if (InterlockedDecrement(&k->refs)) return;
    CloseHandle(k->wake);
    free(k->frame);
    free(k);
}

static void CALLBACK on_status(HINTERNET handle, DWORD_PTR context, DWORD status, LPVOID info, DWORD size) {
    (void)handle, (void)size;
    conn *k = (conn *)context;
    LONG bit = 0;
    if (!k) return;
    switch (status) {
        case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING: conn_release(k); return;
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE: bit = SENT_REQUEST; break;
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: bit = GOT_HEADERS; break;
        case WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE: bit = WROTE; break;
        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: {
            WINHTTP_WEB_SOCKET_STATUS *read = info;
            k->read_size = read->dwBytesTransferred;
            k->read_type = read->eBufferType;
            bit = READ;
            break;
        }
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
            k->error = ((WINHTTP_ASYNC_RESULT *)info)->dwError;  // also the start of the WebSocket variant
            bit = FAILED;
            break;
        default: return;
    }
    InterlockedOr(&k->happened, bit);
    SetEvent(k->wake);
}

static void send_line(conn *k, const char *prefix, const char *rest) {
    size_t a = strlen(prefix), b = strlen(rest);
    if (a + b > sizeof k->sending || k->out_size + a + b + 1 > sizeof k->out) return;
    memcpy(k->out + k->out_size, prefix, a);
    memcpy(k->out + k->out_size + a, rest, b);
    k->out_size += a + b + 1;
    k->out[k->out_size - 1] = '\n';
}

static void flush(conn *k) {  // WinHTTP allows one send at a time
    if (k->writing || !k->out_size || k->lost) return;
    size_t n = (size_t)((char *)memchr(k->out, '\n', k->out_size) - k->out);
    memcpy(k->sending, k->out, n);
    k->out_size -= n + 1;
    memmove(k->out, k->out + n + 1, k->out_size);
    k->writing = true;
    if (WinHttpWebSocketSend(k->socket, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, k->sending, (DWORD)n))
        k->lost = "Disconnected";
}

static void handle_line(conn *k, char *raw) {
    tw_chat *c = k->chat;
    irc_line line;
    if (!parse_line(raw, &line)) return;
    const char *command = line.command;
    bool has_text = line.trailing && *line.trailing;

    // Announcements and resubs carry a chat message too. Plain sub notices have no text.
    if (!strcmp(command, "PRIVMSG") || (!strcmp(command, "USERNOTICE") && has_text)) {
        emit(c, parse_message(&line));
    } else if (!strcmp(command, "PING")) {
        send_line(k, "PONG :", line.trailing ? line.trailing : line.target ? line.target : "tmi.twitch.tv");
    } else if (!strcmp(command, "CLEARCHAT")) {
        slice user = tag(&line, "target-user-id");
        if (has_text && !user.n) return;  // names a user we cannot identify, so not a full clear
        emit(c, new_event(TW_CHAT_CLEAR, str(""), str(""), user, str(""), str(""), str("")));
    } else if (!strcmp(command, "CLEARMSG")) {
        slice id = tag(&line, "target-msg-id");
        if (id.n) emit(c, new_event(TW_CHAT_CLEAR, str(""), str(""), str(""), id, str(""), str("")));
    } else if (!strcmp(command, "ROOMSTATE")) {
        slice room = tag(&line, "room-id");
        if (!c->sent_room && room.n <= 18 && only(room, DIGITS)) {
            c->sent_room = true;
            emit(c, new_event(TW_CHAT_ROOM, room, str(""), str(""), str(""), str(""), str("")));
        }
        if (!k->joined) {  // also sent whenever slow mode etc. changes
            k->joined = GetTickCount64();
            emit_state(c, "Connected", true);
        }
    } else if (!strcmp(command, "RECONNECT")) {
        k->lost = "Twitch asked to reconnect";
    } else if (!strcmp(command, "NOTICE")) {
        slice id = tag(&line, "msg-id");
        if (id.n == 21 && !memcmp(id.p, "msg_channel_suspended", 21)) {
            emit_state(c, has_text ? line.trailing : "Channel unavailable", false);
            k->lost = "";
            k->finished = true;
        }
    }
}

static void handle_read(conn *k) {
    size_t n = k->read_size;
    k->received = GetTickCount64();
    k->pinged = 0;  // any traffic proves the link works
    if (k->read_type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE || n > sizeof k->in || k->frame_size + n > MAX_FRAME) {
        k->lost = "Disconnected";
        return;
    }
    if (k->frame_size + n + 1 > k->frame_capacity) {
        size_t capacity = (k->frame_size + n + 1) * 2;
        char *frame = realloc(k->frame, capacity);
        if (!frame) { k->lost = "Disconnected"; return; }
        k->frame = frame;
        k->frame_capacity = capacity;
    }
    memcpy(k->frame + k->frame_size, k->in, n);
    k->frame_size += n;
    if (k->read_type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE ||
        k->read_type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE) return;

    sanitize(k->frame, k->frame_size);
    k->frame[k->frame_size] = 0;
    for (char *s = k->frame, *next; s && !k->lost; s = next) {
        if ((next = strchr(s, '\n'))) *next++ = 0;
        size_t length = strlen(s);
        if (length && s[length - 1] == '\r') s[length - 1] = 0;
        handle_line(k, s);
    }
    k->frame_size = 0;
}

static void receive(conn *k) {
    if (!k->lost && WinHttpWebSocketReceive(k->socket, k->in, sizeof k->in, NULL, NULL)) k->lost = "Disconnected";
}

static bool start_request(conn *k, HINTERNET session) {
    DWORD_PTR context = (DWORD_PTR)k;
    // Certificate checks stay at the WinHTTP default: chain, host name and expiry must all be valid.
    DWORD off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    k->connect = WinHttpConnect(session, TW_CHAT_HOST, TW_CHAT_PORT, 0);
    if (!k->connect) return false;
    k->request = WinHttpOpenRequest(k->connect, L"GET", L"/", NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    TW_CHAT_TLS ? WINHTTP_FLAG_SECURE : 0);
    if (!k->request) return false;
    if (!WinHttpSetOption(k->request, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof context)) return false;
    InterlockedIncrement(&k->refs);
    return WinHttpSetOption(k->request, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off)
        && WinHttpSetOption(k->request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0)
        && WinHttpSendRequest(k->request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, context);
}

static void upgrade(conn *k) {
    DWORD code = 0, size = sizeof code;
    WinHttpQueryHeaders(k->request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &size, NULL);
    InterlockedIncrement(&k->refs);
    if (code == 101) k->socket = WinHttpWebSocketCompleteUpgrade(k->request, (DWORD_PTR)k);
    if (!k->socket) {
        InterlockedDecrement(&k->refs);
        k->lost = "Could not connect";
        return;
    }
    LARGE_INTEGER seed;
    char nick[16];
    QueryPerformanceCounter(&seed);
    snprintf(nick, sizeof nick, "%u", 10000 + (unsigned)((seed.QuadPart ^ GetCurrentThreadId() * 7919u) % 90000));
    // twitch.tv/membership is left out on purpose: it only adds JOIN/PART traffic for every viewer.
    send_line(k, "CAP REQ :twitch.tv/tags twitch.tv/commands", "");
    send_line(k, "NICK justinfan", nick);
    send_line(k, "JOIN #", k->chat->channel);
    receive(k);
}

// Runs until the connection ends. k->lost stays NULL if tw_chat_close ended it.
static void run(conn *k, HINTERNET session) {
    tw_chat *c = k->chat;
    k->opened = GetTickCount64();
    if (!session || !start_request(k, session)) k->lost = "Could not connect";
    while (!k->lost) {
        ULONGLONG now = GetTickCount64();
        ULONGLONG due = !k->joined ? k->opened + scaled(JOIN_TIMEOUT)
                      : k->pinged ? k->pinged + scaled(PONG_TIMEOUT) : k->received + scaled(IDLE_BEFORE_PING);
        HANDLE handles[] = { c->stop, k->wake };
        DWORD woke = WaitForMultipleObjects(2, handles, FALSE, due > now ? (DWORD)(due - now) : 0);
        if (woke == WAIT_OBJECT_0) return;
        AcquireSRWLockExclusive(&c->lock);
        notify_locked(c);
        ReleaseSRWLockExclusive(&c->lock);

        LONG happened = InterlockedExchange(&k->happened, 0);
        if (happened & READ) {
            handle_read(k);
            receive(k);
        }
        if (happened & WROTE) k->writing = false;
        if ((happened & FAILED) && !k->lost)
            k->lost = k->error == ERROR_WINHTTP_SECURE_FAILURE || k->error == ERROR_WINHTTP_SECURE_CHANNEL_ERROR
                    ? "Secure connection failed"
                    : k->socket ? "Disconnected" : "Could not connect";
        if ((happened & SENT_REQUEST) && !k->lost && !WinHttpReceiveResponse(k->request, NULL)) k->lost = "Could not connect";
        if ((happened & GOT_HEADERS) && !k->lost) upgrade(k);
        if (!happened && GetTickCount64() >= due) {
            if (!k->joined) k->lost = k->received ? "Could not join channel" : "Could not connect";
            else if (k->pinged) k->lost = "Connection timed out";
            else {
                k->pinged = GetTickCount64();
                send_line(k, "PING :keepalive", "");
            }
        }
        flush(k);
    }
}

static void chat_release(tw_chat *c) {
    if (InterlockedDecrement(&c->refs)) return;
    for (item *next; c->head; c->head = next) {
        next = c->head->next;
        tw_chat_free_event(&c->head->event);
    }
    if (c->stop) CloseHandle(c->stop);
    free(c);
}

static HINTERNET open_session(void) {
    HINTERNET session = WinHttpOpen(L"irc-client/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    if (!session) return NULL;
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetTimeouts(session, 0, JOIN_TIMEOUT * 1000, JOIN_TIMEOUT * 1000, RECEIVE_TIMEOUT * 1000);
    if (WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols) &&
        WinHttpSetStatusCallback(session, on_status, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0)
            != WINHTTP_INVALID_STATUS_CALLBACK) return session;
    WinHttpCloseHandle(session);
    return NULL;
}

static DWORD WINAPI worker(LPVOID context) {
    tw_chat *c = context;
    HINTERNET session = NULL;
    unsigned failures = 0;
    bool again = true;
    emit_state(c, "Connecting…", false);
    while (again) {
        const char *lost = "Could not connect";
        conn *k = calloc(1, sizeof *k);
        if (k && (k->wake = CreateEventW(NULL, FALSE, FALSE, NULL))) {
            if (!session) session = open_session();
            k->refs = 1;
            k->chat = c;
            run(k, session);
            lost = k->lost;
            again = lost && !k->finished;
            // A socket that joins and drops straight away must not reset the backoff.
            if (k->joined && GetTickCount64() - k->joined >= scaled(HEALTHY_UPTIME)) failures = 0;
            if (k->socket) {
                // Closing the handle is enough on Windows. Wine leaves its pending receive blocked, so
                // also say goodbye, which makes the server hang up.
                WinHttpWebSocketShutdown(k->socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
                WinHttpCloseHandle(k->socket);
            }
            if (k->request) WinHttpCloseHandle(k->request);
            if (k->connect) WinHttpCloseHandle(k->connect);
            conn_release(k);
        } else free(k);
        if (!again) break;

        unsigned delay = failures < 5 ? 1u << failures : MAX_BACKOFF;
        char status[80];
        failures++;
        snprintf(status, sizeof status, "%s, retrying in %us…", lost, delay);
        emit_state(c, status, false);
        DWORD jitter = GetTickCount() % 250;
        again = WaitForSingleObject(c->stop, (DWORD)(scaled(delay) * (1000 + jitter) / 1000)) == WAIT_TIMEOUT;
    }
    if (session) WinHttpCloseHandle(session);
    chat_release(c);
    return 0;
}

#pragma endregion
#pragma region Public API

tw_chat *tw_chat_join(const char *login, HWND hwnd, UINT notify_message) {
    tw_chat *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->refs = 1;
    c->hwnd = hwnd;
    c->message = notify_message;
    InitializeSRWLock(&c->lock);

    slice name = str(login);
    while (name.n && strchr(" \t\r\n", *name.p)) name.p++, name.n--;
    while (name.n && strchr(" \t\r\n", name.p[name.n - 1])) name.n--;
    if (name.n && *name.p == '#') name.p++, name.n--;
    // Also keeps line breaks, and so other IRC commands, out of the JOIN.
    if (name.n >= sizeof c->channel || !only(name, ID_CHARS) || memchr(name.p, '-', name.n)) {
        emit_state(c, "Invalid channel name", false);
        return c;
    }
    for (size_t i = 0; i < name.n; i++) c->channel[i] = name.p[i] >= 'A' && name.p[i] <= 'Z' ? name.p[i] + 32 : name.p[i];

    c->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->refs = 2;
    HANDLE thread = c->stop ? CreateThread(NULL, 0, worker, c, 0, NULL) : NULL;
    if (thread) CloseHandle(thread);
    else {
        c->refs = 1;
        emit_state(c, "Could not start chat", false);
    }
    return c;
}

void tw_chat_close(tw_chat *c) {
    if (!c) return;
    AcquireSRWLockExclusive(&c->lock);
    c->closed = true;
    ReleaseSRWLockExclusive(&c->lock);
    if (c->stop) SetEvent(c->stop);
    chat_release(c);
}

tw_chat_event *tw_chat_pop(tw_chat *c) {
    if (!c) return NULL;
    AcquireSRWLockExclusive(&c->lock);
    item *it = c->head;
    if (it) {
        if (!(c->head = it->next)) c->tail = NULL;
        c->count--;
        it->next = NULL;
    } else c->notified = false;
    ReleaseSRWLockExclusive(&c->lock);
    return it ? &it->event : NULL;
}

#pragma endregion
