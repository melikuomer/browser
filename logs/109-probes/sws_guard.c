// Scratch: does sws_scale write past width*height*4 bytes of the destination, as
// linux_media.c convert_picture (same size, BGRA) and decode_image (scaled, RGBA) size it?
// The destination ends exactly at a PROT_NONE guard page, so one byte over is a SIGSEGV.
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
static uint8_t *fault_end; static uint8_t *fault_start;
static void on_fault(int sig, siginfo_t *info, void *u) { (void)sig; (void)u; long over = (long)((uint8_t *)info->si_addr - fault_end); char line[128]; int n = snprintf(line, sizeof line, "  FAULT at %ld bytes past the end\n", over); write(2, line, n); _exit(3); }
static uint8_t *guarded(size_t bytes, void **base, size_t *mapped)
{
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t data_pages = (bytes + page - 1) / page;
    *mapped = (data_pages + 1) * page;
    uint8_t *map = mmap(NULL, *mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    mprotect(map + data_pages * page, page, PROT_NONE);
    *base = map;
    return map + data_pages * page - bytes;
}
int main(void)
{
    enum AVPixelFormat formats[] = {AV_PIX_FMT_YUV420P, AV_PIX_FMT_NV12, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_YUVA420P, AV_PIX_FMT_YUV444P, AV_PIX_FMT_ARGB, AV_PIX_FMT_RGB24};
    int sizes[][2] = {{1, 1}, {2, 2}, {3, 3}, {7, 5}, {9, 9}, {13, 7}, {17, 3}, {33, 31}, {100, 75}, {426, 240}, {641, 361}, {853, 480}, {1279, 719}};
    int maximum[][2] = {{0, 0}, {1, 1}, {5, 5}, {64, 64}, {123, 77}, {320, 180}};
    long runs = 0;
    long overs = 0;
    for (size_t f = 0; f < sizeof formats / sizeof formats[0]; f++)
        for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++)
            for (size_t m = 0; m < sizeof maximum / sizeof maximum[0]; m++)
                for (int out = 0; out < 2; out++) {
                    int natural_width = sizes[s][0];
                    int natural_height = sizes[s][1];
                    AVFrame *frame = av_frame_alloc();
                    frame->format = formats[f];
                    frame->width = natural_width;
                    frame->height = natural_height;
                    if (av_frame_get_buffer(frame, 0) < 0) { av_frame_free(&frame); continue; }
                    for (int plane = 0; plane < 4 && frame->buf[plane]; plane++)
                        memset(frame->buf[plane]->data, 0x55 + plane, frame->buf[plane]->size);
                    int width = natural_width;
                    int height = natural_height;
                    if (maximum[m][0]) {
                        double scale = 1.0;
                        if ((unsigned)natural_width > (unsigned)maximum[m][0]) scale = (double)maximum[m][0] / natural_width;
                        if ((unsigned)natural_height * scale > (unsigned)maximum[m][1]) scale = (double)maximum[m][1] / natural_height;
                        width = (int)(natural_width * scale + 0.5); height = (int)(natural_height * scale + 0.5);
                        if (width < 1) width = 1;
                        if (height < 1) height = 1;
                    }
                    void *base; size_t mapped;
                    uint8_t *pixels = guarded((size_t)width * height * 4, &base, &mapped);
                    enum AVPixelFormat target = out ? AV_PIX_FMT_RGBA : AV_PIX_FMT_BGRA;
                    struct SwsContext *scaler = sws_getContext(natural_width, natural_height, formats[f], width, height, target, SWS_BILINEAR, NULL, NULL, NULL);
                    if (scaler) {
                        fault_end = pixels + (size_t)width * height * 4; fault_start = pixels;
                        pid_t child = fork();
                        if (child == 0) {
                            struct sigaction action; memset(&action, 0, sizeof action); action.sa_sigaction = on_fault; action.sa_flags = SA_SIGINFO; sigaction(SIGSEGV, &action, NULL);
                        uint8_t *destination[4] = {pixels, NULL, NULL, NULL};
                        int strides[4] = {width * 4, 0, 0, 0};
                        sws_scale(scaler, (const uint8_t *const *)frame->data, frame->linesize, 0, natural_height, destination, strides);
                        _exit(0);
                        }
                        int status = 0; waitpid(child, &status, 0);
                        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) { printf("OVER %s %dx%d -> %dx%d %s\n", av_get_pix_fmt_name(formats[f]), natural_width, natural_height, width, height, out ? "rgba" : "bgra"); overs++; }
                        sws_freeContext(scaler);
                        runs++;
                    }
                    munmap(base, mapped);
                    av_frame_free(&frame);
                }
    printf("sws_guard: %ld conversions, %ld wrote past width*height*4\n", runs, overs);
    return 0;
}
