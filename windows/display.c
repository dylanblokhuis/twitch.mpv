// Display uses a single D3D11 device and a two-buffer flip swap chain. No
// shader compiler, staging readback or per-frame trips through the UI thread.
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include "display.h"

#define DROP(object) do { if (object) IUnknown_Release((IUnknown *)(object)); (object) = NULL; } while (0)

static void drop_inputs(tw_display *d)
{
    for (size_t i = 0; i < ARRAYSIZE(d->inputs); ++i) DROP(d->inputs[i]);
    d->input_texture = NULL;
}

static void drop_views(tw_display *d)
{
    drop_inputs(d);
    DROP(d->target);
    DROP(d->processor);
    DROP(d->formats);
    DROP(d->back);
}

void tw_display_destroy(tw_display *d)
{
    drop_views(d);
    DROP(d->video_context);
    DROP(d->video_device);
    DROP(d->chain);
    if (d->context) {
        ID3D11DeviceContext_ClearState(d->context);
        ID3D11DeviceContext_Flush(d->context);
    }
    DROP(d->context);
    DROP(d->device);
}

bool tw_display_init(tw_display *d, HWND window, ID3D11Device *decoder)
{
    *d = (tw_display){.window = window};
    if (decoder) {
        ID3D11Device_AddRef(decoder);
        d->device = decoder;
        ID3D11Device_GetImmediateContext(decoder, &d->context);
        if (FAILED(ID3D11Device_QueryInterface(decoder, &IID_ID3D11VideoDevice,
                                               (void **)&d->video_device)) ||
            FAILED(ID3D11DeviceContext_QueryInterface(d->context, &IID_ID3D11VideoContext,
                                                      (void **)&d->video_context))) {
            tw_display_destroy(d);
            return false;
        }
        return true;
    }
    return SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &d->device, NULL, &d->context));
}

static bool swap_chain(tw_display *d)
{
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory *factory = NULL;
    DXGI_SWAP_CHAIN_DESC desc = {
        .BufferDesc = {.Width = d->width, .Height = d->height, .Format = DXGI_FORMAT_B8G8R8A8_UNORM},
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 2, .OutputWindow = d->window, .Windowed = TRUE,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
    };
    if (FAILED(ID3D11Device_QueryInterface(d->device, &IID_IDXGIDevice, (void **)&dxgi)) ||
        FAILED(IDXGIDevice_GetAdapter(dxgi, &adapter)) ||
        FAILED(IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory, (void **)&factory)))
        goto done;
    if (FAILED(IDXGIFactory_CreateSwapChain(factory, (IUnknown *)d->device, &desc, &d->chain))) {
        // Compatibility with older display drivers and virtual desktops.
        desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        IDXGIFactory_CreateSwapChain(factory, (IUnknown *)d->device, &desc, &d->chain);
    }
    if (d->chain)
        IDXGIFactory_MakeWindowAssociation(factory, d->window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
done:
    DROP(factory);
    DROP(adapter);
    DROP(dxgi);
    return d->chain != NULL;
}

bool tw_display_setup(tw_display *d, UINT width, UINT height, bool hardware,
                      bool bt601, bool full_range)
{
    drop_views(d);
    bool resized = d->width != width || d->height != height;
    d->width = width;
    d->height = height;
    d->frame_no = 0;
    if (!d->device || !width || !height) return false;
    if (!d->chain) {
        if (!swap_chain(d)) return false;
    } else if (resized && FAILED(IDXGISwapChain_ResizeBuffers(d->chain, 0, width, height, DXGI_FORMAT_UNKNOWN, 0))) {
        return false;
    }
    if (FAILED(IDXGISwapChain_GetBuffer(d->chain, 0, &IID_ID3D11Texture2D, (void **)&d->back)))
        return false;
    if (!hardware) return true;
    if (!d->video_device) return false;

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc = {
        .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE,
        .InputWidth = width, .InputHeight = height, .InputFrameRate = {60, 1},
        .OutputWidth = width, .OutputHeight = height, .OutputFrameRate = {60, 1},
        .Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL,
    };
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC target = {.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
    if (FAILED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(d->video_device, &desc, &d->formats)) ||
        FAILED(ID3D11VideoDevice_CreateVideoProcessor(d->video_device, d->formats, 0, &d->processor)) ||
        FAILED(ID3D11VideoDevice_CreateVideoProcessorOutputView(d->video_device,
            (ID3D11Resource *)d->back, d->formats, &target, &d->target))) return false;

    ID3D11VideoContext *vc = d->video_context;
    ID3D11VideoProcessor *vp = d->processor;
    // The D3D11VA decode surface may be padded to a macroblock boundary.
    RECT visible = {0, 0, (LONG)width, (LONG)height};
    ID3D11VideoContext_VideoProcessorSetStreamSourceRect(vc, vp, 0, TRUE, &visible);
    ID3D11VideoContext_VideoProcessorSetStreamDestRect(vc, vp, 0, TRUE, &visible);
    ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(vc, vp, 0, FALSE);
    ID3D11VideoContext_VideoProcessorSetStreamFrameFormat(vc, vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE input = {
        .YCbCr_Matrix = !bt601,
        .Nominal_Range = full_range ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                                    : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235,
    };
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE output = {.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255};
    ID3D11VideoContext_VideoProcessorSetStreamColorSpace(vc, vp, 0, &input);
    ID3D11VideoContext_VideoProcessorSetOutputColorSpace(vc, vp, &output);
    return true;
}

bool tw_display_video(tw_display *d, ID3D11Texture2D *texture, UINT slice)
{
    if (!d->processor || !texture) return false;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc = {
        .ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D,
        .Texture2D.ArraySlice = slice,
    };
    if (texture != d->input_texture) drop_inputs(d);
    bool cache = slice < ARRAYSIZE(d->inputs);
    ID3D11VideoProcessorInputView *input = cache ? d->inputs[slice] : NULL;
    if (!input) {
        if (FAILED(ID3D11VideoDevice_CreateVideoProcessorInputView(d->video_device,
            (ID3D11Resource *)texture, d->formats, &desc, &input))) return false;
        if (cache) {
            d->input_texture = texture;
            d->inputs[slice] = input;
        }
    }
    D3D11_VIDEO_PROCESSOR_STREAM stream = {
        .Enable = TRUE, .pInputSurface = input, .InputFrameOrField = d->frame_no,
    };
    HRESULT hr = ID3D11VideoContext_VideoProcessorBlt(d->video_context, d->processor,
        d->target, d->frame_no++, 1, &stream);
    if (!cache) ID3D11VideoProcessorInputView_Release(input);
    return SUCCEEDED(hr);
}

void tw_display_upload(tw_display *d, const uint8_t *bgra, UINT stride)
{
    ID3D11DeviceContext_UpdateSubresource(d->context, (ID3D11Resource *)d->back, 0,
                                         NULL, bgra, stride, 0);
}

bool tw_display_present(tw_display *d)
{
    // mpv timed the flip against audio. DXGI presents on the next refresh.
    return SUCCEEDED(IDXGISwapChain_Present(d->chain, 1, 0));
}

bool tw_display_lost(const tw_display *d)
{
    return d->device && FAILED(ID3D11Device_GetDeviceRemovedReason(d->device));
}

static BOOL CALLBACK check_hevc(INIT_ONCE *once, void *data, void **context)
{
    (void)once;
    (void)context;
    ID3D11Device *device = NULL;
    ID3D11VideoDevice *video = NULL;
    BOOL supported = FALSE;
    if (SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &device, NULL, NULL)) &&
        SUCCEEDED(ID3D11Device_QueryInterface(device, &IID_ID3D11VideoDevice, (void **)&video))) {
        ID3D11VideoDevice_CheckVideoDecoderFormat(video, &D3D11_DECODER_PROFILE_HEVC_VLD_MAIN,
                                                 DXGI_FORMAT_NV12, &supported);
    }
    DROP(video);
    DROP(device);
    *(bool *)data = supported != FALSE;
    return TRUE;
}

bool tw_display_has_hevc(void)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static bool supported;
    InitOnceExecuteOnce(&once, check_hevc, &supported, NULL);
    return supported;
}
