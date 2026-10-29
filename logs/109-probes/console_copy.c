#include "arena.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define TAB_CONSOLE_LIMIT 200000
typedef struct BrowserTab { Arena *arena; char *console; uint32_t console_length; uint32_t console_capacity; uint32_t last_line_start;
    uint32_t last_line_length; uint32_t last_line_repeats; uint8_t has_last_line; uint8_t console_dirty; } BrowserTab;
void tab_console_append(BrowserTab *tab, const char *text, size_t length);
void tab_console_clear(BrowserTab *tab);
static int console_reserve(BrowserTab *tab, uint32_t more)
{
    if (tab->console_length + more + 1 <= tab->console_capacity)
        return 0;
    uint32_t capacity = tab->console_capacity ? tab->console_capacity : 1024;
    while (capacity < tab->console_length + more + 1)
        capacity *= 2;
    char *grown = arena_resize(tab->arena, tab->console, capacity);
    if (!grown)
        return -1;
    tab->console = grown;
    tab->console_capacity = capacity;
    return 0;
}

static void console_put(BrowserTab *tab, const char *text, size_t length)
{
    if (console_reserve(tab, (uint32_t)length) != 0)
        return;
    memcpy(tab->console + tab->console_length, text, length);
    tab->console_length += (uint32_t)length;
    tab->console[tab->console_length] = 0;
}

void tab_console_clear(BrowserTab *tab)
{
    tab->console_length = 0;
    if (tab->console)
        tab->console[0] = 0;
    tab->has_last_line = 0;
    tab->last_line_repeats = 0;
    tab->last_line_start = 0;
    tab->console_dirty = 1;
}

// Line by line: an identical consecutive line becomes "(xN)" on the first one (a page logging
// one error in a loop costs one line), a form-feed line (console.clear()) empties it.
void tab_console_append(BrowserTab *tab, const char *text, size_t length)
{
    size_t start = 0;
    tab->console_dirty = 1;
    while (start < length) {
        size_t end = start;
        while (end < length && text[end] != '\n')
            end++;
        if (end >= length) {
            // A partial line (only the shell's own notes could do that): kept as is, and it
            // ends any run of repeats.
            console_put(tab, text + start, length - start);
            tab->has_last_line = 0;
            break;
        }
        const char *line = text + start;
        size_t line_length = end - start;
        start = end + 1;
        if (line_length == 1 && line[0] == '\f') {
            tab_console_clear(tab);
            continue;
        }
        if (tab->has_last_line && line_length == tab->last_line_length && tab->console
            && memcmp(tab->console + tab->last_line_start, line, line_length) == 0) {
            tab->last_line_repeats++;
            tab->console_length = tab->last_line_start + (uint32_t)line_length;
            char suffix[32];
            int suffix_length = snprintf(suffix, sizeof suffix, " (x%u)\n", tab->last_line_repeats);
            console_put(tab, suffix, (size_t)suffix_length);
            continue;
        }
        tab->last_line_start = tab->console_length;
        console_put(tab, line, line_length);
        console_put(tab, "\n", 1);
        tab->has_last_line = 1;
        tab->last_line_length = (uint32_t)line_length;
        tab->last_line_repeats = 1;
    }
    if (tab->console_length > TAB_CONSOLE_LIMIT) {
        uint32_t excess = tab->console_length - TAB_CONSOLE_LIMIT;
        while (excess < tab->console_length && ((unsigned char)tab->console[excess] & 0xC0) == 0x80)
            excess++;
        memmove(tab->console, tab->console + excess, tab->console_length - excess + 1);
        tab->console_length -= excess;
        if (tab->last_line_start < excess)
            tab->has_last_line = 0;
        else
            tab->last_line_start -= excess;
    }
}

