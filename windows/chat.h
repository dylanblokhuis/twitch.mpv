// Read-only anonymous Twitch chat. Link with -lwinhttp.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <windows.h>

typedef enum { TW_CHAT_MESSAGE, TW_CHAT_STATE, TW_CHAT_ROOM, TW_CHAT_CLEAR } tw_chat_kind;

// UTF-8 byte offsets [start, end) of one Twitch emote in the text. id only has letters, digits, '_', '-'.
typedef struct { size_t start, end; char id[129]; } tw_span;

// Every string is valid UTF-8 and never NULL; absent fields are "".
typedef struct tw_chat_event {
    tw_chat_kind kind;
    char *text;        // MESSAGE: text without the /me wrapper. STATE: status. ROOM: numeric room ID.
    char *name;        // display name, falls back to login
    char *user_id;     // CLEAR: ban or timeout of this user
    char *message_id;  // CLEAR: this one message. Both empty: clear everything.
    char *color;       // "#RRGGBB" or ""
    char *badges;      // "moderator/1,subscriber/12"
    bool action, connected;
    int span_count;
    tw_span *spans;    // sorted, never overlapping
} tw_chat_event;

typedef struct tw_chat tw_chat;

// Connects in the background and reconnects by itself until closed. NULL only when out of memory.
// notify_message is posted once when events arrive, then not again until tw_chat_pop returned NULL,
// so always drain to NULL (or post it to yourself when stopping early).
tw_chat *tw_chat_join(const char *login, HWND hwnd, UINT notify_message);
// Never blocks. Nothing is posted after this returns, but one earlier notification may still be in
// the message queue. The pointer is dead afterwards. NULL is fine.
void tw_chat_close(tw_chat *chat);
// Next event, or NULL. Free it with tw_chat_free_event; it stays valid after tw_chat_close.
tw_chat_event *tw_chat_pop(tw_chat *chat);
void tw_chat_free_event(tw_chat_event *event);
