// Arena storage for the DOM and the queries the shell runs once per page. See dom.h for
// the lifetime rules.
#include "dom.h"

#include "image.h"
#include "style.h"

#include <stdlib.h>
#include <string.h>

// Same order as TagId. Lowercase, because the tokenizer lowercases tag names.
// Sorted by bytes (tag_lookup binary-searches it): keep it so when adding a tag.
static const char *const tag_names[TAG_COUNT] = {
    "",
    "a", "abbr", "address", "applet", "area", "article", "aside", "audio",
    "b", "base", "basefont", "bgsound", "big", "blockquote", "body", "br", "button",
    "canvas", "caption", "center", "cite", "code", "col", "colgroup", "data", "datalist",
    "dd", "del", "details", "dfn", "dialog", "dir", "div", "dl", "dt",
    "em", "embed", "fieldset", "figcaption", "figure", "font", "footer", "form", "frame", "frameset",
    "h1", "h2", "h3", "h4", "h5", "h6", "head", "header", "hgroup", "hr", "html",
    "i", "iframe", "img", "input", "ins", "kbd", "keygen", "label", "legend", "li", "link",
    "listing", "main", "mark", "marquee", "menu", "meta", "meter", "nav", "nobr", "noembed", "noframes",
    "noscript", "object", "ol", "optgroup", "option", "output", "p", "param", "picture", "plaintext",
    "pre", "progress", "q", "rb", "rp", "rt", "rtc", "ruby", "s", "samp", "script", "search", "section", "select",
    "slot", "small", "source", "span", "strike", "strong", "style", "sub", "summary", "sup",
    "svg", "table", "tbody", "td", "template", "textarea", "tfoot", "th", "thead", "time",
    "title", "tr", "track", "tt", "u", "ul", "var", "video", "wbr", "xmp",
};

TagId tag_lookup(const char *name, size_t length)
{
    // Binary search: tag_names is sorted by bytes (TAG_UNKNOWN's "" first, skipped). The
    // parser asks once per tag token, so this sits on the parse's hot path (m9 measured a
    // linear scan at a third of hackernews' parse time).
    if (length == 0 || length > 10)
        return TAG_UNKNOWN;
    int low = 1;
    int high = TAG_COUNT - 1;
    while (low <= high) {
        int middle = (low + high) / 2;
        const char *candidate = tag_names[middle];
        size_t candidate_length = strlen(candidate);
        size_t shorter = candidate_length < length ? candidate_length : length;
        int order = memcmp(candidate, name, shorter);
        if (order == 0)
            order = candidate_length < length ? -1 : (candidate_length > length ? 1 : 0);
        if (order == 0)
            return (TagId)middle;
        if (order < 0)
            low = middle + 1;
        else
            high = middle - 1;
    }
    return TAG_UNKNOWN;
}

const char *tag_name(TagId tag)
{
    if ((int)tag < 0 || tag >= TAG_COUNT)
        return "";
    return tag_names[tag];
}

// A page's first chunk: room for a small page's DOM and the start of its JS runtime.
#define PAGE_ARENA_FIRST_CHUNK (64 * 1024)

Document *document_create(void)
{
    Arena *arena = arena_create(PAGE_ARENA_FIRST_CHUNK);
    if (!arena)
        return NULL;
    Document *document = arena_push(arena, sizeof *document);
    if (!document) {
        arena_destroy(arena);
        return NULL;
    }
    memset(document, 0, sizeof *document);
    document->arena = arena;
    document->focused = NODE_NONE;
    uint32_t root = document_add_node(document, NODE_DOCUMENT, TAG_UNKNOWN, NULL, 0);
    if (root != DOCUMENT_NODE_INDEX) {
        document_destroy(document);
        return NULL;
    }
    return document;
}

// The one step that frees a page: the DOM and everything else in its arena.
void document_destroy(Document *document)
{
    if (!document)
        return;
    image_table_free(document);
    style_destroy(document);
    arena_destroy(document->arena);
}

void document_release(const Document *document, void *buffer)
{
    arena_release(document->arena, buffer);
}

uint32_t document_store_string(Document *document, const char *bytes, size_t length)
{
    if (document->out_of_memory)
        return UINT32_MAX;
    // Offsets are uint32, but the real limit is the phone: a 5 MB page needs a few MB of
    // pool, and only a script looping on setAttribute/innerHTML gets near this cap.
    if (document->string_length + length >= DOM_MAXIMUM_STRING_BYTES) {
        document->out_of_memory = 1;
        return UINT32_MAX;
    }
    if (document->string_length + length > document->string_capacity) {
        size_t capacity = document->string_capacity ? document->string_capacity : 4096;
        while (capacity < document->string_length + length)
            capacity *= 2;
        char *grown = arena_resize(document->arena, document->strings, capacity);
        if (!grown) {
            document->out_of_memory = 1;
            return UINT32_MAX;
        }
        document->strings = grown;
        document->string_capacity = capacity;
    }
    uint32_t offset = (uint32_t)document->string_length;
    if (length > 0)
        memcpy(document->strings + offset, bytes, length);
    document->string_length += length;
    return offset;
}

uint32_t document_add_node(Document *document, NodeKind kind, TagId tag, const char *data, size_t data_length)
{
    if (document->out_of_memory)
        return NODE_NONE;
    // Script can create nodes forever (setInterval + innerHTML). Past the cap the page
    // gets "out of memory" exceptions instead of taking the whole app down.
    if (document->spare_count == 0 && document->node_count >= DOM_MAXIMUM_NODES) {
        document->out_of_memory = 1;
        return NODE_NONE;
    }
    if (document->spare_count == 0 && document->node_count == document->node_capacity) {
        if (document->node_capacity >= UINT32_MAX / 2) {
            document->out_of_memory = 1;
            return NODE_NONE;
        }
        uint32_t capacity = document->node_capacity ? document->node_capacity * 2 : 256;
        Node *grown = arena_resize(document->arena, document->nodes, (size_t)capacity * sizeof *grown);
        if (!grown) {
            document->out_of_memory = 1;
            return NODE_NONE;
        }
        document->nodes = grown;
        document->node_capacity = capacity;
    }
    uint32_t data_offset = 0;
    if (data_length > 0) {
        data_offset = document_store_string(document, data, data_length);
        if (data_offset == UINT32_MAX)
            return NODE_NONE;
    }
    uint32_t index = document->node_count;
    if (document->spare_count > 0) {
        document->spare_count--;
        index = document->spare_nodes[document->spare_count];
    } else {
        document->node_count++;
    }
    Node *node = &document->nodes[index];
    node->parent = NODE_NONE;
    node->first_child = NODE_NONE;
    node->last_child = NODE_NONE;
    node->next_sibling = NODE_NONE;
    node->previous_sibling = NODE_NONE;
    node->kind = (uint8_t)kind;
    node->flags = 0;
    node->tag = (uint16_t)tag;
    node->data_offset = data_offset;
    node->data_length = (uint32_t)data_length;
    node->first_attribute = 0;
    node->attribute_count = 0;
    if (kind == NODE_ELEMENT && (tag == TAG_VIDEO || tag == TAG_AUDIO))
        document->media_elements_made++;
    return index;
}

const DocumentMedia *document_media_for(const Document *document, uint32_t node)
{
    for (uint32_t index = 0; index < document->media_count; index++)
        if (document->media[index].node == node)
            return &document->media[index];
    return NULL;
}

void document_append_child(Document *document, uint32_t parent, uint32_t child)
{
    if (parent == NODE_NONE || child == NODE_NONE)
        return;
    // The tree changed: layout_generation moves on every tree or attribute change (selector.c's
    // :lang cache, the prelude's live collections read it); the parser comes through here.
    document->layout_generation++;
    Node *parent_node = &document->nodes[parent];
    Node *child_node = &document->nodes[child];
    child_node->parent = parent;
    child_node->previous_sibling = parent_node->last_child;
    child_node->next_sibling = NODE_NONE;
    if (parent_node->last_child != NODE_NONE)
        document->nodes[parent_node->last_child].next_sibling = child;
    else
        parent_node->first_child = child;
    parent_node->last_child = child;
}

const char *document_attribute(const Document *document, uint32_t node, const char *name, size_t *length)
{
    *length = 0;
    if (node >= document->node_count)
        return NULL;
    const Node *element = &document->nodes[node];
    size_t name_length = strlen(name);
    for (uint32_t index = 0; index < element->attribute_count; index++) {
        const Attribute *attribute = &document->attributes[element->first_attribute + index];
        if (attribute->name_length == name_length && memcmp(document->strings + attribute->name_offset, name, name_length) == 0) {
            *length = attribute->value_length;
            return document->strings + attribute->value_offset;
        }
    }
    return NULL;
}

int document_has_attribute(const Document *document, uint32_t node, const char *name)
{
    size_t length;
    return document_attribute(document, node, name, &length) != NULL;
}

// Pre-order successor without recursion: first child, else next sibling, else the next
// sibling of the nearest ancestor that has one.
static uint32_t next_in_tree_order(const Document *document, uint32_t node)
{
    const Node *current = &document->nodes[node];
    if (current->first_child != NODE_NONE)
        return current->first_child;
    while (node != NODE_NONE) {
        if (document->nodes[node].next_sibling != NODE_NONE)
            return document->nodes[node].next_sibling;
        node = document->nodes[node].parent;
    }
    return NODE_NONE;
}

uint32_t document_find_first(const Document *document, TagId tag)
{
    for (uint32_t node = DOCUMENT_NODE_INDEX; node != NODE_NONE; node = next_in_tree_order(document, node)) {
        const Node *current = &document->nodes[node];
        if (current->kind == NODE_ELEMENT && current->tag == tag)
            return node;
    }
    return NODE_NONE;
}

// Concatenated data of the element's direct text children (what <title> and <script>
// hold: the tokenizer gives them nothing but text).
static char *child_text(const Document *document, uint32_t element, size_t *length)
{
    size_t total = 0;
    for (uint32_t child = document->nodes[element].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
        if (document->nodes[child].kind == NODE_TEXT)
            total += document->nodes[child].data_length;
    }
    char *text = arena_alloc(document->arena, total + 1);
    if (!text) {
        *length = 0;
        return NULL;
    }
    size_t written = 0;
    for (uint32_t child = document->nodes[element].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
        const Node *node = &document->nodes[child];
        if (node->kind != NODE_TEXT)
            continue;
        memcpy(text + written, document->strings + node->data_offset, node->data_length);
        written += node->data_length;
    }
    text[written] = 0;
    *length = written;
    return text;
}

static int is_ascii_whitespace(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\f' || character == '\r';
}

char *document_title(const Document *document, size_t *length)
{
    *length = 0;
    uint32_t title = document_find_first(document, TAG_TITLE);
    if (title == NODE_NONE)
        return NULL;
    size_t raw_length;
    char *text = child_text(document, title, &raw_length);
    if (!text)
        return NULL;
    // Collapse in place: the output never runs ahead of the input.
    size_t written = 0;
    int pending_space = 0;
    for (size_t index = 0; index < raw_length; index++) {
        if (is_ascii_whitespace(text[index])) {
            pending_space = written > 0;
            continue;
        }
        if (pending_space) {
            text[written] = ' ';
            written++;
            pending_space = 0;
        }
        text[written] = text[index];
        written++;
    }
    if (written == 0) {
        arena_release(document->arena, text);
        return NULL;
    }
    text[written] = 0;
    *length = written;
    return text;
}

char *document_base_href(const Document *document, size_t *length)
{
    *length = 0;
    for (uint32_t node = DOCUMENT_NODE_INDEX; node != NODE_NONE; node = next_in_tree_order(document, node)) {
        const Node *current = &document->nodes[node];
        if (current->kind != NODE_ELEMENT || current->tag != TAG_BASE)
            continue;
        size_t href_length;
        const char *href = document_attribute(document, node, "href", &href_length);
        if (!href)
            continue;
        char *copy = arena_alloc(document->arena, href_length + 1);
        if (!copy)
            return NULL;
        memcpy(copy, href, href_length);
        copy[href_length] = 0;
        *length = href_length;
        return copy;
    }
    return NULL;
}

static int equals_ignoring_ascii_case(const char *left, size_t left_length, const char *right)
{
    size_t right_length = strlen(right);
    if (left_length != right_length)
        return 0;
    for (size_t index = 0; index < left_length; index++) {
        char character = left[index];
        if (character >= 'A' && character <= 'Z')
            character = (char)(character + 32);
        if (character != right[index])
            return 0;
    }
    return 1;
}

// <meta name="viewport" content="width=850, ...">: the layout width the page asks for in
// CSS px, or 0 for the device width (no meta, width=device-width, or a value we do not
// read). Pages built for a fixed width (Speedometer: 850) are laid out at that width and
// the shell scales the drawing down to the screen, as mobile browsers do. Pages with no
// meta at all stay at the device width: the 980 px desktop fallback browsers use makes
// most pages unreadable on a phone without pinch zoom, which this shell does not have.
float document_viewport_width(const Document *document)
{
    for (uint32_t node = DOCUMENT_NODE_INDEX; node != NODE_NONE; node = next_in_tree_order(document, node)) {
        const Node *current = &document->nodes[node];
        if (current->kind != NODE_ELEMENT || current->tag != TAG_META)
            continue;
        size_t name_length;
        const char *name = document_attribute(document, node, "name", &name_length);
        if (!name || !equals_ignoring_ascii_case(name, name_length, "viewport"))
            continue;
        size_t content_length;
        const char *content = document_attribute(document, node, "content", &content_length);
        if (!content)
            return 0;
        size_t at = 0;
        while (at < content_length) {
            while (at < content_length && (is_ascii_whitespace(content[at]) || content[at] == ',' || content[at] == ';'))
                at++;
            size_t key_start = at;
            while (at < content_length && content[at] != '=' && content[at] != ',' && content[at] != ';' && !is_ascii_whitespace(content[at]))
                at++;
            size_t key_length = at - key_start;
            while (at < content_length && is_ascii_whitespace(content[at]))
                at++;
            if (at >= content_length || content[at] != '=')
                continue;
            at++;
            while (at < content_length && is_ascii_whitespace(content[at]))
                at++;
            size_t value_start = at;
            while (at < content_length && content[at] != ',' && content[at] != ';' && !is_ascii_whitespace(content[at]))
                at++;
            if (!equals_ignoring_ascii_case(content + key_start, key_length, "width"))
                continue;
            float width = 0;
            int digits = 0;
            for (size_t index = value_start; index < at && content[index] >= '0' && content[index] <= '9'; index++) {
                width = width * 10 + (float)(content[index] - '0');
                digits++;
            }
            // The spec clamps to 1..10000; under 200 is never a real request on a phone.
            if (digits == 0 || width < 200)
                return 0;
            return width > 10000 ? 10000 : width;
        }
        return 0;
    }
    return 0;
}

// Classic script per the spec's "JavaScript MIME type essence match", or no type at all.
// type="module" is the other kind that runs (is_module_script_type); JSON and template
// types are data, not code.
static int is_classic_script_type(const char *type, size_t length)
{
    while (length > 0 && is_ascii_whitespace(type[0])) {
        type++;
        length--;
    }
    while (length > 0 && is_ascii_whitespace(type[length - 1]))
        length--;
    if (length == 0)
        return 1;
    static const char *const types[] = {
        "text/javascript", "application/javascript", "application/ecmascript", "application/x-ecmascript",
        "application/x-javascript", "text/ecmascript", "text/javascript1.0", "text/javascript1.1",
        "text/javascript1.2", "text/javascript1.3", "text/javascript1.4", "text/javascript1.5",
        "text/jscript", "text/livescript", "text/x-ecmascript", "text/x-javascript",
    };
    for (size_t index = 0; index < sizeof types / sizeof types[0]; index++) {
        if (equals_ignoring_ascii_case(type, length, types[index]))
            return 1;
    }
    return 0;
}

static int is_module_script_type(const char *type, size_t length)
{
    while (length > 0 && is_ascii_whitespace(type[0])) {
        type++;
        length--;
    }
    while (length > 0 && is_ascii_whitespace(type[length - 1]))
        length--;
    return equals_ignoring_ascii_case(type, length, "module");
}

static void put_u32(char *output, uint32_t value)
{
    output[0] = (char)(value & 0xFF);
    output[1] = (char)((value >> 8) & 0xFF);
    output[2] = (char)((value >> 16) & 0xFF);
    output[3] = (char)((value >> 24) & 0xFF);
}

static int inside_template(const Document *document, uint32_t node)
{
    for (uint32_t ancestor = document->nodes[node].parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
        if (document->nodes[ancestor].kind == NODE_ELEMENT && document->nodes[ancestor].tag == TAG_TEMPLATE)
            return 1;
    }
    return 0;
}

// ---- mutation -----------------------------------------------------------------------

uint32_t document_next_in_subtree(const Document *document, uint32_t root, uint32_t node)
{
    const Node *current = &document->nodes[node];
    if (current->first_child != NODE_NONE)
        return current->first_child;
    while (node != root && node != NODE_NONE) {
        if (document->nodes[node].next_sibling != NODE_NONE)
            return document->nodes[node].next_sibling;
        node = document->nodes[node].parent;
    }
    return NODE_NONE;
}

uint32_t document_next_queryable(const Document *document, uint32_t root, uint32_t node)
{
    const Node *current = &document->nodes[node];
    int template_element = current->kind == NODE_ELEMENT && current->tag == TAG_TEMPLATE;
    if (current->first_child != NODE_NONE && !template_element)
        return current->first_child;
    while (node != root && node != NODE_NONE) {
        if (document->nodes[node].next_sibling != NODE_NONE)
            return document->nodes[node].next_sibling;
        node = document->nodes[node].parent;
    }
    return NODE_NONE;
}

uint32_t document_attach_shadow(Document *document, uint32_t host, int closed)
{
    if (host >= document->node_count || document->nodes[host].kind != NODE_ELEMENT || (document->nodes[host].flags & NODE_FLAG_SHADOW_HOST))
        return NODE_NONE;
    if (document->shadow_count == document->shadow_capacity) {
        uint32_t capacity = document->shadow_capacity ? document->shadow_capacity * 2 : 8;
        uint32_t *hosts = arena_resize(document->arena, document->shadow_hosts, (size_t)capacity * sizeof *hosts);
        if (!hosts)
            return NODE_NONE;
        document->shadow_hosts = hosts;
        uint32_t *roots = arena_resize(document->arena, document->shadow_roots, (size_t)capacity * sizeof *roots);
        if (!roots)
            return NODE_NONE;
        document->shadow_roots = roots;
        document->shadow_capacity = capacity;
    }
    uint32_t root = document_add_node(document, NODE_DOCUMENT_FRAGMENT, TAG_UNKNOWN, NULL, 0);
    if (root == NODE_NONE)
        return NODE_NONE;
    document->nodes[root].flags |= NODE_FLAG_SHADOW_ROOT | (closed ? NODE_FLAG_SHADOW_CLOSED : 0);
    document->nodes[root].data_offset = host;
    document->nodes[host].flags |= NODE_FLAG_SHADOW_HOST;
    document->shadow_hosts[document->shadow_count] = host;
    document->shadow_roots[document->shadow_count] = root;
    document->shadow_count++;
    // What renders under host changed.
    style_invalidate_node(document, host);
    return root;
}

uint32_t document_shadow_root(const Document *document, uint32_t host)
{
    if (host >= document->node_count || !(document->nodes[host].flags & NODE_FLAG_SHADOW_HOST))
        return NODE_NONE;
    for (uint32_t index = 0; index < document->shadow_count; index++) {
        if (document->shadow_hosts[index] == host)
            return document->shadow_roots[index];
    }
    return NODE_NONE;
}

uint32_t document_shadow_host(const Document *document, uint32_t root)
{
    if (root >= document->node_count || !(document->nodes[root].flags & NODE_FLAG_SHADOW_ROOT))
        return NODE_NONE;
    return document->nodes[root].data_offset;
}

uint32_t document_composed_parent(const Document *document, uint32_t node)
{
    uint32_t parent = document->nodes[node].parent;
    if (parent != NODE_NONE && (document->nodes[parent].flags & NODE_FLAG_SHADOW_ROOT))
        return document->nodes[parent].data_offset;
    if (parent == NODE_NONE && (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT))
        return document->nodes[node].data_offset;
    return parent;
}

int document_is_connected(const Document *document, uint32_t node)
{
    while (node != NODE_NONE && node < document->node_count) {
        if (node == DOCUMENT_NODE_INDEX)
            return 1;
        uint32_t parent = document->nodes[node].parent;
        if (parent == NODE_NONE && (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT))
            parent = document->nodes[node].data_offset;
        node = parent;
    }
    return 0;
}

uint32_t document_composed_first_child(const Document *document, uint32_t node)
{
    if (document->nodes[node].flags & NODE_FLAG_SHADOW_HOST) {
        uint32_t root = document_shadow_root(document, node);
        return root == NODE_NONE ? NODE_NONE : document->nodes[root].first_child;
    }
    return document->nodes[node].first_child;
}

uint32_t document_next_composed(const Document *document, uint32_t node)
{
    return document_next_composed_in(document, DOCUMENT_NODE_INDEX, node);
}

uint32_t document_next_composed_in(const Document *document, uint32_t root, uint32_t node)
{
    uint32_t first = document_composed_first_child(document, node);
    if (first != NODE_NONE)
        return first;
    while (node != NODE_NONE && node != root && node != DOCUMENT_NODE_INDEX) {
        if (document->nodes[node].next_sibling != NODE_NONE)
            return document->nodes[node].next_sibling;
        node = document_composed_parent(document, node);
    }
    return NODE_NONE;
}

void document_remove_child(Document *document, uint32_t child)
{
    if (child >= document->node_count)
        return;
    // Computed styles depend on the tree (selectors): the old parent's subtree is stale.
    style_invalidate_node(document, document->nodes[child].parent);
    Node *node = &document->nodes[child];
    uint32_t parent = node->parent;
    if (parent == NODE_NONE)
        return;
    if (node->previous_sibling != NODE_NONE)
        document->nodes[node->previous_sibling].next_sibling = node->next_sibling;
    else
        document->nodes[parent].first_child = node->next_sibling;
    if (node->next_sibling != NODE_NONE)
        document->nodes[node->next_sibling].previous_sibling = node->previous_sibling;
    else
        document->nodes[parent].last_child = node->previous_sibling;
    node->parent = NODE_NONE;
    node->next_sibling = NODE_NONE;
    node->previous_sibling = NODE_NONE;
}

int document_is_inclusive_ancestor(const Document *document, uint32_t ancestor, uint32_t node)
{
    for (uint32_t current = node; current != NODE_NONE; current = document->nodes[current].parent) {
        if (current == ancestor)
            return 1;
    }
    return 0;
}

uint32_t document_depth(const Document *document, uint32_t node)
{
    uint32_t depth = 0;
    for (uint32_t current = document->nodes[node].parent; current != NODE_NONE; current = document->nodes[current].parent)
        depth++;
    return depth;
}

// Levels below root, counting root's children as 1 (a leaf has height 0).
static uint32_t subtree_height(const Document *document, uint32_t root)
{
    uint32_t height = 0;
    uint32_t depth = 0;
    uint32_t node = root;
    for (;;) {
        const Node *current = &document->nodes[node];
        if (current->first_child != NODE_NONE) {
            node = current->first_child;
            depth++;
            if (depth > height)
                height = depth;
            continue;
        }
        while (node != root && document->nodes[node].next_sibling == NODE_NONE) {
            node = document->nodes[node].parent;
            depth--;
        }
        if (node == root)
            return height;
        node = document->nodes[node].next_sibling;
    }
}

int document_insert_before(Document *document, uint32_t parent, uint32_t child, uint32_t reference)
{
    if (parent >= document->node_count || child >= document->node_count)
        return DOM_HIERARCHY_ERROR;
    // Computed styles depend on the tree (selectors): the new parent's subtree is stale (a
    // move also removes child from its old parent, which marks that one).
    style_invalidate_node(document, parent);
    uint8_t parent_kind = document->nodes[parent].kind;
    if (parent_kind != NODE_ELEMENT && parent_kind != NODE_DOCUMENT && parent_kind != NODE_DOCUMENT_FRAGMENT)
        return DOM_HIERARCHY_ERROR;
    // A fragment is never inserted itself: the caller moves its children one by one.
    uint8_t child_kind = document->nodes[child].kind;
    if (child_kind == NODE_DOCUMENT || child_kind == NODE_DOCUMENT_FRAGMENT || document_is_inclusive_ancestor(document, child, parent))
        return DOM_HIERARCHY_ERROR;
    if (reference != NODE_NONE && (reference >= document->node_count || document->nodes[reference].parent != parent))
        return DOM_NOT_FOUND;
    if (document_depth(document, parent) + 1 + subtree_height(document, child) > DOM_MAXIMUM_DEPTH)
        return DOM_TOO_DEEP;
    if (reference == child)
        return DOM_OK;
    document_remove_child(document, child);
    if (reference == NODE_NONE) {
        document_append_child(document, parent, child);
        return DOM_OK;
    }
    Node *node = &document->nodes[child];
    Node *before = &document->nodes[reference];
    node->parent = parent;
    node->next_sibling = reference;
    node->previous_sibling = before->previous_sibling;
    if (before->previous_sibling != NODE_NONE)
        document->nodes[before->previous_sibling].next_sibling = child;
    else
        document->nodes[parent].first_child = child;
    before->previous_sibling = child;
    return DOM_OK;
}

static int reserve_attributes(Document *document, uint32_t extra);

uint32_t document_clone_node(Document *document, uint32_t node, int deep)
{
    if (node >= document->node_count || document->nodes[node].kind == NODE_DOCUMENT)
        return NODE_NONE;
    // The copy takes the attribute texts: stale inline styles are written first (#113).
    document_style_flush_all(document);
    // A clone is detached: nothing rendered changes until it is inserted (which marks).
    // Copied by value: adding nodes may move the array.
    Node source = document->nodes[node];
    uint32_t copy = document_add_node(document, (NodeKind)source.kind, (TagId)source.tag, NULL, 0);
    if (copy == NODE_NONE)
        return NODE_NONE;
    Node *made = &document->nodes[copy];
    // Strings are never changed in place (a new value is a new string), so sharing is safe.
    made->data_offset = source.data_offset;
    made->data_length = source.data_length;
    made->flags = source.flags;
    if (source.attribute_count > 0) {
        if (!reserve_attributes(document, source.attribute_count))
            return NODE_NONE;
        memcpy(&document->attributes[document->attribute_count], &document->attributes[source.first_attribute],
               (size_t)source.attribute_count * sizeof(Attribute));
        made = &document->nodes[copy];
        made->first_attribute = document->attribute_count;
        made->attribute_count = source.attribute_count;
        document->attribute_count += source.attribute_count;
    }
    if (deep) {
        // Depth is bounded by DOM_MAXIMUM_DEPTH, so the recursion is too.
        for (uint32_t child = source.first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            uint32_t child_copy = document_clone_node(document, child, 1);
            if (child_copy == NODE_NONE)
                return NODE_NONE;
            document_append_child(document, copy, child_copy);
        }
    }
    return copy;
}

const char *document_element_name(const Document *document, uint32_t node, size_t *length)
{
    *length = 0;
    if (node >= document->node_count || document->nodes[node].kind != NODE_ELEMENT)
        return "";
    const Node *element = &document->nodes[node];
    if (element->tag != TAG_UNKNOWN) {
        const char *name = tag_name((TagId)element->tag);
        *length = strlen(name);
        return name;
    }
    *length = element->data_length;
    return element->data_length ? document->strings + element->data_offset : "";
}

static int reserve_attributes(Document *document, uint32_t extra)
{
    if (document->attribute_count > UINT32_MAX / 2 - extra) {
        document->out_of_memory = 1;
        return 0;
    }
    uint32_t needed = document->attribute_count + extra;
    if (needed <= document->attribute_capacity)
        return 1;
    uint32_t capacity = document->attribute_capacity ? document->attribute_capacity : 64;
    while (capacity < needed)
        capacity *= 2;
    Attribute *grown = arena_resize(document->arena, document->attributes, (size_t)capacity * sizeof *grown);
    if (!grown) {
        document->out_of_memory = 1;
        return 0;
    }
    document->attributes = grown;
    document->attribute_capacity = capacity;
    return 1;
}

static Attribute *find_attribute(Document *document, uint32_t node, const char *name, size_t name_length)
{
    Node *element = &document->nodes[node];
    for (uint32_t index = 0; index < element->attribute_count; index++) {
        Attribute *attribute = &document->attributes[element->first_attribute + index];
        if (attribute->name_length == name_length && memcmp(document->strings + attribute->name_offset, name, name_length) == 0)
            return attribute;
    }
    return NULL;
}

static void drop_style_block(Document *document, uint32_t node);

static int is_style_attribute(const char *name, size_t name_length)
{
    return name_length == 5 && memcmp(name, "style", 5) == 0;
}

// The attribute record itself, without the style-block rule or invalidation: what
// document_set_attribute does, and what a style flush writes through.
static int store_attribute(Document *document, uint32_t node, const char *name, size_t name_length, const char *value,
                           size_t value_length);

int document_set_attribute(Document *document, uint32_t node, const char *name, size_t name_length, const char *value,
                           size_t value_length)
{
    uint8_t kind = node < document->node_count ? document->nodes[node].kind : NODE_DOCUMENT;
    if (kind != NODE_ELEMENT && kind != NODE_PROCESSING_INSTRUCTION)
        return DOM_HIERARCHY_ERROR;
    style_invalidate_node(document, node);
    // Writing the style attribute's text makes the text the truth again (#113).
    if (is_style_attribute(name, name_length))
        drop_style_block(document, node);
    return store_attribute(document, node, name, name_length, value, value_length);
}

static int store_attribute(Document *document, uint32_t node, const char *name, size_t name_length, const char *value,
                           size_t value_length)
{
    if (name_length > UINT32_MAX || value_length > UINT32_MAX)
        return DOM_OUT_OF_MEMORY;
    Attribute *existing = find_attribute(document, node, name, name_length);
    if (existing) {
        uint32_t value_offset = document_store_string(document, value, value_length);
        if (value_offset == UINT32_MAX)
            return DOM_OUT_OF_MEMORY;
        // store_string may have moved the pool, never the attribute array.
        existing->value_offset = value_offset;
        existing->value_length = (uint32_t)value_length;
        return DOM_OK;
    }
    // An element's attributes are one contiguous run, so adding one copies the run to the
    // end of the array. The old slots become garbage until the page dies.
    uint32_t name_offset = document_store_string(document, name, name_length);
    uint32_t value_offset = document_store_string(document, value, value_length);
    if (name_offset == UINT32_MAX || value_offset == UINT32_MAX)
        return DOM_OUT_OF_MEMORY;
    Node *element = &document->nodes[node];
    uint32_t count = element->attribute_count;
    int at_end = count > 0 && element->first_attribute + count == document->attribute_count;
    if (!reserve_attributes(document, at_end ? 1 : count + 1))
        return DOM_OUT_OF_MEMORY;
    if (!at_end) {
        uint32_t first = document->attribute_count;
        if (count > 0)
            memmove(&document->attributes[first], &document->attributes[element->first_attribute], (size_t)count * sizeof(Attribute));
        element->first_attribute = first;
        document->attribute_count += count;
    }
    Attribute *added = &document->attributes[document->attribute_count];
    added->name_offset = name_offset;
    added->name_length = (uint32_t)name_length;
    added->value_offset = value_offset;
    added->value_length = (uint32_t)value_length;
    document->attribute_count++;
    element->attribute_count = count + 1;
    return DOM_OK;
}

static void remove_attribute_record(Document *document, uint32_t node, const char *name, size_t name_length);

void document_remove_attribute(Document *document, uint32_t node, const char *name, size_t name_length)
{
    if (node >= document->node_count || document->nodes[node].kind != NODE_ELEMENT)
        return;
    // Computed styles depend on attributes (selectors): the element's subtree is stale.
    style_invalidate_node(document, node);
    if (is_style_attribute(name, name_length))
        drop_style_block(document, node);
    remove_attribute_record(document, node, name, name_length);
}

static void remove_attribute_record(Document *document, uint32_t node, const char *name, size_t name_length)
{
    Attribute *found = find_attribute(document, node, name, name_length);
    if (!found)
        return;
    Node *element = &document->nodes[node];
    Attribute *last = &document->attributes[element->first_attribute + element->attribute_count - 1];
    memmove(found, found + 1, (size_t)(last - found) * sizeof(Attribute));
    element->attribute_count--;
}

// ---- inline style blocks (#113) -------------------------------------------------------
//
// See dom.h (InlineStyle) and NOTES.md "#113" for the design: CSSOM writes edit a block of
// declarations and the attribute text is written only when something reads it, so a script
// resetting 200 properties one at a time costs 200 small values, not 200 copies of a 5 KB
// attribute in the append-only pool.

static int style_space(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f';
}

static char style_lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character - 'A' + 'a') : character;
}

// A declaration's name as written against a CSS name the caller has lowercased (custom
// properties included, as the text-based code always did).
static int style_name_matches(const char *name, size_t name_length, const char *css_name, size_t css_length)
{
    if (name_length != css_length)
        return 0;
    for (size_t index = 0; index < css_length; index++) {
        if (style_lower(name[index]) != css_name[index])
            return 0;
    }
    return 1;
}

typedef struct StyleText {
    size_t name_start;
    size_t name_end;
    size_t value_start;
    size_t value_end;  // trimmed, priority not removed
} StyleText;

// The next declaration in a style attribute's text from *offset: split at ';' outside quotes
// and parentheses; a piece without a colon is skipped, as the CSS parser does. 0 at the end.
static int next_style_text(const char *text, size_t length, size_t *offset, StyleText *found)
{
    for (;;) {
        size_t position = *offset;
        while (position < length && (style_space(text[position]) || text[position] == ';'))
            position++;
        if (position >= length)
            return 0;
        size_t start = position;
        int depth = 0;
        char quote = 0;
        size_t colon = SIZE_MAX;
        while (position < length) {
            char character = text[position];
            if (quote) {
                if (character == quote)
                    quote = 0;
            } else if (character == '"' || character == '\'') {
                quote = character;
            } else if (character == '(') {
                depth++;
            } else if (character == ')') {
                depth--;
            } else if (character == ';' && depth <= 0) {
                break;
            } else if (character == ':' && colon == SIZE_MAX) {
                colon = position;
            }
            position++;
        }
        *offset = position;
        if (colon == SIZE_MAX)
            continue;
        size_t name_end = colon;
        while (name_end > start && style_space(text[name_end - 1]))
            name_end--;
        size_t value_start = colon + 1;
        while (value_start < position && style_space(text[value_start]))
            value_start++;
        size_t value_end = position;
        while (value_end > value_start && style_space(text[value_end - 1]))
            value_end--;
        *found = (StyleText){start, name_end, value_start, value_end};
        return 1;
    }
}

// Cuts a trailing "!important" (any case, spaces allowed around the '!') off a value.
static int cut_important(const char *text, size_t start, size_t *end)
{
    static const char word[] = "important";
    size_t at = *end;
    if (at - start < 10)
        return 0;
    for (size_t index = 0; index < 9; index++) {
        if (style_lower(text[at - 9 + index]) != word[index])
            return 0;
    }
    at -= 9;
    while (at > start && style_space(text[at - 1]))
        at--;
    if (at == start || text[at - 1] != '!')
        return 0;
    at--;
    while (at > start && style_space(text[at - 1]))
        at--;
    *end = at;
    return 1;
}

static uint32_t style_block_index(const Document *document, uint32_t node)
{
    if (node >= document->node_inline_styles_capacity)
        return UINT32_MAX;
    uint32_t slot = document->node_inline_styles[node];
    return slot ? slot - 1 : UINT32_MAX;
}

static void drop_style_block(Document *document, uint32_t node)
{
    uint32_t index = style_block_index(document, node);
    if (index == UINT32_MAX)
        return;
    document->inline_styles[index].node = NODE_NONE;
    document->node_inline_styles[node] = 0;
    if (document->nodes[node].flags & NODE_FLAG_STYLE_STALE) {
        document->nodes[node].flags = (uint8_t)(document->nodes[node].flags & ~NODE_FLAG_STYLE_STALE);
        document->stale_styles--;
    }
}

// Room for `extra` more declarations in the block's run. Moves the run to the end of the
// array when it is not there already (the old slots become garbage).
static int style_block_reserve(Document *document, uint32_t index, uint32_t extra)
{
    InlineStyle *style = &document->inline_styles[index];
    if (style->count + extra <= style->capacity)
        return 1;
    uint32_t capacity = (style->count + extra) * 2;
    if (capacity < 8)
        capacity = 8;
    int at_end = style->first + style->capacity == document->inline_declaration_count;
    uint32_t first = at_end ? style->first : document->inline_declaration_count;
    uint64_t needed = (uint64_t)first + capacity;
    if (needed > UINT32_MAX / 2)
        return 0;
    if (needed > document->inline_declaration_capacity) {
        uint32_t grown_capacity = document->inline_declaration_capacity ? document->inline_declaration_capacity : 64;
        while (grown_capacity < needed)
            grown_capacity *= 2;
        InlineDeclaration *grown = arena_resize(document->arena, document->inline_declarations, (size_t)grown_capacity * sizeof *grown);
        if (!grown)
            return 0;
        document->inline_declarations = grown;
        document->inline_declaration_capacity = grown_capacity;
    }
    if (!at_end && style->count > 0)
        memmove(&document->inline_declarations[first], &document->inline_declarations[style->first], (size_t)style->count * sizeof(InlineDeclaration));
    style->first = first;
    style->capacity = capacity;
    document->inline_declaration_count = first + capacity;
    return 1;
}

static void style_block_remove_at(Document *document, InlineStyle *style, uint32_t at)
{
    InlineDeclaration *run = &document->inline_declarations[style->first];
    memmove(&run[at], &run[at + 1], (size_t)(style->count - at - 1) * sizeof *run);
    style->count--;
}

// The block for node, made from its attribute text on first use. UINT32_MAX when out of memory.
// The declarations point into the text's pool string: nothing is copied.
static uint32_t style_block_make(Document *document, uint32_t node)
{
    uint32_t existing = style_block_index(document, node);
    if (existing != UINT32_MAX)
        return existing;
    if (node >= document->node_inline_styles_capacity) {
        uint32_t capacity = document->node_capacity > node ? document->node_capacity : node + 1;
        uint32_t *grown = arena_resize(document->arena, document->node_inline_styles, (size_t)capacity * sizeof *grown);
        if (!grown)
            return UINT32_MAX;
        memset(grown + document->node_inline_styles_capacity, 0, (size_t)(capacity - document->node_inline_styles_capacity) * sizeof *grown);
        document->node_inline_styles = grown;
        document->node_inline_styles_capacity = capacity;
    }
    if (document->inline_style_count == document->inline_style_capacity) {
        uint32_t capacity = document->inline_style_capacity ? document->inline_style_capacity * 2 : 16;
        InlineStyle *grown = arena_resize(document->arena, document->inline_styles, (size_t)capacity * sizeof *grown);
        if (!grown)
            return UINT32_MAX;
        document->inline_styles = grown;
        document->inline_style_capacity = capacity;
    }
    uint32_t index = document->inline_style_count;
    document->inline_styles[index] = (InlineStyle){node, document->inline_declaration_count, 0, 0};
    document->inline_style_count++;
    document->node_inline_styles[node] = index + 1;
    size_t length = 0;
    const char *text = document_attribute(document, node, "style", &length);
    if (!text)
        return index;
    uint32_t base = (uint32_t)(text - document->strings);
    size_t offset = 0;
    StyleText found;
    while (next_style_text(text, length, &offset, &found)) {
        // A later declaration of the same name wins, and takes the later place.
        InlineStyle *style = &document->inline_styles[index];
        for (uint32_t at = 0; at < style->count; at++) {
            const InlineDeclaration *declaration = &document->inline_declarations[style->first + at];
            if (declaration->name_length == found.name_end - found.name_start &&
                memcmp(document->strings + declaration->name_offset, text + found.name_start, declaration->name_length) == 0) {
                style_block_remove_at(document, style, at);
                break;
            }
        }
        if (!style_block_reserve(document, index, 1)) {
            drop_style_block(document, node);
            return UINT32_MAX;
        }
        style = &document->inline_styles[index];
        size_t value_end = found.value_end;
        int important = cut_important(text, found.value_start, &value_end);
        document->inline_declarations[style->first + style->count] = (InlineDeclaration){
            base + (uint32_t)found.name_start, (uint32_t)(found.name_end - found.name_start), base + (uint32_t)found.value_start,
            (uint32_t)(value_end - found.value_start), (uint32_t)(value_end - found.value_start), (uint32_t)important};
        style->count++;
    }
    return index;
}

static void mark_style_stale(Document *document, uint32_t node)
{
    if (document->nodes[node].flags & NODE_FLAG_STYLE_STALE)
        return;
    document->nodes[node].flags = (uint8_t)(document->nodes[node].flags | NODE_FLAG_STYLE_STALE);
    document->stale_styles++;
}

int document_style_set(Document *document, uint32_t node, const char *name, size_t name_length, const char *value, size_t value_length,
                       int important)
{
    if (node >= document->node_count || document->nodes[node].kind != NODE_ELEMENT)
        return DOM_HIERARCHY_ERROR;
    if (name_length > UINT32_MAX || value_length > UINT32_MAX)
        return DOM_OUT_OF_MEMORY;
    uint32_t index = style_block_make(document, node);
    if (index == UINT32_MAX)
        return DOM_OUT_OF_MEMORY;
    InlineStyle *style = &document->inline_styles[index];
    uint32_t found = UINT32_MAX;
    for (uint32_t at = 0; at < style->count; at++) {
        const InlineDeclaration *declaration = &document->inline_declarations[style->first + at];
        if (style_name_matches(document->strings + declaration->name_offset, declaration->name_length, name, name_length))
            found = at;
    }
    if (found == UINT32_MAX && value_length == 0)
        return DOM_OK;  // removing what is not there changes nothing
    InlineDeclaration kept = {0};
    if (found != UINT32_MAX) {
        kept = document->inline_declarations[style->first + found];
        style_block_remove_at(document, style, found);
    }
    if (value_length > 0) {
        if (found == UINT32_MAX) {
            uint32_t name_offset = document_store_string(document, name, name_length);
            if (name_offset == UINT32_MAX)
                return DOM_OUT_OF_MEMORY;
            kept.name_offset = name_offset;
            kept.name_length = (uint32_t)name_length;
        }
        if (found != UINT32_MAX && value_length <= kept.value_capacity) {
            // This declaration's own slot: nothing else points into it once the block owns it.
            memcpy(document->strings + kept.value_offset, value, value_length);
        } else {
            uint32_t value_offset = document_store_string(document, value, value_length);
            if (value_offset == UINT32_MAX)
                return DOM_OUT_OF_MEMORY;
            kept.value_offset = value_offset;
            kept.value_capacity = (uint32_t)value_length;
        }
        kept.value_length = (uint32_t)value_length;
        kept.important = important ? 1 : 0;
        if (!style_block_reserve(document, index, 1))
            return DOM_OUT_OF_MEMORY;
        style = &document->inline_styles[index];
        document->inline_declarations[style->first + style->count] = kept;
        style->count++;
        // The attribute exists from the first declaration on (hasAttribute, attribute order);
        // its text is written by the flush.
        if (!find_attribute(document, node, "style", 5) && store_attribute(document, node, "style", 5, "", 0) != DOM_OK)
            return DOM_OUT_OF_MEMORY;
    }
    mark_style_stale(document, node);
    // An emptied block removes the attribute now, so the attribute's presence never lags.
    if (document->inline_styles[index].count == 0)
        return document_style_flush(document, node);
    return DOM_OK;
}

const char *document_style_get(const Document *document, uint32_t node, const char *name, size_t name_length, size_t *value_length,
                               int *important)
{
    *value_length = 0;
    *important = 0;
    if (node >= document->node_count)
        return NULL;
    uint32_t index = style_block_index(document, node);
    if (index != UINT32_MAX) {
        const InlineStyle *style = &document->inline_styles[index];
        for (uint32_t at = style->count; at > 0; at--) {
            const InlineDeclaration *declaration = &document->inline_declarations[style->first + at - 1];
            if (style_name_matches(document->strings + declaration->name_offset, declaration->name_length, name, name_length)) {
                *value_length = declaration->value_length;
                *important = (int)declaration->important;
                return document->strings + declaration->value_offset;
            }
        }
        return NULL;
    }
    size_t length = 0;
    const char *text = document_attribute(document, node, "style", &length);
    if (!text)
        return NULL;
    const char *result = NULL;
    size_t offset = 0;
    StyleText found;
    while (next_style_text(text, length, &offset, &found)) {
        if (!style_name_matches(text + found.name_start, found.name_end - found.name_start, name, name_length))
            continue;
        size_t value_end = found.value_end;
        *important = cut_important(text, found.value_start, &value_end);
        *value_length = value_end - found.value_start;
        result = text + found.value_start;  // the last one wins, as in the cascade
    }
    return result;
}

// "name: value[ !important];" joined by spaces: the format the text-based code wrote.
int document_style_flush(Document *document, uint32_t node)
{
    if (node >= document->node_count || !(document->nodes[node].flags & NODE_FLAG_STYLE_STALE))
        return DOM_OK;
    uint32_t index = style_block_index(document, node);
    int status = DOM_OK;
    if (index != UINT32_MAX && document->inline_styles[index].count > 0) {
        const InlineStyle *style = &document->inline_styles[index];
        size_t size = 0;
        for (uint32_t at = 0; at < style->count; at++) {
            const InlineDeclaration *declaration = &document->inline_declarations[style->first + at];
            // ' ' + name + ": " + value + " !important" + ';' = name + value + 15 at most.
            size += declaration->name_length + declaration->value_length + 15;
        }
        char *text = arena_alloc(document->arena, size);
        if (!text)
            return DOM_OUT_OF_MEMORY;
        size_t used = 0;
        for (uint32_t at = 0; at < style->count; at++) {
            const InlineDeclaration *declaration = &document->inline_declarations[style->first + at];
            if (at > 0)
                text[used++] = ' ';
            memcpy(text + used, document->strings + declaration->name_offset, declaration->name_length);
            used += declaration->name_length;
            text[used++] = ':';
            text[used++] = ' ';
            memcpy(text + used, document->strings + declaration->value_offset, declaration->value_length);
            used += declaration->value_length;
            if (declaration->important) {
                memcpy(text + used, " !important", 11);
                used += 11;
            }
            text[used++] = ';';
        }
        status = store_attribute(document, node, "style", 5, text, used);
        arena_release(document->arena, text);
    } else {
        remove_attribute_record(document, node, "style", 5);
    }
    if (status == DOM_OK) {
        document->nodes[node].flags = (uint8_t)(document->nodes[node].flags & ~NODE_FLAG_STYLE_STALE);
        document->stale_styles--;
    }
    return status;
}

void document_style_flush_all(Document *document)
{
    for (uint32_t index = 0; index < document->inline_style_count && document->stale_styles > 0; index++) {
        uint32_t node = document->inline_styles[index].node;
        if (node != NODE_NONE)
            document_style_flush(document, node);
    }
}

// Growable output for the text and HTML producers below, in the document's arena. failed
// sticks once a resize fails; the producer then returns NULL instead of a truncated string.
typedef struct Buffer {
    Arena *arena;
    char *bytes;
    size_t length;
    size_t capacity;
    int failed;
} Buffer;

static void buffer_append(Buffer *buffer, const char *bytes, size_t length)
{
    if (buffer->failed)
        return;
    if (buffer->length + length + 1 > buffer->capacity) {
        size_t capacity = buffer->capacity ? buffer->capacity : 256;
        while (capacity < buffer->length + length + 1)
            capacity *= 2;
        char *grown = arena_resize(buffer->arena, buffer->bytes, capacity);
        if (!grown) {
            buffer->failed = 1;
            return;
        }
        buffer->bytes = grown;
        buffer->capacity = capacity;
    }
    memcpy(buffer->bytes + buffer->length, bytes, length);
    buffer->length += length;
    buffer->bytes[buffer->length] = 0;
}

static char *buffer_finish(Buffer *buffer, size_t *length)
{
    if (!buffer->failed && !buffer->bytes)
        buffer_append(buffer, "", 0);
    if (buffer->failed) {
        arena_release(buffer->arena, buffer->bytes);
        *length = 0;
        return NULL;
    }
    *length = buffer->length;
    return buffer->bytes;
}

char *document_text_content(const Document *document, uint32_t node, size_t *length)
{
    Buffer buffer = { .arena = document->arena };
    const Node *root = &document->nodes[node];
    if (node_kind_has_data(root->kind)) {
        buffer_append(&buffer, document->strings + root->data_offset, root->data_length);
        return buffer_finish(&buffer, length);
    }
    for (uint32_t current = root->first_child; current != NODE_NONE; current = document_next_in_subtree(document, node, current)) {
        const Node *text = &document->nodes[current];
        if ((text->kind == NODE_TEXT || text->kind == NODE_CDATA_SECTION) && text->data_length > 0)
            buffer_append(&buffer, document->strings + text->data_offset, text->data_length);
    }
    return buffer_finish(&buffer, length);
}

static void remove_all_children(Document *document, uint32_t node)
{
    while (document->nodes[node].first_child != NODE_NONE)
        document_remove_child(document, document->nodes[node].first_child);
}

int document_set_text_content(Document *document, uint32_t node, const char *text, size_t length)
{
    if (node >= document->node_count)
        return DOM_HIERARCHY_ERROR;
    // An element's children are replaced (its subtree is stale); a text node's data only
    // matters to its parent (:empty, and layout).
    style_invalidate_node(document, document->nodes[node].kind == NODE_ELEMENT ? node : document->nodes[node].parent);
    Node *target = &document->nodes[node];
    if (node_kind_has_data(target->kind)) {
        uint32_t offset = length ? document_store_string(document, text, length) : 0;
        if (offset == UINT32_MAX || length > UINT32_MAX)
            return DOM_OUT_OF_MEMORY;
        document->nodes[node].data_offset = offset;
        document->nodes[node].data_length = (uint32_t)length;
        return DOM_OK;
    }
    // Elements and fragments (shadow roots too) have their children replaced; document and
    // doctype ignore it, per spec. jQuery 3 empties its parse fragment this way (#155).
    if (target->kind != NODE_ELEMENT && target->kind != NODE_DOCUMENT_FRAGMENT)
        return DOM_OK;
    uint32_t added = NODE_NONE;
    if (length > 0) {
        added = document_add_node(document, NODE_TEXT, TAG_UNKNOWN, text, length);
        if (added == NODE_NONE)
            return DOM_OUT_OF_MEMORY;
    }
    remove_all_children(document, node);
    if (added != NODE_NONE)
        document_append_child(document, node, added);
    return DOM_OK;
}

static int is_void_element(TagId tag)
{
    switch (tag) {
    case TAG_AREA: case TAG_BASE: case TAG_BR: case TAG_COL: case TAG_EMBED: case TAG_HR: case TAG_IMG: case TAG_INPUT:
    case TAG_KEYGEN: case TAG_LINK: case TAG_META: case TAG_PARAM: case TAG_SOURCE: case TAG_TRACK: case TAG_WBR:
        return 1;
    default:
        return 0;
    }
}

// Children of these serialize as raw text: the tokenizer read them raw, so escaping them
// would change the script on a round trip.
static int is_raw_text_element(TagId tag)
{
    switch (tag) {
    case TAG_SCRIPT: case TAG_STYLE: case TAG_XMP: case TAG_IFRAME: case TAG_NOEMBED: case TAG_NOFRAMES: case TAG_PLAINTEXT:
    case TAG_NOSCRIPT:
        return 1;
    default:
        return 0;
    }
}

static void append_escaped(Buffer *buffer, const char *text, size_t length, int in_attribute)
{
    size_t start = 0;
    for (size_t index = 0; index < length; index++) {
        const char *replacement = NULL;
        size_t skip = 1;
        unsigned char character = (unsigned char)text[index];
        if (character == '&')
            replacement = "&amp;";
        else if (character == '"' && in_attribute)
            replacement = "&quot;";
        else if (character == '<' && !in_attribute)
            replacement = "&lt;";
        else if (character == '>' && !in_attribute)
            replacement = "&gt;";
        else if (character == 0xC2 && index + 1 < length && (unsigned char)text[index + 1] == 0xA0) {
            replacement = "&nbsp;";
            skip = 2;
        }
        if (!replacement)
            continue;
        buffer_append(buffer, text + start, index - start);
        buffer_append(buffer, replacement, strlen(replacement));
        index += skip - 1;
        start = index + 1;
    }
    buffer_append(buffer, text + start, length - start);
}

static void append_start_tag(Buffer *buffer, const Document *document, uint32_t node)
{
    const Node *element = &document->nodes[node];
    size_t name_length;
    const char *name = document_element_name(document, node, &name_length);
    buffer_append(buffer, "<", 1);
    buffer_append(buffer, name, name_length);
    for (uint32_t index = 0; index < element->attribute_count; index++) {
        const Attribute *attribute = &document->attributes[element->first_attribute + index];
        buffer_append(buffer, " ", 1);
        buffer_append(buffer, document->strings + attribute->name_offset, attribute->name_length);
        buffer_append(buffer, "=\"", 2);
        append_escaped(buffer, document->strings + attribute->value_offset, attribute->value_length, 1);
        buffer_append(buffer, "\"", 1);
    }
    buffer_append(buffer, ">", 1);
}

static void append_end_tag(Buffer *buffer, const Document *document, uint32_t node)
{
    const Node *element = &document->nodes[node];
    if (element->kind != NODE_ELEMENT || is_void_element((TagId)element->tag))
        return;
    size_t name_length;
    const char *name = document_element_name(document, node, &name_length);
    buffer_append(buffer, "</", 2);
    buffer_append(buffer, name, name_length);
    buffer_append(buffer, ">", 1);
}

static void append_node_open(Buffer *buffer, const Document *document, uint32_t node)
{
    const Node *current = &document->nodes[node];
    const char *data = document->strings + current->data_offset;
    switch (current->kind) {
    case NODE_ELEMENT:
        append_start_tag(buffer, document, node);
        break;
    case NODE_CDATA_SECTION:
    case NODE_TEXT: {
        uint32_t parent = current->parent;
        int raw = parent != NODE_NONE && document->nodes[parent].kind == NODE_ELEMENT &&
                  is_raw_text_element((TagId)document->nodes[parent].tag);
        if (raw)
            buffer_append(buffer, data, current->data_length);
        else
            append_escaped(buffer, data, current->data_length, 0);
        break;
    }
    case NODE_COMMENT:
        buffer_append(buffer, "<!--", 4);
        buffer_append(buffer, data, current->data_length);
        buffer_append(buffer, "-->", 3);
        break;
    case NODE_DOCTYPE:
        buffer_append(buffer, "<!DOCTYPE ", 10);
        buffer_append(buffer, data, current->data_length);
        buffer_append(buffer, ">", 1);
        break;
    case NODE_PROCESSING_INSTRUCTION: {
        size_t target_length;
        const char *target = document_attribute(document, node, "target", &target_length);
        buffer_append(buffer, "<?", 2);
        if (target)
            buffer_append(buffer, target, target_length);
        buffer_append(buffer, " ", 1);
        buffer_append(buffer, data, current->data_length);
        buffer_append(buffer, ">", 1);
        break;
    }
    default:
        break;
    }
}

// root's children, serialized into buffer. Iterative: each end tag is written when the walk
// leaves its element.
static void append_children(Buffer *buffer, const Document *document, uint32_t root)
{
    uint32_t node = document->nodes[root].first_child;
    while (node != NODE_NONE) {
        append_node_open(buffer, document, node);
        const Node *current = &document->nodes[node];
        int descend = current->kind == NODE_ELEMENT && current->first_child != NODE_NONE && !is_void_element((TagId)current->tag);
        if (descend) {
            node = current->first_child;
            continue;
        }
        append_end_tag(buffer, document, node);
        while (node != NODE_NONE && document->nodes[node].next_sibling == NODE_NONE) {
            node = document->nodes[node].parent;
            if (node == root || node == NODE_NONE) {
                node = NODE_NONE;
                break;
            }
            append_end_tag(buffer, document, node);
        }
        if (node != NODE_NONE)
            node = document->nodes[node].next_sibling;
    }
}

char *document_serialize_children(const Document *document, uint32_t root, size_t *length)
{
    Buffer buffer = { .arena = document->arena };
    append_children(&buffer, document, root);
    return buffer_finish(&buffer, length);
}

char *document_serialize_node(const Document *document, uint32_t node, size_t *length)
{
    Buffer buffer = { .arena = document->arena };
    append_node_open(&buffer, document, node);
    const Node *current = &document->nodes[node];
    if (current->kind == NODE_ELEMENT && !is_void_element((TagId)current->tag)) {
        append_children(&buffer, document, node);
        append_end_tag(&buffer, document, node);
    }
    return buffer_finish(&buffer, length);
}

uint32_t document_html_element(const Document *document)
{
    for (uint32_t child = document->nodes[DOCUMENT_NODE_INDEX].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
        if (document->nodes[child].kind == NODE_ELEMENT)
            return child;
    }
    return NODE_NONE;
}

uint32_t document_body_element(const Document *document)
{
    uint32_t html = document_html_element(document);
    if (html == NODE_NONE)
        return NODE_NONE;
    for (uint32_t child = document->nodes[html].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
        if (document->nodes[child].kind == NODE_ELEMENT && document->nodes[child].tag == TAG_BODY)
            return child;
    }
    return NODE_NONE;
}

// Copies one node (not its children) from source into document: kind, tag, name or data,
// attributes. Returns the new index or NODE_NONE.
static uint32_t import_node(Document *document, const Document *source, uint32_t node)
{
    const Node *original = &source->nodes[node];
    // Shadow roots keep their host index in data_offset: no string to copy.
    int shadow_root = (original->flags & NODE_FLAG_SHADOW_ROOT) != 0;
    uint32_t copy = document_add_node(document, (NodeKind)original->kind, (TagId)original->tag,
                                      shadow_root ? NULL : source->strings + original->data_offset, shadow_root ? 0 : original->data_length);
    if (copy == NODE_NONE)
        return NODE_NONE;
    // Namespace flags (svg, math) travel with the node; shadow and display state do not.
    document->nodes[copy].flags = original->flags & (NODE_FLAG_SVG | NODE_FLAG_MATHML);
    for (uint32_t index = 0; index < original->attribute_count; index++) {
        const Attribute *attribute = &source->attributes[original->first_attribute + index];
        int status = document_set_attribute(document, copy, source->strings + attribute->name_offset, attribute->name_length,
                                            source->strings + attribute->value_offset, attribute->value_length);
        if (status != DOM_OK)
            return NODE_NONE;
    }
    return copy;
}

uint32_t document_subtree_size(const Document *document, uint32_t root)
{
    uint32_t count = 0;
    for (uint32_t node = root; node != NODE_NONE; node = document_next_in_subtree(document, root, node)) {
        count++;
        if (document->nodes[node].flags & NODE_FLAG_SHADOW_HOST) {
            uint32_t shadow = document_shadow_root(document, node);
            if (shadow != NODE_NONE)
                count += document_subtree_size(document, shadow);
        }
    }
    return count;
}

static uint32_t import_subtree(Document *target, const Document *source, uint32_t node, uint32_t *pairs, uint32_t capacity, uint32_t *count,
                               uint32_t depth)
{
    if (depth > DOM_MAXIMUM_DEPTH)
        return NODE_NONE;
    uint32_t copy = import_node(target, source, node);
    if (copy == NODE_NONE)
        return NODE_NONE;
    if (*count < capacity) {
        pairs[*count * 2] = node;
        pairs[*count * 2 + 1] = copy;
        (*count)++;
    }
    for (uint32_t child = source->nodes[node].first_child; child != NODE_NONE; child = source->nodes[child].next_sibling) {
        uint32_t child_copy = import_subtree(target, source, child, pairs, capacity, count, depth + 1);
        if (child_copy == NODE_NONE)
            return NODE_NONE;
        document_append_child(target, copy, child_copy);
    }
    if (source->nodes[node].flags & NODE_FLAG_SHADOW_HOST) {
        uint32_t shadow = document_shadow_root(source, node);
        if (shadow != NODE_NONE) {
            uint32_t root = document_attach_shadow(target, copy, (source->nodes[shadow].flags & NODE_FLAG_SHADOW_CLOSED) != 0);
            if (root != NODE_NONE) {
                if (*count < capacity) {
                    pairs[*count * 2] = shadow;
                    pairs[*count * 2 + 1] = root;
                    (*count)++;
                }
                for (uint32_t child = source->nodes[shadow].first_child; child != NODE_NONE; child = source->nodes[child].next_sibling) {
                    uint32_t child_copy = import_subtree(target, source, child, pairs, capacity, count, depth + 1);
                    if (child_copy == NODE_NONE)
                        return NODE_NONE;
                    document_append_child(target, root, child_copy);
                }
            }
        }
    }
    return copy;
}

uint32_t document_import_subtree(Document *target, const Document *source, uint32_t root, uint32_t *pairs, uint32_t capacity, uint32_t *count)
{
    *count = 0;
    if (root >= source->node_count || source->nodes[root].kind == NODE_DOCUMENT)
        return NODE_NONE;
    return import_subtree(target, source, root, pairs, capacity, count, 0);
}

int document_set_inner_html(Document *document, uint32_t parent, const char *html, size_t length)
{
    // The parent's subtree is replaced: stale from here.
    if (parent < document->node_count)
        style_invalidate_node(document, parent);
    // Elements, and shadow roots (ShadowRoot.innerHTML parses as if into a <div>).
    if (parent >= document->node_count ||
        (document->nodes[parent].kind != NODE_ELEMENT && !(document->nodes[parent].flags & NODE_FLAG_SHADOW_ROOT)))
        return DOM_HIERARCHY_ERROR;
    // The fragment parsing algorithm with parent as the context element (a shadow root
    // parses as if into a <div>), built in this document under a detached root: the parent
    // is untouched until the parse has succeeded, and a failure leaves only detached
    // garbage in the arena.
    const Node *context = &document->nodes[parent];
    size_t context_length = 3;
    const char *context_name = "div";
    int context_namespace = 0;
    if (context->kind == NODE_ELEMENT) {
        context_name = document_element_name(document, parent, &context_length);
        context_namespace = (context->flags & NODE_FLAG_SVG) ? 1 : (context->flags & NODE_FLAG_MATHML) ? 2 : 0;
    }
    uint32_t context_element;
    uint32_t root = html_parse_fragment_into(document, html, length, context_name, context_length, context_namespace, &context_element);
    if (root == NODE_NONE)
        return DOM_OUT_OF_MEMORY;
    if (document_depth(document, parent) + subtree_height(document, root) > DOM_MAXIMUM_DEPTH)
        return DOM_TOO_DEEP;
    remove_all_children(document, parent);
    // The root's children move over as one sibling list.
    uint32_t first = document->nodes[root].first_child;
    uint32_t last = document->nodes[root].last_child;
    for (uint32_t child = first; child != NODE_NONE; child = document->nodes[child].next_sibling)
        document->nodes[child].parent = parent;
    document->nodes[root].first_child = NODE_NONE;
    document->nodes[root].last_child = NODE_NONE;
    document->nodes[parent].first_child = first;
    document->nodes[parent].last_child = last;
    // The holder, the context element and the root are dead now (nothing outside the parse
    // ever saw their indices); unlinked, they are the next nodes anything makes.
    uint32_t dead[3] = {document->nodes[root].parent, context_element, root};
    for (int index = 0; index < 3; index++) {
        if (dead[index] == NODE_NONE || document->spare_count == 3)
            continue;
        Node *node = &document->nodes[dead[index]];
        node->parent = NODE_NONE;
        node->first_child = NODE_NONE;
        node->last_child = NODE_NONE;
        node->next_sibling = NODE_NONE;
        node->previous_sibling = NODE_NONE;
        document->spare_nodes[document->spare_count] = dead[index];
        document->spare_count++;
    }
    return DOM_OK;
}

int document_set_title(Document *document, const char *text, size_t length)
{
    uint32_t title = document_find_first(document, TAG_TITLE);
    if (title == NODE_NONE) {
        uint32_t head = document_find_first(document, TAG_HEAD);
        uint32_t parent = head != NODE_NONE ? head : document_html_element(document);
        if (parent == NODE_NONE)
            return DOM_HIERARCHY_ERROR;
        title = document_add_node(document, NODE_ELEMENT, TAG_TITLE, NULL, 0);
        if (title == NODE_NONE)
            return DOM_OUT_OF_MEMORY;
        int status = document_insert_before(document, parent, title, document->nodes[parent].first_child);
        if (status != DOM_OK)
            return status;
    }
    return document_set_text_content(document, title, text, length);
}

static int append_script_entry(Buffer *buffer, int external, int flags, const char *bytes, size_t length)
{
    if (length > UINT32_MAX - 16)
        return 0;
    char header[6];
    header[0] = (char)external;
    header[1] = (char)flags;
    put_u32(header + 2, (uint32_t)length);
    buffer_append(buffer, header, 6);
    buffer_append(buffer, bytes, length);
    return !buffer->failed;
}

// The one walk over classic scripts in run order: packs them into buffer when it is not
// NULL, and stores the first capacity script nodes in nodes. document_scripts and
// document_script_nodes share it, so the ordinal the shell runs a script under always
// names the same <script>.
static void walk_scripts(const Document *document, Buffer *buffer, uint32_t *count_out, uint32_t *nodes, uint32_t capacity)
{
    uint32_t count = 0;
    // Pass 0: parser-blocking scripts. Pass 1: deferred ones. Same filters both times.
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t node = DOCUMENT_NODE_INDEX; node != NODE_NONE; node = next_in_tree_order(document, node)) {
            const Node *current = &document->nodes[node];
            if (current->kind != NODE_ELEMENT || current->tag != TAG_SCRIPT)
                continue;
            size_t type_length;
            const char *type = document_attribute(document, node, "type", &type_length);
            int module = type && is_module_script_type(type, type_length);
            if (type && !module && !is_classic_script_type(type, type_length))
                continue;
            // nomodule is the fallback for browsers without modules; this one has them.
            if (!module && document_has_attribute(document, node, "nomodule"))
                continue;
            if (inside_template(document, node))
                continue;
            size_t src_length;
            const char *src = document_attribute(document, node, "src", &src_length);
            // defer and async only mean something on external classic scripts. A module is
            // deferred whether inline or not, and runs in document order with the deferred
            // classic ones; async (run when ready) is treated as defer for both.
            int deferred = module || (src && (document_has_attribute(document, node, "defer") || document_has_attribute(document, node, "async")));
            if (deferred != pass)
                continue;
            int flags = deferred | (module << 1);
            if (src) {
                // An empty src is an error event in a browser; here it is simply nothing.
                if (src_length == 0)
                    continue;
                if (buffer && !append_script_entry(buffer, 1, flags, src, src_length))
                    goto done;
                if (nodes && count < capacity)
                    nodes[count] = node;
                count++;
                continue;
            }
            size_t text_length;
            char *text = child_text(document, node, &text_length);
            if (!text)
                goto done;
            int blank = 1;
            for (size_t index = 0; index < text_length && blank; index++)
                blank = is_ascii_whitespace(text[index]);
            int stored = blank || !buffer || append_script_entry(buffer, 0, flags, text, text_length);
            arena_release(document->arena, text);
            if (!stored)
                goto done;
            if (!blank) {
                if (nodes && count < capacity)
                    nodes[count] = node;
                count++;
            }
        }
    }
done:
    if (count_out)
        *count_out = count;
}

uint32_t document_script_nodes(const Document *document, uint32_t *nodes, uint32_t capacity)
{
    uint32_t count = 0;
    walk_scripts(document, NULL, &count, nodes, capacity);
    return count;
}

char *document_scripts(const Document *document, size_t *length)
{
    *length = 0;
    Buffer buffer = { .arena = document->arena };
    char count_bytes[4] = {0};
    buffer_append(&buffer, count_bytes, 4);
    uint32_t count = 0;
    walk_scripts(document, &buffer, &count, NULL, 0);
    size_t used;
    char *packed = buffer_finish(&buffer, &used);
    if (!packed || count == 0) {
        arena_release(document->arena, packed);
        return NULL;
    }
    put_u32(packed, count);
    *length = used;
    return packed;
}
