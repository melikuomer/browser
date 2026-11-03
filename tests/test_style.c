// The cascade and computed styles: colors, lengths and calc(), media queries at a phone's
// 412 px, specificity / order / !important / style attribute, inheritance, custom
// properties with var() and fallbacks, the user-agent sheet's defaults, and ::before /
// ::after content.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "style.h"

static MediaEnvironment phone = {412, 780, 2.625f};

static Document *page(const char *html)
{
    Document *document = html_parse(html, strlen(html));
    style_compute(document, &phone);
    return document;
}

static uint32_t by_id(Document *document, const char *id)
{
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t length;
        const char *value = document_attribute(document, node, "id", &length);
        if (value && length == strlen(id) && memcmp(value, id, length) == 0)
            return node;
    }
    return NODE_NONE;
}

static const ComputedStyle *of(Document *document, const char *id)
{
    return style_of(document, by_id(document, id));
}

static int near(float actual, float expected)
{
    return fabsf(actual - expected) < 0.01f;
}

static void test_colors(void)
{
    static const struct {
        const char *text;
        uint32_t argb;
    } cases[] = {
        {"red", 0xFFFF0000}, {"#0f0", 0xFF00FF00}, {"#0000ff80", 0x800000FF}, {"#ABCDEF", 0xFFABCDEF}, {"rgb(1, 2, 3)", 0xFF010203},
        {"rgba(255,0,0,0.5)", 0x80FF0000}, {"rgb(100% 0% 0% / 50%)", 0x80FF0000}, {"hsl(120, 100%, 50%)", 0xFF00FF00},
        {"transparent", 0}, {"RebeccaPurple", 0xFF663399}, {" #fff ", 0xFFFFFFFF},
    };
    int all = 1;
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        uint32_t argb = 1;
        if (!style_parse_color(cases[index].text, strlen(cases[index].text), &argb) || argb != cases[index].argb) {
            printf("  (%s -> %08x, wanted %08x)\n", cases[index].text, argb, cases[index].argb);
            all = 0;
        }
    }
    check(all, "colors", NULL);
    uint32_t ignored;
    check(!style_parse_color("#12", 3, &ignored) && !style_parse_color("blurple", 7, &ignored) && !style_parse_color("rgb(1,2)", 8, &ignored),
          "bad_colors_rejected", NULL);
}

static void test_media(void)
{
    static const struct {
        const char *query;
        int matches;
    } cases[] = {
        {"(max-width: 600px)", 1}, {"(min-width: 768px)", 0}, {"screen and (max-width: 991px)", 1}, {"print", 0}, {"not print", 1},
        {"only screen and (min-width: 400px) and (max-width: 420px)", 1}, {"(orientation: portrait)", 1}, {"(prefers-color-scheme: dark)", 0},
        {"(prefers-color-scheme: light)", 1}, {"(hover: none)", 1}, {"(hover: hover)", 0}, {"(pointer: coarse)", 1},
        {"(min-resolution: 2dppx)", 1}, {"(min-resolution: 300dpi)", 0}, {"print, (max-width: 500px)", 1}, {"(max-width: 25em)", 0},
        {"(max-width: 30em)", 1}, {"(unknown-feature: 1)", 0}, {"(-webkit-min-device-pixel-ratio: 2)", 1}, {"all", 1},
    };
    int all = 1;
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        if (style_media_matches(cases[index].query, strlen(cases[index].query), &phone) != cases[index].matches) {
            printf("  (%s should %s)\n", cases[index].query, cases[index].matches ? "match" : "not match");
            all = 0;
        }
    }
    check(all, "media_queries_at_412px", NULL);
    // Range syntax (Media Queries 4): what minifiers such as lightningcss emit, and all of
    // GitHub's breakpoints. Unsupported, every one of them silently never matched.
    static const struct {
        const char *query;
        int matches;
    } ranges[] = {
        {"(width<=767px)", 1}, {"(width>=1012px)", 0}, {"(width < 412px)", 0}, {"(width <= 412px)", 1}, {"(width > 400px)", 1},
        {"(768px<=width<=1011px)", 0}, {"(400px < width < 500px)", 1}, {"(500px > width)", 1}, {"(height>=700px)", 1},
        {"(width>=768px) and (width<=1011px)", 0}, {"not (width<=460px)", 0}, {"(width = 412px)", 1},
    };
    all = 1;
    for (size_t index = 0; index < sizeof ranges / sizeof ranges[0]; index++) {
        if (style_media_matches(ranges[index].query, strlen(ranges[index].query), &phone) != ranges[index].matches) {
            printf("  (%s should %s)\n", ranges[index].query, ranges[index].matches ? "match" : "not match");
            all = 0;
        }
    }
    check(all, "media_range_syntax_at_412px", NULL);
}

// The background shorthand sets every background longhand: a color it does not name is
// transparent, and an image it cannot draw (gradients, url()) must not leave an earlier
// rule's color behind, nor have a color stop inside it read as the background color.
static void test_background_shorthand(void)
{
    Document *document = page("<style>div { background-color: #000 } .g { background: linear-gradient(90deg, #fffffff2 0%, #ffffff91 300%) }"
                              ".u { background: url(a.png) no-repeat } .c { background: #ff0000 url(a.png) } .z { background: 0 0 }"
                              ".r { background: radial-gradient(#000 10%, #e1a6ff 20% 30%) }</style>"
                              "<div id=g class=g>g</div><div id=u class=u>u</div><div id=c class=c>c</div><div id=z class=z>z</div>"
                              "<div id=r class=r>r</div><div id=k>k</div>");
    check(of(document, "g")->background_color == 0, "background_gradient_resets_color", NULL);
    check(of(document, "u")->background_color == 0, "background_url_resets_color", NULL);
    check(of(document, "c")->background_color == 0xFFFF0000, "background_color_beside_image_kept", NULL);
    check(of(document, "z")->background_color == 0, "background_position_only_resets_color", NULL);
    check(of(document, "r")->background_color == 0, "background_color_stop_not_taken", NULL);
    check(of(document, "k")->background_color == 0xFF000000, "background_color_longhand", NULL);
    document_destroy(document);
}

// The common reset "html { box-sizing: border-box } *, ::before, ::after { box-sizing:
// inherit }" (Google's sign-in page): inherit was ignored for box-sizing, so every width:
// 100% box with padding came out wider than its container.
static void test_box_sizing_inherit(void)
{
    Document *document = page("<style>html { box-sizing: border-box } *, :after, :before { box-sizing: inherit } .c { box-sizing: content-box }"
                              "</style><div id=a><p id=b>b</p></div><div class=c><p id=d>d</p></div>");
    check(of(document, "a")->border_box == 1 && of(document, "b")->border_box == 1, "box_sizing_inherit", NULL);
    check(of(document, "d")->border_box == 0, "box_sizing_inherit_from_content_box", NULL);
    document_destroy(document);
}

static void test_cascade(void)
{
    Document *document = page("<style>"
                              "p { color: red } .x { color: green } #y { color: blue } p.x { color: purple }"
                              "p { margin: 1px } p { margin: 2px }"
                              ".imp { color: red !important } #imp { color: blue }"
                              "@media (max-width: 600px) { .m { display: none } } @media (min-width: 900px) { .n { display: none } }"
                              "</style>"
                              "<p id=a>a</p><p id=b class=x>b</p><p id=y class=x>c</p><p id=imp class=imp style='color: lime'>d</p>"
                              "<p id=inl style='color: #123456'>e</p><div id=m class=m>m</div><div id=n class=n>n</div>");
    check(of(document, "a")->color == 0xFFFF0000, "type_selector", NULL);
    check(of(document, "b")->color == 0xFF800080, "more_specific_wins", NULL);
    check(of(document, "y")->color == 0xFF0000FF, "id_beats_classes", NULL);
    check(near(of(document, "a")->margin[SIDE_TOP].px, 2), "later_rule_wins_at_equal_specificity", NULL);
    check(of(document, "imp")->color == 0xFFFF0000, "important_beats_id_and_inline", NULL);
    check(of(document, "inl")->color == 0xFF123456, "inline_beats_rules", NULL);
    check(of(document, "m")->display == STYLE_DISPLAY_NONE && of(document, "n")->display == STYLE_DISPLAY_BLOCK, "media_rules", NULL);
    document_destroy(document);
}

// Style sharing: elements with the same parent style, matched rules, hint text and no style
// attribute share one stored style; anything that tells them apart must keep them apart.
static void test_style_sharing(void)
{
    Document *document = page("<style>li { color: red } .x { color: green } li:first-child { color: blue }"
                              "li.x + li { color: lime } *, ::before, ::after { box-sizing: border-box }"
                              ".q::before { content: 'Q' }</style>"
                              "<ul><li id=a>a<li id=b>b<li id=c>c<li id=d class=x>d<li id=e>e<li id=f>f"
                              "<li id=g class=q>g<li id=h style='color: #010203'>h<li id=i style='color: #010203'>i</ul>"
                              "<table><tr><td id=t1 bgcolor=red>1<td id=t2 bgcolor=blue>2<td id=t3 bgcolor=red>3</table>");
    check(of(document, "a")->color == 0xFF0000FF && of(document, "b")->color == 0xFFFF0000 && of(document, "d")->color == 0xFF008000 &&
              of(document, "e")->color == 0xFF00FF00 && of(document, "f")->color == 0xFFFF0000,
          "sharing_keeps_different_matches_apart", NULL);
    check(of(document, "b") == of(document, "c") && of(document, "b") == of(document, "f"), "identical_siblings_share", NULL);
    const char *content = NULL;
    size_t content_length = 0;
    check(style_pseudo(document, by_id(document, "g"), 0, &content, &content_length) && content_length == 1 && content[0] == 'Q' &&
              !style_pseudo(document, by_id(document, "f"), 0, &content, &content_length),
          "pseudo_content_not_shared_away", NULL);
    check(of(document, "h")->color == 0xFF010203 && of(document, "i")->color == 0xFF010203, "same_style_attribute_parsed_once_applies_twice",
          NULL);
    check(of(document, "t1")->background_color == 0xFFFF0000 && of(document, "t2")->background_color == 0xFF0000FF &&
              of(document, "t1") == of(document, "t3"),
          "hints_tell_apart_and_share", NULL);
    uint32_t elements = 0;
    for (uint32_t node = 0; node < document->node_count; node++)
        elements += document->nodes[node].kind == NODE_ELEMENT;
    check(style_unique_count(document) < elements, "fewer_styles_than_elements", NULL);
    document_destroy(document);
}

// Sheets are parsed with comments blanked in place in the page's own copy of the text: the
// DOM's <style> text keeps its comments, and "/*" inside a string is not a comment.
static void test_comments_in_place(void)
{
    Document *document = page("<style>p::before { content: '/* kept */' } /* gone { } */ p { color: red }</style><p id=p>x</p>");
    const char *content = NULL;
    size_t content_length = 0;
    check(of(document, "p")->color == 0xFFFF0000 && style_pseudo(document, by_id(document, "p"), 0, &content, &content_length) &&
              content_length == 10 && memcmp(content, "/* kept */", 10) == 0,
          "comment_in_string_kept", NULL);
    uint32_t style_element = NODE_NONE;
    for (uint32_t node = 0; node < document->node_count; node++) {
        if (document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == TAG_STYLE)
            style_element = node;
    }
    size_t length = 0;
    char *text = document_text_content(document, style_element, &length);
    check(text && memmem(text, length, "/* gone { } */", 14) != NULL, "dom_style_text_untouched", NULL);
    document_release(document, text);
    document_destroy(document);
}

static void test_inheritance_units_calc(void)
{
    Document *document = page("<style>"
                              "html { font-size: 20px } div { font-size: 2em; color: green; margin-left: 1rem; width: calc(100% - 2 * 10px) }"
                              "span { font-size: 50%; padding: 1em 2em; height: 10vh; max-width: none; min-width: 3vw }"
                              "b { font-weight: bolder; line-height: 1.5 } i { line-height: 20px } u { letter-spacing: 0.1em }"
                              "</style>"
                              "<div id=d><span id=s><b id=b>x</b><i id=i>y</i><u id=u>z</u></span></div>");
    const ComputedStyle *div = of(document, "d");
    const ComputedStyle *span = of(document, "s");
    check(near(div->font_size, 40) && div->color == 0xFF008000, "em_against_parent_and_color_inherits", NULL);
    check(near(div->margin[SIDE_LEFT].px, 20), "rem_against_root", NULL);
    check(div->width.kind == LENGTH_FIXED && near(div->width.percent, 100) && near(div->width.px, -20), "calc_keeps_percent_and_px", NULL);
    check(near(span->font_size, 20) && span->color == 0xFF008000, "percent_font_size_and_inherited_color", NULL);
    check(near(span->padding[SIDE_TOP].px, 20) && near(span->padding[SIDE_RIGHT].px, 40) && near(span->padding[SIDE_LEFT].px, 40),
          "padding_shorthand_em", NULL);
    check(near(span->height.px, 78) && span->max_width.kind == LENGTH_NONE && near(span->min_width.px, 412 * 0.03f), "viewport_units", NULL);
    check(of(document, "b")->font_weight == 700 && near(of(document, "b")->line_height, 30), "bolder_and_unitless_line_height", NULL);
    check(near(of(document, "i")->line_height, 20) && near(of(document, "u")->letter_spacing, 2), "line_height_px_and_letter_spacing_em", NULL);
    document_destroy(document);
}

static void test_custom_properties(void)
{
    Document *document = page("<style>"
                              ":root { --main: #ff0000; --gap: 8px; --double: calc(var(--gap) * 2) }"
                              ".card { --main: rgb(0, 0, 255); color: var(--main); margin: var(--gap) var(--double) }"
                              ".fallback { color: var(--missing, green); padding: var(--missing) }"
                              ".nested { color: var(--missing, var(--main)) } .cycle { --a: var(--b); --b: var(--a); color: var(--a, blue) }"
                              "</style>"
                              "<div id=root><div id=card class=card><p id=inner style='background-color: var(--main)'>x</p></div>"
                              "<p id=fallback class=fallback>y</p><p id=nested class=nested>z</p><p id=cycle class=cycle>w</p></div>");
    const ComputedStyle *card = of(document, "card");
    check(card->color == 0xFF0000FF && near(card->margin[SIDE_TOP].px, 8) && near(card->margin[SIDE_RIGHT].px, 16), "var_and_calc_of_var", NULL);
    check(of(document, "inner")->background_color == 0xFF0000FF, "custom_property_inherits", NULL);
    check(of(document, "fallback")->color == 0xFF008000 && near(of(document, "fallback")->padding[SIDE_TOP].px, 0), "fallback_and_invalid_var",
          NULL);
    check(of(document, "nested")->color == 0xFFFF0000, "nested_fallback_var", NULL);
    check(of(document, "cycle")->color == 0xFF0000FF || of(document, "cycle")->color == 0xFF000000, "cycle_does_not_hang", NULL);
    document_destroy(document);
}

// Chains long enough to be indexed (style.c CUSTOM_INDEX_RUN): 100 names on one ancestor,
// 40 more plus an override on the child (a second index on top of the first), and a
// grandchild that adds one. The nearest declaration must win at every depth.
static void test_custom_property_index(void)
{
    static char html[16384];
    size_t used = 0;
    used += (size_t)snprintf(html + used, sizeof html - used, "<style>.big {");
    for (int index = 0; index < 100; index++)
        used += (size_t)snprintf(html + used, sizeof html - used, " --p%d: %dpx;", index, index);
    used += (size_t)snprintf(html + used, sizeof html - used, " margin-top: var(--p7) } .mid { --p5: 55px;");
    for (int index = 0; index < 40; index++)
        used += (size_t)snprintf(html + used, sizeof html - used, " --q%d: %dpx;", index, 200 + index);
    used += (size_t)snprintf(html + used, sizeof html - used,
                             " margin-top: var(--p5) } .leaf { --q3: 9px; margin-top: var(--p5); margin-left: var(--p99);"
                             " margin-right: var(--q39); margin-bottom: var(--q3); padding-top: var(--nothing, 3px) }"
                             ".far { margin-top: var(--p1); margin-left: var(--q0) }</style>"
                             "<div id=big class=big><div id=mid class=mid><p id=leaf class=leaf>x</p></div><p id=far class=far>y</p></div>");
    Document *document = page(html);
    check(near(of(document, "big")->margin[SIDE_TOP].px, 7), "custom_index_own_chain", NULL);
    check(near(of(document, "mid")->margin[SIDE_TOP].px, 55), "custom_index_override_above_index", NULL);
    const ComputedStyle *leaf = of(document, "leaf");
    check(near(leaf->margin[SIDE_TOP].px, 55) && near(leaf->margin[SIDE_LEFT].px, 99) && near(leaf->margin[SIDE_RIGHT].px, 239) &&
              near(leaf->margin[SIDE_BOTTOM].px, 9) && near(leaf->padding[SIDE_TOP].px, 3),
          "custom_index_nearest_wins_through_two_indexes", NULL);
    const ComputedStyle *far = of(document, "far");
    check(near(far->margin[SIDE_TOP].px, 1) && near(far->margin[SIDE_LEFT].px, 0), "custom_index_sibling_does_not_see_cousin", NULL);
    document_destroy(document);
}

static void test_user_agent_and_pseudo(void)
{
    Document *document = page("<style>.q::before { content: \"\\201C\" } .q::after { content: '!' ' end'; color: red } "
                              ".none::before { content: none }</style>"
                              "<h1 id=h>t</h1><p id=p>p</p><a id=a href=/x>l</a><a id=plain>n</a><ul id=ul><li id=li>i</li></ul>"
                              "<pre id=pre>c</pre><b id=b>b</b><p id=q class=q>q</p><p id=hidden hidden>h</p><p id=none class=none>n</p>");
    check(near(of(document, "h")->font_size, 32) && of(document, "h")->font_weight == 700 && near(of(document, "h")->margin[SIDE_TOP].px, 32 * 0.67f),
          "ua_h1", NULL);
    check(near(of(document, "p")->margin[SIDE_TOP].px, 16) && of(document, "p")->display == STYLE_DISPLAY_BLOCK, "ua_paragraph", NULL);
    check(of(document, "a")->color == 0xFF0000EE && (of(document, "a")->decoration & DECORATION_UNDERLINE) && of(document, "plain")->color == 0xFF000000,
          "ua_link_only_with_href", NULL);
    check(near(of(document, "ul")->padding[SIDE_LEFT].px, 40) && of(document, "li")->display == STYLE_DISPLAY_LIST_ITEM, "ua_lists", NULL);
    check(of(document, "pre")->family == FAMILY_MONOSPACE && of(document, "pre")->white_space == WHITE_SPACE_PRE && near(of(document, "pre")->font_size, 13),
          "ua_pre", NULL);
    check(of(document, "hidden")->display == STYLE_DISPLAY_NONE && of(document, "b")->font_weight == 700, "ua_hidden_and_bold", NULL);
    uint32_t q = by_id(document, "q");
    const char *content;
    size_t length;
    const ComputedStyle *before = style_pseudo(document, q, 0, &content, &length);
    check(before && length == 3 && memcmp(content, "\xE2\x80\x9C", 3) == 0, "before_content_escape", NULL);
    const ComputedStyle *after = style_pseudo(document, q, 1, &content, &length);
    check(after && length == 5 && memcmp(content, "! end", 5) == 0 && after->color == 0xFFFF0000, "after_content_and_style", NULL);
    check(!style_pseudo(document, by_id(document, "none"), 0, &content, &length), "content_none_no_pseudo", NULL);
    check(style_of(document, document->nodes[q].first_child) == of(document, "q"), "text_node_uses_parent_style", NULL);
    char text[64];
    style_value_text(of(document, "h"), CSS_FONT_SIZE, text, sizeof text);
    check(strcmp(text, "32px") == 0, "computed_value_text", text);
    document_destroy(document);
}

static void test_buckets_scale(void)
{
    // 2000 class rules, 500 elements: buckets keep it to the rules each element can match.
    size_t capacity = 2000 * 40 + 500 * 40 + 64;
    char *html = malloc(capacity);
    size_t length = (size_t)sprintf(html, "<style>");
    for (int index = 0; index < 2000; index++)
        length += (size_t)sprintf(html + length, ".c%d{margin-top:%dpx}", index, index % 50);
    length += (size_t)sprintf(html + length, "</style>");
    for (int index = 0; index < 500; index++)
        length += (size_t)sprintf(html + length, "<div class=c%d>x</div>", index * 4);
    Document *document = html_parse(html, length);
    style_compute(document, &phone);
    uint32_t checked = 0;
    int right = 1;
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t class_length;
        const char *name = document_attribute(document, node, "class", &class_length);
        if (!name)
            continue;
        int number = atoi(name + 1);
        right &= near(style_of(document, node)->margin[SIDE_TOP].px, (float)(number % 50));
        checked++;
    }
    check(checked == 500 && right, "class_buckets_match", NULL);
    free(html);
    document_destroy(document);
}

// <link rel=stylesheet> sheets cascade in their document position among <style> elements.
static void test_link_sheets(void)
{
    const char *html = "<link rel=stylesheet href=a.css><style>p { color: green }</style><link rel='preload stylesheet' href=b.css>"
                       "<link rel='alternate stylesheet' href=c.css><p id=p>x</p>";
    Document *document = html_parse(html, strlen(html));
    size_t length;
    char *hrefs = style_link_hrefs(document, &length);
    uint32_t count = 0;
    if (hrefs)
        memcpy(&count, hrefs, 4);
    check(count == 2 && memmem(hrefs, length, "a.css", 5) && memmem(hrefs, length, "b.css", 5) && !memmem(hrefs, length, "c.css", 5),
          "link_hrefs_skip_alternate", NULL);
    document_release(document, hrefs);
    style_set_link_sheet(document, 0, "p { color: red; margin-top: 3px }", 34);   // before the <style>: green wins
    style_set_link_sheet(document, 1, "p { margin-top: 7px }", 21);               // after it: 7px wins
    style_compute(document, &phone);
    check(of(document, "p")->color == 0xFF008000 && near(of(document, "p")->margin[SIDE_TOP].px, 7), "link_sheets_in_document_order", NULL);
    style_set_link_sheet(document, 0, "p { color: blue }", 17);  // late: appended, so it wins
    style_compute(document, &phone);
    check(of(document, "p")->color == 0xFF0000FF, "late_link_sheet_appended", NULL);
    document_destroy(document);
}

// HTML's presentational attributes join the cascade as author rules of zero specificity:
// they beat the UA sheet and lose to every author rule (Hacker News is styled with them).
static void test_presentational_hints(void)
{
    Document *document = page("<body id=body bgcolor=#ff6600 text=#333333>"
                              "<table id=t width='85%' cellpadding=3 cellspacing=0 border=0 align=center>"
                              "<tr id=r bgcolor=#f6f6ef><td id=c bgcolor=red width=18 height=10 align=right valign=top nowrap>x</td>"
                              "<td id=plain>y</td></tr></table>"
                              "<font id=f color=#828282 size=2 face=monospace>f</font><font id=big size=+2>g</font>"
                              "<center><table id=centered width=200><tr><td>z</td></tr></table></center>"
                              "<div id=d align=center>d</div><img id=i width=40 height=30>"
                              "<table id=bordered border=2 cellspacing=4><tr><td id=bc>b</td></tr></table>");
    check(of(document, "body")->background_color == 0xFFFF6600 && of(document, "body")->color == 0xFF333333, "hint_body_bgcolor_text", NULL);
    const ComputedStyle *table = of(document, "t");
    check(table->display == STYLE_DISPLAY_TABLE, "table_display_table", NULL);
    check(table->width.kind == LENGTH_FIXED && near(table->width.percent, 85) && near(table->width.px, 0), "hint_table_width_percent", NULL);
    check(near(table->border_spacing, 0), "hint_cellspacing", NULL);
    check(table->margin[SIDE_LEFT].kind == LENGTH_AUTO && table->margin[SIDE_RIGHT].kind == LENGTH_AUTO, "hint_table_align_center", NULL);
    check(of(document, "r")->background_color == 0xFFF6F6EF, "hint_row_bgcolor", NULL);
    const ComputedStyle *cell = of(document, "c");
    check(cell->background_color == 0xFFFF0000 && near(cell->width.px, 18) && near(cell->height.px, 10), "hint_cell_bgcolor_size", NULL);
    check(cell->text_align == TEXT_ALIGN_RIGHT && cell->vertical_align == VALIGN_TOP && cell->white_space == WHITE_SPACE_NOWRAP,
          "hint_cell_align_valign_nowrap", NULL);
    check(near(cell->padding[SIDE_LEFT].px, 3) && near(of(document, "plain")->padding[SIDE_TOP].px, 3), "hint_cellpadding_beats_ua", NULL);
    check(of(document, "plain")->vertical_align == VALIGN_MIDDLE, "ua_cell_valign_middle", NULL);
    const ComputedStyle *font = of(document, "f");
    check(font->color == 0xFF828282 && near(font->font_size, 13) && font->family == FAMILY_MONOSPACE, "hint_font_color_size_face", NULL);
    check(near(of(document, "big")->font_size, 24), "hint_font_relative_size", NULL);
    check(of(document, "centered")->margin[SIDE_LEFT].kind == LENGTH_AUTO, "center_centers_tables", NULL);
    check(of(document, "d")->text_align == TEXT_ALIGN_CENTER, "hint_div_align", NULL);
    check(near(of(document, "i")->width.px, 40) && near(of(document, "i")->height.px, 30), "hint_img_size", NULL);
    check(near(of(document, "bordered")->border_width[SIDE_TOP], 2) && near(of(document, "bordered")->border_spacing, 4) &&
          near(of(document, "bc")->border_width[SIDE_LEFT], 1), "hint_table_border", NULL);
    document_destroy(document);
    document = page("<style>td { background-color: blue; padding: 7px } .w { width: 5px }</style>"
                    "<table cellpadding=3><tr><td id=c bgcolor=red class=w width=18>x</td></tr></table>");
    check(of(document, "c")->background_color == 0xFF0000FF && near(of(document, "c")->padding[SIDE_TOP].px, 7) && near(of(document, "c")->width.px, 5),
          "author_rules_beat_hints", NULL);
    document_destroy(document);
    // No history: :visited never matches (Hacker News lists a:visited after a:link, and
    // every title went grey while it matched like :link).
    document = page("<style>a:link { color: #000000 } a:visited { color: #828282 }</style><a id=a href=x>t</a>");
    check(of(document, "a")->color == 0xFF000000, "visited_never_matches", NULL);
    document_destroy(document);
}

// Incremental restyle (style_invalidate_node): after any series of DOM changes, the styles a
// partial restyle leaves must equal what a full restyle computes, and a change deep in a
// big list must restyle only around it.
static uint32_t random_state = 12345;
static uint32_t next_random(void)
{
    random_state = random_state * 1103515245u + 12345u;
    return random_state >> 8;
}

// Every connected element's style as text (a few properties each, plus ::before content).
static char *snapshot(Document *document, size_t *length)
{
    static const CssProperty properties[] = {CSS_DISPLAY, CSS_COLOR, CSS_FONT_SIZE, CSS_MARGIN_LEFT, CSS_BACKGROUND_COLOR,
                                             CSS_FONT_WEIGHT, CSS_PADDING_LEFT};
    size_t capacity = 1 << 20;
    char *text = malloc(capacity);
    size_t used = 0;
    for (uint32_t node = 0; node < document->node_count; node++) {
        if (document->nodes[node].kind != NODE_ELEMENT || !document_is_connected(document, node))
            continue;
        const ComputedStyle *style = style_of(document, node);
        used += (size_t)snprintf(text + used, capacity - used, "%u:", node);
        for (size_t index = 0; style && index < sizeof properties / sizeof properties[0]; index++) {
            char value[96];
            if (style_value_text(style, properties[index], value, sizeof value))
                used += (size_t)snprintf(text + used, capacity - used, "%s,", value);
        }
        const char *content = NULL;
        size_t content_length = 0;
        if (style_pseudo(document, node, 0, &content, &content_length))
            used += (size_t)snprintf(text + used, capacity - used, "before=%.*s", (int)content_length, content);
        used += (size_t)snprintf(text + used, capacity - used, "\n");
        if (used > capacity - 512)
            break;
    }
    *length = used;
    return text;
}

static void restyle_matches_full(const char *name, const char *css)
{
    char html[16384];
    size_t used = (size_t)snprintf(html, sizeof html, "<style>%s</style><div id=app class=app><ul id=list>", css);
    for (int index = 0; index < 60; index++)
        used += (size_t)snprintf(html + used, sizeof html - used, "<li class='item%s'><span>%d</span><b>x</b></li>",
                                 index % 3 == 0 ? " done" : "", index);
    snprintf(html + used, sizeof html - used, "</ul><p id=footer>end</p></div>");
    Document *document = page(html);
    uint32_t list = by_id(document, "list");
    int all_equal = 1;
    for (int round = 0; round < 60 && all_equal; round++) {
        // One to three random changes, then a (partial) restyle.
        int changes = 1 + (int)(next_random() % 3);
        for (int change = 0; change < changes; change++) {
            uint32_t children[512];
            uint32_t count = 0;
            for (uint32_t child = document->nodes[list].first_child; child != NODE_NONE && count < 512; child = document->nodes[child].next_sibling)
                children[count++] = child;
            uint32_t pick = count ? children[next_random() % count] : NODE_NONE;
            switch (next_random() % 5) {
            case 0:
                if (pick != NODE_NONE) {
                    int done = next_random() % 2;
                    document_set_attribute(document, pick, "class", 5, done ? "item done" : "item", done ? 9 : 4);
                }
                break;
            case 1: {
                uint32_t made = document_add_node(document, NODE_ELEMENT, TAG_LI, NULL, 0);
                document_set_attribute(document, made, "class", 5, "item", 4);
                document_insert_before(document, list, made, pick);
                break;
            }
            case 2:
                if (pick != NODE_NONE && count > 3)
                    document_remove_child(document, pick);
                break;
            case 3:
                {
                    int dark = next_random() % 2;
                    document_set_attribute(document, by_id(document, "app"), "class", 5, dark ? "app dark" : "app", dark ? 8 : 3);
                }
                break;
            default:
                if (pick != NODE_NONE)
                    document_set_text_content(document, pick, "text", 4);
                break;
            }
        }
        style_compute(document, &phone);
        size_t partial_length;
        char *partial = snapshot(document, &partial_length);
        style_invalidate(document);
        style_compute(document, &phone);
        size_t full_length;
        char *full = snapshot(document, &full_length);
        if (partial_length != full_length || memcmp(partial, full, full_length) != 0) {
            all_equal = 0;
            printf("  (round %d: partial and full restyle differ)\n", round);
        }
        free(partial);
        free(full);
    }
    check(all_equal, name, NULL);
    document_destroy(document);
}

static void test_incremental_restyle(void)
{
    restyle_matches_full("partial_equals_full_descendant_rules",
                         ".app .item { color: rgb(1, 2, 3) } .app.dark .item { color: rgb(9, 9, 9) } li:first-child { margin-left: 5px }"
                         " li:nth-child(2n) { padding-left: 3px } .done span { font-weight: 700 } ul > li > b { font-size: 20px }"
                         " .item::before { content: 'o' } .done::before { content: 'x' } li:empty { display: none }");
    restyle_matches_full("partial_equals_full_sibling_rules",
                         ".item + .done { color: rgb(4, 5, 6) } .done ~ .item b { background-color: rgb(7, 8, 9) } .done { margin-left: 2px }");
    // A change deep in a long list restyles only that list item, not the page.
    char html[65536];
    size_t used = (size_t)snprintf(html, sizeof html, "<style>.item { color: red } .item.done { color: green }</style><ul id=list>");
    for (int index = 0; index < 400 && used < sizeof html - 200; index++)
        used += (size_t)snprintf(html + used, sizeof html - used, "<li class=item id=i%d><span>%d</span></li>", index, index);
    snprintf(html + used, sizeof html - used, "</ul>");
    Document *document = page(html);
    uint32_t total = style_last_restyled(document);
    uint32_t item = by_id(document, "i200");
    document_set_attribute(document, item, "class", 5, "item done", 9);
    style_compute(document, &phone);
    uint32_t partial = style_last_restyled(document);
    char detail[64];
    snprintf(detail, sizeof detail, "%u of %u elements", partial, total);
    check(total > 800 && partial <= 4, "change_restyles_only_its_subtree", detail);
    check(style_of(document, item)->color == 0xFF008000u, "partial_restyle_applied", NULL);
    document_destroy(document);
}

// m8.3: Speedometer's details view: --viewport-width: max(800px, 80vw) inside
// calc(var(--viewport-width) / -2 - 21px). min()/max()/clamp() compare when every argument
// is absolute; with a percentage the first argument stands in (no layout-time comparison).
static void test_min_max_clamp(void)
{
    Document *document = page("<style>"
                              "#a { --w: max(800px, 80vw); margin-left: calc(var(--w) / -2 - 21px); width: var(--w) }"
                              "#b { width: min(100px, 10vw); height: clamp(10px, 50vh, 200px); margin-top: max(1em, 30px) }"
                              "#c { width: min(50%, 300px); padding-left: calc(10px + max(5px, 2px)) }"
                              "</style><div id=a></div><div id=b></div><div id=c></div>");
    const ComputedStyle *a = of(document, "a");
    const ComputedStyle *b = of(document, "b");
    const ComputedStyle *c = of(document, "c");
    check(a && near(a->width.px, 800) && near(a->margin[SIDE_LEFT].px, -421), "max_in_var_in_calc", NULL);
    check(b && near(b->width.px, 41.2f) && near(b->height.px, 200) && near(b->margin[SIDE_TOP].px, 30), "min_clamp_max_absolute", NULL);
    check(c && near(c->width.percent, 50) && near(c->padding[SIDE_LEFT].px, 15), "percent_argument_first_and_nested_max", NULL);
    document_destroy(document);
}

// F8 (bug hunt m17): every restyle pushed the restyled elements' custom-property chains (and,
// past 32 entries, a hash index) into the page arena, which only navigation frees: with 200
// custom properties on :root, each toggle of a class on <html> grew the page by ~13.7 KB, for
// the page's life. The chains now have an arena of their own that full restyles replace.
static void test_custom_chains_reclaimed(void)
{
    static char html[16384];
    size_t used = (size_t)snprintf(html, sizeof html, "<style>:root {");
    for (int index = 0; index < 200; index++)
        used += (size_t)snprintf(html + used, sizeof html - used, " --c%d: %dpx;", index, index);
    used += (size_t)snprintf(html + used, sizeof html - used, " } .on { color: red } div { margin-left: var(--c7) }</style>");
    for (int index = 0; index < 50; index++)
        used += (size_t)snprintf(html + used, sizeof html - used, "<div id=d%d>x</div>", index);
    Document *document = page(html);
    uint32_t root = document_html_element(document);
    // The per-node arrays and style blocks settle in the first restyles (once, not per toggle).
    for (int toggle = 0; toggle < 200; toggle++) {
        document_set_attribute(document, root, "class", 5, (toggle & 1) ? "on" : "off", (toggle & 1) ? 2 : 3);
        style_compute(document, &phone);
    }
    size_t before = document->arena->pushed_bytes;
    for (int toggle = 0; toggle < 1000; toggle++) {
        document_set_attribute(document, root, "class", 5, (toggle & 1) ? "on" : "off", (toggle & 1) ? 2 : 3);
        style_compute(document, &phone);
    }
    size_t page_growth = document->arena->pushed_bytes - before;
    size_t customs = style_custom_bytes(document);
    char detail[96];
    snprintf(detail, sizeof detail, "page arena +%zu bytes over 1000 toggles, chains hold %zu", page_growth, customs);
    check(page_growth + customs < 256 * 1024, "restyle_does_not_grow_page_arena", detail);
    printf("  (%s)\n", detail);
    const ComputedStyle *last = of(document, "d49");
    check(last && near(last->margin[SIDE_LEFT].px, 7) && of(document, "d0")->color == 0xFFFF0000u, "custom_chains_right_after_reclaim", NULL);
    document_destroy(document);
}

// #128: a window resize used to restyle the whole page on every width step (a new MediaEnvironment
// was always a full compute). Now a width change restyles nothing unless a media query result
// flips or a computed value used a viewport unit; then it is the full restyle it was.
static void test_width_change_restyle(void)
{
    MediaEnvironment narrow = {400, 780, 1};
    MediaEnvironment wider = {500, 780, 1};
    MediaEnvironment widest = {900, 780, 1};
    char html[16384];
    size_t used = (size_t)snprintf(html, sizeof html, "<style>p { color: rgb(1, 2, 3) } @media (min-width: 800px) { #a { margin-left: 9px } }</style>");
    for (int index = 0; index < 100; index++)
        used += (size_t)snprintf(html + used, sizeof html - used, "<p id=p%d>x</p>", index);
    snprintf(html + used, sizeof html - used, "<p id=a>a</p>");
    Document *document = page(html);  // computed at the phone's 412 px
    uint32_t first = style_last_restyled(document);
    style_compute(document, &narrow);
    style_compute(document, &wider);
    uint32_t after_width = style_last_restyled(document);
    char detail[96];
    snprintf(detail, sizeof detail, "%u restyled at 500 px (first compute %u)", after_width, first);
    check(first > 100 && after_width == 0, "width_change_without_media_flip_restyles_nothing", detail);
    check(near(style_of(document, by_id(document, "a"))->margin[SIDE_LEFT].px, 0), "width_change_keeps_styles", NULL);
    style_compute(document, &widest);
    snprintf(detail, sizeof detail, "%u restyled at 900 px", style_last_restyled(document));
    check(style_last_restyled(document) > 100 && near(style_of(document, by_id(document, "a"))->margin[SIDE_LEFT].px, 9),
          "media_flip_restyles", detail);
    style_compute(document, &narrow);
    check(near(style_of(document, by_id(document, "a"))->margin[SIDE_LEFT].px, 0), "media_flip_back_restyles", NULL);
    document_destroy(document);
    // A viewport unit anywhere makes every width a full restyle again.
    document = page("<style>#v { margin-left: 10vw } #w { width: calc(50vw - 10px) }</style><p id=v>v</p><div id=w>w</div>");
    style_compute(document, &narrow);
    style_compute(document, &wider);
    snprintf(detail, sizeof detail, "margin %.1f width %.1f", style_of(document, by_id(document, "v"))->margin[SIDE_LEFT].px,
             style_of(document, by_id(document, "w"))->width.px);
    check(near(style_of(document, by_id(document, "v"))->margin[SIDE_LEFT].px, 50) && near(style_of(document, by_id(document, "w"))->width.px, 240),
          "viewport_units_follow_width", detail);
    document_destroy(document);
    // Only vh (marginalia's case): a width change keeps the styles, a height change does not.
    document = page("<style>#h { min-height: 50vh }</style><p id=h>h</p><p>x</p>");
    MediaEnvironment taller = {500, 900, 1};
    style_compute(document, &narrow);
    style_compute(document, &wider);
    uint32_t width_only = style_last_restyled(document);
    style_compute(document, &taller);
    snprintf(detail, sizeof detail, "%u restyled for the width, %u for the height, min-height %.1f", width_only, style_last_restyled(document),
             style_of(document, by_id(document, "h"))->min_height.px);
    check(width_only == 0 && style_last_restyled(document) > 0 && near(style_of(document, by_id(document, "h"))->min_height.px, 450),
          "height_units_ignore_width_changes", detail);
    document_destroy(document);
}

// @scope (deepmind.google, 2026-10-28: its whole design system sits in @scope (abc-bridge) to
// (abc-legacy) { @layer ... }). Skipped whole before, so the hero lost display:block and its
// margin under the transparent header, and the light header text showed on white.
static void test_scope_rule(void)
{
    Document *document = page("<style>@scope (.card) { :scope { color: #00ff00 } p { color: #ff0000 } > b { color: #0000ff } }"
                              "@scope (.box) to (.legacy) { i { color: #ff00ff } }"
                              "@scope (.outer) { @scope (.inner) { u { color: #00ffff } } }</style>"
                              "<div id=card class=card><p id=inside>in</p><b id=direct>b</b><span><b id=deep>b</b></span></div><p id=outside>out</p>"
                              "<div class=box><i id=boxed>i</i><div class=legacy id=limit><i id=past>i</i></div></div><i id=unboxed>i</i>"
                              "<div class=outer><div class=inner><u id=nested>u</u></div></div><div class=inner><u id=lone>u</u></div>");
    check(of(document, "card")->color == 0xFF00FF00, "scope_pseudo_is_the_root", NULL);
    check(of(document, "inside")->color == 0xFFFF0000, "scope_rule_applies_inside", NULL);
    check(of(document, "outside")->color != 0xFFFF0000, "scope_rule_not_outside", NULL);
    check(of(document, "direct")->color == 0xFF0000FF && of(document, "deep")->color != 0xFF0000FF, "scope_relative_child_selector", NULL);
    check(of(document, "boxed")->color == 0xFFFF00FF && of(document, "unboxed")->color != 0xFFFF00FF, "scope_with_limit_applies_above_it", NULL);
    check(of(document, "past")->color != 0xFFFF00FF, "scope_limit_excludes_below", NULL);
    check(of(document, "nested")->color == 0xFF00FFFF && of(document, "lone")->color != 0xFF00FFFF, "nested_scopes", NULL);
    document_destroy(document);
}

// myanimelist.net's consent overlay (#155): Quantcast's CMP says z-index:99999999999999, past
// int32. The float was cast straight to int32_t (undefined; x86 gives INT32_MIN), so the
// overlay painted under the whole page and showed only as a dark band beside it. CSS Values 4
// (numeric ranges): an integer outside the supported range is clamped.
static void test_z_index_clamped(void)
{
    char detail[96];
    Document *document = page("<p id=huge style='z-index:99999999999999'>a</p><p id=low style='z-index:-99999999999999'>b</p>"
                              "<p id=plain style='z-index:7'>c</p>");
    snprintf(detail, sizeof detail, "huge %d (auto %d), low %d, plain %d", (int)of(document, "huge")->z_index,
             (int)of(document, "huge")->z_index_auto, (int)of(document, "low")->z_index, (int)of(document, "plain")->z_index);
    check(!of(document, "huge")->z_index_auto && of(document, "huge")->z_index == INT32_MAX && of(document, "low")->z_index == INT32_MIN &&
              of(document, "plain")->z_index == 7,
          "z_index_out_of_range_clamped", detail);
    document_destroy(document);
}

int main(void)
{
    test_colors();
    test_media();
    test_background_shorthand();
    test_box_sizing_inherit();
    test_cascade();
    test_inheritance_units_calc();
    test_custom_properties();
    test_custom_property_index();
    test_user_agent_and_pseudo();
    test_buckets_scale();
    test_link_sheets();
    test_style_sharing();
    test_comments_in_place();
    test_presentational_hints();
    test_incremental_restyle();
    test_width_change_restyle();
    test_min_max_clamp();
    test_custom_chains_reclaimed();
    test_scope_rule();
    test_z_index_clamped();
    return check_summary("style");
}
