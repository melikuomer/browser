// The one table (#104): the row sink every source writes through, and the two ways its window
// is drawn: HTML for an about:X tab, a display list for a panel. NOTES.md "#104".
//
// Windowing: the sink keeps rows [first, first + capacity) of the walk and only counts the
// others. A source formats a value only through the sink, so a row outside the window costs a
// counter increment (and a hash when it has children: expansion is looked up by key). Rows
// under a collapsed parent are not part of the walk at all: the source does not write them.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "layout.h"
#include "panels.h"

// Values longer than this are cut (at a UTF-8 boundary) and end in "...": a panel row is one
// line, and an about: page showed at most 700 bytes of a message before.
#define ROW_VALUE_BYTES 1024

void row_sink_begin(RowSink *sink, Arena *arena, uint32_t first, uint32_t capacity, const PanelState *state, int expand_all)
{
    memset(sink, 0, sizeof *sink);
    sink->arena = arena;
    sink->first = first;
    sink->capacity = capacity;
    sink->state = state;
    sink->expand_all = expand_all;
    sink->rows = capacity ? arena_push(arena, (size_t)capacity * sizeof *sink->rows) : NULL;
    if (capacity && !sink->rows) {
        sink->capacity = 0;
        sink->out_of_memory = 1;
    }
}

// FNV-1a over the name, seeded with the parent's key: siblings with the same name under
// different parents get different keys, and the same row keeps its key across refreshes.
static uint64_t row_key(uint64_t parent, const char *name, uint64_t id)
{
    uint64_t hash = parent ^ 0xcbf29ce484222325ull;
    for (const unsigned char *at = (const unsigned char *)name; at && *at; at++) {
        hash ^= *at;
        hash *= 0x100000001b3ull;
    }
    for (int shift = 0; shift < 64; shift += 8) {
        hash ^= (id >> shift) & 0xFF;
        hash *= 0x100000001b3ull;
    }
    return hash;
}

static int hidden(const RowSink *sink)
{
    return sink->hidden_depth != 0 && sink->depth >= sink->hidden_depth;
}

int row_wanted(const RowSink *sink)
{
    return !hidden(sink) && sink->total >= sink->first && sink->total < sink->first + sink->capacity;
}

static char *copy_string(RowSink *sink, const char *text, size_t length)
{
    char *copy = arena_push(sink->arena, length + 1);
    if (!copy) {
        sink->out_of_memory = 1;
        return NULL;
    }
    memcpy(copy, text, length);
    copy[length] = 0;
    return copy;
}

static const char *format_value(RowSink *sink, const char *format, va_list arguments)
{
    if (!format)
        return "";
    char buffer[ROW_VALUE_BYTES];
    int written = vsnprintf(buffer, sizeof buffer, format, arguments);
    if (written < 0)
        return "";
    size_t length = (size_t)written;
    if (length >= sizeof buffer) {
        // Cut at a code point boundary, then mark the cut.
        length = sizeof buffer - 4;
        while (length > 0 && ((unsigned char)buffer[length] & 0xC0) == 0x80)
            length--;
        memcpy(buffer + length, "...", 3);
        length += 3;
    }
    char *copy = copy_string(sink, buffer, length);
    return copy ? copy : "";
}

// The next row of the walk: a slot when it is inside the window, else NULL (counted only).
static Row *row_take(RowSink *sink)
{
    uint32_t index = sink->total++;
    if (index < sink->first || index - sink->first >= sink->capacity || sink->count >= sink->capacity)
        return NULL;
    Row *row = &sink->rows[sink->count++];
    memset(row, 0, sizeof *row);
    row->index = index;
    row->depth = sink->depth;
    return row;
}

static int expanded(const RowSink *sink, uint64_t key, uint8_t flags)
{
    int open = (flags & ROW_OPEN_BY_DEFAULT) != 0;
    if (sink->state && panel_state_toggled(sink->state, key))
        open = !open;
    return open;
}

// key_name NULL: the key is the parent's and id only (the name may be "" outside the window).
static int open_row(RowSink *sink, uint8_t kind, uint8_t flags, uint64_t id, const char *key_name, const char *name, const char *value_format,
                    va_list arguments)
{
    if (hidden(sink)) {
        sink->depth++;
        return 0;
    }
    uint64_t parent = sink->depth > 0 ? sink->parents[(sink->depth - 1) < ROW_DEPTH_LIMIT ? sink->depth - 1 : ROW_DEPTH_LIMIT - 1] : 0;
    uint64_t key = row_key(parent, key_name, id);
    int open = expanded(sink, key, flags);
    Row *row = row_take(sink);
    if (row) {
        row->key = key;
        row->kind = kind;
        row->flags = (uint8_t)(flags | ROW_HAS_CHILDREN | (open ? ROW_EXPANDED : 0));
        row->name = copy_string(sink, name, strlen(name));
        if (!row->name)
            row->name = "";
        row->value = format_value(sink, value_format, arguments);
    }
    sink->parents[sink->depth < ROW_DEPTH_LIMIT ? sink->depth : ROW_DEPTH_LIMIT - 1] = key;
    sink->depth++;
    // HTML writes every child (a closed <details> holds them); a panel only an open row's.
    int wanted = sink->expand_all || open;
    if (!wanted)
        sink->hidden_depth = sink->depth;
    return wanted;
}

int row_open(RowSink *sink, uint8_t kind, uint8_t flags, const char *name, const char *value_format, ...)
{
    va_list arguments;
    va_start(arguments, value_format);
    int wanted = open_row(sink, kind, flags, 0, name, name, value_format, arguments);
    va_end(arguments);
    return wanted;
}

int row_open_id(RowSink *sink, uint8_t kind, uint8_t flags, uint64_t id, const char *name, const char *value_format, ...)
{
    va_list arguments;
    va_start(arguments, value_format);
    int wanted = open_row(sink, kind, flags, id, NULL, name, value_format, arguments);
    va_end(arguments);
    return wanted;
}

void row_close(RowSink *sink)
{
    if (sink->depth > 0)
        sink->depth--;
    if (sink->hidden_depth != 0 && sink->depth < sink->hidden_depth)
        sink->hidden_depth = 0;
}

void row_leaf(RowSink *sink, uint8_t kind, uint8_t flags, const char *name, const char *value_format, ...)
{
    if (hidden(sink))
        return;
    Row *row = row_take(sink);
    if (!row)
        return;
    row->kind = kind;
    row->flags = flags;
    row->name = copy_string(sink, name, strlen(name));
    if (!row->name)
        row->name = "";
    va_list arguments;
    va_start(arguments, value_format);
    row->value = format_value(sink, value_format, arguments);
    va_end(arguments);
}

void row_leaf_named(RowSink *sink, uint8_t kind, uint8_t flags, const char *value, const char *name_format, ...)
{
    if (hidden(sink))
        return;
    Row *row = row_take(sink);
    if (!row)
        return;
    row->kind = kind;
    row->flags = flags;
    va_list arguments;
    va_start(arguments, name_format);
    row->name = format_value(sink, name_format, arguments);
    va_end(arguments);
    row->value = value ? copy_string(sink, value, strlen(value)) : "";
    if (!row->value)
        row->value = "";
}

Row *row_last(RowSink *sink)
{
    if (sink->count == 0)
        return NULL;
    Row *row = &sink->rows[sink->count - 1];
    return row->index + 1 == sink->total ? row : NULL;
}

char *row_format(RowSink *sink, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    const char *text = format_value(sink, format, arguments);
    va_end(arguments);
    return (char *)text;
}

// ---- HTML ------------------------------------------------------------------------------------------

static const char *const kind_names[] = {"text", "number", "code", "link", "note", "gone", "edit"};

static const char *scope_word(uint8_t scope)
{
    return scope == CONFIG_SCOPE_SITE ? "site" : scope == CONFIG_SCOPE_TAB ? "tab" : scope == CONFIG_SCOPE_PANEL ? "panel" : "global";
}

static void html_attribute(const HtmlOut *out, const char *name, const char *value)
{
    out->text(out->context, " ");
    out->text(out->context, name);
    out->text(out->context, "=\"");
    out->escaped(out->context, value, strlen(value), 300);
    out->text(out->context, "\"");
}

// The hidden fields naming a config slot: method POST, no action (the page's own URL; the edit
// path never sends it there). data-* are for tests and about:dom readers. NOTES.md "#103".
static void html_edit_form_open(const HtmlOut *out, const RowEdit *edit, const char *op)
{
    out->text(out->context, "<form method=post class=edit");
    html_attribute(out, "data-op", op);
    html_attribute(out, "data-scope", scope_word(edit->scope));
    if (edit->target && edit->target[0])
        html_attribute(out, "data-target", edit->target);
    html_attribute(out, "data-key", config_keys[edit->key].name);
    out->text(out->context, "><input type=hidden name=op");
    html_attribute(out, "value", op);
    out->text(out->context, "><input type=hidden name=scope");
    html_attribute(out, "value", scope_word(edit->scope));
    out->text(out->context, ">");
    if (edit->target && edit->target[0]) {
        out->text(out->context, "<input type=hidden name=target");
        html_attribute(out, "value", edit->target);
        out->text(out->context, ">");
    }
    out->text(out->context, "<input type=hidden name=key");
    html_attribute(out, "value", config_keys[edit->key].name);
    out->text(out->context, ">");
}

static void html_edit(const HtmlOut *out, const RowEdit *edit)
{
    const ConfigKey *key = &config_keys[edit->key];
    if (edit->op == ROW_EDIT_ADD) {
        // A new site entry: everything typed, checked by the file's own grammar.
        out->text(out->context, "<form id=add method=post class=edit data-op=set data-scope=site><input type=hidden name=op value=set>"
                                "<input type=hidden name=scope value=site><input name=target");
        html_attribute(out, "value", edit->target ? edit->target : "");
        out->text(out->context, " placeholder=\"host, e.g. example.com\"><select name=key>");
        for (int index = 0; index < CONFIG_KEY_COUNT; index++) {
            if (!(config_keys[index].scopes & CONFIG_SCOPE_SITE))
                continue;
            out->text(out->context, "<option");
            html_attribute(out, "value", config_keys[index].name);
            out->text(out->context, ">");
            out->text(out->context, config_keys[index].name);
            out->text(out->context, "</option>");
        }
        out->text(out->context, "</select><input name=value placeholder=\"value, e.g. off\"><input type=submit value=Add></form>");
        return;
    }
    if (edit->op == ROW_EDIT_REMOVE) {
        html_edit_form_open(out, edit, "remove");
        out->text(out->context, "<input type=submit");
        html_attribute(out, "value", edit->label ? edit->label : "Remove");
        out->text(out->context, "></form>");
        return;
    }
    html_edit_form_open(out, edit, "set");
    if (key->type == CONFIG_TEXT) {
        // Never filled in: search.template's text is a secret.
        out->text(out->context, "<input name=value value=\"\" placeholder=\"https://...?q=%s\"><input type=submit");
        html_attribute(out, "value", edit->label ? edit->label : "Set");
        out->text(out->context, "></form>");
        return;
    }
    const char *choices = key->type == CONFIG_SWITCH ? "on off" : key->choices;
    for (const char *at = choices; *at;) {
        size_t span = strcspn(at, " ");
        char choice[64];
        snprintf(choice, sizeof choice, "%.*s", (int)(span < 63 ? span : 63), at);
        int chosen = edit->current && strcmp(edit->current, choice) == 0;
        out->text(out->context, "<input type=submit name=value");
        html_attribute(out, "value", choice);
        out->text(out->context, chosen ? " class=chosen>" : ">");
        at += span;
        while (*at == ' ')
            at++;
    }
    out->text(out->context, "</form>");
}

static void html_row_body(const HtmlOut *out, const Row *row)
{
    if (row->kind == ROW_LINK && row->link) {
        out->text(out->context, "<a class=name");
        html_attribute(out, "href", row->link);
        out->text(out->context, ">");
        out->escaped(out->context, row->name, strlen(row->name), 400);
        out->text(out->context, "</a>");
    } else {
        out->text(out->context, row->kind == ROW_NOTE ? "<span class=\"name note\">" : "<span class=name>");
        out->escaped(out->context, row->name, strlen(row->name), 2000);
        out->text(out->context, "</span>");
    }
    if (row->value && row->value[0]) {
        out->text(out->context, row->kind == ROW_CODE || row->kind == ROW_LINK ? " <span class=\"value m\">" : " <span class=value>");
        out->escaped(out->context, row->value, strlen(row->value), 2000);
        out->text(out->context, "</span>");
    }
    if (row->kind == ROW_EDIT && row->edit) {
        out->text(out->context, " ");
        html_edit(out, row->edit);
    }
}

static void html_row_attributes(const HtmlOut *out, const Row *row, uint32_t indent)
{
    out->text(out->context, " class=\"row k-");
    out->text(out->context, kind_names[row->kind < 7 ? row->kind : 0]);
    out->text(out->context, row->flags & ROW_MINE ? " mine\"" : "\"");
    html_attribute(out, "data-name", row->name);
    if (row->value && row->value[0])
        html_attribute(out, "data-value", row->value);
    char number[48];
    snprintf(number, sizeof number, " data-depth=%u data-index=%u", row->depth, row->index);
    out->text(out->context, number);
    if (indent) {
        snprintf(number, sizeof number, " style=\"padding-left:%upx\"", indent * 12);
        out->text(out->context, number);
    }
}

// Nesting stops this deep: a 412 px phone has room for about this many indents. A deeper row
// is written flat with padding for the levels it did not nest.
#define HTML_NEST_LIMIT 24

void table_write_html(const RowSink *sink, const HtmlOut *out)
{
    out->text(out->context, "<div id=rows");
    char counts[96];
    snprintf(counts, sizeof counts, " data-first=%u data-shown=%u data-total=%u>", sink->first, sink->count, sink->total);
    out->text(out->context, counts);
    uint16_t open_depths[HTML_NEST_LIMIT];
    uint32_t open_count = 0;
    for (uint32_t index = 0; index < sink->count; index++) {
        const Row *row = &sink->rows[index];
        while (open_count > 0 && open_depths[open_count - 1] >= row->depth) {
            out->text(out->context, "</details>");
            open_count--;
        }
        // Levels this row sits below that are not open <details> here (the window began inside
        // them, or nesting stopped at the limit): padding stands in for them.
        uint32_t indent = row->depth > open_count ? row->depth - open_count : 0;
        int nest = (row->flags & ROW_HAS_CHILDREN) && open_count < HTML_NEST_LIMIT;
        if (nest) {
            out->text(out->context, "<details");
            html_row_attributes(out, row, indent);
            out->text(out->context, row->flags & ROW_EXPANDED ? " open><summary>" : "><summary>");
            html_row_body(out, row);
            out->text(out->context, "</summary>");
            open_depths[open_count++] = row->depth;
        } else {
            out->text(out->context, "<div");
            html_row_attributes(out, row, indent);
            out->text(out->context, ">");
            html_row_body(out, row);
            out->text(out->context, "</div>");
        }
    }
    while (open_count > 0) {
        out->text(out->context, "</details>");
        open_count--;
    }
    out->text(out->context, "</div>");
}

// ---- display list ------------------------------------------------------------------------------------

typedef struct ListOut {
    Arena *arena;
    char *bytes;
    size_t length;
    size_t capacity;
    uint32_t items;
    int failed;
} ListOut;

static void list_reserve(ListOut *out, size_t more)
{
    if (out->failed || out->length + more <= out->capacity)
        return;
    size_t capacity = out->capacity ? out->capacity * 2 : 16384;
    while (capacity < out->length + more)
        capacity *= 2;
    char *grown = arena_resize(out->arena, out->bytes, capacity);
    if (!grown) {
        out->failed = 1;
        return;
    }
    out->bytes = grown;
    out->capacity = capacity;
}

static void list_u32(ListOut *out, uint32_t value)
{
    list_reserve(out, 4);
    if (out->failed)
        return;
    memcpy(out->bytes + out->length, &value, 4);
    out->length += 4;
}

static void list_f32(ListOut *out, float value)
{
    list_reserve(out, 4);
    if (out->failed)
        return;
    memcpy(out->bytes + out->length, &value, 4);
    out->length += 4;
}

static void list_rect(ListOut *out, float x, float y, float width, float height, uint32_t color)
{
    list_u32(out, DISPLAY_RECT);
    list_f32(out, x);
    list_f32(out, y);
    list_f32(out, width);
    list_f32(out, height);
    list_u32(out, color);
    list_u32(out, RECT_FILL);
    out->items++;
}

static void list_text(ListOut *out, float x, float baseline, uint32_t flags, uint32_t color, const char *text, size_t length)
{
    if (length == 0)
        return;
    size_t padded = (length + 3u) & ~(size_t)3u;
    list_u32(out, DISPLAY_TEXT);
    list_f32(out, x);
    list_f32(out, baseline);
    list_f32(out, PANEL_FONT_SIZE);
    list_u32(out, flags);
    list_u32(out, color);
    list_u32(out, (uint32_t)length);
    list_reserve(out, padded);
    if (out->failed)
        return;
    memcpy(out->bytes + out->length, text, length);
    memset(out->bytes + out->length + length, 0, padded - length);
    out->length += padded;
    out->items++;
}

static void list_clip(ListOut *out, float x, float y, float width, float height)
{
    list_u32(out, DISPLAY_CLIP_PUSH);
    list_f32(out, x);
    list_f32(out, y);
    list_f32(out, width);
    list_f32(out, height);
    out->items++;
}

static void list_unclip(ListOut *out)
{
    list_u32(out, DISPLAY_CLIP_POP);
    list_u32(out, 0);
    out->items++;
}

// Values start at this share of the width, or past the name column's minimum.
#define PANEL_VALUE_COLUMN 0.42f
#define PANEL_INDENT 12.0f

const char *table_write_list(const RowSink *sink, Arena *arena, float width, float height, const char *const *titles, uint32_t title_count,
                             uint32_t shown, int focused, size_t *length)
{
    ListOut out = {arena, NULL, 0, 0, 0, 0};
    list_u32(&out, DISPLAY_LIST_MAGIC);
    list_u32(&out, 0);
    list_f32(&out, width);
    list_f32(&out, height);
    // The panel's frame: a header with its name and a close mark, a light body, a left rule
    // that parts it from what is beside it.
    list_rect(&out, 0, 0, width, height, 0xFFFFFFFFu);
    list_rect(&out, 0, 0, width, PANEL_HEADER_HEIGHT, focused ? 0xFFD3E3FDu : 0xFFF1F3F4u);
    list_rect(&out, 0, PANEL_HEADER_HEIGHT - 1, width, 1, 0xFFDADCE0u);
    list_rect(&out, 0, 0, 1, height, 0xFFDADCE0u);
    // A stack's tabs share the header in equal cells: panels.c maps a click's x to a cell with
    // the same division, so what is drawn is what is hit.
    float cell = title_count > 1 ? (width - 20) / (float)title_count : width - 20;
    for (uint32_t index = 0; index < title_count; index++) {
        float x = cell * (float)index;
        if (title_count > 1 && index == shown)
            list_rect(&out, x + 1, 2, cell - 2, PANEL_HEADER_HEIGHT - 3, 0xFFFFFFFFu);
        list_clip(&out, x, 0, cell, PANEL_HEADER_HEIGHT);
        uint32_t color = title_count > 1 && index != shown ? 0xFF5F6368u : 0xFF202124u;
        list_text(&out, x + 8, 15, title_count > 1 && index != shown ? 0 : TEXT_BOLD, color, titles[index], strlen(titles[index]));
        list_unclip(&out);
    }
    list_text(&out, width - 16, 16, 0, 0xFF5F6368u, "\xC3\x97", 2);  // ×
    float value_x = width * PANEL_VALUE_COLUMN;
    if (value_x < 90)
        value_x = 90;
    char counts[64];
    for (uint32_t index = 0; index < sink->count; index++) {
        const Row *row = &sink->rows[index];
        float top = PANEL_HEADER_HEIGHT + PANEL_ROW_HEIGHT * (float)index;
        if (top + PANEL_ROW_HEIGHT > height)
            break;
        float baseline = top + 13;
        if (row->flags & ROW_MINE)
            list_rect(&out, 1, top, width - 1, PANEL_ROW_HEIGHT, 0xFFF3F6FCu);
        float x = 6 + PANEL_INDENT * (float)(row->depth < 24 ? row->depth : 24);
        if (row->flags & ROW_HAS_CHILDREN)
            list_text(&out, x, baseline, 0, 0xFF5F6368u, row->flags & ROW_EXPANDED ? "\xE2\x96\xBE" : "\xE2\x96\xB8", 3);  // ▾ ▸
        x += PANEL_INDENT;
        uint32_t color = row->kind == ROW_GONE ? 0xFFB3261Eu : row->kind == ROW_NOTE ? 0xFF5F6368u : row->kind == ROW_LINK ? 0xFF1A4FB4u : 0xFF202124u;
        uint32_t flags = (row->flags & ROW_MINE) ? TEXT_BOLD : 0;
        if (row->kind == ROW_GONE || row->kind == ROW_NOTE)
            flags |= TEXT_ITALIC;
        // A gone row with a value (#112: a failed request's status) keeps its value column.
        int spans = row->kind == ROW_NOTE || !row->value[0];
        float name_right = spans ? width - 6 : value_x - 6;
        if (name_right > x) {
            list_clip(&out, x, top, name_right - x, PANEL_ROW_HEIGHT);
            list_text(&out, x, baseline, flags, color, row->name, strlen(row->name));
            list_unclip(&out);
        }
        if (!spans) {
            list_clip(&out, value_x, top, width - 6 - value_x, PANEL_ROW_HEIGHT);
            uint32_t value_flags = row->kind == ROW_CODE ? TEXT_MONOSPACE : 0;
            list_text(&out, value_x, baseline, value_flags, row->kind == ROW_EDIT ? 0xFF1A4FB4u : 0xFF3C4043u, row->value, strlen(row->value));
            list_unclip(&out);
        }
    }
    // Where the window sits in the whole walk: a thin bar on the right edge.
    float body = height - PANEL_HEADER_HEIGHT;
    if (sink->total > sink->count && body > 0) {
        float bar_top = PANEL_HEADER_HEIGHT + body * (float)sink->first / (float)sink->total;
        float bar_height = body * (float)sink->count / (float)sink->total;
        list_rect(&out, width - 4, bar_top, 3, bar_height < 6 ? 6 : bar_height, 0xFFBDC1C6u);
    }
    if (sink->total == 0) {
        snprintf(counts, sizeof counts, "no rows");
        list_text(&out, 18, PANEL_HEADER_HEIGHT + 13, TEXT_ITALIC, 0xFF5F6368u, counts, strlen(counts));
    }
    if (out.failed)
        return NULL;
    memcpy(out.bytes + 4, &out.items, 4);
    *length = out.length;
    return out.bytes;
}
