#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    unsigned char *pixels; // count frames of width * height * 4, premultiplied BGRA
    uint32_t *ends;        // cumulative end time of each frame in ms
    int width, height, count;
} tw_image;

// WebP, GIF or PNG. The calling thread must have initialized COM.
bool tw_image_decode(const unsigned char *data, size_t length, tw_image *out);
// Downsample all frames on the worker, preserving timing and premultiplied alpha.
void tw_image_fit(tw_image *image, int target_height);
void tw_image_free(tw_image *);
size_t tw_image_bytes(const tw_image *);
