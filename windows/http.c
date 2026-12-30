#include "http.h"

#include <windows.h>
#include <winhttp.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef WINHTTP_OPTION_DECOMPRESSION
#define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
#define WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL 133
#endif

enum { STEP_MS = 15000, TOTAL_MS = 30000 };

static HINTERNET session;

static void set_option(HINTERNET handle, DWORD option, DWORD value) {
    WinHttpSetOption(handle, option, &value, sizeof value);
}

static bool response_timeout(HINTERNET request, ULONGLONG deadline) {
    ULONGLONG now = GetTickCount64();
    if (now >= deadline) {
        SetLastError(ERROR_WINHTTP_TIMEOUT);
        return false;
    }
    DWORD ms = (DWORD)(deadline - now);
    if (ms > STEP_MS) ms = STEP_MS;
    set_option(request, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, ms);
    set_option(request, WINHTTP_OPTION_RECEIVE_TIMEOUT, ms);
    return true;
}

static BOOL CALLBACK open_session(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    (void)once, (void)parameter, (void)context;
    session = WinHttpOpen(L"Mozilla/5.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    if (!session) session = WinHttpOpen(L"Mozilla/5.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (!session) return FALSE; // The next call tries again.
    WinHttpSetTimeouts(session, STEP_MS, STEP_MS, STEP_MS, STEP_MS);
    set_option(session, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, STEP_MS); // Separate, and 90 s by default.
    // Optional: without these it is plain HTTP/1.1.
    set_option(session, WINHTTP_OPTION_DECOMPRESSION, 3);         // gzip | deflate
    set_option(session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, 1);  // HTTP/2
    return TRUE;
}

static wchar_t *widen(const char *text) {
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    wchar_t *wide = count ? malloc(count * sizeof *wide) : NULL;
    if (wide) MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, count);
    return wide;
}

/// Reads the whole body, or returns NULL with the last error set.
static unsigned char *read_body(HINTERNET request, ULONGLONG deadline, size_t max, size_t *length) {
    size_t used = 0, capacity = 16384;
    unsigned char *body = malloc(capacity);
    DWORD error = ERROR_NOT_ENOUGH_MEMORY;
    while (body) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) { error = ERROR_WINHTTP_TIMEOUT; break; }
        ULONGLONG left = deadline - now;
        set_option(request, WINHTTP_OPTION_RECEIVE_TIMEOUT, left < STEP_MS ? (DWORD)left : STEP_MS);

        DWORD available = 0, got = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) { error = GetLastError(); break; }
        if (available > max - used) { error = ERROR_FILE_TOO_LARGE; break; }
        if (available >= capacity - used) {
            do capacity *= 2; while (available >= capacity - used);
            unsigned char *grown = realloc(body, capacity);
            if (!grown) break;
            body = grown;
        }
        if (available && !WinHttpReadData(request, body + used, available, &got)) {
            error = GetLastError();
            break;
        }
        used += got;
        if (!got) {
            body[used] = 0;
            *length = used;
            return body;
        }
    }
    free(body);
    SetLastError(error);
    return NULL;
}

/// Splits an https URL; *path keeps the query but not the fragment. Modifies url.
static bool split_url(wchar_t *url, wchar_t host[256], INTERNET_PORT *port, const wchar_t **path) {
    wchar_t *fragment = wcschr(url, '#');
    if (fragment) *fragment = 0;
    // User info is refused, not ignored, because it only ever disguises the host.
    size_t authority = wcslen(url) < 8 ? 0 : wcscspn(url + 8, L"/?");
    if (!authority || wmemchr(url + 8, '@', authority)) return false;

    URL_COMPONENTS parts = {
        .dwStructSize = sizeof parts, .lpszHostName = host, .dwHostNameLength = 256,
        .dwUrlPathLength = (DWORD)-1, .dwExtraInfoLength = (DWORD)-1,
    };
    if (!WinHttpCrackUrl(url, 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS || !host[0])
        return false;
    *port = parts.nPort;
    *path = url + 8 + authority; // Empty, or starting with '/' or '?'.
    return true;
}

unsigned char *tw_http(const char *url, const char *post_json, const char *headers,
                       size_t max_bytes, size_t *length, int *status) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    ULONGLONG deadline = GetTickCount64() + TOTAL_MS;
    HINTERNET connection = NULL, request = NULL;
    unsigned char *body = NULL;
    wchar_t *wide = NULL, *target = NULL, *extra = NULL, host[256] = L"";
    const wchar_t *path;
    INTERNET_PORT port;
    size_t received = 0;
    DWORD code = 0, error = ERROR_WINHTTP_INVALID_URL;

    if (length) *length = 0;
    if (status) *status = 0;

    // Escaping is off below, so nothing may slip through that could break the request line.
    for (const char *c = url; *c; c++)
        if (*c <= ' ' || *c >= 0x7f) goto done;
    wide = widen(url);
    if (!wide || !split_url(wide, host, &port, &path)) goto done;

    error = ERROR_NOT_ENOUGH_MEMORY;
    size_t size = wcslen(path) + 2;
    if (!(target = malloc(size * sizeof *target))) goto done;
    target[0] = 0;
    if (*path != '/') wcscpy(target, L"/");
    wcscat(target, path);
    if (headers && !(extra = widen(headers))) goto done;

    size_t post_length = post_json ? strlen(post_json) : 0;
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!InitOnceExecuteOnce(&once, open_session, NULL, NULL)
        || !(connection = WinHttpConnect(session, host, port, 0))
        || !(request = WinHttpOpenRequest(connection, post_json ? L"POST" : L"GET", target, NULL,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                          WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE))
        || !WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled))
        goto failed;
    set_option(request, WINHTTP_OPTION_REDIRECT_POLICY, WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP);
    set_option(request, WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS, 5);

    const DWORD add = WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE;
    if ((post_json && !WinHttpAddRequestHeaders(request, L"Content-Type: application/json", (DWORD)-1, add))
        || (extra && *extra && !WinHttpAddRequestHeaders(request, extra, (DWORD)-1, add))
        || !WinHttpSendRequest(request, NULL, 0, (void *)post_json, (DWORD)post_length, (DWORD)post_length, 0)
        || !response_timeout(request, deadline)
        || !WinHttpReceiveResponse(request, NULL)
        || !WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL,
                                &code, &(DWORD){sizeof code}, NULL)
        || !(body = read_body(request, deadline, max_bytes, &received)))
        goto failed;

    if (length) *length = received;
    if (status) *status = (int)code;
    error = ERROR_SUCCESS;
    goto done;

failed:
    error = GetLastError();
    if (error == WSAETIMEDOUT) error = ERROR_WINHTTP_TIMEOUT; // Wine passes the socket error through.
done:
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    free(extra);
    free(target);
    free(wide);
    SetLastError(error);
    return body;
}
