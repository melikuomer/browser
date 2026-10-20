// Tree builder: tokens in, a Document out. A simplified version of the WHATWG tree
// construction stage, enough for real pages to come out with the right shape:
//
//   - html, head and body are implied when missing; head content that appears before the
//     body goes into head, anything else opens the body.
//   - Implied end tags: a block start closes an open <p>; <li> closes the open <li>,
//     <dt>/<dd> the open <dt>/<dd>, <option> the open <option>, <tr>/<td>/<th> the open row
//     or cell; a heading start inside a heading closes it; a nested <a> closes the outer.
//   - Void elements never take children; "<br/>"-style self-closing is ignored on other
//     HTML elements, as in the spec (but honoured inside <svg>, where it is real).
//   - End tags: a block end tag pops to its element if one is open in scope and is ignored
//     otherwise; any other end tag pops to the nearest element with that name unless a
//     block element is in the way. A stray "</p>" makes an empty <p>, "</br>" a <br>.
//
// Not done: the adoption agency algorithm (so "<b><i></b></i>" loses the italics after
// "</b>" instead of rebuilding them), active formatting reconstruction, foster parenting
// for text directly inside <table>, implied <tbody>/<tr>, forms, frameset, and foreign
// content. None of these crash on bad input; they produce a slightly different tree.
//
// Depth: at DOM_MAXIMUM_DEPTH open elements, the next element becomes a sibling of the
// deepest one instead of its child (see dom.h).
#include <stdlib.h>
#include <string.h>

#include "dom.h"
#include "html_tokenizer.h"

typedef struct TreeBuilder {
    Document *document;
    // The stack of open elements, bottom (html) first. Fixed size because of the depth cap.
    uint32_t open[DOM_MAXIMUM_DEPTH + 1];
    uint32_t open_count;
    uint32_t html;
    uint32_t head;
    uint32_t body;
    int head_closed;
    // A newline right after <pre>, <listing> or <textarea> is not content.
    int skip_next_newline;
    // Number of <svg> elements on the stack: inside one, "<path/>" really closes.
    uint32_t svg_depth;
} TreeBuilder;

static TagId node_tag(const TreeBuilder *builder, uint32_t node)
{
    const Node *element = &builder->document->nodes[node];
    if (element->kind != NODE_ELEMENT)
        return TAG_UNKNOWN;
    return (TagId)element->tag;
}

static uint32_t current_node(const TreeBuilder *builder)
{
    if (builder->open_count == 0)
        return DOCUMENT_NODE_INDEX;
    return builder->open[builder->open_count - 1];
}

static void pop(TreeBuilder *builder)
{
    if (builder->open_count == 0)
        return;
    builder->open_count--;
    if (node_tag(builder, builder->open[builder->open_count]) == TAG_SVG && builder->svg_depth > 0)
        builder->svg_depth--;
}

// Pops everything above and including the entry at stack position index.
static void pop_through(TreeBuilder *builder, uint32_t index)
{
    while (builder->open_count > index)
        pop(builder);
}

static void push(TreeBuilder *builder, uint32_t node)
{
    if (builder->open_count >= DOM_MAXIMUM_DEPTH + 1)
        return;
    builder->open[builder->open_count] = node;
    builder->open_count++;
    if (node_tag(builder, node) == TAG_SVG)
        builder->svg_depth++;
}

static int is_heading(TagId tag)
{
    return tag >= TAG_H1 && tag <= TAG_H6;
}

static int is_void(TagId tag)
{
    switch (tag) {
    case TAG_AREA: case TAG_BASE: case TAG_BR: case TAG_COL: case TAG_EMBED: case TAG_HR: case TAG_IMG:
    case TAG_INPUT: case TAG_KEYGEN: case TAG_LINK: case TAG_META: case TAG_PARAM: case TAG_SOURCE:
    case TAG_TRACK: case TAG_WBR:
        return 1;
    default:
        return 0;
    }
}

// The spec's "special" category: elements an unrelated end tag may not pop through.
static int is_special(TagId tag)
{
    switch (tag) {
    case TAG_ADDRESS: case TAG_APPLET: case TAG_AREA: case TAG_ARTICLE: case TAG_ASIDE: case TAG_BASE:
    case TAG_BLOCKQUOTE: case TAG_BODY: case TAG_BR: case TAG_BUTTON: case TAG_CAPTION: case TAG_CENTER:
    case TAG_COL: case TAG_COLGROUP: case TAG_DD: case TAG_DETAILS: case TAG_DIR: case TAG_DIV: case TAG_DL:
    case TAG_DT: case TAG_EMBED: case TAG_FIELDSET: case TAG_FIGCAPTION: case TAG_FIGURE: case TAG_FOOTER:
    case TAG_FORM: case TAG_FRAMESET: case TAG_H1: case TAG_H2: case TAG_H3: case TAG_H4: case TAG_H5:
    case TAG_H6: case TAG_HEAD: case TAG_HEADER: case TAG_HGROUP: case TAG_HR: case TAG_HTML: case TAG_IFRAME:
    case TAG_IMG: case TAG_INPUT: case TAG_KEYGEN: case TAG_LI: case TAG_LINK: case TAG_LISTING: case TAG_MAIN:
    case TAG_MARQUEE: case TAG_MENU: case TAG_META: case TAG_NAV: case TAG_NOEMBED: case TAG_NOFRAMES:
    case TAG_NOSCRIPT: case TAG_OBJECT: case TAG_OL: case TAG_P: case TAG_PARAM: case TAG_PLAINTEXT:
    case TAG_PRE: case TAG_SCRIPT: case TAG_SEARCH: case TAG_SECTION: case TAG_SELECT: case TAG_SOURCE:
    case TAG_STYLE: case TAG_SUMMARY: case TAG_TABLE: case TAG_TBODY: case TAG_TD: case TAG_TEMPLATE:
    case TAG_TEXTAREA: case TAG_TFOOT: case TAG_TH: case TAG_THEAD: case TAG_TITLE: case TAG_TR:
    case TAG_TRACK: case TAG_UL: case TAG_WBR: case TAG_XMP:
        return 1;
    default:
        return 0;
    }
}

// Start tags that close an open <p> first ("<p>one<div>two" puts the div beside the p).
static int closes_paragraph(TagId tag)
{
    switch (tag) {
    case TAG_ADDRESS: case TAG_ARTICLE: case TAG_ASIDE: case TAG_BLOCKQUOTE: case TAG_CENTER: case TAG_DETAILS:
    case TAG_DIALOG: case TAG_DIR: case TAG_DIV: case TAG_DL: case TAG_FIELDSET: case TAG_FIGCAPTION:
    case TAG_FIGURE: case TAG_FOOTER: case TAG_HEADER: case TAG_HGROUP: case TAG_MAIN: case TAG_MENU:
    case TAG_NAV: case TAG_OL: case TAG_P: case TAG_SEARCH: case TAG_SECTION: case TAG_SUMMARY: case TAG_UL:
    case TAG_H1: case TAG_H2: case TAG_H3: case TAG_H4: case TAG_H5: case TAG_H6: case TAG_PRE:
    case TAG_LISTING: case TAG_FORM: case TAG_LI: case TAG_DD: case TAG_DT: case TAG_PLAINTEXT:
    case TAG_TABLE: case TAG_HR: case TAG_XMP:
        return 1;
    default:
        return 0;
    }
}

typedef enum Scope {
    SCOPE_DEFAULT,
    SCOPE_LIST_ITEM,
    SCOPE_BUTTON,
    SCOPE_TABLE,
} Scope;

static int is_scope_boundary(TagId tag, Scope scope)
{
    if (scope == SCOPE_TABLE)
        return tag == TAG_HTML || tag == TAG_TABLE || tag == TAG_TEMPLATE;
    switch (tag) {
    case TAG_APPLET: case TAG_CAPTION: case TAG_HTML: case TAG_TABLE: case TAG_TD: case TAG_TH:
    case TAG_MARQUEE: case TAG_OBJECT: case TAG_TEMPLATE:
        return 1;
    case TAG_OL: case TAG_UL:
        return scope == SCOPE_LIST_ITEM;
    case TAG_BUTTON:
        return scope == SCOPE_BUTTON;
    default:
        return 0;
    }
}

// Stack position of the topmost element with this tag before a scope boundary, or -1.
static int64_t find_in_scope(const TreeBuilder *builder, TagId tag, Scope scope)
{
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        TagId open_tag = node_tag(builder, builder->open[index]);
        if (open_tag == tag)
            return index;
        if (is_scope_boundary(open_tag, scope))
            return -1;
    }
    return -1;
}

static uint32_t create_element(TreeBuilder *builder, TagId tag, const Token *token)
{
    Document *document = builder->document;
    // Known tags are named by tag_name(); only unknown ones spend pool bytes on the name.
    uint32_t node = document_add_node(document, NODE_ELEMENT, tag, tag == TAG_UNKNOWN && token ? token->data : NULL,
                                      tag == TAG_UNKNOWN && token ? token->length : 0);
    if (node == NODE_NONE || !token || token->attribute_count == 0)
        return node;
    if (document->attribute_count > UINT32_MAX - token->attribute_count) {
        document->out_of_memory = 1;
        return node;
    }
    uint32_t needed = document->attribute_count + token->attribute_count;
    if (needed > document->attribute_capacity) {
        uint32_t capacity = document->attribute_capacity ? document->attribute_capacity : 64;
        while (capacity < needed && capacity < UINT32_MAX / 2)
            capacity *= 2;
        if (capacity < needed) {
            document->out_of_memory = 1;
            return node;
        }
        Attribute *grown = arena_resize(document->arena, document->attributes, (size_t)capacity * sizeof *grown);
        if (!grown) {
            document->out_of_memory = 1;
            return node;
        }
        document->attributes = grown;
        document->attribute_capacity = capacity;
    }
    uint32_t first = document->attribute_count;
    for (uint32_t index = 0; index < token->attribute_count; index++) {
        const TokenAttribute *source = &token->attributes[index];
        uint32_t name_offset = document_store_string(document, token->buffer + source->name_offset, source->name_length);
        uint32_t value_offset = document_store_string(document, token->buffer + source->value_offset, source->value_length);
        if (name_offset == UINT32_MAX || value_offset == UINT32_MAX)
            break;
        Attribute *attribute = &document->attributes[document->attribute_count];
        attribute->name_offset = name_offset;
        attribute->name_length = source->name_length;
        attribute->value_offset = value_offset;
        attribute->value_length = source->value_length;
        document->attribute_count++;
    }
    document->nodes[node].first_attribute = first;
    document->nodes[node].attribute_count = document->attribute_count - first;
    return node;
}

// Creates the element as a child of the current node and, unless it is void, makes it
// the current node. At the depth cap the deepest element is closed first.
static uint32_t insert_element(TreeBuilder *builder, TagId tag, const Token *token)
{
    if (builder->open_count >= DOM_MAXIMUM_DEPTH)
        pop(builder);
    uint32_t node = create_element(builder, tag, token);
    if (node == NODE_NONE)
        return NODE_NONE;
    document_append_child(builder->document, current_node(builder), node);
    int self_closed_foreign = token && token->self_closing && builder->svg_depth > 0 && tag == TAG_UNKNOWN;
    if (!is_void(tag) && !self_closed_foreign)
        push(builder, node);
    return node;
}

static void ensure_html(TreeBuilder *builder)
{
    if (builder->html != NODE_NONE)
        return;
    builder->html = create_element(builder, TAG_HTML, NULL);
    if (builder->html == NODE_NONE)
        return;
    document_append_child(builder->document, DOCUMENT_NODE_INDEX, builder->html);
    push(builder, builder->html);
}

static void ensure_head(TreeBuilder *builder)
{
    ensure_html(builder);
    if (builder->head != NODE_NONE)
        return;
    builder->head = insert_element(builder, TAG_HEAD, NULL);
}

static void close_head(TreeBuilder *builder)
{
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        if (builder->open[index] == builder->head) {
            pop_through(builder, (uint32_t)index);
            break;
        }
    }
    builder->head_closed = 1;
}

static void ensure_body(TreeBuilder *builder, const Token *body_token)
{
    if (builder->body != NODE_NONE)
        return;
    // Every document gets a head before its body, even "<p>hi" with no head content.
    ensure_head(builder);
    close_head(builder);
    // Whatever head content was still open (an unclosed <title> at the end of a broken
    // head) is closed too: body starts as a child of html.
    while (builder->open_count > 1)
        pop(builder);
    builder->body = insert_element(builder, TAG_BODY, body_token);
}

// Closes an open <p>, if there is one the start tag can see.
static void close_paragraph_if_open(TreeBuilder *builder)
{
    int64_t index = find_in_scope(builder, TAG_P, SCOPE_BUTTON);
    if (index >= 0)
        pop_through(builder, (uint32_t)index);
}

// <li>, <dt>, <dd>: walk down the stack; the first element matching closes (with
// everything above it). Stop at any special element other than address, div and p,
// so a nested list's <li> does not close the outer list's item.
static void close_list_item(TreeBuilder *builder, TagId first, TagId second)
{
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        TagId tag = node_tag(builder, builder->open[index]);
        if (tag == first || tag == second) {
            pop_through(builder, (uint32_t)index);
            return;
        }
        if (is_special(tag) && tag != TAG_ADDRESS && tag != TAG_DIV && tag != TAG_P)
            return;
    }
}

// Table rows and cells: pop through the outermost of the given tags found above the
// nearest table-level boundary, so "<td>a<tr>" closes both the cell and the row.
static void close_table_parts(TreeBuilder *builder, int close_rows, int close_sections)
{
    int64_t outermost = -1;
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        TagId tag = node_tag(builder, builder->open[index]);
        if (tag == TAG_TD || tag == TAG_TH) {
            outermost = index;
            continue;
        }
        if (tag == TAG_TR) {
            if (!close_rows)
                break;
            outermost = index;
            continue;
        }
        if (tag == TAG_TBODY || tag == TAG_THEAD || tag == TAG_TFOOT) {
            if (!close_sections)
                break;
            outermost = index;
            continue;
        }
        if (tag == TAG_TABLE || tag == TAG_HTML || tag == TAG_TEMPLATE)
            break;
    }
    if (outermost >= 0)
        pop_through(builder, (uint32_t)outermost);
}

static int is_head_content(TagId tag)
{
    switch (tag) {
    case TAG_BASE: case TAG_LINK: case TAG_META: case TAG_TITLE: case TAG_STYLE: case TAG_SCRIPT:
    case TAG_NOSCRIPT: case TAG_TEMPLATE: case TAG_NOFRAMES:
        return 1;
    default:
        return 0;
    }
}

static void insert_text(TreeBuilder *builder, const char *text, size_t length)
{
    if (length == 0)
        return;
    Document *document = builder->document;
    uint32_t parent = current_node(builder);
    uint32_t last = document->nodes[parent].last_child;
    // Adjacent text merges when the previous text node's bytes end the pool, which they do
    // whenever nothing else was stored in between (the common case: text split by a
    // reference or by a comment the tokenizer dropped).
    if (last != NODE_NONE && document->nodes[last].kind == NODE_TEXT &&
        (size_t)document->nodes[last].data_offset + document->nodes[last].data_length == document->string_length &&
        (size_t)document->nodes[last].data_length + length < UINT32_MAX) {
        if (document_store_string(document, text, length) != UINT32_MAX)
            document->nodes[last].data_length += (uint32_t)length;
        return;
    }
    uint32_t node = document_add_node(document, NODE_TEXT, TAG_UNKNOWN, text, length);
    document_append_child(document, parent, node);
}

static int is_html_whitespace(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\f';
}

static void handle_text(TreeBuilder *builder, const Token *token)
{
    const char *text = token->data;
    size_t length = token->length;
    if (builder->skip_next_newline && length > 0 && text[0] == '\n') {
        text++;
        length--;
    }
    if (builder->body != NODE_NONE) {
        insert_text(builder, text, length);
        return;
    }
    // Before the body: text inside a head element (title, style, script) belongs to it;
    // whitespace between head elements is dropped; anything else starts the body.
    uint32_t current = current_node(builder);
    TagId current_tag = node_tag(builder, current);
    if (builder->open_count > 0 && current_tag != TAG_HTML && current_tag != TAG_HEAD) {
        insert_text(builder, text, length);
        return;
    }
    size_t skip = 0;
    while (skip < length && is_html_whitespace(text[skip]))
        skip++;
    if (skip == length)
        return;
    ensure_body(builder, NULL);
    insert_text(builder, text + skip, length - skip);
}

static void handle_start_tag(TreeBuilder *builder, const Token *token)
{
    TagId tag = tag_lookup(token->data, token->length);
    if (token->length == 5 && memcmp(token->data, "image", 5) == 0)
        tag = TAG_IMG;  // The spec's one rename, for pages from 1996.
    if (tag == TAG_HTML) {
        if (builder->html == NODE_NONE) {
            builder->html = create_element(builder, TAG_HTML, token);
            document_append_child(builder->document, DOCUMENT_NODE_INDEX, builder->html);
            if (builder->html != NODE_NONE)
                push(builder, builder->html);
        }
        return;
    }
    if (tag == TAG_HEAD) {
        if (builder->head == NODE_NONE && builder->body == NODE_NONE) {
            ensure_html(builder);
            builder->head = insert_element(builder, TAG_HEAD, token);
        }
        return;
    }
    if (tag == TAG_BODY) {
        if (builder->body == NODE_NONE)
            ensure_body(builder, token);
        return;
    }
    // Inside a <template> before the body exists (a template in head), everything is the
    // template's content: no implied body.
    int in_template = 0;
    for (uint32_t index = 0; index < builder->open_count && !in_template; index++)
        in_template = node_tag(builder, builder->open[index]) == TAG_TEMPLATE;
    if (builder->body == NODE_NONE && is_head_content(tag) && !in_template) {
        ensure_head(builder);
        // After "</head>" but before the body, head content still goes into head.
        if (builder->head_closed && builder->head != NODE_NONE && current_node(builder) != builder->head)
            push(builder, builder->head);
        insert_element(builder, tag, token);
        return;
    }
    if (!in_template)
        ensure_body(builder, NULL);

    if (closes_paragraph(tag)) {
        if (tag == TAG_LI)
            close_list_item(builder, TAG_LI, TAG_LI);
        else if (tag == TAG_DD || tag == TAG_DT)
            close_list_item(builder, TAG_DD, TAG_DT);
        close_paragraph_if_open(builder);
        if (is_heading(tag) && is_heading(node_tag(builder, current_node(builder))))
            pop(builder);
    }
    switch (tag) {
    case TAG_A: {
        // No nested links: an open <a> closes before the new one.
        for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
            if (node_tag(builder, builder->open[index]) == TAG_A) {
                pop_through(builder, (uint32_t)index);
                break;
            }
        }
        break;
    }
    case TAG_OPTION:
    case TAG_OPTGROUP:
        if (node_tag(builder, current_node(builder)) == TAG_OPTION)
            pop(builder);
        break;
    case TAG_TR:
        close_table_parts(builder, 1, 0);
        break;
    case TAG_TD:
    case TAG_TH:
        close_table_parts(builder, 0, 0);
        break;
    case TAG_TBODY:
    case TAG_THEAD:
    case TAG_TFOOT:
        close_table_parts(builder, 1, 1);
        break;
    default:
        break;
    }
    insert_element(builder, tag, token);
    if (tag == TAG_PRE || tag == TAG_LISTING || tag == TAG_TEXTAREA)
        builder->skip_next_newline = 1;
}

// Does the open element at stack position index have the end tag's name?
static int open_element_named(const TreeBuilder *builder, uint32_t index, TagId tag, const Token *token)
{
    const Node *element = &builder->document->nodes[builder->open[index]];
    if (element->tag != tag)
        return 0;
    if (tag != TAG_UNKNOWN)
        return 1;
    return element->data_length == token->length &&
           memcmp(builder->document->strings + element->data_offset, token->data, token->length) == 0;
}

static void handle_end_tag(TreeBuilder *builder, const Token *token)
{
    TagId tag = tag_lookup(token->data, token->length);
    if (tag == TAG_HTML || tag == TAG_BODY)
        return;  // Content after "</body>" still goes into the body, as in every browser.
    if (tag == TAG_HEAD) {
        if (builder->body == NODE_NONE && builder->head != NODE_NONE)
            close_head(builder);
        return;
    }
    if (tag == TAG_BR) {
        ensure_body(builder, NULL);
        insert_element(builder, TAG_BR, NULL);
        return;
    }
    if (tag == TAG_P) {
        if (find_in_scope(builder, TAG_P, SCOPE_BUTTON) < 0) {
            ensure_body(builder, NULL);
            insert_element(builder, TAG_P, NULL);
        }
        close_paragraph_if_open(builder);
        return;
    }
    if (is_heading(tag)) {
        // "</h2>" closes an open <h1>: any heading end tag closes the open heading.
        for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
            TagId open_tag = node_tag(builder, builder->open[index]);
            if (is_heading(open_tag)) {
                pop_through(builder, (uint32_t)index);
                return;
            }
            if (is_scope_boundary(open_tag, SCOPE_DEFAULT))
                return;
        }
        return;
    }
    if (tag != TAG_UNKNOWN && is_special(tag)) {
        Scope scope = SCOPE_DEFAULT;
        if (tag == TAG_LI)
            scope = SCOPE_LIST_ITEM;
        else if (tag == TAG_TR || tag == TAG_TBODY || tag == TAG_THEAD || tag == TAG_TFOOT || tag == TAG_TABLE)
            scope = SCOPE_TABLE;
        int64_t index = find_in_scope(builder, tag, scope);
        if (index >= 0)
            pop_through(builder, (uint32_t)index);
        return;
    }
    // Formatting and unknown elements: the nearest one with this name, unless a special
    // element sits in between ("<b><div></b>" leaves both open).
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        if (open_element_named(builder, (uint32_t)index, tag, token)) {
            pop_through(builder, (uint32_t)index);
            return;
        }
        if (is_special(node_tag(builder, builder->open[index])))
            return;
    }
}

Document *html_parse(const char *input, size_t length)
{
    Document *document = document_create();
    if (!document)
        return NULL;
    HtmlTokenizer tokenizer;
    if (html_tokenizer_init(&tokenizer, input, length) != 0) {
        document->out_of_memory = 1;
        return document;
    }
    // Page-load lifetime, like the tokenizer it sits next to.
    TreeBuilder *builder = arena_push(tokenizer.arena, sizeof *builder);
    if (!builder) {
        html_tokenizer_free(&tokenizer);
        document->out_of_memory = 1;
        return document;
    }
    memset(builder, 0, sizeof *builder);
    builder->document = document;
    builder->html = NODE_NONE;
    builder->head = NODE_NONE;
    builder->body = NODE_NONE;
    for (;;) {
        const Token *token = html_tokenizer_next(&tokenizer);
        if (token->kind == TOKEN_END_OF_FILE || document->out_of_memory)
            break;
        int was_skipping_newline = builder->skip_next_newline;
        switch (token->kind) {
        case TOKEN_START_TAG:
            handle_start_tag(builder, token);
            break;
        case TOKEN_END_TAG:
            handle_end_tag(builder, token);
            break;
        case TOKEN_TEXT: {
            // The data state passes NUL through; in body the spec drops it.
            if (memchr(token->data, 0, token->length)) {
                char *text = (char *)token->data;
                size_t kept = 0;
                for (size_t index = 0; index < token->length; index++) {
                    if (text[index] != 0)
                        text[kept++] = text[index];
                }
                ((Token *)token)->length = kept;
            }
            handle_text(builder, token);
            break;
        }
        case TOKEN_COMMENT: {
            uint32_t comment = document_add_node(document, NODE_COMMENT, TAG_UNKNOWN, token->data, token->length);
            document_append_child(document, current_node(builder), comment);
            break;
        }
        case TOKEN_DOCTYPE:
            if (builder->html == NODE_NONE) {
                uint32_t doctype = document_add_node(document, NODE_DOCTYPE, TAG_UNKNOWN, token->data, token->length);
                document_append_child(document, DOCUMENT_NODE_INDEX, doctype);
            }
            break;
        case TOKEN_END_OF_FILE:
            break;
        }
        // The newline skip applies to the one token right after the start tag.
        if (was_skipping_newline)
            builder->skip_next_newline = 0;
    }
    // An empty or comment-only input still gets html/head/body, like every browser.
    if (!document->out_of_memory)
        ensure_body(builder, NULL);
    html_tokenizer_free(&tokenizer);
    return document;
}
