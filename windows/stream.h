#pragma once
#include <stdbool.h>

typedef struct {
    char label[96]; ///< "1080p60 (Source)", "480p", "Audio only"
    char *url;      ///< Signed and short-lived. Do not log or persist.
    int height, fps; ///< 0 if unknown or audio only
    bool source, audio_only;
} tw_variant;

/// Strings are UTF-8, and empty if unknown.
typedef struct {
    char login[26], channel_id[32];
    char display_name[256]; ///< Falls back to login
    char title[2048], game[256], avatar_url[2048];
    unsigned viewers; ///< 0 if unknown
    int count;
    tw_variant variants[32]; ///< Best first, audio last
} tw_stream;

/// Lowercased login from a bare login or a twitch.tv channel URL; false for anything else
/// (lookalike hosts, VODs, clips, directory pages, ...).
bool tw_login(const char *input, char out[26]);

/// Blocks on up to three HTTP requests; call it off the UI thread. Accepts anything tw_login does.
/// out must be zeroed. On success it has at least one variant and needs tw_stream_free; on failure
/// it is zeroed again and error is fit to show to the user, without URLs or tokens.
bool tw_resolve(const char *input, tw_stream *out, char error[256]);

/// Frees the variants, not stream itself. Safe to repeat, and on a zeroed stream.
void tw_stream_free(tw_stream *stream);

/// Only advertise HEVC when the adapter supports it. A definitive offline,
/// nonexistent or restricted result should stop automatic retries.
bool tw_resolve_playback(const char *input, tw_stream *out, char error[256],
                         bool hevc, bool *retryable);
