// The Linux skin's libavcodec/swscale glue (src/linux/linux_media.c), included whole so its static
// conversion functions can be driven directly with real libavcodec frames.
//
// Why the allocator is swapped (#109): the overrun this suite guards is written by libswscale, which
// is not instrumented, so ASan never sees it (that is how "malloc(): corrupted top size" on YouTube's
// watch page survived an ASan session). Every malloc/realloc linux_media.c makes here returns a
// block that ends exactly at a PROT_NONE page: one byte written past what the code asked for is a
// SIGSEGV. Each case runs in a child, so that crash is a FAIL line and the suite goes on.
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <alsa/asoundlib.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

static void *guarded_malloc(size_t size);
static void *guarded_realloc(void *block, size_t size);
static void guarded_free(void *block);
#define malloc guarded_malloc
#define realloc guarded_realloc
#define free guarded_free
#include "linux_media.c"
#undef malloc
#undef realloc
#undef free

#include "check.h"

// A guarded block: [header page(s) | data ending at the guard | PROT_NONE page]. The header keeps
// the mapping and the size asked for, so realloc can copy and free can unmap.
typedef struct GuardedHeader {
    void *map;
    size_t mapped;
    size_t size;
} GuardedHeader;

static void *guarded_malloc(size_t size)
{
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t data_pages = (size + sizeof(GuardedHeader) + page - 1) / page;
    size_t mapped = (data_pages + 1) * page;
    uint8_t *map = mmap(NULL, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (map == MAP_FAILED)
        return NULL;
    mprotect(map + data_pages * page, page, PROT_NONE);
    uint8_t *data = map + data_pages * page - size;
    // Unaligned on purpose when size is: a block as glibc returns it is 16-aligned, but what
    // matters here is where it ends. The header sits just before the data.
    GuardedHeader header = {map, mapped, size};
    memcpy(data - sizeof header, &header, sizeof header);
    return data;
}

static void guarded_free(void *block)
{
    if (!block)
        return;
    GuardedHeader header;
    memcpy(&header, (uint8_t *)block - sizeof header, sizeof header);
    munmap(header.map, header.mapped);
}

static void *guarded_realloc(void *block, size_t size)
{
    void *grown = guarded_malloc(size);
    if (!grown || !block)
        return grown;
    GuardedHeader header;
    memcpy(&header, (uint8_t *)block - sizeof header, sizeof header);
    memcpy(grown, block, header.size < size ? header.size : size);
    guarded_free(block);
    return grown;
}

int64_t platform_now_ms(void)
{
    return 0;
}

// A yuv420p picture of this size with a gradient in it, as a decoder hands one out.
static AVFrame *picture(int width, int height)
{
    AVFrame *frame = av_frame_alloc();
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width = width;
    frame->height = height;
    frame->colorspace = AVCOL_SPC_BT709;
    frame->color_range = AVCOL_RANGE_MPEG;
    if (av_frame_get_buffer(frame, 0) < 0) {
        av_frame_free(&frame);
        return NULL;
    }
    for (int plane = 0; plane < 3; plane++) {
        int rows = plane ? (height + 1) / 2 : height;
        for (int row = 0; row < rows; row++)
            for (int x = 0; x < frame->linesize[plane]; x++)
                frame->data[plane][(size_t)row * frame->linesize[plane] + x] = (uint8_t)(16 + (x + row) % 200);
    }
    return frame;
}

// convert_picture in a child: 0 when it ran to the end and every pixel of the picture was
// written (the canary 0xA5 0xA5 0xA5 0xA5 is not a colour BT.709 limited range makes with A 255),
// 1 when some pixels were left as they were, 2 when it crashed (a write past its block).
static int convert_in_child(int width, int height)
{
    pid_t child = fork();
    if (child == 0) {
        LinuxDecoder decoder;
        memset(&decoder, 0, sizeof decoder);
        decoder.kind = 1;
        decoder.colorspace = -1;
        decoder.frame = picture(width, height);
        if (!decoder.frame)
            _exit(3);
        // A buffer from an earlier, larger picture would hide the overrun: none.
        PlatformMediaOutput output;
        memset(&output, 0, sizeof output);
        if (convert_picture(&decoder, &output) != 0)
            _exit(4);
        int unwritten = 0;
        for (uint32_t row = 0; row < output.height; row++)
            for (uint32_t x = 0; x < output.width; x++) {
                const uint8_t *pixel = output.bgra + (size_t)row * output.stride + (size_t)x * 4;
                if (pixel[3] != 255)
                    unwritten = 1;
            }
        _exit(unwritten ? 1 : 0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    if (WIFSIGNALED(status))
        return 2;
    return WEXITSTATUS(status);
}

// #109: convert_picture sized its BGRA block as width * height * 4 with that as the stride.
// libswscale's x86 converters write past such a block when the row is not a multiple of 64
// bytes: measured on this host (SSSE3), 24 bytes past for 426x240 (YouTube's 240p), 56 for 2x2,
// and 854x480 (480p) had pixels at the right edge left unwritten. Past a malloc'd block that is
// glibc's next chunk header: "malloc(): corrupted top size" on the watch page.
static void test_convert_picture_stays_in_its_block(void)
{
    int sizes[][2] = {{426, 240}, {256, 144}, {640, 360}, {854, 480}, {1280, 720}, {2, 2}, {6, 6}, {424, 240}, {842, 474}, {1, 1}};
    for (size_t index = 0; index < sizeof sizes / sizeof sizes[0]; index++) {
        int width = sizes[index][0];
        int height = sizes[index][1];
        int result = convert_in_child(width, height);
        char name[96];
        char detail[96];
        snprintf(name, sizeof name, "convert_picture_%dx%d_stays_in_its_block", width, height);
        snprintf(detail, sizeof detail, "%s", result == 2 ? "SIGSEGV: wrote past its block" : result == 1 ? "pixels left unwritten" : "could not run");
        check(result == 0, name, detail);
    }
}

// The same rule for the WebP still pictures (decode_image): a lossy WebP is yuv420p too, and its
// pixels are a malloc'd block handed to the core as width * height * 4 tight rows.
static void test_decode_image_stays_in_its_block(void)
{
    const AVCodec *encoder = avcodec_find_encoder_by_name("libwebp");
    if (!encoder) {
        skipped_count++;
        printf("SKIP decode_image_webp_stays_in_its_block: this libavcodec has no libwebp encoder to make the input\n");
        return;
    }
    int sizes[][2] = {{426, 240}, {2, 2}, {854, 480}};
    for (size_t index = 0; index < sizeof sizes / sizeof sizes[0]; index++) {
        int width = sizes[index][0];
        int height = sizes[index][1];
        AVCodecContext *state = avcodec_alloc_context3(encoder);
        state->width = width;
        state->height = height;
        state->pix_fmt = AV_PIX_FMT_YUV420P;
        state->time_base = (AVRational){1, 25};
        AVFrame *frame = picture(width, height);
        AVPacket *packet = av_packet_alloc();
        int made = avcodec_open2(state, encoder, NULL) == 0 && avcodec_send_frame(state, frame) == 0 && avcodec_send_frame(state, NULL) == 0 &&
                   avcodec_receive_packet(state, packet) == 0;
        char name[96];
        snprintf(name, sizeof name, "decode_image_webp_%dx%d_stays_in_its_block", width, height);
        if (!made) {
            check(0, name, "the libwebp encoder made no picture");
        } else {
            pid_t child = fork();
            if (child == 0) {
                PlatformImage image;
                memset(&image, 0, sizeof image);
                int status = decode_image(NULL, packet->data, (size_t)packet->size, 0, 0, &image);
                _exit(status == 0 && image.pixel_width == (uint32_t)width && image.pixel_height == (uint32_t)height ? 0 : 4);
            }
            int status = 0;
            waitpid(child, &status, 0);
            check(WIFEXITED(status) && WEXITSTATUS(status) == 0, name, WIFSIGNALED(status) ? "SIGSEGV: wrote past its block" : "decode failed");
        }
        av_packet_free(&packet);
        av_frame_free(&frame);
        avcodec_free_context(&state);
    }
}

int main(void)
{
    av_log_set_level(AV_LOG_QUIET);
    test_convert_picture_stays_in_its_block();
    test_decode_image_stays_in_its_block();
    return check_summary("linux_media");
}
