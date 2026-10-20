// The selector subset over a parsed fixture, no JS: parse errors for everything outside
// the subset, matches for everything inside it, and the deep-tree case that would be
// exponential with naive backtracking.
#include <string.h>
#include <time.h>

#include "check.h"
#include "dom.h"
#include "js_test_util.h"
#include "selector.h"

static const char *fixtures;

static uint32_t count_matches(const Document *document, const char *selector)
{
    SelectorList list;
    if (selector_parse(selector, strlen(selector), &list) != 0)
        return UINT32_MAX;
    uint32_t count = 0;
    for (uint32_t node = 0; node < document->node_count; node++) {
        if (document_is_inclusive_ancestor(document, DOCUMENT_NODE_INDEX, node) && selector_matches(document, &list, node))
            count++;
    }
    return count;
}

static void expect_count(const Document *document, const char *selector, uint32_t expected, const char *name)
{
    uint32_t got = count_matches(document, selector);
    char detail[256];
    snprintf(detail, sizeof detail, "'%s' matched %u, wanted %u", selector, got, expected);
    check(got == expected, name, detail);
}

static int parses(const char *selector)
{
    SelectorList list;
    return selector_parse(selector, strlen(selector), &list) == 0;
}

static void test_parse_errors(void)
{
    static const char *const rejected[] = {
        "", " ", ",", "a,", ",a", "a > ", "> a", "a >> b", "#", ".", "[", "[a=]", "[a%=b]", "a:unknown", "::marker",
        "a::before b", "a::before.x", ":not(a, )", ":has()", ":is(a::before)", ":nth-child(x)", ":nth-child(2n+)", "a + ", "~ a",
        "a!", "[a=\"b\\\"c\"]", "*.", "a..b",
    };
    int all = 1;
    for (size_t index = 0; index < sizeof rejected / sizeof rejected[0]; index++) {
        if (parses(rejected[index])) {
            printf("  (accepted '%s')\n", rejected[index]);
            all = 0;
        }
    }
    check(all, "unsupported_or_malformed_rejected", NULL);
    static const char *const accepted[] = {
        "div", "*", "#main", ".item", "[href]", "[data-role=aside]", "[data-role='aside']", "[data-role=\"aside\"]",
        "div p", "div > p", "ul>li", "  div   p  ", "h1, p", "li.item.done", "div#main.content", "*[id]", "a , b",
        "[a~=b]", "[a^=b]", "[a$='b']", "[a*=b]", "[lang|=en]", "[a=b i]", "a:hover", "a + b", "a ~ b", "a+b~c>d e",
        "::before", "p::after", "a:before", "li:first-child", "li:nth-child(2n+1)", "li:nth-child( -n + 3 )", "li:nth-child(odd)",
        ":not(.x)", "div:not([hidden]):not(.a.b)", ":root", "input:checked", "button:disabled", "a:link", "a:visited", "p:empty",
    };
    all = 1;
    for (size_t index = 0; index < sizeof accepted / sizeof accepted[0]; index++) {
        if (!parses(accepted[index])) {
            printf("  (rejected '%s')\n", accepted[index]);
            all = 0;
        }
    }
    check(all, "subset_accepted", NULL);
    // 17 comma-separated selectors is past SELECTOR_MAXIMUM_COMPLEX.
    check(!parses("a,a,a,a,a,a,a,a,a,a,a,a,a,a,a,a,a"), "too_many_complex_rejected", NULL);
    check(parses("a,a,a,a,a,a,a,a,a,a,a,a,a,a,a,a"), "sixteen_complex_accepted", NULL);
}

static void test_matching(void)
{
    Document *document = parse_fixture(fixtures, "dom_page.html");
    expect_count(document, "p", 2, "tag");
    expect_count(document, "P", 2, "tag_case_insensitive");
    expect_count(document, "#main", 1, "id");
    expect_count(document, "#MAIN", 0, "id_case_sensitive");
    expect_count(document, ".item", 3, "class");
    expect_count(document, ".item.done", 1, "two_classes");
    expect_count(document, "li.done", 1, "tag_and_class");
    expect_count(document, ".big", 1, "class_among_several");
    expect_count(document, "[href]", 1, "attribute_exists");
    expect_count(document, "[data-role=aside]", 1, "attribute_equals");
    expect_count(document, "[DATA-ROLE='aside']", 1, "attribute_name_case_insensitive");
    expect_count(document, "[data-role=Aside]", 0, "attribute_value_case_sensitive");
    expect_count(document, "div p", 2, "descendant");
    expect_count(document, "div > p", 2, "child");
    expect_count(document, "body > p", 0, "child_not_grandchild");
    expect_count(document, "div b", 1, "descendant_deeper");
    expect_count(document, "div > b", 0, "child_rejects_grandchild");
    expect_count(document, "#main > ul > li", 3, "child_chain");
    expect_count(document, "body #list li.item", 3, "mixed_chain");
    expect_count(document, "html div > p > b", 1, "descendant_then_child");
    expect_count(document, "h1, #side, .intro", 3, "comma_list");
    expect_count(document, "p, p", 2, "comma_list_no_duplicates");
    uint32_t elements = 0;
    for (uint32_t node = 0; node < document->node_count; node++)
        elements += document->nodes[node].kind == NODE_ELEMENT;
    expect_count(document, "*", elements, "star_matches_every_element");
    SelectorList list;
    selector_parse("li", 2, &list);
    uint32_t list_element = selector_query_first(document, &list, DOCUMENT_NODE_INDEX);
    size_t length;
    const char *text_class = document_attribute(document, list_element, "class", &length);
    check(text_class && length == 4 && memcmp(text_class, "item", 4) == 0, "query_first_is_document_order", NULL);
    selector_parse("li", 2, &list);
    uint32_t side = NODE_NONE;
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t id_length;
        const char *id = document_attribute(document, node, "id", &id_length);
        if (id && id_length == 4 && memcmp(id, "side", 4) == 0)
            side = node;
    }
    check(selector_query_first(document, &list, side) == NODE_NONE, "query_first_scoped_to_root", NULL);
    document_destroy(document);
}

// 500 nested divs and a selector that would make backtracking try every split.
static void test_deep_tree(void)
{
    size_t size = 500 * 5 + 64;
    char *html = malloc(size);
    size_t used = 0;
    for (int index = 0; index < 500; index++) {
        memcpy(html + used, "<div>", 5);
        used += 5;
    }
    memcpy(html + used, "<p>x", 4);
    used += 4;
    Document *document = html_parse(html, used);
    free(html);
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    expect_count(document, "div div div div div div div div div div div div div div div span", 0, "deep_tree_no_match");
    expect_count(document, "div div div div div div div div div div div div div div div p", 1, "deep_tree_match");
    expect_count(document, "body > div > div p", 1, "deep_tree_child_and_descendant");
    struct timespec end;
    clock_gettime(CLOCK_MONOTONIC, &end);
    int64_t elapsed = (int64_t)(end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000;
    char detail[64];
    snprintf(detail, sizeof detail, "%lld ms", (long long)elapsed);
    check(elapsed < 2000, "deep_tree_fast", detail);
    document_destroy(document);
}

// The milestone 7 additions against a small tree.
static void test_extended(void)
{
    const char *html = "<ul id=list><li id=l1 class='a b'>1</li><li id=l2 lang=en-GB>2</li><li id=l3 data-x='prefix-mid-suffix'>3</li>"
                       "<li id=l4></li><li id=l5><a id=link href=/x>x</a><a id=bare>y</a></li></ul>"
                       "<p id=p1>a</p><span id=s1></span><p id=p2>b</p>"
                       "<form><input id=c1 type=checkbox checked><input id=c2 type=checkbox><button id=b1 disabled>x</button></form>";
    Document *document = html_parse(html, strlen(html));
    static const struct {
        const char *selector;
        uint32_t count;
    } cases[] = {
        {"li:first-child", 1}, {"li:last-child", 1}, {"a:only-child", 0}, {"li:nth-child(odd)", 3}, {"li:nth-child(2n)", 2},
        {"li:nth-child(-n+2)", 2}, {"li:nth-child(3)", 1}, {"li:nth-last-child(1)", 1}, {"li:not(.a)", 4}, {"li:not([lang]):not(#l3)", 3},
        {":root", 1}, {"li:empty", 1}, {"a:link", 1}, {"a:visited", 0}, {"input:checked", 1}, {":disabled", 1}, {"input:enabled", 2},
        {"[class~=b]", 1}, {"[lang|=en]", 1}, {"[data-x^=prefix]", 1}, {"[data-x$=suffix]", 1}, {"[data-x*=mid]", 1}, {"[data-x^='']", 0},
        {"#l1 + li", 1}, {"#l1 ~ li", 4}, {"p + span", 1}, {"p ~ p", 1}, {"span + p", 1}, {"ul > li + li > a", 2}, {"li:hover", 0},
        {"li::before", 0}, {"[ID=L1]", 0}, {"[ID=l1]", 1}, {"[id=L1 i]", 1},
    };
    int all = 1;
    for (size_t index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        uint32_t got = count_matches(document, cases[index].selector);
        if (got != cases[index].count) {
            printf("  ('%s' matched %u, wanted %u)\n", cases[index].selector, got, cases[index].count);
            all = 0;
        }
    }
    check(all, "extended_selectors_match", NULL);
    SelectorList list;
    selector_parse("#a .b c, div::after, :not(#x)", 29, &list);
    check(list.complexes[0].specificity == (1u << 20 | 1u << 10 | 1u) && list.complexes[1].pseudo_element == SELECTOR_PSEUDO_AFTER &&
              list.complexes[1].specificity == 2 && list.complexes[2].specificity == 1u << 20,
          "specificity", NULL);
    // Sibling chains on a long list stay linear: 5000 siblings, "li ~ li ~ li ~ li.z".
    char *long_html = malloc(5000 * 10 + 64);
    size_t length = (size_t)sprintf(long_html, "<ul>");
    for (int index = 0; index < 5000; index++)
        length += (size_t)sprintf(long_html + length, "<li>x</li>");
    Document *wide = html_parse(long_html, length);
    clock_t start = clock();
    uint32_t matched = count_matches(wide, "li ~ li ~ li ~ li.z");
    double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
    check(matched == 0 && seconds < 2.0, "sibling_chain_not_exponential", NULL);
    free(long_html);
    document_destroy(wide);
    document_destroy(document);
}

// m7.3 (#40 (2), INBOX 00:12 (d)): the Selectors 4 functional pseudo-classes sites use:
// :is/:where/:not(list) and :has (kagi: `.dropdown:has(.dd-toggle:checked)`), the -of-type
// family, :scope, :placeholder-shown, nested lists inside nested lists.
static void test_selectors_4(void)
{
    const char *html = "<div id=a class=dropdown><input class=dd-toggle type=checkbox checked><p class=x>1</p><p>2</p><span>3</span></div>"
                       "<div id=b class=dropdown><input class=dd-toggle type=checkbox><p>4</p></div>"
                       "<section><h2>t</h2><p class=y>5</p><input placeholder=search><input placeholder=q value=filled></section>";
    Document *document = html_parse(html, strlen(html));
    expect_count(document, ".dropdown:has(.dd-toggle:checked)", 1, "has_descendant");
    expect_count(document, "div:has(> p.x)", 1, "has_child");
    expect_count(document, "h2:has(+ p)", 1, "has_adjacent");
    expect_count(document, "h2:has(~ input)", 1, "has_sibling");
    expect_count(document, "div:has(span, .x)", 1, "has_list");
    expect_count(document, "div:not(:has(span))", 1, "not_has");
    expect_count(document, ":is(span, h2)", 2, "is_list");
    expect_count(document, ":where(div, section) > p", 4, "where_list");
    expect_count(document, "p:not(.x, .y)", 2, "not_list");
    expect_count(document, "p:not(div p)", 1, "not_complex");
    expect_count(document, ":not(:not(span))", 1, "not_not");
    expect_count(document, "p:first-of-type", 3, "first_of_type");
    expect_count(document, "p:last-of-type", 3, "last_of_type");
    expect_count(document, "span:only-of-type", 1, "only_of_type");
    expect_count(document, "p:nth-of-type(2)", 1, "nth_of_type");
    expect_count(document, "input:placeholder-shown", 1, "placeholder_shown");
    expect_count(document, ":is(div:has(:is(.x)))", 1, "nested_in_nested");
    // End of input closes open brackets and strings (CSS Syntax), as Chrome's querySelector
    // does: dotnet passes jQuery '*[data-target="#report-issue-modal"'.
    expect_count(document, "*[class=\"x\"", 1, "eof_closes_bracket");
    expect_count(document, "p[class='x", 1, "eof_closes_string_and_bracket");
    expect_count(document, "div:has(.x", 1, "eof_closes_parenthesis");
    SelectorList list;
    const char *scoped = ":scope > body";
    check(selector_parse(scoped, strlen(scoped), &list) == 0, "scope_parses", NULL);
    uint32_t first = selector_query_first(document, &list, 0);
    check(first != NODE_NONE, "scope_without_scope_is_root_only", NULL);
    document_destroy(document);
}

static void test_lang_and_dir(void)
{
    const char *html = "<div lang=en-US><p id=a>1</p><p lang=fr>2</p></div><section dir=rtl><p>3</p><p dir=ltr>4</p></section><p>5</p>";
    Document *document = html_parse(html, strlen(html));
    expect_count(document, "p:lang(en)", 1, "lang_prefix");
    expect_count(document, "p:lang(EN-us)", 1, "lang_case_insensitive");
    expect_count(document, "p:lang(e)", 0, "lang_not_partial_subtag");
    expect_count(document, "p:lang(fr, \"en\")", 2, "lang_list");
    expect_count(document, "p:lang(\\*)", 2, "lang_escaped_star");
    expect_count(document, "p:lang(\"*\")", 2, "lang_quoted_star");
    check(!parses("p:lang(*)"), "lang_bare_star_invalid", NULL);
    check(!parses("p:lang(de, 0)"), "lang_number_invalid", NULL);
    expect_count(document, "p:dir(rtl)", 1, "dir_rtl");
    expect_count(document, "p:dir(ltr)", 4, "dir_ltr_default");
    check(!parses("p:dir(up)"), "dir_bad_argument_rejected", NULL);
    document_destroy(document);
}

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    test_parse_errors();
    test_matching();
    test_deep_tree();
    test_extended();
    test_selectors_4();
    test_lang_and_dir();
    return check_summary("selector");
}
