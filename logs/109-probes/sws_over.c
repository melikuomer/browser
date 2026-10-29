// Scratch: how many bytes past width*height*4 does sws_scale write, per YouTube size, unscaled
// yuv420p -> BGRA as linux_media.c convert_picture asks for it. Canary tail of 4 KB.
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv)
{
    int sizes[][2] = {{256, 144}, {426, 240}, {640, 360}, {854, 480}, {1280, 720}, {1920, 1080}, {2, 2}, {4, 4}, {6, 6}, {10, 6}, {18, 10}, {426, 2}, {428, 240}, {424, 240}, {430, 240}, {842, 474}};
    (void)argc; (void)argv;
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        int width = sizes[s][0];
        int height = sizes[s][1];
        AVFrame *frame = av_frame_alloc();
        frame->format = AV_PIX_FMT_YUV420P;
        frame->width = width;
        frame->height = height;
        av_frame_get_buffer(frame, 0);
        for (int plane = 0; plane < 3 && frame->buf[plane]; plane++)
            memset(frame->buf[plane]->data, 0x55 + plane * 40, frame->buf[plane]->size);
        size_t bytes = (size_t)width * height * 4;
        uint8_t *pixels = malloc(bytes + 4096);
        memset(pixels, 0xA5, bytes + 4096);
        struct SwsContext *scaler = sws_getContext(width, height, AV_PIX_FMT_YUV420P, width, height, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL);
        uint8_t *destination[4] = {pixels, NULL, NULL, NULL};
        int strides[4] = {width * 4, 0, 0, 0};
        sws_scale(scaler, (const uint8_t *const *)frame->data, frame->linesize, 0, height, destination, strides);
        size_t last = 0;
        for (size_t at = 0; at < 4096; at++)
            if (pixels[bytes + at] != 0xA5)
                last = at + 1;
        // Unwritten pixels inside the picture (left as the canary) say a fast path skipped columns.
        size_t untouched = 0;
        for (size_t at = 0; at < bytes; at += 4)
            if (pixels[at] == 0xA5 && pixels[at + 1] == 0xA5 && pixels[at + 2] == 0xA5)
                untouched++;
        printf("%4dx%-4d stride %5d: %zu bytes written past the end; %zu pixels inside left unwritten\n", width, height, width * 4, last, untouched);
        sws_freeContext(scaler);
        free(pixels);
        av_frame_free(&frame);
    }
    return 0;
}
