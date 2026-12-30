#pragma once
#include <windows.h>

// GDI is used only when Direct3D is unavailable. It has a separate HWND
// because a window with a DXGI flip chain cannot reliably return to GDI.
typedef struct tw_software {
    HWND window;
    SRWLOCK lock;
    struct mp_image *last;
} tw_software;

void tw_software_paint(tw_software *target);
