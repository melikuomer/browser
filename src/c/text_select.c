// Text selection over a display list (#133): see text_select.h.
#include "text_select.h"

#include <math.h>
#include <string.h>

#include "layout.h"

// One TEXT item as the walk sees it.
typedef struct Run {
    uint32_t ordinal;
    float x;
    float baseline;
    float size;
    uint32_t flags;
    const char *text;
    uint32_t length;
    int fixed;  // inside a LAYER_FIXED stretch: viewport coordinates
} Run;

typedef struct Walk {
    const char *at;
    const char *end;
    uint32_t ordinal;
    int fixed;
} Walk;

static uint32_t read_u32(const char *bytes)
{
    uint32_t value;
    memcpy(&value, bytes, 4);
    return value;
}

static float read_f32(const char *bytes)
{
    float value;
    memcpy(&value, bytes, 4);
    return value;
}

static void walk_begin(Walk *walk, const char *list, size_t length)
{
    walk->at = list && length >= 16 && read_u32(list) == DISPLAY_LIST_MAGIC ? list + 16 : NULL;
    walk->end = list + length;
    walk->ordinal = 0;
    walk->fixed = 0;
}

// The next TEXT item, or 0 at the end (or where the list breaks). Item sizes as layout.h
// describes them; raster.c and the skins' link_at walk the same format.
static int walk_next(Walk *walk, Run *run)
{
    while (walk->at && walk->at + 8 <= walk->end) {
        const char *item = walk->at;
        size_t remaining = (size_t)(walk->end - item);
        uint32_t kind = read_u32(item);
        size_t size = 0;
        switch (kind) {
        case DISPLAY_TEXT: {
            if (remaining < 28)
                return 0;
            uint32_t text_length = read_u32(item + 24);
            if (text_length > remaining - 28)
                return 0;
            size = 28 + (((size_t)text_length + 3) & ~(size_t)3);
            run->ordinal = walk->ordinal++;
            run->x = read_f32(item + 4);
            run->baseline = read_f32(item + 8);
            run->size = read_f32(item + 12);
            run->flags = read_u32(item + 16);
            run->text = item + 28;
            run->length = text_length;
            run->fixed = walk->fixed;
            if (!isfinite(run->x) || !isfinite(run->baseline) || !isfinite(run->size) || run->size < 0)
                run->size = 0;  // drawn nowhere: never hit, still counted so ordinals match
            walk->at = size > remaining ? walk->end : item + size;
            return 1;
        }
        case DISPLAY_RECT:
        case DISPLAY_IMAGE:
            size = 28;
            break;
        case DISPLAY_LINK:
            if (remaining < 24)
                return 0;
            size = 24 + (((size_t)read_u32(item + 20) + 3) & ~(size_t)3);
            break;
        case DISPLAY_CLIP_PUSH:
            size = 20;
            break;
        case DISPLAY_CLIP_POP:
        case DISPLAY_OPACITY:
        case DISPLAY_OPACITY_END:
            size = 8;
            break;
        case DISPLAY_LAYER:
            walk->fixed = read_u32(item + 4) == LAYER_FIXED;
            size = 8;
            break;
        case DISPLAY_PATTERN:
            size = 48;
            break;
        case DISPLAY_PATH:
            if (remaining < 32)
                return 0;
            size = 32 + (size_t)read_u32(item + 28) * 4;
            break;
        case DISPLAY_BORDER:
            size = 88;
            break;
        case DISPLAY_VIDEO:
            size = 36;
            break;
        default:
            return 0;
        }
        if (size > remaining)
            return 0;
        walk->at = item + size;
    }
    return 0;
}

static int find_run(const char *list, size_t length, uint32_t ordinal, Run *run)
{
    Walk walk;
    walk_begin(&walk, list, length);
    while (walk_next(&walk, run)) {
        if (run->ordinal == ordinal)
            return 1;
    }
    return 0;
}

// The code point at text[*position], advancing past it. Malformed bytes come out one at a time
// as U+FFFD, as raster.c draws them.
static uint32_t next_code_point(const char *text, uint32_t length, uint32_t *position)
{
    const unsigned char *bytes = (const unsigned char *)text;
    uint32_t at = *position;
    unsigned char lead = bytes[at];
    uint32_t need = lead < 0x80 ? 0 : (lead & 0xE0) == 0xC0 ? 1 : (lead & 0xF0) == 0xE0 ? 2 : (lead & 0xF8) == 0xF0 ? 3 : 4;
    if (need == 0) {
        *position = at + 1;
        return lead;
    }
    if (need == 4 || at + need >= length) {
        *position = at + 1;
        return 0xFFFD;
    }
    uint32_t code_point = lead & (0x3F >> need);
    for (uint32_t index = 1; index <= need; index++) {
        unsigned char continuation = bytes[at + index];
        if ((continuation & 0xC0) != 0x80) {
            *position = at + 1;
            return 0xFFFD;
        }
        code_point = (code_point << 6) | (continuation & 0x3F);
    }
    *position = at + need + 1;
    return code_point;
}

static float advance_of(const TextMeasure *measure, const Run *run, uint32_t code_point)
{
    if (!measure || !measure->advance)
        return run->size * 0.5f;
    float advance = measure->advance(measure->context, code_point, run->flags, run->size);
    return isfinite(advance) && advance > 0 ? advance : 0;
}

// Width of text[start, end).
static float span_width(const TextMeasure *measure, const Run *run, uint32_t start, uint32_t end)
{
    float width = 0;
    uint32_t position = start;
    while (position < end && position < run->length)
        width += advance_of(measure, run, next_code_point(run->text, run->length, &position));
    return width;
}

// The run's top and bottom: the em box around the baseline, as a line of text occupies it.
static void run_band(const Run *run, float scroll_y, float *top, float *bottom)
{
    float baseline = run->baseline + (run->fixed ? scroll_y : 0);
    *top = baseline - run->size * 0.9f;
    *bottom = baseline + run->size * 0.3f;
}

int text_point_at(const char *list, size_t length, const TextMeasure *measure, float x, float y, float scroll_x, float scroll_y,
                  TextPoint *point)
{
    Walk walk;
    walk_begin(&walk, list, length);
    Run run;
    Run best;
    float best_vertical = INFINITY;
    float best_horizontal = INFINITY;
    float best_left = 0;
    int found = 0;
    while (walk_next(&walk, &run)) {
        if (run.size <= 0 || run.length == 0)
            continue;
        float top;
        float bottom;
        run_band(&run, scroll_y, &top, &bottom);
        float vertical = y < top ? top - y : y > bottom ? y - bottom : 0;
        if (vertical > best_vertical)
            continue;  // measuring only what can still win keeps a mouse move cheap on long pages
        float left = run.x + (run.fixed ? scroll_x : 0);
        float right = left + span_width(measure, &run, 0, run.length);
        float horizontal = x < left ? left - x : x > right ? x - right : 0;
        if (vertical < best_vertical || horizontal < best_horizontal) {
            best = run;
            best_vertical = vertical;
            best_horizontal = horizontal;
            best_left = left;
            found = 1;
        }
    }
    if (!found)
        return 0;
    point->run = best.ordinal;
    // The offset whose glyph edge is nearest x: past a glyph's middle counts as after it.
    float pen = best_left;
    uint32_t position = 0;
    while (position < best.length) {
        uint32_t next = position;
        float advance = advance_of(measure, &best, next_code_point(best.text, best.length, &next));
        if (x < pen + advance * 0.5f)
            break;
        pen += advance;
        position = next;
    }
    point->offset = position;
    return 1;
}

uint32_t text_run_hash(const char *list, size_t length, uint32_t ordinal)
{
    Run run;
    if (!find_run(list, length, ordinal, &run))
        return 0;
    uint32_t hash = 2166136261u;
    for (uint32_t index = 0; index < run.length; index++) {
        hash ^= (unsigned char)run.text[index];
        hash *= 16777619u;
    }
    return hash ? hash : 1;
}

static int is_word_byte(unsigned char byte)
{
    return byte >= 0x80 || (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || byte == '_' ||
           byte == '\'';
}

static int is_continuation(unsigned char byte)
{
    return (byte & 0xC0) == 0x80;
}

// Lines continue a paragraph when the next run is on the same line or the line right below:
// a block's lines sit one line-height apart, while blocks are usually further apart (margins).
static int continues(const Run *before, const Run *after)
{
    float size = before->size > after->size ? before->size : after->size;
    float step = after->baseline - before->baseline;
    return before->fixed == after->fixed && step > -0.5f * size && step < 1.8f * size;
}

void text_select_unit(const char *list, size_t length, TextPoint point, int unit, TextSelection *selection)
{
    Run run;
    if (!find_run(list, length, point.run, &run)) {
        selection->active = 0;
        return;
    }
    uint32_t offset = point.offset < run.length ? point.offset : run.length;
    TextPoint start = {point.run, offset};
    TextPoint end = {point.run, offset};
    if (unit == TEXT_UNIT_WORD && run.length > 0) {
        const unsigned char *bytes = (const unsigned char *)run.text;
        uint32_t at = offset < run.length ? offset : run.length - 1;
        while (at > 0 && is_continuation(bytes[at]))
            at--;
        if (is_word_byte(bytes[at])) {
            uint32_t left = at;
            while (left > 0 && is_word_byte(bytes[left - 1]))
                left--;
            uint32_t right = at;
            while (right < run.length && is_word_byte(bytes[right]))
                right++;
            start.offset = left;
            end.offset = right;
        } else {
            uint32_t next = at;
            next_code_point(run.text, run.length, &next);
            start.offset = at;
            end.offset = next;
        }
    } else if (unit == TEXT_UNIT_PARAGRAPH) {
        // Back to the first run of the paragraph, then forward to its last.
        Walk walk;
        walk_begin(&walk, list, length);
        Run previous;
        Run current;
        int have_previous = 0;
        uint32_t first = point.run;
        while (walk_next(&walk, &current) && current.ordinal <= point.run) {
            if (current.size <= 0)
                continue;
            if (!have_previous || !continues(&previous, &current))
                first = current.ordinal;
            previous = current;
            have_previous = 1;
        }
        Run last = run;
        if (have_previous) {
            while (walk_next(&walk, &current)) {
                if (current.size <= 0)
                    continue;
                if (!continues(&last, &current))
                    break;
                last = current;
            }
        }
        start.run = first;
        start.offset = 0;
        end.run = last.ordinal;
        end.offset = last.length;
    }
    selection->active = 1;
    selection->anchor = start;
    selection->focus = end;
    selection->anchor_hash = text_run_hash(list, length, start.run);
    selection->focus_hash = text_run_hash(list, length, end.run);
}

void text_select_all(const char *list, size_t length, TextSelection *selection)
{
    Walk walk;
    walk_begin(&walk, list, length);
    Run run;
    Run last;
    int any = 0;
    while (walk_next(&walk, &run)) {
        last = run;
        any = 1;
    }
    selection->active = any;
    if (!any)
        return;
    selection->anchor.run = 0;
    selection->anchor.offset = 0;
    selection->focus.run = last.ordinal;
    selection->focus.offset = last.length;
    selection->anchor_hash = text_run_hash(list, length, 0);
    selection->focus_hash = text_run_hash(list, length, last.ordinal);
}

void text_select_extend(const char *list, size_t length, TextPoint focus, TextSelection *selection)
{
    selection->focus = focus;
    selection->focus_hash = text_run_hash(list, length, focus.run);
}

int text_selection_holds(const char *list, size_t length, const TextSelection *selection)
{
    return selection->active && text_run_hash(list, length, selection->anchor.run) == selection->anchor_hash &&
           text_run_hash(list, length, selection->focus.run) == selection->focus_hash;
}

static int point_before(TextPoint left, TextPoint right)
{
    return left.run < right.run || (left.run == right.run && left.offset < right.offset);
}

static void ordered(const TextSelection *selection, TextPoint *start, TextPoint *end)
{
    if (point_before(selection->focus, selection->anchor)) {
        *start = selection->focus;
        *end = selection->anchor;
    } else {
        *start = selection->anchor;
        *end = selection->focus;
    }
}

// The part of run inside [start, end): byte range, 0 when none of it is.
static int run_part(const Run *run, TextPoint start, TextPoint end, uint32_t *from, uint32_t *to)
{
    if (run->ordinal < start.run || run->ordinal > end.run)
        return 0;
    *from = run->ordinal == start.run ? start.offset : 0;
    *to = run->ordinal == end.run ? end.offset : run->length;
    if (*from > run->length)
        *from = run->length;
    if (*to > run->length)
        *to = run->length;
    return *to > *from;
}

size_t text_selection_text(const char *list, size_t length, const TextMeasure *measure, const TextSelection *selection, char *out,
                           size_t capacity)
{
    if (!selection->active)
        return 0;
    TextPoint start;
    TextPoint end;
    ordered(selection, &start, &end);
    Walk walk;
    walk_begin(&walk, list, length);
    Run run;
    Run previous;
    float previous_right = 0;
    int have_previous = 0;
    size_t total = 0;
    while (walk_next(&walk, &run) && run.ordinal <= end.run) {
        uint32_t from;
        uint32_t to;
        if (!run_part(&run, start, end, &from, &to))
            continue;
        if (have_previous) {
            float size = run.size > previous.size ? run.size : previous.size;
            char separator = 0;
            if (fabsf(run.baseline - previous.baseline) > 0.5f * size || run.fixed != previous.fixed)
                separator = '\n';
            else if (run.x - previous_right > 0.15f * size && previous.text[previous.length - 1] != ' ' && run.text[from] != ' ')
                separator = ' ';
            if (separator) {
                if (total < capacity)
                    out[total] = separator;
                total++;
            }
        }
        for (uint32_t index = from; index < to; index++) {
            if (total < capacity)
                out[total] = run.text[index];
            total++;
        }
        previous = run;
        previous.length = to;  // what the separator test looks at is where this part ended
        previous_right = run.x + span_width(measure, &run, 0, to);
        have_previous = 1;
    }
    return total;
}

uint32_t text_selection_boxes(const char *list, size_t length, const TextMeasure *measure, const TextSelection *selection, float scroll_x,
                              float scroll_y, float *boxes, uint32_t capacity)
{
    if (!selection->active)
        return 0;
    TextPoint start;
    TextPoint end;
    ordered(selection, &start, &end);
    Walk walk;
    walk_begin(&walk, list, length);
    Run run;
    uint32_t count = 0;
    while (walk_next(&walk, &run) && run.ordinal <= end.run) {
        uint32_t from;
        uint32_t to;
        if (run.size <= 0 || !run_part(&run, start, end, &from, &to))
            continue;
        if (count < capacity) {
            float left = run.x + (run.fixed ? scroll_x : 0) + span_width(measure, &run, 0, from);
            float top;
            float bottom;
            run_band(&run, scroll_y, &top, &bottom);
            float *box = boxes + (size_t)count * 4;
            box[0] = left;
            box[1] = top;
            box[2] = span_width(measure, &run, from, to);
            box[3] = bottom - top;
        }
        count++;
    }
    return count;
}

void text_paint_boxes(uint32_t *pixels, int32_t width, int32_t height, int32_t stride, float scale, float scroll_x, float scroll_y,
                      int32_t origin_y, const float *boxes, uint32_t count, uint32_t argb)
{
    uint32_t alpha = argb >> 24;
    if (!pixels || alpha == 0)
        return;
    // Premultiplied source over the destination: d = s + d * (255 - a) / 255, per channel.
    uint32_t red = ((argb >> 16) & 0xFF) * alpha / 255;
    uint32_t green = ((argb >> 8) & 0xFF) * alpha / 255;
    uint32_t blue = (argb & 0xFF) * alpha / 255;
    uint32_t keep = 255 - alpha;
    for (uint32_t index = 0; index < count; index++) {
        const float *box = boxes + (size_t)index * 4;
        float left = (box[0] - scroll_x) * scale;
        float top = (box[1] - scroll_y) * scale + (float)origin_y;
        float right = left + box[2] * scale;
        float bottom = top + box[3] * scale;
        if (!(right > 0 && bottom > (float)origin_y && left < (float)width && top < (float)height))
            continue;  // NaN fails these too
        int32_t x0 = left < 0 ? 0 : (int32_t)floorf(left);
        int32_t y0 = top < (float)origin_y ? origin_y : (int32_t)floorf(top);
        int32_t x1 = right > (float)width ? width : (int32_t)ceilf(right);
        int32_t y1 = bottom > (float)height ? height : (int32_t)ceilf(bottom);
        for (int32_t row = y0; row < y1; row++) {
            uint32_t *line = pixels + (size_t)row * (size_t)stride;
            for (int32_t column = x0; column < x1; column++) {
                uint32_t pixel = line[column];
                uint32_t out_alpha = alpha + ((pixel >> 24) * keep) / 255;
                uint32_t out_red = red + (((pixel >> 16) & 0xFF) * keep) / 255;
                uint32_t out_green = green + (((pixel >> 8) & 0xFF) * keep) / 255;
                uint32_t out_blue = blue + ((pixel & 0xFF) * keep) / 255;
                line[column] = (out_alpha << 24) | (out_red << 16) | (out_green << 8) | out_blue;
            }
        }
    }
}
