// Text selection over a display list (#133, src/c/text_select.c). Lists are written by hand so
// every position is known: the measure gives every code point half its font size (10 px at 20 px),
// the way a monospace face would.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "layout.h"
#include "text_select.h"

typedef struct ListWriter {
    char bytes[8192];
    size_t length;
    uint32_t items;
} ListWriter;

static void put_u32(ListWriter *writer, uint32_t value)
{
    memcpy(writer->bytes + writer->length, &value, 4);
    writer->length += 4;
}

static void put_f32(ListWriter *writer, float value)
{
    memcpy(writer->bytes + writer->length, &value, 4);
    writer->length += 4;
}

static void list_begin(ListWriter *writer)
{
    writer->length = 0;
    writer->items = 0;
    put_u32(writer, DISPLAY_LIST_MAGIC);
    put_u32(writer, 0);
    put_f32(writer, 800);
    put_f32(writer, 600);
}

static void text(ListWriter *writer, float x, float baseline, float size, const char *string)
{
    uint32_t length = (uint32_t)strlen(string);
    put_u32(writer, DISPLAY_TEXT);
    put_f32(writer, x);
    put_f32(writer, baseline);
    put_f32(writer, size);
    put_u32(writer, 0);
    put_u32(writer, 0xFF000000u);
    put_u32(writer, length);
    memcpy(writer->bytes + writer->length, string, length);
    writer->length += (length + 3) & ~3u;
    writer->items++;
}

static void rect(ListWriter *writer)
{
    put_u32(writer, DISPLAY_RECT);
    for (int index = 0; index < 4; index++)
        put_f32(writer, 0);
    put_u32(writer, 0xFFFFFFFFu);
    put_u32(writer, 0);
    writer->items++;
}

static void layer(ListWriter *writer, uint32_t mode)
{
    put_u32(writer, DISPLAY_LAYER);
    put_u32(writer, mode);
    writer->items++;
}

static float half_em(void *context, uint32_t code_point, uint32_t flags, float size)
{
    (void)context;
    (void)code_point;
    (void)flags;
    return size * 0.5f;
}

static const TextMeasure measure = {half_em, NULL};
static char detail[512];

static int point_is(TextPoint point, uint32_t run, uint32_t offset)
{
    return point.run == run && point.offset == offset;
}

static char *copied(const ListWriter *writer, const TextSelection *selection)
{
    static char out[1024];
    size_t length = text_selection_text(writer->bytes, writer->length, &measure, selection, out, sizeof out - 1);
    out[length < sizeof out - 1 ? length : sizeof out - 1] = 0;
    return out;
}

// Two paragraphs: "Hello world" / "second line" one line apart, then "Next block" 60 px lower.
static void paragraphs(ListWriter *writer)
{
    list_begin(writer);
    rect(writer);
    text(writer, 10, 30, 20, "Hello world");
    text(writer, 10, 54, 20, "second line");
    rect(writer);
    text(writer, 10, 114, 20, "Next block");
}

static void test_hit(void)
{
    ListWriter writer;
    paragraphs(&writer);
    TextPoint point;
    int found = text_point_at(writer.bytes, writer.length, &measure, 10 + 10 * 4 + 6, 25, 0, 0, &point);
    snprintf(detail, sizeof detail, "found %d run %u offset %u", found, point.run, point.offset);
    check(found && point_is(point, 0, 5), "hit_past_glyph_middle_is_after_it", detail);
    found = text_point_at(writer.bytes, writer.length, &measure, 10 + 10 * 4 + 4, 25, 0, 0, &point);
    snprintf(detail, sizeof detail, "found %d run %u offset %u", found, point.run, point.offset);
    check(found && point_is(point, 0, 4), "hit_before_glyph_middle_is_before_it", detail);
    found = text_point_at(writer.bytes, writer.length, &measure, 500, 50, 0, 0, &point);
    snprintf(detail, sizeof detail, "found %d run %u offset %u", found, point.run, point.offset);
    check(found && point_is(point, 1, 11), "hit_right_of_line_is_its_end", detail);
    found = text_point_at(writer.bytes, writer.length, &measure, 0, 70, 0, 0, &point);
    snprintf(detail, sizeof detail, "found %d run %u offset %u", found, point.run, point.offset);
    check(found && point.run == 1 && point.offset == 0, "hit_between_blocks_takes_nearest_line", detail);
    ListWriter empty;
    list_begin(&empty);
    rect(&empty);
    check(!text_point_at(empty.bytes, empty.length, &measure, 5, 5, 0, 0, &point), "hit_without_text_finds_nothing", NULL);
    check(!text_point_at("junk", 4, &measure, 5, 5, 0, 0, &point), "hit_on_garbage_finds_nothing", NULL);
}

static void test_drag_and_copy(void)
{
    ListWriter writer;
    paragraphs(&writer);
    TextSelection selection;
    TextPoint start = {0, 6};
    text_select_unit(writer.bytes, writer.length, start, TEXT_UNIT_CHARACTER, &selection);
    TextPoint end = {1, 6};
    text_select_extend(writer.bytes, writer.length, end, &selection);
    snprintf(detail, sizeof detail, "'%s'", copied(&writer, &selection));
    check(strcmp(copied(&writer, &selection), "world\nsecond") == 0, "drag_across_lines_copies_with_newline", detail);
    // Backwards drag: the same text.
    TextSelection backwards;
    text_select_unit(writer.bytes, writer.length, end, TEXT_UNIT_CHARACTER, &backwards);
    text_select_extend(writer.bytes, writer.length, start, &backwards);
    check(strcmp(copied(&writer, &backwards), "world\nsecond") == 0, "backwards_drag_same_text", copied(&writer, &backwards));
    TextSelection collapsed;
    text_select_unit(writer.bytes, writer.length, start, TEXT_UNIT_CHARACTER, &collapsed);
    check(copied(&writer, &collapsed)[0] == 0, "click_selects_nothing", NULL);
    text_select_all(writer.bytes, writer.length, &selection);
    snprintf(detail, sizeof detail, "'%s'", copied(&writer, &selection));
    check(strcmp(copied(&writer, &selection), "Hello world\nsecond line\nNext block") == 0, "select_all_copies_everything", detail);
    char small[4];
    size_t needed = text_selection_text(writer.bytes, writer.length, &measure, &selection, small, sizeof small);
    check(needed == strlen("Hello world\nsecond line\nNext block") && memcmp(small, "Hell", 4) == 0, "copy_reports_full_length", NULL);
}

static void test_words_and_paragraphs(void)
{
    ListWriter writer;
    paragraphs(&writer);
    TextSelection selection;
    TextPoint inside = {0, 8};
    text_select_unit(writer.bytes, writer.length, inside, TEXT_UNIT_WORD, &selection);
    check(strcmp(copied(&writer, &selection), "world") == 0, "double_click_selects_word", copied(&writer, &selection));
    TextPoint space = {0, 5};
    text_select_unit(writer.bytes, writer.length, space, TEXT_UNIT_WORD, &selection);
    check(strcmp(copied(&writer, &selection), " ") == 0, "double_click_on_space_selects_it", copied(&writer, &selection));
    TextPoint end_of_word = {0, 11};
    text_select_unit(writer.bytes, writer.length, end_of_word, TEXT_UNIT_WORD, &selection);
    check(strcmp(copied(&writer, &selection), "world") == 0, "double_click_at_run_end_takes_last_word", copied(&writer, &selection));
    TextPoint second = {1, 2};
    text_select_unit(writer.bytes, writer.length, second, TEXT_UNIT_PARAGRAPH, &selection);
    snprintf(detail, sizeof detail, "'%s'", copied(&writer, &selection));
    check(strcmp(copied(&writer, &selection), "Hello world\nsecond line") == 0, "triple_click_selects_paragraph", detail);
    TextPoint last = {2, 0};
    text_select_unit(writer.bytes, writer.length, last, TEXT_UNIT_PARAGRAPH, &selection);
    check(strcmp(copied(&writer, &selection), "Next block") == 0, "triple_click_stops_at_block_gap", copied(&writer, &selection));
    // UTF-8: "çay ölçü" double-clicked in the second word takes it whole.
    ListWriter turkish;
    list_begin(&turkish);
    text(&turkish, 0, 20, 20, "\xc3\xa7" "ay \xc3\xb6l\xc3\xa7\xc3\xbc");
    TextPoint middle = {0, 7};
    text_select_unit(turkish.bytes, turkish.length, middle, TEXT_UNIT_WORD, &selection);
    check(strcmp(copied(&turkish, &selection), "\xc3\xb6l\xc3\xa7\xc3\xbc") == 0, "double_click_word_with_non_ascii_letters", NULL);
}

static void test_same_line_runs(void)
{
    // Layout splits a line where the style changes: "a " bold "b" then " c", touching runs.
    ListWriter writer;
    list_begin(&writer);
    text(&writer, 0, 20, 20, "one");
    text(&writer, 30, 20, 20, "two");     // touching "one"
    text(&writer, 100, 20, 20, "three");  // a gap before it (another cell, a float)
    TextSelection selection;
    text_select_all(writer.bytes, writer.length, &selection);
    check(strcmp(copied(&writer, &selection), "onetwo three") == 0, "same_line_runs_joined_gap_is_space", copied(&writer, &selection));
}

static void test_boxes_and_hold(void)
{
    ListWriter writer;
    paragraphs(&writer);
    TextSelection selection;
    TextPoint start = {0, 6};
    text_select_unit(writer.bytes, writer.length, start, TEXT_UNIT_CHARACTER, &selection);
    TextPoint end = {1, 6};
    text_select_extend(writer.bytes, writer.length, end, &selection);
    float boxes[16];
    uint32_t count = text_selection_boxes(writer.bytes, writer.length, &measure, &selection, 0, 0, boxes, 4);
    snprintf(detail, sizeof detail, "count %u box0 %.1f %.1f %.1f %.1f box1 %.1f %.1f %.1f %.1f", count, boxes[0], boxes[1], boxes[2], boxes[3], boxes[4],
             boxes[5], boxes[6], boxes[7]);
    check(count == 2 && fabsf(boxes[0] - 70) < 0.01f && fabsf(boxes[2] - 50) < 0.01f && fabsf(boxes[1] - 12) < 0.01f && fabsf(boxes[3] - 24) < 0.01f &&
              fabsf(boxes[4] - 10) < 0.01f && fabsf(boxes[6] - 60) < 0.01f,
          "boxes_cover_selected_glyphs", detail);
    check(text_selection_holds(writer.bytes, writer.length, &selection), "selection_holds_on_same_list", NULL);
    ListWriter changed;
    list_begin(&changed);
    text(&changed, 10, 30, 20, "Other text!");
    text(&changed, 10, 54, 20, "second line");
    check(!text_selection_holds(changed.bytes, changed.length, &selection), "selection_dropped_when_text_changed", NULL);
    // Text in a fixed layer is in viewport coordinates: at scroll 100 its page y is 100 lower.
    ListWriter fixed;
    list_begin(&fixed);
    layer(&fixed, LAYER_FIXED);
    text(&fixed, 0, 20, 20, "header");
    layer(&fixed, LAYER_SCROLLING);
    text(&fixed, 0, 400, 20, "body");
    TextPoint point;
    int found = text_point_at(fixed.bytes, fixed.length, &measure, 25, 115, 0, 100, &point);
    snprintf(detail, sizeof detail, "found %d run %u offset %u", found, point.run, point.offset);
    check(found && point_is(point, 0, 3), "fixed_layer_text_hit_in_viewport_coordinates", detail);
}

static void test_paint(void)
{
    uint32_t pixels[4 * 4];
    for (int index = 0; index < 16; index++)
        pixels[index] = 0xFFFFFFFFu;
    float box[4] = {1, 1, 2, 1};
    text_paint_boxes(pixels, 4, 4, 4, 1, 0, 0, 0, box, 1, 0x803390FFu);
    // White under 50 % #3390FF: 0x33*128/255 + 255*127/255 and so on.
    uint32_t expected = (255u << 24) | ((0x33u * 128 / 255 + 255u * 127 / 255) << 16) | ((0x90u * 128 / 255 + 255u * 127 / 255) << 8) |
                        (0xFFu * 128 / 255 + 255u * 127 / 255);
    snprintf(detail, sizeof detail, "pixel %08x wanted %08x, outside %08x", pixels[5], expected, pixels[0]);
    check(pixels[5] == expected && pixels[6] == expected && pixels[0] == 0xFFFFFFFFu && pixels[7] == 0xFFFFFFFFu && pixels[9] == 0xFFFFFFFFu,
          "paint_blends_inside_box_only", detail);
    float wild[8] = {NAN, 0, 5, 5, -1e30f, -1e30f, 1e30f, 1e30f};
    text_paint_boxes(pixels, 4, 4, 4, 1, 0, 0, 0, wild, 2, 0x803390FFu);
    check(1, "paint_survives_nan_and_huge_boxes", NULL);
}

int main(void)
{
    test_hit();
    test_drag_and_copy();
    test_words_and_paragraphs();
    test_same_line_runs();
    test_boxes_and_hold();
    test_paint();
    return check_summary("text_select");
}
