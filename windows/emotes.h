// 7TV (global + channel) and native Twitch emotes, plus Twitch chat badges (global + channel):
// catalogs, lazy image loading, cache.
// UI thread only. Loading happens on private worker threads.
#pragma once
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct tw_emotes tw_emotes;
typedef struct tw_emote tw_emote;

typedef struct {
    const unsigned char *bgra; // premultiplied, tightly packed, top-down; NULL while pending or failed
    int width, height;
    unsigned next_ms;          // until the next frame; 0 for a still image
    unsigned retry_ms;         // when to revisit a temporary still or failed download
} tw_frame;

// Workers post notify_message (wparam and lparam 0, coalesced) when tw_emotes_pump has work.
// channel_id is the numeric Twitch user id; NULL or invalid means global emotes and badges only.
tw_emotes *tw_emotes_open(const char *channel_id, HWND hwnd, UINT notify_message);
// Pick the smallest CDN representation that meets the pane's real pixel size.
tw_emotes *tw_emotes_scaled(const char *channel_id, HWND hwnd, UINT notify_message, int height);
// Never waits for the network. No message is posted after it returns, though one posted
// earlier can still be in the queue.
void tw_emotes_close(tw_emotes *);
bool tw_emotes_need_retry(const tw_emotes *);
// Drops the old channel's emotes, badges and queued loads. Passing the current channel again
// retries a catalog that failed to load.
void tw_emotes_room(tw_emotes *, const char *channel_id);
// Applies finished work. True means the catalog changed: lay everything out again and drop
// every tw_emote held. (Old handles stay readable until the following pump.)
bool tw_emotes_pump(tw_emotes *);

// Exact, case-sensitive 7TV name or alias. Channel emotes shadow global ones.
tw_emote *tw_emotes_lookup(tw_emotes *, const char *token);
// For ids from the IRC `emotes` tag. NULL for a malformed id.
tw_emote *tw_emotes_twitch(tw_emotes *, const char *id);
// For one `<set>/<version>` entry of the IRC `badges` tag. Channel badges (subscriber, bits)
// shadow global ones. NULL when malformed, unknown or not loaded yet.
tw_emote *tw_emotes_badge(tw_emotes *, const char *badge);
bool tw_emote_zero_width(const tw_emote *); // draw over the preceding emote without advancing
// What to show for a badge: Twitch's title, or its set when it has none. For a 7TV emote its
// name, for a Twitch emote its id (only the message has the name). Never NULL.
const char *tw_emote_title(const tw_emote *);
double tw_emote_aspect(const tw_emote *);   // width / height; 1 when unknown (all Twitch emotes)

// Queues a load if the image is missing, so call it only for visible emotes. Pixels stay
// valid until the next pump or close. All users of one time_ms clock animate in phase.
tw_frame tw_emote_frame(tw_emotes *, tw_emote *, uint64_t time_ms);
