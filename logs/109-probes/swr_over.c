// Scratch: does swr_convert write past out_count * channels floats (linux_media.c convert_samples)?
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libswresample/swresample.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(void)
{
    enum AVSampleFormat formats[] = {AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_S16, AV_SAMPLE_FMT_S16P, AV_SAMPLE_FMT_S32P, AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_DBLP};
    int channel_counts[] = {1, 2, 3, 6, 8};
    int counts[] = {1, 3, 7, 15, 17, 960, 1023, 1024, 1152, 2047};
    long cases = 0, over = 0;
    for (size_t f = 0; f < 6; f++)
        for (size_t c = 0; c < 5; c++)
            for (size_t n = 0; n < 10; n++) {
                AVChannelLayout layout;
                av_channel_layout_default(&layout, channel_counts[c]);
                AVFrame *frame = av_frame_alloc();
                frame->format = formats[f];
                frame->nb_samples = counts[n];
                av_channel_layout_copy(&frame->ch_layout, &layout);
                frame->sample_rate = 48000;
                av_frame_get_buffer(frame, 0);
                for (int plane = 0; plane < 8 && frame->buf[plane]; plane++)
                    memset(frame->buf[plane]->data, 0x11, frame->buf[plane]->size);
                SwrContext *resampler = NULL;
                swr_alloc_set_opts2(&resampler, &layout, AV_SAMPLE_FMT_FLT, 48000, &layout, formats[f], 48000, 0, NULL);
                swr_init(resampler);
                size_t floats = (size_t)counts[n] * channel_counts[c];
                uint8_t *pcm = malloc(floats * 4 + 4096);
                memset(pcm, 0xA5, floats * 4 + 4096);
                uint8_t *destination[1] = {pcm};
                int converted = swr_convert(resampler, destination, counts[n], (const uint8_t **)frame->extended_data, counts[n]);
                size_t last = 0;
                for (size_t at = 0; at < 4096; at++)
                    if (pcm[floats * 4 + at] != 0xA5)
                        last = at + 1;
                cases++;
                if (last) { over++; printf("OVER %d ch %d samples fmt %d: %zu bytes past (converted %d)\n", channel_counts[c], counts[n], formats[f], last, converted); }
                free(pcm);
                swr_free(&resampler);
                av_frame_free(&frame);
                av_channel_layout_uninit(&layout);
            }
    printf("swr_over: %ld cases, %ld wrote past out_count*channels floats\n", cases, over);
    return 0;
}
