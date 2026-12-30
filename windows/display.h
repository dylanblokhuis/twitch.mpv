#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <windows.h>
#include <d3d11.h>

// Owned solely by mpv's VO thread. A frame's original dimensions stay fixed
// in the swap chain while DXGI scales to the aspect-fitted child window.
typedef struct tw_display {
    HWND window;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    IDXGISwapChain *chain;
    ID3D11Texture2D *back;
    ID3D11VideoDevice *video_device;
    ID3D11VideoContext *video_context;
    ID3D11VideoProcessorEnumerator *formats;
    ID3D11VideoProcessor *processor;
    ID3D11VideoProcessorOutputView *target;
    // FFmpeg normally keeps the decode pool in a single texture array.
    // A cached view holds its texture alive until reconfiguration.
    ID3D11Texture2D *input_texture;
    ID3D11VideoProcessorInputView *inputs[64];
    UINT frame_no, width, height;
} tw_display;

bool tw_display_init(tw_display *d, HWND window, ID3D11Device *decoder);
bool tw_display_setup(tw_display *d, UINT width, UINT height, bool hardware,
                      bool bt601, bool full_range);
bool tw_display_video(tw_display *d, ID3D11Texture2D *texture, UINT slice);
void tw_display_upload(tw_display *d, const uint8_t *bgra, UINT stride);
bool tw_display_present(tw_display *d);
void tw_display_destroy(tw_display *d);
bool tw_display_lost(const tw_display *d);
bool tw_display_has_hevc(void);
