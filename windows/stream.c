#include "stream.h"
#include "http.h"
#include "cJSON.h"

#include <windows.h>
#include <winhttp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Public client ID of Twitch's own web player; anonymous playback needs no other credentials.
#define CLIENT_ID "Client-ID: kimne78kx3ncx6brgo4mv6wki5h1ko"

#define DIGITS "0123456789"
#define ALNUM DIGITS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"

// These are JSON request bodies, hence the double escaping. %s is a validated login.
#define TOKEN_FIELD \
    "streamPlaybackAccessToken(channelName:$login,params:" \
    "{platform:\\\"web\\\",playerBackend:\\\"mediaplayer\\\",playerType:\\\"site\\\"}){value signature}"
#define BODY(fields) "{\"query\":\"query($login:String!){" fields "}\",\"variables\":{\"login\":\"%s\"}}"

static const char full_query[] = BODY(
    "user(login:$login){id displayName profileImageURL(width:150) "
    "broadcastSettings{title game{displayName}} stream{viewersCount title game{displayName}}} "
    TOKEN_FIELD);
// Used if Twitch ever rejects the metadata part of the query, so playback keeps working.
static const char token_query[] = BODY(TOKEN_FIELD);

enum { MAX_REPLY = 1 << 20 };

// MARK: Helpers

/// Copies at most size - 1 bytes, never cutting a UTF-8 sequence in half.
static void copy_text(char *out, size_t size, const char *text, size_t length) {
    if (length >= size) {
        length = size - 1;
        while (length && ((unsigned char)text[length] & 0xC0) == 0x80) length--;
    }
    memcpy(out, text, length);
    out[length] = 0;
}

/// Always returns false.
__attribute__((format(printf, 2, 3)))
static bool fail(char error[256], const char *format, ...) {
    char message[512];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(message, sizeof message, format, arguments);
    va_end(arguments);
    message[sizeof message - 1] = 0;
    copy_text(error, 256, message, strlen(message));
    return false;
}

static bool service_error(char error[256]) {
    return fail(error, "Twitch didn’t return a playable stream. Try again in a moment.");
}

static bool status_error(char error[256], int status) {
    return status == 429 ? fail(error, "Twitch is limiting requests. Try again in a moment.")
                         : service_error(error);
}

static bool transport_error(char error[256]) {
    return GetLastError() == ERROR_WINHTTP_TIMEOUT
        ? fail(error, "Twitch took too long to respond.")
        : fail(error, "Couldn’t reach Twitch. Check your connection.");
}

static bool valid_utf8(const void *data, size_t length) {
    return length && length <= INT_MAX
        && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, (int)length, NULL, 0) > 0;
}

static cJSON *parse_json(const void *data, size_t length) {
    return valid_utf8(data, length) ? cJSON_ParseWithLength(data, length) : NULL;
}

// Like cJSON's own accessors, these take NULL and items of the wrong type.
static const cJSON *get(const cJSON *object, const char *key) {
    return cJSON_IsObject(object) ? cJSON_GetObjectItemCaseSensitive(object, key) : NULL;
}

static const char *text(const cJSON *item) {
    return cJSON_IsString(item) && item->valuestring[0] ? item->valuestring : NULL;
}

/// Copies the first of two values that is a nonempty string.
static void put(char *out, size_t size, const cJSON *item, const cJSON *fallback) {
    const char *value = text(item);
    if (!value) value = text(fallback);
    if (value) copy_text(out, size, value, strlen(value));
}

static bool put_id(char out[32], const cJSON *item) {
    char number[32] = "";
    const char *id = text(item);
    if (!id && cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble < 9007199254740992.0) {
        snprintf(number, sizeof number, "%.0f", item->valuedouble);
        id = number;
    }
    if (!id || !*id || strlen(id) > 31 || id[strspn(id, DIGITS)]) return false;
    strcpy(out, id);
    return true;
}

// MARK: Channel input

static int hex(char c) {
    const char *digits = "0123456789abcdef", *found = c ? strchr(digits, c | 0x20) : NULL;
    return found ? (int)(found - digits) : -1;
}

/// Percent-decodes into out; escapes are already known to be well-formed. False if it doesn't fit.
static bool decode(const char *in, size_t length, char *out, size_t size) {
    for (const char *end = in + length; in < end; in++) {
        char c = *in;
        if (c == '%') c = (char)(hex(in[1]) << 4 | hex(in[2])), in += 2;
        if (size < 2 || !c) return false;
        *out++ = c, size--;
    }
    *out = 0;
    return true;
}

/// Finds the channel part of a trimmed ASCII URL, and writes it to out without checking it.
static bool login_from_url(const char *url, char *out, size_t size) {
    static const char *const hosts[] = {"twitch.tv", "www.twitch.tv", "m.twitch.tv", "go.twitch.tv"};

    for (const char *c = url; *c; c++) {
        if (strchr("\"<>\\^`{|}", *c)) return false;
        if (*c == '%' && (hex(c[1]) < 0 || hex(c[2]) < 0)) return false;
    }
    if (strstr(url, "://")) {
        if (!_strnicmp(url, "https://", 8)) url += 8;
        else if (!_strnicmp(url, "http://", 7)) url += 7;
        else return false;
    }

    // User info and ports are part of the host here, so neither can match.
    char host[32];
    size_t length = strcspn(url, "/?#");
    if (length >= sizeof host) return false;
    memcpy(host, url, length);
    host[length] = 0;
    const char *path = url + length;
    length = strcspn(path, "?#");

    if (!_stricmp(host, "player.twitch.tv")) {
        bool found = false;
        if (length > 1 || path[length] != '?') return false;
        for (const char *item = path + length; *item == '?' || *item == '&';) {
            item++;
            size_t whole = strcspn(item, "&#"), name = strcspn(item, "=&#");
            char key[16];
            if (decode(item, name, key, sizeof key) && !strcmp(key, "channel")) {
                if (found || name == whole || !decode(item + name + 1, whole - name - 1, out, size)) return false;
                found = true;
            }
            item += whole;
        }
        return found;
    }
    for (size_t i = 0; i < sizeof hosts / sizeof *hosts; i++) {
        if (_stricmp(host, hosts[i])) continue;
        if (length && *path == '/') path++, length--;
        if (length && path[length - 1] == '/') length--;
        if (length >= size) return false;
        memcpy(out, path, length);
        out[length] = 0;
        return true;
    }
    return false;
}

bool tw_login(const char *input, char out[26]) {
    static const char *const reserved[] = {
        "activate", "bits", "broadcast", "clips", "collections", "communities", "dashboard",
        "directory", "downloads", "drops", "embed", "following", "friends", "inventory",
        "jobs", "login", "logout", "messages", "moderator", "p", "payments", "popout",
        "prime", "products", "search", "settings", "signup", "store", "subs",
        "subscriptions", "team", "turbo", "user", "videos", "wallet",
    };
    static const char space[] = " \t\n\v\f\r";
    char trimmed[2048], login[26];

    out[0] = 0;
    if (!input) return false;
    input += strspn(input, space);
    size_t length = strlen(input);
    while (length && strchr(space, input[length - 1])) length--;
    if (length >= sizeof trimmed) return false;
    for (size_t i = 0; i < length; i++)
        if (input[i] <= ' ' || input[i] >= 0x7f) return false; // char is signed, so this covers non-ASCII.
    memcpy(trimmed, input, length);
    trimmed[length] = 0;

    if (strpbrk(trimmed, "./:")) {
        if (!login_from_url(trimmed, login, sizeof login)) return false;
    } else {
        if (length >= sizeof login) return false;
        strcpy(login, trimmed);
    }

    if (!login[0] || login[0] == '_' || login[strspn(login, ALNUM "_")]) return false;
    for (char *c = login; *c; c++)
        if (*c >= 'A' && *c <= 'Z') *c |= 0x20;
    for (size_t i = 0; i < sizeof reserved / sizeof *reserved; i++)
        if (!strcmp(login, reserved[i])) return false;
    strcpy(out, login);
    return true;
}

// MARK: Playlist

typedef struct { char group[96], name[96]; } group_name;
typedef struct { tw_variant variant; int64_t rank[6]; } candidate;

/// Finds KEY in `#TAG:KEY=value,KEY="quoted, value"`. out is empty if it isn't there.
static bool attribute(const char *line, const char *key, char *out, size_t size) {
    size_t key_length = strlen(key);
    const char *at = strchr(line, ':');
    out[0] = 0;
    while (at && *at) {
        at++; // The colon or a comma.
        size_t name = strcspn(at, "=,");
        if (at[name] != '=') { at += name; continue; }
        const char *value = at + name + 1, *end = *value == '"' ? strchr(value + 1, '"') : NULL;
        if (end) value++;
        else end = value + strcspn(value, ",");
        if (name == key_length && !memcmp(at, key, name)) {
            copy_text(out, size, value, end - value);
            return true;
        }
        at = end + strcspn(end, ",");
    }
    return false;
}

static int number(const char *digits) {
    long value = strtol(digits, NULL, 10);
    return value < 0 ? 0 : value > 100000 ? 100000 : (int)value;
}

/// name is NULL if the variant has no group.
static candidate describe(const char *info, const char *name) {
    candidate result = {0};
    tw_variant *variant = &result.variant;
    char group[96], codecs[96], resolution[32], value[32];
    int width = 0;
    attribute(info, "VIDEO", group, sizeof group);
    attribute(info, "CODECS", codecs, sizeof codecs);
    bool sized = attribute(info, "RESOLUTION", resolution, sizeof resolution);
    attribute(info, "BANDWIDTH", value, sizeof value);
    int64_t bandwidth = strtoll(value, NULL, 10);

    variant->audio_only = !strcmp(group, "audio_only")
        || (!sized && !strncmp(codecs, "mp4a", 4) && !strchr(codecs, ','));
    if (variant->audio_only) {
        strcpy(variant->label, "Audio only");
        result.rank[5] = bandwidth;
        return result;
    }

    char lower[96] = "";
    if (name) copy_text(lower, sizeof lower, name, strlen(name));
    variant->source = !strcmp(group, "chunked") || strstr(_strlwr(lower), "source");
    char *x = strchr(resolution, 'x');
    if (x) width = number(resolution), variant->height = number(x + 1);
    attribute(info, "FRAME-RATE", value, sizeof value);
    double fps = strtod(value, NULL);
    if (fps > 0 && fps < 1000) variant->fps = (int)(fps + 0.5);

    // Twitch's name is authoritative for the label ("480p" may really be 852x480 at 30 fps).
    char label[80] = "";
    for (const char *c = name ? name + strcspn(name, DIGITS) : ""; *c; c += strcspn(c, DIGITS)) {
        size_t height = strspn(c, DIGITS);
        if (c[height] != 'p') { c += height; continue; }
        const char *rate = c + height + 1;
        copy_text(label, sizeof label, c, height + 1 + strspn(rate, DIGITS));
        if (!variant->height) variant->height = number(c);
        if (!variant->fps) variant->fps = number(rate);
        break;
    }
    if (!label[0] && variant->height) {
        int used = snprintf(label, sizeof label, "%dp", variant->height);
        if (variant->fps > 30) snprintf(label + used, sizeof label - used, "%d", variant->fps);
    }
    if (variant->source) snprintf(variant->label, sizeof variant->label, label[0] ? "%s (Source)" : "Source", label);
    else if (label[0]) strcpy(variant->label, label);
    else strcpy(variant->label, name && *name ? name : "Video"); // Names are at most 95 bytes.

    int64_t rank[] = {1, variant->source, (int64_t)width * variant->height, variant->height, variant->fps, bandwidth};
    memcpy(result.rank, rank, sizeof rank);
    return result;
}

static bool better(const candidate *a, const candidate *b) {
    for (int i = 0; i < 6; i++)
        if (a->rank[i] != b->rank[i]) return a->rank[i] > b->rank[i];
    return false;
}

/// Fills in the best variants, best first. Modifies playlist.
static void parse_playlist(char *playlist, tw_stream *stream) {
    enum { LIMIT = sizeof stream->variants / sizeof *stream->variants };
    candidate best[LIMIT];
    group_name names[64];
    int count = 0, name_count = 0;
    const char *info = NULL;
    if (strncmp(playlist, "#EXTM3U", 7)) return;

    for (char *line = playlist, *next; line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) *next++ = 0;
        line += strspn(line, " \t");
        size_t length = strlen(line);
        while (length && strchr(" \t", line[length - 1])) line[--length] = 0;

        char group[96];
        int i = 0;
        if (!strncmp(line, "#EXT-X-MEDIA:", 13)) {
            if (!attribute(line, "GROUP-ID", group, sizeof group)) continue;
            while (i < name_count && strcmp(names[i].group, group)) i++;
            if (i == sizeof names / sizeof *names) continue;
            if (i == name_count) name_count++;
            strcpy(names[i].group, group);
            if (!attribute(line, "NAME", names[i].name, sizeof names[i].name)) strcpy(names[i].name, group);
        } else if (!strncmp(line, "#EXT-X-STREAM-INF:", 18)) {
            info = line;
        } else if (length && *line != '#' && info) {
            const char *name = NULL;
            if (attribute(info, "VIDEO", group, sizeof group)) {
                while (i < name_count && strcmp(names[i].group, group)) i++;
                name = i < name_count ? names[i].name : group;
            }
            candidate found = describe(info, name);
            info = NULL;
            if (_strnicmp(line, "https://", 8) || !line[8] || strchr("/?#:", line[8]) || strpbrk(line, " \t")) continue;

            int position = count;
            while (position && better(&found, &best[position - 1])) position--;
            if (position == LIMIT || !(found.variant.url = _strdup(line))) continue;
            if (count == LIMIT) free(best[--count].variant.url);
            memmove(&best[position + 1], &best[position], (count++ - position) * sizeof *best);
            best[position] = found;
        }
    }
    for (int i = 0; i < count; i++) stream->variants[i] = best[i].variant;
    stream->count = count;
}

// MARK: Resolver

void tw_stream_free(tw_stream *stream) {
    for (int i = 0; i < stream->count; i++) free(stream->variants[i].url);
    memset(stream->variants, 0, sizeof stream->variants);
    stream->count = 0;
}

static char *append_encoded(char *out, const char *value) {
    for (; *value; value++) {
        if (strchr(ALNUM "-._~", *value)) *out++ = *value;
        else out += sprintf(out, "%%%02X", (unsigned char)*value);
    }
    *out = 0;
    return out;
}

static bool request_playlist(tw_stream *stream, const char *token, const char *signature, char error[256],
                             bool hevc, bool *retryable) {
    static const char format[] =
        "https://usher.ttvnw.net/api/channel/hls/%s.m3u8?allow_source=true&allow_audio_only=true"
        "&playlist_include_framerate=true&supported_codecs=%s&platform=web&player=twitchweb&p=%u&sig=";
    LARGE_INTEGER ticks;
    QueryPerformanceCounter(&ticks); // p only has to defeat caches.
    char *url = malloc(sizeof format + 64 + 3 * (strlen(token) + strlen(signature)));
    if (!url) return service_error(error);
    char *end = url + sprintf(url, format, stream->login, hevc ? "h265%2Ch264" : "h264",
                              (unsigned)(ticks.QuadPart % 10000000));
    end = append_encoded(end, signature);
    append_encoded(end + sprintf(end, "&token="), token);

    size_t length;
    int status;
    char *body = (char *)tw_http(url, NULL, NULL, MAX_REPLY, &length, &status);
    if (!body) transport_error(error); // First, because free() may change the last error.
    free(url);
    if (!body) return false;

    if (status == 200) {
        if (valid_utf8(body, length)) parse_playlist(body, stream);
        if (!stream->count) service_error(error);
    } else if (status == 404) {
        *retryable = false;
        fail(error, "%s is offline.", stream->display_name);
    } else if (status == 403) {
        // Only error_code is safe to read here: the body also echoes the signed URL.
        cJSON *reply = parse_json(body, length);
        const char *code = text(get(cJSON_IsArray(reply) ? reply->child : reply, "error_code"));
        *retryable = code && !strncmp(code, "nauth", 5);
        if (*retryable) service_error(error);
        else if (code && strstr(code, "geo")) fail(error, "This stream isn’t available in your region.");
        else fail(error, "This stream is restricted, for example to subscribers, and can’t be watched anonymously.");
        cJSON_Delete(reply);
    } else {
        status_error(error, status);
    }
    free(body);
    return stream->count > 0;
}

static bool request_token(tw_stream *stream, const char *query, char error[256],
                          bool hevc, bool *retryable) {
    char request[1024];
    size_t length;
    int status;
    if (query == full_query) snprintf(request, sizeof request, full_query, stream->login);
    else snprintf(request, sizeof request, token_query, stream->login);
    unsigned char *body = tw_http("https://gql.twitch.tv/gql", request, CLIENT_ID, MAX_REPLY, &length, &status);
    if (!body) return transport_error(error);
    cJSON *reply = parse_json(body, length);
    free(body);

    const cJSON *data = get(reply, "data"), *user = get(data, "user");
    const cJSON *access = get(data, "streamPlaybackAccessToken"), *live = get(user, "stream");
    const char *token = text(get(access, "value")), *signature = text(get(access, "signature"));
    bool partial = get(reply, "errors") != NULL, ok = false;

    put(stream->display_name, sizeof stream->display_name, get(user, "displayName"), NULL);
    if (!stream->display_name[0]) strcpy(stream->display_name, stream->login);

    // With GraphQL errors a null can mean "failed" rather than "doesn't exist".
    if (status == 200 && !partial && (cJSON_IsNull(user) || (cJSON_IsNull(access) && !cJSON_IsObject(user)))) {
        *retryable = false;
        fail(error, "There’s no Twitch channel named “%s”.", stream->login);
    } else if (status == 200 && !partial && cJSON_IsNull(live)) {
        *retryable = false;
        fail(error, "%s is offline.", stream->display_name);
    } else if (!token || !signature) {
        if (partial && query == full_query) ok = request_token(stream, token_query, error, hevc, retryable);
        else status_error(error, status);
    } else {
        const cJSON *settings = get(user, "broadcastSettings"), *viewers = get(live, "viewersCount");
        const char *avatar = text(get(user, "profileImageURL"));
        put(stream->title, sizeof stream->title, get(live, "title"), get(settings, "title"));
        put(stream->game, sizeof stream->game, get(get(live, "game"), "displayName"),
            get(get(settings, "game"), "displayName"));
        if (cJSON_IsNumber(viewers) && viewers->valuedouble > 0)
            stream->viewers = viewers->valuedouble < UINT_MAX ? (unsigned)viewers->valuedouble : UINT_MAX;
        if (avatar && strlen(avatar) < sizeof stream->avatar_url) strcpy(stream->avatar_url, avatar);
        if (!put_id(stream->channel_id, get(user, "id"))) {
            cJSON *claims = parse_json(token, strlen(token));
            put_id(stream->channel_id, get(claims, "channel_id"));
            cJSON_Delete(claims);
        }
        ok = request_playlist(stream, token, signature, error, hevc, retryable);
    }
    cJSON_Delete(reply);
    return ok;
}

bool tw_resolve_playback(const char *input, tw_stream *out, char error[256],
                         bool hevc, bool *retryable) {
    *retryable = false;
    error[0] = 0;
    if (!tw_login(input, out->login))
        return fail(error, "Enter a Twitch channel name or a twitch.tv channel link.");
    *retryable = true;
    if (request_token(out, full_query, error, hevc, retryable)) {
        *retryable = false;
        return true;
    }
    tw_stream_free(out);
    memset(out, 0, sizeof *out);
    return false;
}

bool tw_resolve(const char *input, tw_stream *out, char error[256]) {
    bool retryable;
    return tw_resolve_playback(input, out, error, true, &retryable);
}
