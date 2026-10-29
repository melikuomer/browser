// Scratch: the most sws_scale writes past stride*height, and pixels it leaves unwritten, over
// widths 1..1930 x a few heights, yuv420p/nv12 -> BGRA unscaled, for a given stride rule.
// argv[1]: 0 = stride width*4 (today), N = stride rounded up to N bytes.
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv)
{
    int align = argc > 1 ? atoi(argv[1]) : 0;
    int heights[] = {1, 2, 3, 9, 144, 240, 241};
    enum AVPixelFormat formats[] = {AV_PIX_FMT_YUV420P, AV_PIX_FMT_NV12, AV_PIX_FMT_YUV420P10LE};
    size_t worst = 0;
    int worst_width = 0, worst_height = 0;
    long cases = 0, over_cases = 0, short_cases = 0;
    for (size_t f = 0; f < 3; f++)
    for (size_t h = 0; h < sizeof heights / sizeof heights[0]; h++)
        for (int width = 1; width <= 1930; width += (width < 64 ? 1 : 7)) {
            int height = heights[h];
            AVFrame *frame = av_frame_alloc();
            frame->format = formats[f];
            frame->width = width;
            frame->height = height;
            if (av_frame_get_buffer(frame, 0) < 0) { av_frame_free(&frame); continue; }
            for (int plane = 0; plane < 4 && frame->buf[plane]; plane++)
                memset(frame->buf[plane]->data, 0x40, frame->buf[plane]->size);
            int stride = align ? (width * 4 + align - 1) / align * align : width * 4;
            size_t bytes = (size_t)stride * height;
            uint8_t *pixels = malloc(bytes + 4096);
            memset(pixels, 0xA5, bytes + 4096);
            struct SwsContext *scaler = sws_getContext(width, height, formats[f], width, height, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL);
            uint8_t *destination[4] = {pixels, NULL, NULL, NULL};
            int strides[4] = {stride, 0, 0, 0};
            sws_scale(scaler, (const uint8_t *const *)frame->data, frame->linesize, 0, height, destination, strides);
            size_t last = 0;
            for (size_t at = 0; at < 4096; at++)
                if (pixels[bytes + at] != 0xA5)
                    last = at + 1;
            size_t untouched = 0;
            for (int row = 0; row < height; row++)
                for (int x = 0; x < width; x++) {
                    uint8_t *p = pixels + (size_t)row * stride + (size_t)x * 4;
                    if (p[0] == 0xA5 && p[1] == 0xA5 && p[2] == 0xA5 && p[3] == 0xA5)
                        untouched++;
                }
            cases++;
            if (last) over_cases++;
            if (untouched) short_cases++;
            if (last > worst) { worst = last; worst_width = width; worst_height = height; }
            sws_freeContext(scaler);
            free(pixels);
            av_frame_free(&frame);
        }
    printf("stride rule %s%d: %ld cases, %ld wrote past stride*height (worst %zu bytes at %dx%d), %ld left pixels unwritten\n",
           align ? "align " : "width*4", align, cases, over_cases, worst, worst_width, worst_height, short_cases);
    return 0;
}
