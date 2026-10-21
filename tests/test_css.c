// CSS parsing: rules and declarations, comma lists, !important, custom properties, var()
// detection, @media nesting, skipped at-rules, comments and strings, and recovery from
// broken input (the sheet goes on after a bad rule or declaration).
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "css.h"

static CssStyle style;
static Arena *arena;

static void parse(const char *text)
{
    if (arena)
        arena_destroy(arena);
    arena = arena_create(64 * 1024);
    css_style_init(&style, arena);
    css_parse_sheet(&style, text, strlen(text), CSS_ORIGIN_AUTHOR);
}

static int value_is(uint32_t declaration, CssProperty property, const char *value)
{
    if (declaration >= style.declaration_count)
        return 0;
    const CssDeclaration *found = &style.declarations[declaration];
    int same = found->property == property && found->value_length == strlen(value) && memcmp(found->value, value, found->value_length) == 0;
    if (!same)
        printf("  (declaration %u: %s '%.*s', wanted %s '%s')\n", declaration, css_property_name((CssProperty)found->property),
               (int)found->value_length, found->value, css_property_name(property), value);
    return same;
}

static void test_basics(void)
{
    parse("p { color: red; margin: 0 auto }\n.a, #b > c { display:none!important ; --gap : 4px ; width: var(--w, 10px) }");
    check(style.rule_count == 3 && style.declaration_count == 5, "rules_and_declarations", NULL);
    check(value_is(0, CSS_COLOR, "red") && value_is(1, CSS_MARGIN, "0 auto"), "declaration_values_trimmed", NULL);
    check(value_is(2, CSS_DISPLAY, "none") && style.declarations[2].important, "important", NULL);
    check(style.declarations[3].property == CSS_CUSTOM && style.declarations[3].name_length == 5 &&
              memcmp(style.declarations[3].name, "--gap", 5) == 0 && value_is(3, CSS_CUSTOM, "4px"),
          "custom_property", NULL);
    check(style.declarations[4].has_var && !style.declarations[0].has_var, "var_detected", NULL);
    check(style.rules[1].first_declaration == style.rules[2].first_declaration && style.rules[1].declaration_count == 3,
          "comma_list_shares_declarations", NULL);
    check(style.rules[1].specificity == (1u << 10) && style.rules[2].specificity == (1u << 20 | 1u) && style.rules[0].order < style.rules[1].order &&
              style.rules[1].order < style.rules[2].order,
          "specificity_and_order", NULL);
}

static void test_at_rules_and_comments(void)
{
    parse("/* a { color: blue } */ @charset \"utf-8\"; @import url(x.css);\n"
          "@media (max-width: 600px) { a { color: red } @media print { b { color: blue } } }\n"
          "@font-face { font-family: x; src: url(a) } @keyframes spin { from { color: red } to { color: blue } }\n"
          "@supports (display: grid) { c { display: grid } } @supports not (display: grid) { d { color: red } }\n"
          "e { content: \"/* not a comment */ { }\"; } @layer base { f { color: green } }");
    uint32_t names = 0;
    for (uint32_t index = 0; index < style.rule_count; index++)
        names = names * 10 + (uint32_t)(style.parts[style.compounds[style.complexes[style.rules[index].complex].first_compound].first_part].name[0] - 'a' + 1);
    check(style.rule_count == 5 && names == 12356, "rules_from_media_supports_layer_only", NULL);
    check(style.rules[0].media == 1 && style.rules[1].media == 2 && style.media[2].parent == 1 && style.media[1].length == 18 &&
              memcmp(style.media[1].text, "(max-width: 600px)", 18) == 0 && style.media[2].length == 5,
          "media_nesting", NULL);
    check(value_is(style.rules[3].first_declaration, CSS_CONTENT, "\"/* not a comment */ { }\""), "string_with_comment_and_braces", NULL);
}

// Found by fuzz_css (UBSan): a first selector with no parts copied from a NULL array.
static void test_partless_first_selector(void)
{
    parse("* { color: red } ::before { content: 'x' }");
    check(style.rule_count == 2 && style.compounds[style.complexes[style.rules[0].complex].first_compound].part_count == 0 &&
              style.rules[1].pseudo_element == SELECTOR_PSEUDO_BEFORE,
          "partless_first_selector", NULL);
}

static void test_comments_inside(void)
{
    parse("a/* x */b { color: /* why */ red /* end */ } c { width: 1px /* unclosed");
    check(style.rule_count == 2 && value_is(0, CSS_COLOR, "red") && style.compounds[style.complexes[style.rules[0].complex].first_compound + 1].combinator ==
                                                                            COMBINATOR_DESCENDANT,
          "comments_are_whitespace", NULL);
    check(value_is(1, CSS_WIDTH, "1px"), "unclosed_comment_runs_to_end", NULL);
}

static void test_recovery(void)
{
    // Broken pieces between good rules: each good one must survive.
    parse("a { color: red } b { color } c { : x; width: 5px } } d:unknown { color: red } e { color: blue; ; ; height: 1px }"
          "f { color: red g { color: blue } h { margin: 0 }");
    // b has no valid declaration (no rule); c keeps width; the stray '}' is skipped; d is
    // dropped (bad selector); e keeps two; f's block runs to its brace: "color: red g {
    // color: blue" is one bad declaration... then h survives.
    uint32_t found = 0;
    for (uint32_t index = 0; index < style.rule_count; index++)
        found |= 1u << (style.parts[style.compounds[style.complexes[style.rules[index].complex].first_compound].first_part].name[0] - 'a');
    check((found & 0x1) && !(found & 0x2) && (found & 0x4) && !(found & 0x8) && (found & 0x10), "good_rules_survive_bad_neighbours", NULL);
    check(style.dropped_rules == 1, "bad_selector_counted", NULL);
    parse("a{color:red");
    check(style.rule_count == 1 && value_is(0, CSS_COLOR, "red"), "unclosed_block_runs_to_end", NULL);
    parse("a { color: red !important; b: c; COLOR: Blue ! IMPORTANT }");
    check(style.declaration_count == 2 && style.declarations[0].important && value_is(1, CSS_COLOR, "Blue") && style.declarations[1].important,
          "important_variants_unknown_dropped", NULL);
    parse("<!-- a { color: red } -->");
    check(style.rule_count == 1, "html_comment_tokens_ignored", NULL);
    parse("html, body, div, span, applet, object, iframe, h1, h2, h3, h4, h5, h6, p, blockquote, pre, a, abbr, acronym, address, big,"
          " cite, code, del, dfn, em, img, ins, kbd, q, s, samp, small, strike, strong, sub, sup, tt, var, b, u, i { margin: 0 }");
    check(style.rule_count == 42, "long_selector_list", NULL);
    parse("a, b:unknown { color: red }");
    check(style.rule_count == 0 && style.dropped_rules == 1, "one_bad_selector_drops_the_list", NULL);
    // Hostile: deep nesting, huge counts, NUL bytes, lone quotes.
    char hostile[20000];
    size_t length = 0;
    for (int index = 0; index < 3000; index++)
        hostile[length++] = '{';
    memcpy(hostile + length, "\"unterminated\n'x\0y;;;}}}}@media{@media{@media{", 47);
    length += 47;
    if (arena)
        arena_destroy(arena);
    arena = arena_create(64 * 1024);
    css_style_init(&style, arena);
    check(css_parse_sheet(&style, hostile, length, CSS_ORIGIN_AUTHOR) == 0 && style.rule_count == 0, "hostile_input_no_rules_no_crash", NULL);
}

static void test_inline(void)
{
    if (arena)
        arena_destroy(arena);
    arena = arena_create(64 * 1024);
    css_style_init(&style, arena);
    uint32_t first;
    uint32_t count;
    css_parse_inline(&style, "display: none; color: rgb(1, 2, 3) ; bogus: 1", 46, &first, &count);
    check(first == 0 && count == 2 && value_is(1, CSS_COLOR, "rgb(1, 2, 3)"), "inline_declarations", NULL);
    check(css_property_lookup("Background-Color", 16) == CSS_BACKGROUND_COLOR && css_property_lookup("--x", 3) == CSS_CUSTOM &&
              css_property_lookup("grid-template", 13) == CSS_UNKNOWN,
          "property_lookup", NULL);
}

// #55: a declaration whose value does not parse is dropped at parse time (CSS Syntax
// "consume a declaration" then the property grammar), so an earlier valid one still wins in
// the cascade. Done for the background-* longhands m11 added; var() defers to computed time.
static void test_invalid_background_values(void)
{
    parse("a { background-image: url(x.png); background-image: none, auto; background-position: left right;"
          " background-position: 1% center 2px; background-image: radial-gradient(20px -30px at center, red, blue);"
          " background-image: cross-fade(1px red, green); background-image: var(--image); background-position: inherit }");
    check(style.declaration_count == 3 && value_is(0, CSS_BACKGROUND_IMAGE, "url(x.png)") && value_is(1, CSS_BACKGROUND_IMAGE, "var(--image)") &&
              value_is(2, CSS_BACKGROUND_POSITION, "inherit"),
          "invalid_background_values_dropped", NULL);
    parse("b { background-position: right 11% bottom; background-position: top 17px right 18px; background-position: -2% -3%;"
          " background-position: 0 0, center; background-image: linear-gradient(red, blue), -webkit-linear-gradient(top, red, blue);"
          " background-image: cross-fade(red 1%, cross-fade(red 2%, green)); background-image: light-dark(url(a.png), none);"
          " background-image: image-set(\"a.png\" 1x, url(b.png) 2x); background-image: radial-gradient(red -10px, blue) }");
    check(style.declaration_count == 9, "valid_background_values_kept", NULL);
    if (style.declaration_count != 9) {
        for (uint32_t index = 0; index < style.declaration_count; index++)
            printf("  kept '%.*s'\n", (int)style.declarations[index].value_length, style.declarations[index].value);
    }
}

int main(void)
{
    test_basics();
    test_at_rules_and_comments();
    test_partless_first_selector();
    test_comments_inside();
    test_recovery();
    test_inline();
    test_invalid_background_values();
    arena_destroy(arena);
    return check_summary("css");
}
