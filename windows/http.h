#pragma once
#include <stddef.h>

/// Blocking HTTPS request; call it off the UI thread, from any number of threads at once.
/// Connections are pooled across calls. GET if post_json is NULL. headers is optional,
/// CRLF-separated and trusted. All strings are UTF-8, and url must be ASCII (percent-encoded).
///
/// Returns the body of any HTTP response, including non-2xx, NUL-terminated for convenience but
/// possibly binary; free() it. On failure (transport, TLS, timeout, bad URL, or a body over
/// max_bytes) returns NULL with *status 0 and *length 0, and GetLastError() tells why.
unsigned char *tw_http(const char *url, const char *post_json, const char *headers,
                       size_t max_bytes, size_t *length, int *status);
