// Scratch: tab_console_append under ASan with random lines, repeats, clears, partial lines,
// UTF-8 continuation bytes at the trim point, and 50 KB slices against the 200 000-byte cap.
#include "arena.h"
#include <stdint.h>
typedef struct BrowserTab { Arena *arena; char *console; uint32_t console_length; uint32_t console_capacity; uint32_t last_line_start; uint32_t last_line_length; uint32_t last_line_repeats; uint8_t has_last_line; uint8_t console_dirty; } BrowserTab;
void tab_console_append(BrowserTab *tab, const char *text, size_t length);
void tab_console_clear(BrowserTab *tab);
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint64_t seed = 88172645463325252ull;
static uint32_t next(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (uint32_t)seed; }
int main(int argc, char **argv)
{
    long rounds = argc > 1 ? atol(argv[1]) : 200000;
    static char text[200000];
    for (long round = 0; round < rounds; round++) {
        BrowserTab tab;
        memset(&tab, 0, sizeof tab);
        tab.arena = arena_create(4096);
        int steps = 1 + next() % 40;
        for (int step = 0; step < steps; step++) {
            size_t length = 0;
            int kind = next() % 8;
            size_t want = kind == 0 ? 50000 + next() % 1000 : kind == 1 ? next() % 200000 : next() % 300;
            int lines = 1 + next() % 4;
            for (int line = 0; line < lines && length < sizeof text - 4; line++) {
                size_t part = want / lines;
                if (length + part + 2 > sizeof text)
                    part = sizeof text - length - 2;
                int fill = next() % 4;
                for (size_t index = 0; index < part; index++)
                    text[length + index] = fill == 0 ? (char)(0x80 | (next() & 0x3F)) : fill == 1 ? 'a' : fill == 2 ? (char)(next() % 256) : "\xc3\xa9"[index & 1];
                length += part;
                int ending = next() % 10;
                if (ending == 0)
                    text[length++] = '\f';
                if (ending != 1)
                    text[length++] = '\n';
            }
            int repeat = 1 + (next() % 3 == 0 ? next() % 5 : 0);
            for (int again = 0; again < repeat; again++)
                tab_console_append(&tab, text, length);
            if (tab.console_length > 200000 + 4)
                printf("over cap: %u\n", tab.console_length);
            if (tab.console && tab.console[tab.console_length] != 0)
                printf("not terminated at %u\n", tab.console_length);
            if (next() % 50 == 0)
                tab_console_clear(&tab);
        }
        arena_destroy(tab.arena);
    }
    printf("console_fuzz rounds %ld done\n", rounds);
    return 0;
}
