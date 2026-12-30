// mpv output driver. FFmpeg and DXGI share the same video device. Hardware
// frames are texture-array slices and never pass through a CPU pixel buffer.
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include "display.h"
#include "software.h"
#include "player.h"

#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include "video/out/vo.h"
#include "video/hwdec.h"
#include "video/mp_image.h"

struct output {
    player_surface *surface;
    tw_display display;
    struct mp_hwdec_ctx hw;
    AVD3D11VADeviceContext *decoder;
    struct mp_image *gdi_frame;
    bool direct, ready, gdi, failed, playing, hidden;
};

static bool update_power(struct output *out)
{
    EXECUTION_STATE state = ES_CONTINUOUS;
    if (out->playing) {
        state |= ES_SYSTEM_REQUIRED;
        if (!out->hidden) state |= ES_DISPLAY_REQUIRED;
    }
    return SetThreadExecutionState(state) != 0;
}

static int start(struct vo *vo)
{
    struct output *out = vo->priv;
    if (vo->opts->WinID == -1 || !vo->opts->WinID) return -1;
    player_surface *s = out->surface = (void *)(intptr_t)vo->opts->WinID;
    int mode = atomic_load(&s->fallback);
    vo->hwdec_devs = hwdec_devices_create();
    if (mode == OUTPUT_AUTO && av_hwdevice_ctx_create(&out->hw.av_device_ref,
        AV_HWDEVICE_TYPE_D3D11VA, NULL, NULL, 0) >= 0) {
        AVHWDeviceContext *av = (void *)out->hw.av_device_ref->data;
        AVD3D11VADeviceContext *decoder = av->hwctx;
        if (decoder->video_device && ID3D11VideoDevice_GetVideoDecoderProfileCount(decoder->video_device) &&
            tw_display_init(&out->display, s->renderer, decoder->device)) {
            out->decoder = decoder;
            out->hw.driver_name = "d3d11va";
            out->hw.hw_imgfmt = IMGFMT_D3D11;
            hwdec_devices_add(vo->hwdec_devs, &out->hw);
        } else {
            av_buffer_unref(&out->hw.av_device_ref);
        }
    }
    if (!out->decoder)
        out->gdi = mode == OUTPUT_GDI || !tw_display_init(&out->display, s->renderer, NULL);
    atomic_store(&s->d3d, !out->gdi);
    return 0;
}

static int supports(struct vo *vo, int format)
{
    struct output *out = vo->priv;
    return (out->decoder && format == IMGFMT_D3D11) || format == IMGFMT_BGRA;
}

static void failed(struct output *out)
{
    if (out->failed) return;
    out->failed = true;
    player_surface *s = out->surface;
    // Give a reset device one fresh start before downgrading the decoder.
    if (!tw_display_lost(&out->display) || atomic_fetch_add(&s->device_resets, 1) != 0)
        atomic_store(&s->fallback, out->direct ? OUTPUT_UPLOAD : OUTPUT_GDI);
    if (s->on_failure) s->on_failure(s->renderer);
}

static int reconfigure(struct vo *vo, struct mp_image_params *params)
{
    struct output *out = vo->priv;
    out->direct = params->imgfmt == IMGFMT_D3D11;
    out->ready = false;
    mp_image_unrefp(&out->gdi_frame);
    if (out->gdi) return out->direct ? -1 : 0;
    if (!tw_display_setup(&out->display, params->w, params->h, out->direct,
                          params->repr.sys == PL_COLOR_SYSTEM_BT_601,
                          params->repr.levels == PL_COLOR_LEVELS_FULL)) {
        failed(out);
        return -1;
    }
    return 0;
}

static bool draw(struct vo *vo, struct vo_frame *frame)
{
    struct output *out = vo->priv;
    const struct mp_image *image = frame->current;
    out->ready = false;
    if (!image || out->failed) return false;
    // Keep mpv's clock and audio running, but skip conversion on the GPU,
    // uploads and presentation until the video is visible again.
    bool hidden = atomic_load_explicit(&out->surface->hidden, memory_order_relaxed);
    if (out->hidden != hidden) {
        out->hidden = hidden;
        update_power(out);
    }
    if (hidden) return false;
    if (out->direct) {
        AVD3D11VADeviceContext *av = out->decoder;
        av->lock(av->lock_ctx);
        bool ok = tw_display_video(&out->display, (ID3D11Texture2D *)image->planes[0],
                                   (UINT)(uintptr_t)image->planes[1]);
        av->unlock(av->lock_ctx);
        if (!ok) { failed(out); return false; }
    } else if (out->gdi) {
        mp_image_setrefp(&out->gdi_frame, frame->current);
    } else {
        if (image->stride[0] <= 0) { failed(out); return false; }
        tw_display_upload(&out->display, image->planes[0], image->stride[0]);
    }
    out->ready = true;
    return true;
}

static bool present_gdi(struct output *out)
{
    tw_software *target = out->surface->software;
    if (!target || !out->gdi_frame) return false;
    AcquireSRWLockExclusive(&target->lock);
    mp_image_unrefp(&target->last);
    target->last = out->gdi_frame;
    out->gdi_frame = NULL;
    ReleaseSRWLockExclusive(&target->lock);
    InvalidateRect(target->window, NULL, FALSE);
    return true;
}

void tw_software_paint(tw_software *target)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(target->window, &ps);
    AcquireSRWLockShared(&target->lock);
    struct mp_image *image = target->last ? mp_image_new_ref(target->last) : NULL;
    ReleaseSRWLockShared(&target->lock);
    if (!image) { EndPaint(target->window, &ps); return; }
    RECT rect;
    GetClientRect(target->window, &rect);
    SetStretchBltMode(dc, COLORONCOLOR);
    BITMAPINFO info = {.bmiHeader = {
        .biSize = sizeof(BITMAPINFOHEADER), .biPlanes = 1, .biBitCount = 32,
        .biWidth = abs(image->stride[0]) / 4, .biHeight = -image->h, .biCompression = BI_RGB,
    }};
    const unsigned char *data = image->planes[0];
    if (image->stride[0] < 0) {
        info.bmiHeader.biHeight = image->h;
        data += (image->h - 1) * (ptrdiff_t)image->stride[0];
    }
    StretchDIBits(dc, 0, 0, rect.right, rect.bottom, 0, 0, image->w, image->h,
                              data, &info, DIB_RGB_COLORS, SRCCOPY);
    mp_image_unrefp(&image);
    EndPaint(target->window, &ps);
}

static void present(struct vo *vo)
{
    struct output *out = vo->priv;
    if (!out->ready) return;
    out->ready = false;
    if (!(out->gdi ? present_gdi(out) : tw_display_present(&out->display))) {
        atomic_fetch_add_explicit(&out->surface->skipped, 1, memory_order_relaxed);
        if (!out->gdi) failed(out);
        return;
    }
    atomic_fetch_add_explicit(&out->surface->frames, 1, memory_order_relaxed);
    if (out->direct) atomic_fetch_add_explicit(&out->surface->direct_frames, 1, memory_order_relaxed);
}

static int control(struct vo *vo, uint32_t request, void *data)
{
    (void)data;
    struct output *out = vo->priv;
    if (request == VOCTRL_KILL_SCREENSAVER || request == VOCTRL_RESTORE_SCREENSAVER) {
        out->playing = request == VOCTRL_KILL_SCREENSAVER;
        return update_power(out) ? VO_TRUE : VO_FALSE;
    }
    if (request != VOCTRL_RESET) return VO_NOTIMPL;
    out->ready = false;
    mp_image_unrefp(&out->gdi_frame);
    return VO_TRUE;
}

static void finish(struct vo *vo)
{
    struct output *out = vo->priv;
    mp_image_unrefp(&out->gdi_frame);
    SetThreadExecutionState(ES_CONTINUOUS);
    tw_software *target = out->surface->software;
    if (out->gdi && target) {
        AcquireSRWLockExclusive(&target->lock);
        mp_image_unrefp(&target->last);
        ReleaseSRWLockExclusive(&target->lock);
    }
    tw_display_destroy(&out->display);
    hwdec_devices_remove(vo->hwdec_devs, &out->hw);
    hwdec_devices_destroy(vo->hwdec_devs);
    av_buffer_unref(&out->hw.av_device_ref);
}

const struct vo_driver video_out_twitch = {
    .name = "twitch",
    .description = "Embedded Direct3D 11 video",
    .preinit = start,
    .query_format = supports,
    .reconfig = reconfigure,
    .control = control,
    .draw_frame = draw,
    .flip_page = present,
    .uninit = finish,
    .priv_size = sizeof(struct output),
};
