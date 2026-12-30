#pragma once
#include "stream.h"
#include <windows.h>

// The update message is only a wakeup. Results stay in the mailbox until
// the UI thread takes ownership. Closing or superseding a request is immediate.
typedef struct tw_resolver tw_resolver;
typedef struct {
    tw_stream stream;
    char error[256];
    bool retryable;
} tw_result;

tw_resolver *resolver_create(HWND hwnd, UINT update);
bool resolver_start(tw_resolver *, const char *login, bool avatar);
void resolver_cancel(tw_resolver *);
tw_result *resolver_take(tw_resolver *);
unsigned char *resolver_take_avatar(tw_resolver *, size_t *length);
void resolver_close(tw_resolver *);
