// mpv output driver for the embedded macOS player. All callbacks run on mpv's
// VO thread. mpv owns the clock, A/V sync and frame dropping. AVFoundation
// receives the decoder's original IOSurface at the scheduled flip, with no
// trip through an AppKit drawing callback or CPU-side frame conversion.
#import <AVFoundation/AVFoundation.h>
#import "player.h"

#include "video/out/vo.h"
#include "video/hwdec.h"
#include "video/mp_image.h"

struct output {
    player_surface *surface;
    struct mp_hwdec_ctx hw;
    CMVideoFormatDescriptionRef format;
    CMSampleBufferRef pending;
    CVPixelBufferPoolRef pool;
};

static int start(struct vo *vo)
{
    struct output *out = vo->priv;
    if (vo->opts->WinID == -1 || !vo->opts->WinID) return -1;
    out->surface = (void *)(intptr_t)vo->opts->WinID;
    vo->hwdec_devs = hwdec_devices_create();
    out->hw.driver_name = "videotoolbox";
    out->hw.hw_imgfmt = IMGFMT_VIDEOTOOLBOX;
    if (av_hwdevice_ctx_create(&out->hw.av_device_ref, AV_HWDEVICE_TYPE_VIDEOTOOLBOX,
                               NULL, NULL, 0) >= 0)
        hwdec_devices_add(vo->hwdec_devs, &out->hw);
    return 0;
}

static int supports(struct vo *vo, int format)
{
    return format == IMGFMT_VIDEOTOOLBOX || format == IMGFMT_NV12;
}

static void clear_pending(struct output *out)
{
    if (out->pending) CFRelease(out->pending);
    out->pending = NULL;
}

static void reset_format(struct output *out)
{
    clear_pending(out);
    if (out->format) CFRelease(out->format);
    out->format = NULL;
    if (out->pool) CVPixelBufferPoolRelease(out->pool);
    out->pool = NULL;
}

static int reconfigure(struct vo *vo, struct mp_image_params *params)
{
    @autoreleasepool {
        struct output *out = vo->priv;
        reset_format(out);
        if (params->imgfmt == IMGFMT_NV12) {
            NSDictionary *attrs = @{
                (id)kCVPixelBufferPixelFormatTypeKey: @(params->repr.levels == PL_COLOR_LEVELS_FULL ?
                    kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                (id)kCVPixelBufferWidthKey: @(params->w),
                (id)kCVPixelBufferHeightKey: @(params->h),
                (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
            };
            if (CVPixelBufferPoolCreate(NULL, NULL, (__bridge CFDictionaryRef)attrs, &out->pool))
                return -1;
        }
        return 0;
    }
}

// Only used when hardware decoding is unavailable. mpv supplies NV12 via
// its normal format negotiation. Respect both source and destination strides.
static CVPixelBufferRef software_image(struct output *out, const struct mp_image *image)
{
    CVPixelBufferRef buffer = NULL;
    if (!out->pool || CVPixelBufferPoolCreatePixelBuffer(NULL, out->pool, &buffer)) return NULL;
    if (CVPixelBufferLockBaseAddress(buffer, 0)) {
        CVPixelBufferRelease(buffer);
        return NULL;
    }
    for (int plane = 0; plane < 2; ++plane) {
        uint8_t *to = CVPixelBufferGetBaseAddressOfPlane(buffer, plane);
        size_t stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, plane);
        size_t bytes = plane ? (image->w + 1) & ~1 : image->w;
        int rows = plane ? (image->h + 1) / 2 : image->h;
        for (int y = 0; y < rows; ++y)
            memcpy(to + stride * y, image->planes[plane] + image->stride[plane] * y, bytes);
    }
    CVPixelBufferUnlockBaseAddress(buffer, 0);
    bool sd = image->params.repr.sys == PL_COLOR_SYSTEM_BT_601;
    CVBufferSetAttachment(buffer, kCVImageBufferYCbCrMatrixKey,
        sd ? kCVImageBufferYCbCrMatrix_ITU_R_601_4 : kCVImageBufferYCbCrMatrix_ITU_R_709_2,
        kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(buffer, kCVImageBufferColorPrimariesKey,
        sd ? kCVImageBufferColorPrimaries_SMPTE_C : kCVImageBufferColorPrimaries_ITU_R_709_2,
        kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(buffer, kCVImageBufferTransferFunctionKey,
        kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    return buffer;
}

static bool draw(struct vo *vo, struct vo_frame *frame)
{
    struct output *out = vo->priv;
    clear_pending(out);
    struct mp_image *image = frame->current;
    if (!image || frame->repeat || frame->redraw) return true;
    bool direct = image->imgfmt == IMGFMT_VIDEOTOOLBOX;
    CVPixelBufferRef pixels = direct ? (CVPixelBufferRef)image->planes[3] : software_image(out, image);
    if (!pixels) return false;

    if (!out->format || !CMVideoFormatDescriptionMatchesImageBuffer(out->format, pixels)) {
        if (out->format) CFRelease(out->format);
        out->format = NULL;
        CMVideoFormatDescriptionCreateForImageBuffer(NULL, pixels, &out->format);
    }
    CMSampleTimingInfo timing = {kCMTimeInvalid, kCMTimeZero, kCMTimeInvalid};
    if (out->format)
        CMSampleBufferCreateReadyWithImageBuffer(NULL, pixels, out->format, &timing, &out->pending);
    if (!direct) CVPixelBufferRelease(pixels);
    if (!out->pending) return false;

    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(out->pending, true);
    CFDictionarySetValue((CFMutableDictionaryRef)CFArrayGetValueAtIndex(attachments, 0),
                         kCMSampleAttachmentKey_DisplayImmediately, kCFBooleanTrue);
    return true;
}

static void present(struct vo *vo)
{
    @autoreleasepool {
        struct output *out = vo->priv;
        if (!out->pending) return;
        player_surface *surface = out->surface;
        AVSampleBufferVideoRenderer *renderer = (__bridge id)surface->renderer;
        if (renderer.status == AVQueuedSampleBufferRenderingStatusFailed ||
            renderer.requiresFlushToResumeDecoding)
            [renderer flush];
        if (renderer.readyForMoreMediaData) {
            [renderer enqueueSampleBuffer:out->pending];
            atomic_fetch_add_explicit(&surface->frames, 1, memory_order_relaxed);
            if (!out->pool) atomic_fetch_add_explicit(&surface->direct_frames, 1, memory_order_relaxed);
        } else {
            atomic_fetch_add_explicit(&surface->skipped, 1, memory_order_relaxed);
        }
        clear_pending(out);
    }
}

static int control(struct vo *vo, uint32_t request, void *data)
{
    if (request != VOCTRL_RESET) return VO_NOTIMPL;
    clear_pending(vo->priv);
    return VO_TRUE;
}

static void finish(struct vo *vo)
{
    struct output *out = vo->priv;
    reset_format(out);
    hwdec_devices_remove(vo->hwdec_devs, &out->hw);
    hwdec_devices_destroy(vo->hwdec_devs);
    av_buffer_unref(&out->hw.av_device_ref);
}

const struct vo_driver video_out_twitch = {
    .name = "twitch",
    .description = "macOS embedded video display",
    .caps = VO_CAP_NORETAIN,
    .preinit = start,
    .query_format = supports,
    .reconfig = reconfigure,
    .control = control,
    .draw_frame = draw,
    .flip_page = present,
    .uninit = finish,
    .priv_size = sizeof(struct output),
};
