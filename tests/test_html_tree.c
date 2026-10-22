// Host tests for src/c/html_tree.c and the page queries in src/c/dom.c. Trees are
// compared as a one-line rendering: <tag attr="v">children</tag>, "text", <!--c-->,
// <!DOCTYPE name>. Every element shows its end tag, so the rendering is the structure.
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "dom.h"

static char *rendered;
static size_t rendered_length;
static size_t rendered_capacity;

static void append(const char *bytes, size_t length)
{
    if (rendered_length + length + 1 > rendered_capacity) {
        size_t capacity = rendered_capacity ? rendered_capacity : 4096;
        while (rendered_length + length + 1 > capacity)
            capacity *= 2;
        rendered = realloc(rendered, capacity);
        rendered_capacity = capacity;
    }
    memcpy(rendered + rendered_length, bytes, length);
    rendered_length += length;
    rendered[rendered_length] = 0;
}

static void append_string(const char *text)
{
    append(text, strlen(text));
}

static const char *element_name(const Document *document, const Node *node, size_t *length)
{
    if (node->tag != TAG_UNKNOWN) {
        *length = strlen(tag_name((TagId)node->tag));
        return tag_name((TagId)node->tag);
    }
    *length = node->data_length;
    return document->strings + node->data_offset;
}

// Iterative, because the depth-cap fixture is 10 000 levels of markup.
static void render_tree(const Document *document)
{
    rendered_length = 0;
    append("", 0);
    uint32_t node = document->nodes[DOCUMENT_NODE_INDEX].first_child;
    while (node != NODE_NONE) {
        const Node *current = &document->nodes[node];
        size_t name_length;
        const char *name;
        switch (current->kind) {
        case NODE_ELEMENT:
            name = element_name(document, current, &name_length);
            append_string("<");
            append(name, name_length);
            for (uint32_t index = 0; index < current->attribute_count; index++) {
                const Attribute *attribute = &document->attributes[current->first_attribute + index];
                append_string(" ");
                append(document->strings + attribute->name_offset, attribute->name_length);
                append_string("=\"");
                append(document->strings + attribute->value_offset, attribute->value_length);
                append_string("\"");
            }
            append_string(">");
            break;
        case NODE_TEXT:
            append_string("\"");
            append(document->strings + current->data_offset, current->data_length);
            append_string("\"");
            break;
        case NODE_COMMENT:
            append_string("<!--");
            append(document->strings + current->data_offset, current->data_length);
            append_string("-->");
            break;
        case NODE_DOCTYPE:
            append_string("<!DOCTYPE ");
            append(document->strings + current->data_offset, current->data_length);
            append_string(">");
            break;
        default:
            break;
        }
        if (current->kind == NODE_ELEMENT && current->first_child != NODE_NONE) {
            node = current->first_child;
            continue;
        }
        // Close this element, then every ancestor whose last child we just finished.
        for (;;) {
            const Node *closing = &document->nodes[node];
            if (closing->kind == NODE_ELEMENT) {
                name = element_name(document, closing, &name_length);
                append_string("</");
                append(name, name_length);
                append_string(">");
            }
            if (closing->next_sibling != NODE_NONE) {
                node = closing->next_sibling;
                break;
            }
            node = closing->parent;
            if (node == NODE_NONE || node == DOCUMENT_NODE_INDEX) {
                node = NODE_NONE;
                break;
            }
        }
    }
}

// Set around the xhtml_parse cases (m11).
static int parse_as_xhtml;

static const char *parse_and_render(const char *input)
{
    Document *document = parse_as_xhtml ? xhtml_parse(input, strlen(input)) : html_parse(input, strlen(input));
    if (!document)
        return "(null document)";
    render_tree(document);
    document_destroy(document);
    return rendered;
}

static void expect(const char *name, const char *input, const char *expected)
{
    const char *got = parse_and_render(input);
    size_t detail_length = strlen(input) + strlen(expected) + strlen(got) + 64;
    char *detail = malloc(detail_length);
    snprintf(detail, detail_length, "\n    input    %s\n    expected %s\n    got      %s", input, expected, got);
    check(strcmp(got, expected) == 0, name, detail);
    free(detail);
}

// Body only, for brevity: the expected string is wrapped in the implied scaffolding.
static void expect_body(const char *name, const char *input, const char *expected_body)
{
    char expected[4096];
    snprintf(expected, sizeof expected, "<html><head></head><body>%s</body></html>", expected_body);
    expect(name, input, expected);
}

static char *read_file(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    if (bytes && fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    if (bytes)
        bytes[size] = 0;
    *length = (size_t)size;
    return bytes;
}

static uint32_t maximum_depth(const Document *document)
{
    uint32_t deepest = 0;
    for (uint32_t node = 0; node < document->node_count; node++) {
        uint32_t depth = 0;
        for (uint32_t ancestor = document->nodes[node].parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent)
            depth++;
        if (depth > deepest)
            deepest = depth;
    }
    return deepest;
}

static int text_equals(const char *bytes, size_t length, const char *expected)
{
    return bytes && length == strlen(expected) && memcmp(bytes, expected, length) == 0;
}

static uint32_t read_u32(const char *bytes)
{
    const unsigned char *unsigned_bytes = (const unsigned char *)bytes;
    return (uint32_t)unsigned_bytes[0] | ((uint32_t)unsigned_bytes[1] << 8) | ((uint32_t)unsigned_bytes[2] << 16) |
           ((uint32_t)unsigned_bytes[3] << 24);
}

static uint32_t element_with_id(const Document *document, const char *id)
{
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t length;
        const char *value = document->nodes[node].kind == NODE_ELEMENT ? document_attribute(document, node, "id", &length) : NULL;
        if (value && text_equals(value, length, id))
            return node;
    }
    return NODE_NONE;
}

// innerHTML parses straight into the page's document (#62): nothing it builds may reach the
// Document node, the context element's name may live in the string pool the parse grows,
// and a refused result (too deep) leaves the parent as it was.
static void test_inner_html_in_place(void)
{
    const char *html = "<div id=a>old</div><x-a-rather-long-custom-element-name id=b></x-a-rather-long-custom-element-name>"
                       "<table><tbody><tr id=r></tr></tbody></table>";
    Document *document = html_parse(html, strlen(html));
    uint32_t a = element_with_id(document, "a");
    const char *fragment = "<!--c--><p>1</p>t<table><tr><td>x</table><select><option>o</select>";
    check(document_set_inner_html(document, a, fragment, strlen(fragment)) == DOM_OK, "inner_html_ok", NULL);
    uint32_t r = element_with_id(document, "r");
    check(document_set_inner_html(document, r, "<td>1</td><td>2</td>", 20) == DOM_OK, "inner_html_row_context_ok", NULL);
    render_tree(document);
    const char *expected = "<html><head></head><body><div id=\"a\"><!--c--><p>\"1\"</p>\"t\"<table><tbody><tr><td>\"x\"</td></tr></tbody></table>"
                           "<select><option>\"o\"</option></select></div>"
                           "<x-a-rather-long-custom-element-name id=\"b\"></x-a-rather-long-custom-element-name>"
                           "<table><tbody><tr id=\"r\"><td>\"1\"</td><td>\"2\"</td></tr></tbody></table></body></html>";
    check(strcmp(rendered, expected) == 0, "inner_html_result_in_place_and_nothing_on_document_node", rendered);
    // 256 KB of text: the string pool moves while the custom element's name is the context.
    size_t big_length = 256 * 1024;
    char *big = malloc(big_length);
    memset(big, 'y', big_length);
    uint32_t b = element_with_id(document, "b");
    check(document_set_inner_html(document, b, big, big_length) == DOM_OK && document->nodes[b].first_child != NODE_NONE &&
              document->nodes[document->nodes[b].first_child].data_length == big_length,
          "inner_html_context_name_survives_pool_growth", NULL);
    free(big);
    // A parent already at the depth cap refuses any element child, and keeps its children.
    uint32_t parent = a;
    for (int level = 0; level < DOM_MAXIMUM_DEPTH; level++) {
        uint32_t child = document_add_node(document, NODE_ELEMENT, TAG_DIV, NULL, 0);
        document_append_child(document, parent, child);
        parent = child;
    }
    document_set_text_content(document, parent, "kept", 4);
    int status = document_set_inner_html(document, parent, "<i>deeper</i>", 13);
    uint32_t kept = document->nodes[parent].first_child;
    check(status == DOM_TOO_DEEP && kept != NODE_NONE && document->nodes[kept].kind == NODE_TEXT, "inner_html_too_deep_leaves_parent", NULL);
    document_destroy(document);
}

// F14 (bug hunt m17): innerHTML's parse into the page (#62) left its holder, the context
// element and the fragment's html root behind on every call: four nodes per "tick" instead of
// one, so the sticky node cap (DOM_MAXIMUM_NODES) arrived four times sooner for a ticker. The
// three are reused by the next node made; the first call's three stay counted.
static void test_inner_html_node_cost(void)
{
    const char *html = "<div id=a>old</div><p id=b>p</p>";
    Document *document = html_parse(html, strlen(html));
    uint32_t a = element_with_id(document, "a");
    uint32_t before = document->node_count;
    for (int tick = 0; tick < 1000; tick++)
        document_set_inner_html(document, a, "tick", 4);
    char detail[64];
    snprintf(detail, sizeof detail, "%u nodes for 1000 sets", document->node_count - before);
    check(document->node_count - before <= 1000 + 3, "inner_html_costs_only_its_content_nodes", detail);
    printf("  (%s)\n", detail);
    // The reused slots make sound nodes: other contexts, elements, and the tree around them.
    check(document_set_inner_html(document, a, "<i>x</i><b>y</b>", 16) == DOM_OK, "inner_html_after_reuse_ok", NULL);
    uint32_t b = element_with_id(document, "b");
    check(document_set_inner_html(document, b, "<span>z</span>", 14) == DOM_OK, "inner_html_other_context_after_reuse_ok", NULL);
    uint32_t made = document_add_node(document, NODE_ELEMENT, TAG_EM, NULL, 0);
    document_append_child(document, a, made);
    render_tree(document);
    const char *expected = "<html><head></head><body><div id=\"a\"><i>\"x\"</i><b>\"y\"</b><em></em></div><p id=\"b\"><span>\"z\"</span></p></body></html>";
    check(strcmp(rendered, expected) == 0, "inner_html_reused_nodes_tree", rendered);
    document_destroy(document);
}

static void test_page_queries(void)
{
    const char *html = "<head><title>\n  Two   words \t</title><base href=\"/root/\"><base href=\"/ignored/\">"
                       "<script>one()</script><script src=x.js>skipped()</script><script type=module>module()</script><script nomodule>skipped()</script>"
                       "<script type=\" TEXT/JavaScript \">two()</script><script type=application/ld+json>{}</script>"
                       "<script>   </script></head><body><template><script>skipped()</script></template>"
                       "<script>three()</script>";
    Document *document = html_parse(html, strlen(html));
    size_t length;
    char *title = document_title(document, &length);
    check(text_equals(title, length, "Two words"), "title_collapsed_and_trimmed", title);
    document_release(document, title);
    char *base = document_base_href(document, &length);
    check(text_equals(base, length, "/root/"), "base_href_first", base);
    document_release(document, base);
    // Scripts in run order: inline ones and the external x.js in document order, then the
    // module (deferred by default, flags 3 = deferred | module); nomodule, JSON, blank and
    // template scripts are not there.
    char *scripts = document_scripts(document, &length);
    int matches = scripts && read_u32(scripts) == 5;
    const char *expected[5] = {"one()", "x.js", "two()", "three()", "module()"};
    const int external[5] = {0, 1, 0, 0, 0};
    const int flags[5] = {0, 0, 0, 0, 3};
    size_t offset = 4;
    for (int index = 0; matches && index < 5; index++) {
        uint32_t script_length = read_u32(scripts + offset + 2);
        matches = scripts[offset] == external[index] && scripts[offset + 1] == flags[index] &&
                  text_equals(scripts + offset + 6, script_length, expected[index]);
        offset += 6 + script_length;
    }
    check(matches && offset == length, "scripts_in_order_module_last_nomodule_skipped", NULL);
    document_release(document, scripts);
    document_destroy(document);

    Document *bare = html_parse("<p>x", 4);
    check(document_title(bare, &length) == NULL && length == 0, "no_title_is_null", NULL);
    check(document_base_href(bare, &length) == NULL, "no_base_is_null", NULL);
    check(document_scripts(bare, &length) == NULL, "no_scripts_is_null", NULL);
    uint32_t paragraph = document_find_first(bare, TAG_P);
    check(paragraph != NODE_NONE && document_attribute(bare, paragraph, "class", &length) == NULL, "missing_attribute_is_null", NULL);
    document_destroy(bare);

    Document *with_attributes = html_parse("<a href='x' class=\"y z\">t</a>", 29);
    uint32_t link = document_find_first(with_attributes, TAG_A);
    const char *href = document_attribute(with_attributes, link, "href", &length);
    check(text_equals(href, length, "x"), "attribute_lookup_href", NULL);
    const char *class_value = document_attribute(with_attributes, link, "class", &length);
    check(text_equals(class_value, length, "y z"), "attribute_lookup_class", NULL);
    document_destroy(with_attributes);
}

static void test_fixtures(const char *fixtures)
{
    char path[1024];
    size_t length;
    snprintf(path, sizeof path, "%s/example.com.html", fixtures);
    char *example = read_file(path, &length);
    if (!example) {
        check(0, "fixture_example_com_readable", path);
        return;
    }
    Document *document = html_parse(example, length);
    render_tree(document);
    // The saved page: one paragraph in the body, an external script after it, and the
    // file's final newline (after </html>, which still lands in the body).
    const char *body = strstr(rendered, "<body><p>\"This domain is for use in documentation examples without needing permission.");
    check(body != NULL && strstr(rendered, "</p><script src=\"/s.js\"></script>\"\n\"</body></html>") != NULL, "example_com_body_shape", rendered);
    const char *head_prefix = "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"></meta><link rel=\"icon\" href=\"data:,\"></link>";
    check(strncmp(rendered, head_prefix, strlen(head_prefix)) == 0, "example_com_head_shape", rendered);
    char *title = document_title(document, &length);
    check(text_equals(title, length, "Example Domain"), "example_com_title", title);
    document_release(document, title);
    char *scripts = document_scripts(document, &length);
    check(scripts && read_u32(scripts) == 1 && scripts[4] == 1, "example_com_one_external_script", NULL);
    document_release(document, scripts);
    document_destroy(document);
    free(example);

    snprintf(path, sizeof path, "%s/hostile.html", fixtures);
    char *hostile = read_file(path, &length);
    if (!hostile) {
        check(0, "fixture_hostile_readable", path);
        return;
    }
    document = html_parse(hostile, length);
    check(document != NULL && !document->out_of_memory, "hostile_parses", NULL);
    uint32_t depth = maximum_depth(document);
    char detail[64];
    snprintf(detail, sizeof detail, "depth %u", depth);
    check(depth <= DOM_MAXIMUM_DEPTH + 1, "hostile_depth_capped", detail);
    title = document_title(document, &length);
    check(text_equals(title, length, "Hostile &bogus; \xEF\xBF\xBD fixture"), "hostile_title_references", title);
    document_release(document, title);
    // The 300 000 byte href survives whole.
    int found_huge = 0;
    for (uint32_t node = 0; node < document->node_count; node++) {
        if (document->nodes[node].kind != NODE_ELEMENT || document->nodes[node].tag != TAG_A)
            continue;
        const char *href = document_attribute(document, node, "href", &length);
        if (href && length == strlen("https://example.com/") + 300000)
            found_huge = 1;
    }
    check(found_huge, "hostile_huge_attribute_kept", NULL);
    render_tree(document);
    check(strstr(rendered, "\"deepest text\"") != NULL, "hostile_deep_text_present", NULL);
    check(strstr(rendered, "<a href=\"one\">\"first link\"</a><a href=\"two\">\"nested link\"</a>") != NULL, "hostile_nested_links_split", NULL);
    check(strstr(rendered, "<p>\"stray end tags\"</p><p></p>") != NULL, "hostile_stray_p_makes_empty_p", NULL);
    document_destroy(document);
    free(hostile);
}

int main(int argument_count, char **arguments)
{
    const char *fixtures = argument_count > 1 ? arguments[1] : "tests/fixtures";

    expect("empty_input", "", "<html><head></head><body></body></html>");
    expect("implied_everything", "hi", "<html><head></head><body>\"hi\"</body></html>");
    expect("doctype_and_comment", "<!DOCTYPE html><!--c--><p>x",
           "<!DOCTYPE html><!--c--><html><head></head><body><p>\"x\"</p></body></html>");
    expect("head_content_goes_to_head", "<title>T</title><meta charset=utf-8><p>x",
           "<html><head><title>\"T\"</title><meta charset=\"utf-8\"></meta></head><body><p>\"x\"</p></body></html>");
    // m9 (spec tree builder): whitespace inside head is kept as text there, as browsers do.
    expect("whitespace_between_head_elements_kept_in_head", "  <html> <head> <title>t</title> </head> <body>x",
           "<html><head>\" \"<title>\"t\"</title>\" \"</head>\" \"<body>\"x\"</body></html>");
    // A template in head keeps its content (Lit-style markup) instead of spilling it into an
    // implied body.
    expect("template_in_head_keeps_content", "<template id=t><li class=a><!--m--><b>x</b></li></template><p>y",
           "<html><head><template id=\"t\"><li class=\"a\"><!--m--><b>\"x\"</b></li></template></head><body><p>\"y\"</p></body></html>");
    expect("head_content_after_head_closed", "<head></head><link rel=a><p>x",
           "<html><head><link rel=\"a\"></link></head><body><p>\"x\"</p></body></html>");
    expect("html_attributes_kept", "<html lang=en><body class=b>x",
           "<html lang=\"en\"><head></head><body class=\"b\">\"x\"</body></html>");
    expect("duplicate_body_ignored", "<body>a<body>b</body></html>c", "<html><head></head><body>\"abc\"</body></html>");

    // m11: documents served as application/xhtml+xml (CSS2's .xht reftests wrap their sheets in CDATA).
    parse_as_xhtml = 1;
    expect("xhtml_style_cdata_unwrapped", "<style><![CDATA[ p + p {} ]]></style>",
           "<html><head><style>\" p + p {} \"</style></head><body></body></html>");
    expect("xhtml_style_comment_dropped_entities_decoded", "<style><!-- x -->a &gt; b&#65;&#x42;&amp;lt;</style>",
           "<html><head><style>\"a > bAB&lt;\"</style></head><body></body></html>");
    expect("xhtml_self_closed_div_is_empty", "<body><div/><p>x</p>", "<html><head></head><body><div></div><p>\"x\"</p></body></html>");
    expect("xhtml_self_closed_style_then_text", "<head><style/></head><body>x", "<html><head><style></style></head><body>\"x\"</body></html>");
    parse_as_xhtml = 0;
    expect("html_style_cdata_kept", "<style><![CDATA[ a ]]></style>", "<html><head><style>\"<![CDATA[ a ]]>\"</style></head><body></body></html>");

    expect_body("paragraph_closes_paragraph", "<p>one<p>two", "<p>\"one\"</p><p>\"two\"</p>");
    expect_body("block_closes_paragraph", "<p>one<div>two</div>", "<p>\"one\"</p><div>\"two\"</div>");
    expect_body("inline_stays_in_paragraph", "<p>a<b>b</b>c", "<p>\"a\"<b>\"b\"</b>\"c\"</p>");
    expect_body("list_items", "<ul><li>a<li>b</ul>", "<ul><li>\"a\"</li><li>\"b\"</li></ul>");
    expect_body("nested_list_items", "<ul><li>a<ul><li>b</ul><li>c</ul>",
                "<ul><li>\"a\"<ul><li>\"b\"</li></ul></li><li>\"c\"</li></ul>");
    expect_body("list_item_closes_paragraph", "<ul><li><p>a<li>b</ul>", "<ul><li><p>\"a\"</p></li><li>\"b\"</li></ul>");
    expect_body("definition_list", "<dl><dt>a<dd>b<dt>c</dl>", "<dl><dt>\"a\"</dt><dd>\"b\"</dd><dt>\"c\"</dt></dl>");
    expect_body("options", "<select><option>a<option>b</select>", "<select><option>\"a\"</option><option>\"b\"</option></select>");
    // m9: rows outside a section get the implied <tbody>.
    expect_body("table_rows_and_cells", "<table><tr><td>a<td>b<tr><th>c</table>",
                "<table><tbody><tr><td>\"a\"</td><td>\"b\"</td></tr><tr><th>\"c\"</th></tr></tbody></table>");
    expect_body("table_sections", "<table><thead><tr><td>h<tbody><tr><td>b</table>",
                "<table><thead><tr><td>\"h\"</td></tr></thead><tbody><tr><td>\"b\"</td></tr></tbody></table>");
    expect_body("void_elements", "<p>a<br>b<img src=x>c<hr>", "<p>\"a\"<br></br>\"b\"<img src=\"x\"></img>\"c\"</p><hr></hr>");
    expect_body("self_closing_ignored_on_html", "<div/>x", "<div>\"x\"</div>");
    expect_body("self_closing_honoured_in_svg", "<svg><path d=\"1\"/><circle/></svg>x",
                "<svg><path d=\"1\"></path><circle></circle></svg>\"x\"");
    expect_body("stray_end_p_makes_empty_p", "a</p>b", "\"a\"<p></p>\"b\"");
    expect_body("end_br_is_br", "a</br>b", "\"a\"<br></br>\"b\"");
    expect_body("stray_end_tags_ignored", "a</div></span></table></li>b", "\"ab\"");
    // m9: the adoption agency reopens the <i> after </b> (it used to lose the italics).
    expect_body("misnested_formatting", "<b><i>x</b>y</i>z", "<b><i>\"x\"</i></b><i>\"y\"</i>\"z\"");
    // m9: the adoption agency moves the block out of the <b> and wraps its content.
    expect_body("formatting_end_blocked_by_block", "<b><div>x</b>y</div>z", "<b></b><div><b>\"x\"</b>\"y\"</div>\"z\"");
    expect_body("nested_links_split", "<a href=1>one<a href=2>two</a>", "<a href=\"1\">\"one\"</a><a href=\"2\">\"two\"</a>");
    expect_body("heading_closes_heading", "<h1>a<h2>b", "<h1>\"a\"</h1><h2>\"b\"</h2>");
    expect_body("any_heading_end_closes", "<h1>a</h2>b", "<h1>\"a\"</h1>\"b\"");
    expect_body("pre_leading_newline_dropped", "<pre>\nx\n</pre>", "<pre>\"x\n\"</pre>");
    expect_body("pre_only_first_newline", "<pre>\n\nx</pre>", "<pre>\"\nx\"</pre>");
    expect_body("unknown_elements", "<custom-el a=1>x</custom-el>y", "<custom-el a=\"1\">\"x\"</custom-el>\"y\"");
    expect_body("unknown_end_tag_not_open", "<p>x</custom>y", "<p>\"xy\"</p>");
    expect_body("content_after_body_end", "a</body><p>b</html>c", "\"a\"<p>\"bc\"</p>");
    expect_body("script_in_body", "<p>a<script>if(a<b)x()</script>b", "<p>\"a\"<script>\"if(a<b)x()\"</script>\"b\"</p>");
    expect_body("image_renamed_img", "<image src=x>", "<img src=\"x\"></img>");
    expect_body("text_merged_across_references", "a&amp;b&#65;c", "\"a&bAc\"");

    // 10 000 nested divs: the tree stops getting deeper at the cap, nothing is lost.
    {
        size_t levels = 10000;
        char *deep = malloc(levels * 5 + 16);
        size_t used = 0;
        for (size_t level = 0; level < levels; level++) {
            memcpy(deep + used, "<div>", 5);
            used += 5;
        }
        memcpy(deep + used, "bottom", 6);
        used += 6;
        Document *document = html_parse(deep, used);
        uint32_t depth = maximum_depth(document);
        uint32_t divs = 0;
        for (uint32_t node = 0; node < document->node_count; node++)
            divs += document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == TAG_DIV;
        char detail[96];
        snprintf(detail, sizeof detail, "depth %u, divs %u", depth, divs);
        check(depth <= DOM_MAXIMUM_DEPTH + 1 && depth >= DOM_MAXIMUM_DEPTH - 1 && divs == levels, "depth_cap_10k_divs", detail);
        document_destroy(document);
        free(deep);
    }

    test_page_queries();
    test_inner_html_in_place();
    test_inner_html_node_cost();
    test_fixtures(fixtures);
    free(rendered);
    return check_summary("html_tree");
}
