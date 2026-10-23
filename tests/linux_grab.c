// Screenshot of an X display's root window (or a part of it) as a PNG, for the Linux skin's
// tests (#90). What `xwd -root | convert` would do; xwd (x11-apps) is not installed on this VM,
// and a PNG writer is 40 lines over zlib.
//   linux_grab OUT.png [X Y WIDTH HEIGHT]        DISPLAY from the environment
// Only for 24/32-bit TrueColor screens with 0xFF0000/0xFF00/0xFF masks (Xvfb's default).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <zlib.h>

static void put_word(uint8_t *at, uint32_t value)
{
    at[0] = (uint8_t)(value >> 24);
    at[1] = (uint8_t)(value >> 16);
    at[2] = (uint8_t)(value >> 8);
    at[3] = (uint8_t)value;
}

static int write_chunk(FILE *file, const char *type, const uint8_t *data, uint32_t length)
{
    uint8_t header[8];
    put_word(header, length);
    memcpy(header + 4, type, 4);
    uint32_t crc = (uint32_t)crc32(0, (const Bytef *)type, 4);
    if (length)
        crc = (uint32_t)crc32(crc, data, length);
    uint8_t trailer[4];
    put_word(trailer, crc);
    return fwrite(header, 1, 8, file) == 8 && (length == 0 || fwrite(data, 1, length, file) == length) && fwrite(trailer, 1, 4, file) == 4 ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc != 2 && argc != 6) {
        fprintf(stderr, "usage: linux_grab OUT.png [X Y WIDTH HEIGHT]\n");
        return 2;
    }
    Display *display = XOpenDisplay(NULL);
    if (!display) {
        fprintf(stderr, "linux_grab: cannot open display\n");
        return 1;
    }
    int screen = DefaultScreen(display);
    int x = 0;
    int y = 0;
    int width = DisplayWidth(display, screen);
    int height = DisplayHeight(display, screen);
    if (argc == 6) {
        x = atoi(argv[2]);
        y = atoi(argv[3]);
        width = atoi(argv[4]);
        height = atoi(argv[5]);
    }
    XImage *image = XGetImage(display, RootWindow(display, screen), x, y, (unsigned)width, (unsigned)height, AllPlanes, ZPixmap);
    if (!image || image->bits_per_pixel != 32) {
        fprintf(stderr, "linux_grab: XGetImage failed or not 32 bits per pixel\n");
        return 1;
    }
    // Rows of RGB, each led by filter byte 0.
    size_t row_bytes = (size_t)width * 3 + 1;
    uint8_t *raw = malloc(row_bytes * (size_t)height);
    uLongf packed_length = compressBound((uLong)(row_bytes * (size_t)height));
    uint8_t *packed = malloc(packed_length);
    if (!raw || !packed)
        return 1;
    for (int row = 0; row < height; row++) {
        uint8_t *out = raw + (size_t)row * row_bytes;
        *out++ = 0;
        for (int column = 0; column < width; column++) {
            unsigned long pixel = XGetPixel(image, column, row);
            *out++ = (uint8_t)(pixel >> 16);
            *out++ = (uint8_t)(pixel >> 8);
            *out++ = (uint8_t)pixel;
        }
    }
    if (compress2(packed, &packed_length, raw, (uLong)(row_bytes * (size_t)height), 6) != Z_OK)
        return 1;
    FILE *file = fopen(argv[1], "wb");
    if (!file)
        return 1;
    uint8_t header[13];
    put_word(header, (uint32_t)width);
    put_word(header + 4, (uint32_t)height);
    header[8] = 8;   // bits per channel
    header[9] = 2;   // RGB
    header[10] = 0;
    header[11] = 0;
    header[12] = 0;
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    int failed = fwrite(signature, 1, 8, file) != 8 || write_chunk(file, "IHDR", header, 13) || write_chunk(file, "IDAT", packed, (uint32_t)packed_length) ||
                 write_chunk(file, "IEND", NULL, 0);
    failed |= fclose(file) != 0;
    XDestroyImage(image);
    XCloseDisplay(display);
    free(raw);
    free(packed);
    if (failed) {
        fprintf(stderr, "linux_grab: writing %s failed\n", argv[1]);
        return 1;
    }
    printf("%s %dx%d\n", argv[1], width, height);
    return 0;
}
