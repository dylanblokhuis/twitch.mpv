#pragma once
#include <windows.h>
#include <stdbool.h>

// Parent receives this command when the user collapses the chat pane.
#define CMD_HIDE_CHAT 120
HWND transcript_create(HWND owner);
void transcript_join(HWND hwnd, const char *login, const char *room);
void transcript_active(HWND hwnd, bool visible);
void transcript_dpi(HWND hwnd, UINT dpi);
// Detach before destroying the window. Release its workers afterwards, so no
// new worker exits coincide with the window manager tearing down the last HWND.
struct transcript;
struct transcript *transcript_detach(HWND hwnd);
void transcript_release(struct transcript *);
