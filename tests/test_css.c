// CSS parsing: rules and declarations, comma lists, !important, custom properties, var()
// detection, @media nesting, skipped at-rules, comments and strings, and recovery from
// broken input (the sheet goes on after a bad rule or declaration).
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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

// #125: @supports is evaluated: a property this engine does not know is unsupported, so a
// page's fallback branch applies (Codex's mask-image icons were solid squares).
static void test_supports(void)
{
    parse("@supports (mask-image: none) { a { color: red } }\n"
          "@supports not ((-webkit-mask-image: none) or (mask-image: none)) { b { color: green } }\n"
          "@supports (display: flex) and (gap: 1px) { c { color: green } }\n"
          "@supports (backdrop-filter: blur(2px)) or (-webkit-backdrop-filter: blur(2px)) { d { color: red } }\n"
          "@supports selector(:has(a)) { e { color: green } }\n"
          "@supports (--brand: 1) { f { color: green } }\n"
          "@supports not (display: grid) { g { color: red } }\n"
          "@supports ((display: grid) and (not (mask-image: none))) { h { color: green } }\n");
    uint32_t names = 0;
    for (uint32_t index = 0; index < style.rule_count; index++)
        names = names * 10 + (uint32_t)(style.parts[style.compounds[style.complexes[style.rules[index].complex].first_compound].first_part].name[0] - 'a' + 1);
    char text[32];
    snprintf(text, sizeof text, "%u", names);
    check(names == 23568, "supports_conditions_evaluated", text);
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
              css_property_lookup("mask-image", 10) == CSS_UNKNOWN && css_property_lookup("grid-template", 13) == CSS_GRID_TEMPLATE,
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

// name( repeated depth times around inner, then the closing parentheses. malloc'd.
static char *nested(const char *name, size_t depth, const char *inner)
{
    size_t name_length = strlen(name);
    size_t inner_length = strlen(inner);
    char *value = malloc(depth * (name_length + 2) + inner_length + 1);
    size_t at = 0;
    for (size_t level = 0; level < depth; level++) {
        memcpy(value + at, name, name_length);
        at += name_length;
        value[at++] = '(';
    }
    memcpy(value + at, inner, inner_length);
    at += inner_length;
    for (size_t level = 0; level < depth; level++)
        value[at++] = ')';
    value[at] = 0;
    return value;
}

// css_value_valid(background-image) in a child process whose stack may grow to 1 MB (a
// default non-main thread's) and that an alarm kills after 5 s: a stack overflow or a stall
// fails the check instead of ending the suite. The child exits 0 when the value came back
// invalid within budget_ms, 1 when valid, 2 when too slow.
static int validate_in_child(const char *value, double budget_ms, char *detail, size_t detail_size)
{
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        struct rlimit stack = {1u << 20, 1u << 20};
        setrlimit(RLIMIT_STACK, &stack);
        alarm(5);
        struct timespec started;
        struct timespec finished;
        clock_gettime(CLOCK_MONOTONIC, &started);
        int valid = css_value_valid(CSS_BACKGROUND_IMAGE, value, strlen(value));
        clock_gettime(CLOCK_MONOTONIC, &finished);
        double elapsed_ms = (double)(finished.tv_sec - started.tv_sec) * 1e3 + (double)(finished.tv_nsec - started.tv_nsec) / 1e6;
        _exit(valid ? 1 : elapsed_ms > budget_ms ? 2 : 0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    if (WIFSIGNALED(status))
        snprintf(detail, detail_size, "child killed by signal %d", WTERMSIG(status));
    else
        snprintf(detail, detail_size, "child exit %d (1 valid, 2 over %.0f ms)", WEXITSTATUS(status), budget_ms);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

// F20 (bug hunt m17): background-image validation recursed once per nested image-set() or
// cross-fade() with no bound, and rescanned the rest of the value at every level. 55 KB of
// nesting overflowed a 1 MB stack; 220 KB took seconds on a 16 MB one. Page CSS and
// element.style assignments both reach it. Two levels is what real pages nest.
static void test_deep_background_image_nesting(void)
{
    char detail[96];
    char *value = nested("image-set", 5000, "url(x)");
    check(validate_in_child(value, 100, detail, sizeof detail), "background_image_deep_image_set_returns_invalid", detail);
    free(value);
    value = nested("cross-fade", 5000, "url(x)");
    check(validate_in_child(value, 100, detail, sizeof detail), "background_image_deep_cross_fade_returns_invalid", detail);
    free(value);
    value = nested("image-set", 100000, "url(x)");
    check(validate_in_child(value, 100, detail, sizeof detail), "background_image_validation_bounded_at_100000_levels", detail);
    free(value);
    value = nested("image-set", 8, "url(x)");
    int image_set_valid = css_value_valid(CSS_BACKGROUND_IMAGE, value, strlen(value));
    free(value);
    value = nested("cross-fade", 8, "url(x)");
    int cross_fade_valid = css_value_valid(CSS_BACKGROUND_IMAGE, value, strlen(value));
    free(value);
    check(image_set_valid && cross_fade_valid, "background_image_shallow_nesting_still_valid", NULL);
}

// The class name of the rule at index, as the sheet stores it ("" when the first part is not a class).
static int rule_class_is(uint32_t rule, const char *name)
{
    if (rule >= style.rule_count)
        return 0;
    const SelectorPart *part = &style.parts[style.compounds[style.complexes[style.rules[rule].complex].first_compound].first_part];
    int same = part->kind == SELECTOR_CLASS && part->name_length == strlen(name) && memcmp(part->name, name, part->name_length) == 0;
    if (!same)
        printf("  (rule %u: kind %u '%.*s', wanted class '%s')\n", rule, part->kind, (int)part->name_length, part->name, name);
    return same;
}

// #100: escaped selectors keep their rules (Tailwind's .md\:flex; kagi's
// .font-\[Arial\,sans-serif\], whose escaped comma must not split the selector list), and the
// decoded names outlive the parse: they are copied into the style's arena, not left in the
// stack SelectorList css.c parsed them into.
static void test_escaped_selectors(void)
{
    parse(".md\\:flex { display: flex } .font-\\[Arial\\,sans-serif\\] { color: red } .a\\{b { color: blue } .w-1\\/2, .x { width: 50% }"
          " .q\\\"r { color: green } p { margin: 0 }");
    check(style.dropped_rules == 0, "escaped_selectors_not_dropped", NULL);
    char count[32];
    snprintf(count, sizeof count, "%u rules", style.rule_count);
    check(style.rule_count == 7, "escaped_selector_rule_count", count);
    check(rule_class_is(0, "md:flex") && rule_class_is(1, "font-[Arial,sans-serif]") && rule_class_is(2, "a{b") && rule_class_is(3, "w-1/2") &&
              rule_class_is(4, "x") && rule_class_is(5, "q\"r"),
          "escaped_class_names_decoded", NULL);
    check(style.declaration_count >= 6 && value_is(1, CSS_COLOR, "red") && value_is(2, CSS_COLOR, "blue") && value_is(4, CSS_COLOR, "green"),
          "escaped_selector_blocks_intact", NULL);
}

int main(void)
{
    test_basics();
    test_at_rules_and_comments();
    test_supports();
    test_partless_first_selector();
    test_comments_inside();
    test_recovery();
    test_inline();
    test_invalid_background_values();
    test_deep_background_image_nesting();
    test_escaped_selectors();
    arena_destroy(arena);
    return check_summary("css");
}
