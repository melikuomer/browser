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
        "", " ", ",", "a,", ",a", "a > ", "> a", "a >> b", "#", ".", "[", "[a", "[a=]", "[a~=b]", "[a^=b]", "a:hover",
        "a + b", "a ~ b", "::before", "a!", "[a='b]", "[a=\"b\\\"c\"]", "*.", "a..b",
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

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    test_parse_errors();
    test_matching();
    test_deep_tree();
    return check_summary("selector");
}
