#ifndef COBJMACROS
#define COBJMACROS
#endif
#include "emote_decode.h"
#include <windows.h>
#include <wincodec.h>
#include <stdlib.h>
#include <string.h>
#include <webp/decode.h>
#include <webp/demux.h>

enum {
    MAX_DIMENSION = 2048,
    MAX_CANVAS_PIXELS = 2 << 20,
    MAX_WORK_PIXELS = 128 << 20, // canvas pixels * source frames
    MAX_IMAGE_BYTES = 8 << 20,   // retained by one image
    MAX_FRAMES = 4096,
};

static bool canvas_allowed(size_t w, size_t h) {
    return w && h && w <= MAX_DIMENSION && h <= MAX_DIMENSION && w * h <= MAX_CANVAS_PIXELS;
}

size_t tw_image_bytes(const tw_image *image) {
    return (size_t)image->width * image->height * 4 * image->count;
}

void tw_image_free(tw_image *image) {
    free(image->pixels);
    free(image->ends);
    *image = (tw_image){0};
}

// Area average in integer coordinates. The source rectangle of a destination
// pixel has width sw and height sh in units of 1/dw and 1/dh respectively.
// Filtering premultiplied channels avoids fringes around transparent edges.
void tw_image_fit(tw_image *image, int target_height) {
    int sw = image->width, sh = image->height;
    if (!image->pixels || !image->count || target_height < 1 || sh <= target_height) return;
    int dh = target_height, dw = (sw * dh + sh/2) / sh;
    if (dw < 1) dw = 1;
    size_t dst_size = (size_t)dw * dh * 4;
    unsigned char *pixels = malloc(dst_size * image->count);
    if (!pixels) return; // still display at the original resolution
    unsigned area = (unsigned)sw * sh;
    for (int n=0; n<image->count; ++n) {
        const unsigned char *input = image->pixels + (size_t)n*area*4;
        unsigned char *output = pixels + n*dst_size;
        for (int y=0; y<dh; ++y) {
            int y0 = y*sh, y1 = y0+sh;
            for (int x=0; x<dw; ++x) {
                int x0 = x*sw, x1 = x0+sw;
                unsigned sum[4] = {0};
                for (int iy=y0/dh; iy*dh<y1; ++iy) {
                    int ya=iy*dh, yb=ya+dh;
                    int dy=(yb<y1 ? yb:y1) - (ya>y0 ? ya:y0);
                    for (int ix=x0/dw; ix*dw<x1; ++ix) {
                        int xa=ix*dw, xb=xa+dw;
                        unsigned weight = (unsigned)(dy * ((xb<x1 ? xb:x1) - (xa>x0 ? xa:x0)));
                        const unsigned char *p=input+(iy*sw+ix)*4;
                        for (int k=0;k<4;++k) sum[k]+=weight*p[k];
                    }
                }
                // canvas_allowed bounds area to 2^21, even for one output pixel.
                for (int k=0;k<4;++k) *output++ = (unsigned char)((sum[k]+area/2)/area);
            }
        }
    }
    free(image->pixels);
    image->width = dw;
    image->height = dh;
    image->pixels = pixels;
}

// Collects frames, thinning them evenly when a long animation would exceed the
// per-image budget. Total duration is preserved.
typedef struct {
    tw_image image;
    size_t source, stride, seen;
    uint32_t end;
} sink;

static bool sink_open(sink *s, size_t w, size_t h, size_t count) {
    // Animations too expensive to walk are shown as their first frame.
    if (count > MAX_FRAMES || count > MAX_WORK_PIXELS / (w * h)) count = 1;
    size_t size = w * h * 4, fit = MAX_IMAGE_BYTES / size;
    size_t stride = (count + fit - 1) / fit, kept = (count + stride - 1) / stride;
    *s = (sink){.image = {.width = (int)w, .height = (int)h}, .source = count, .stride = stride};
    s->image.pixels = malloc(kept * size);
    s->image.ends = malloc(kept * sizeof *s->image.ends);
    if (s->image.pixels && s->image.ends) return true;
    tw_image_free(&s->image);
    return false;
}

static void sink_add(sink *s, const unsigned char *pixels, unsigned ms) {
    // Like browsers and Chatterino: delays up to 10 ms mean "unspecified".
    s->end += ms <= 10 ? 100 : ms < 20 ? 20 : ms > 60000 ? 60000 : ms;
    if (s->seen++ % s->stride == 0) {
        size_t size = (size_t)s->image.width * s->image.height * 4;
        memcpy(s->image.pixels + s->image.count++ * size, pixels, size);
    }
    s->image.ends[s->image.count - 1] = s->end;
}

// A damaged tail still leaves a usable shorter animation.
static bool sink_finish(sink *s, tw_image *out) {
    if (!s->image.count) {
        tw_image_free(&s->image);
        return false;
    }
    void *smaller = realloc(s->image.pixels, tw_image_bytes(&s->image));
    if (smaller) s->image.pixels = smaller;
    *out = s->image;
    return true;
}

static bool decode_webp(const unsigned char *data, size_t length, tw_image *out) {
    WebPBitstreamFeatures features;
    if (WebPGetFeatures(data, length, &features) != VP8_STATUS_OK ||
        !canvas_allowed((size_t)features.width, (size_t)features.height)) return false;
    WebPAnimDecoderOptions options;
    if (!WebPAnimDecoderOptionsInit(&options)) return false;
    options.color_mode = MODE_bgrA;
    WebPData input = {data, length};
    WebPAnimDecoder *decoder = WebPAnimDecoderNew(&input, &options);
    if (!decoder) return false;
    WebPAnimInfo info;
    sink s;
    bool ok = false;
    if (WebPAnimDecoderGetInfo(decoder, &info) && info.frame_count &&
        canvas_allowed(info.canvas_width, info.canvas_height) &&
        sink_open(&s, info.canvas_width, info.canvas_height, info.frame_count)) {
        int previous = 0, timestamp;
        uint8_t *pixels;
        while (s.seen < s.source && WebPAnimDecoderGetNext(decoder, &pixels, &timestamp)) {
            sink_add(&s, pixels, timestamp > previous ? (unsigned)(timestamp - previous) : 0);
            previous = timestamp;
        }
        ok = sink_finish(&s, out);
    }
    WebPAnimDecoderDelete(decoder);
    return ok;
}

static unsigned metadata(IWICMetadataQueryReader *reader, const wchar_t *name) {
    PROPVARIANT value;
    PropVariantInit(&value);
    unsigned result = 0;
    if (reader && SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(reader, name, &value))) {
        if (value.vt == VT_UI1) result = value.bVal;
        else if (value.vt == VT_UI2) result = value.uiVal;
        else if (value.vt == VT_UI4) result = value.ulVal;
        PropVariantClear(&value);
    }
    return result;
}

// *pixels is malloc'd premultiplied BGRA.
static bool read_frame(IWICImagingFactory *factory, IWICBitmapFrameDecode *frame,
                       unsigned char **pixels, UINT *w, UINT *h) {
    *pixels = NULL;
    IWICFormatConverter *converter = NULL;
    if (FAILED(IWICBitmapFrameDecode_GetSize(frame, w, h)) || !canvas_allowed(*w, *h) ||
        FAILED(IWICImagingFactory_CreateFormatConverter(factory, &converter))) return false;
    UINT size = *w * *h * 4;
    bool ok = SUCCEEDED(IWICFormatConverter_Initialize(converter, (IWICBitmapSource *)frame,
                  &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, NULL, 0,
                  WICBitmapPaletteTypeCustom)) &&
              (*pixels = malloc(size)) &&
              SUCCEEDED(IWICFormatConverter_CopyPixels(converter, NULL, *w * 4, size, *pixels));
    IWICFormatConverter_Release(converter);
    if (!ok) {
        free(*pixels);
        *pixels = NULL;
    }
    return ok;
}

// WIC returns raw GIF frames; placement, transparency and disposal are up to us.
static bool decode_gif(IWICImagingFactory *factory, IWICBitmapDecoder *decoder, tw_image *out) {
    IWICMetadataQueryReader *global = NULL;
    IWICBitmapDecoder_GetMetadataQueryReader(decoder, &global);
    UINT count = 0, canvas_w = metadata(global, L"/logscrdesc/Width"), canvas_h = metadata(global, L"/logscrdesc/Height");
    if (global) IWICMetadataQueryReader_Release(global);
    sink s;
    if (FAILED(IWICBitmapDecoder_GetFrameCount(decoder, &count)) || !count ||
        !canvas_allowed(canvas_w, canvas_h) || !sink_open(&s, canvas_w, canvas_h, count)) return false;
    size_t size = (size_t)canvas_w * canvas_h * 4;
    unsigned char *canvas = calloc(1, size), *saved = NULL;
    bool ok = canvas != NULL;
    for (UINT i = 0; ok && i < s.source; i++) {
        IWICBitmapFrameDecode *frame = NULL;
        if (FAILED(IWICBitmapDecoder_GetFrame(decoder, i, &frame))) break;
        IWICMetadataQueryReader *local = NULL;
        IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &local);
        unsigned left = metadata(local, L"/imgdesc/Left"), top = metadata(local, L"/imgdesc/Top");
        unsigned delay = metadata(local, L"/grctlext/Delay"), disposal = metadata(local, L"/grctlext/Disposal");
        if (local) IWICMetadataQueryReader_Release(local);
        unsigned char *pixels;
        UINT w, h;
        ok = read_frame(factory, frame, &pixels, &w, &h);
        IWICBitmapFrameDecode_Release(frame);
        if (ok && disposal == 3) {
            if (!saved) saved = malloc(size);
            if (saved) memcpy(saved, canvas, size);
            else ok = false;
        }
        if (ok) {
            UINT visible_w = left < canvas_w ? (w < canvas_w - left ? w : canvas_w - left) : 0;
            UINT visible_h = left < canvas_w && top < canvas_h ? (h < canvas_h - top ? h : canvas_h - top) : 0;
            for (UINT y = 0; y < visible_h; y++) {
                unsigned char *to = canvas + ((size_t)(top + y) * canvas_w + left) * 4;
                const unsigned char *from = pixels + (size_t)y * w * 4;
                for (UINT x = 0; x < visible_w; x++)
                    if (from[x * 4 + 3]) memcpy(to + x * 4, from + x * 4, 4);
            }
            sink_add(&s, canvas, delay * 10);
            if (disposal == 3) memcpy(canvas, saved, size);
            else if (disposal == 2)
                for (UINT y = 0; y < visible_h; y++)
                    memset(canvas + ((size_t)(top + y) * canvas_w + left) * 4, 0, (size_t)visible_w * 4);
        }
        free(pixels);
    }
    free(canvas);
    free(saved);
    return sink_finish(&s, out);
}

static bool decode_png(IWICImagingFactory *factory, IWICBitmapDecoder *decoder, tw_image *out) {
    IWICBitmapFrameDecode *frame = NULL;
    if (FAILED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame))) return false;
    unsigned char *pixels;
    UINT w, h;
    bool ok = read_frame(factory, frame, &pixels, &w, &h);
    IWICBitmapFrameDecode_Release(frame);
    uint32_t *ends = ok ? malloc(sizeof *ends) : NULL;
    if (!ends) {
        free(pixels);
        return false;
    }
    *ends = 100;
    *out = (tw_image){pixels, ends, (int)w, (int)h, 1};
    return true;
}

static bool decode_wic(const unsigned char *data, size_t length, bool gif, tw_image *out) {
    IWICImagingFactory *factory = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    bool ok = SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                         &IID_IWICImagingFactory, (void **)&factory)) &&
              SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream)) &&
              SUCCEEDED(IWICStream_InitializeFromMemory(stream, (BYTE *)data, (DWORD)length)) &&
              SUCCEEDED(IWICImagingFactory_CreateDecoder(factory,
                  gif ? &GUID_ContainerFormatGif : &GUID_ContainerFormatPng, NULL, &decoder)) &&
              SUCCEEDED(IWICBitmapDecoder_Initialize(decoder, (IStream *)stream, WICDecodeMetadataCacheOnDemand)) &&
              (gif ? decode_gif : decode_png)(factory, decoder, out);
    if (decoder) IWICBitmapDecoder_Release(decoder);
    if (stream) IWICStream_Release(stream);
    if (factory) IWICImagingFactory_Release(factory);
    return ok;
}

bool tw_image_decode(const unsigned char *data, size_t length, tw_image *out) {
    *out = (tw_image){0};
    if (length < 12 || length > MAXDWORD) return false;
    if (!memcmp(data, "RIFF", 4) && !memcmp(data + 8, "WEBP", 4)) return decode_webp(data, length, out);
    if (!memcmp(data, "GIF8", 4)) return decode_wic(data, length, true, out);
    if (!memcmp(data, "\x89PNG\r\n\x1a\n", 8)) return decode_wic(data, length, false, out);
    return false;
}
