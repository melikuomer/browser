// The DOM: one arena per document, owned by the tab that shows it. That arena is the page
// arena: the page's JS runtime, wrappers, listeners and timers are allocated in it too
// (js_seam.c), so a page ends in one arena_destroy.
//
// Lifetime: html_parse creates a Document on whatever thread fetched the page (page-load
// lifetime so far, nobody else can see it). From the moment the tab adopts it, the tab's
// JS thread owns it, and it dies in one document_destroy when the tab navigates away or
// closes. Nothing inside outlives it and nothing outside points into it except by index.
//
// Nodes reference each other by uint32 index into Document.nodes, never by pointer: the
// arrays grow with realloc while parsing (and in milestone 3 while scripts add nodes), and
// an index survives that where a pointer would dangle. NODE_NONE is "no node". Strings
// (tag names of unknown elements, attribute names and values, text) live in one byte pool
// and are referenced by offset + length.
#ifndef BROWSER_DOM_H
#define BROWSER_DOM_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"

#define NODE_NONE UINT32_MAX
#define DOCUMENT_NODE_INDEX 0u

// Past this many open elements the tree builder stops nesting and adds new elements as
// siblings of the deepest one, the way Blink does at 512. It bounds the recursion in
// layout and in everything else that walks the tree, so a page of 100k "<div>"s costs
// memory, not the native stack.
#define DOM_MAXIMUM_DEPTH 512

// Caps on what one page's arena may grow to (script-created nodes and strings included).
// Past either, every further add fails and sets out_of_memory: 2M nodes is 80 MB of Node,
// far beyond any real page.
#define DOM_MAXIMUM_NODES (2u * 1024u * 1024u)
#define DOM_MAXIMUM_STRING_BYTES ((size_t)128 * 1024 * 1024)

typedef enum NodeKind {
    NODE_DOCUMENT = 0,
    NODE_ELEMENT,
    NODE_TEXT,
    NODE_COMMENT,
    NODE_DOCTYPE,
    NODE_DOCUMENT_FRAGMENT,  // made by script; never in the tree (inserting one moves its children)
    // Made by script only (m10; there is no XML parser): never laid out or styled. A
    // processing instruction's data is its data and its target is its one attribute,
    // named "target", so clone and import carry it with no special case. A CDATA section
    // is a Text node to the DOM (data, textContent, serialized escaped in HTML).
    NODE_PROCESSING_INSTRUCTION,
    NODE_CDATA_SECTION,
} NodeKind;

// Text, comment, processing instruction, CDATA: the kinds that hold data (CharacterData).
static inline int node_kind_has_data(uint8_t kind)
{
    return kind == NODE_TEXT || kind == NODE_COMMENT || kind == NODE_PROCESSING_INSTRUCTION || kind == NODE_CDATA_SECTION;
}

// Every tag the tree builder or layout treats specially. Anything else is TAG_UNKNOWN with
// its name in the string pool. Order is the order of tag_names in dom.c. (m9 added the
// ones the spec's tree builder names: basefont, bgsound, font, frame, nobr, rb, rtc, ruby;
// #54 the ones with interfaces of their own: data, datalist, label, meter, output, time.)
typedef enum TagId {
    TAG_UNKNOWN = 0,
    TAG_A, TAG_ABBR, TAG_ADDRESS, TAG_APPLET, TAG_AREA, TAG_ARTICLE, TAG_ASIDE, TAG_AUDIO,
    TAG_B, TAG_BASE, TAG_BASEFONT, TAG_BGSOUND, TAG_BIG, TAG_BLOCKQUOTE, TAG_BODY, TAG_BR, TAG_BUTTON,
    TAG_CANVAS, TAG_CAPTION, TAG_CENTER, TAG_CITE, TAG_CODE, TAG_COL, TAG_COLGROUP, TAG_DATA, TAG_DATALIST,
    TAG_DD, TAG_DEL, TAG_DETAILS, TAG_DFN, TAG_DIALOG, TAG_DIR, TAG_DIV, TAG_DL, TAG_DT,
    TAG_EM, TAG_EMBED, TAG_FIELDSET, TAG_FIGCAPTION, TAG_FIGURE, TAG_FONT, TAG_FOOTER, TAG_FORM, TAG_FRAME, TAG_FRAMESET,
    TAG_H1, TAG_H2, TAG_H3, TAG_H4, TAG_H5, TAG_H6, TAG_HEAD, TAG_HEADER, TAG_HGROUP, TAG_HR, TAG_HTML,
    TAG_I, TAG_IFRAME, TAG_IMG, TAG_INPUT, TAG_INS, TAG_KBD, TAG_KEYGEN, TAG_LABEL, TAG_LEGEND, TAG_LI, TAG_LINK,
    TAG_LISTING, TAG_MAIN, TAG_MARK, TAG_MARQUEE, TAG_MENU, TAG_META, TAG_METER, TAG_NAV, TAG_NOBR, TAG_NOEMBED, TAG_NOFRAMES,
    TAG_NOSCRIPT, TAG_OBJECT, TAG_OL, TAG_OPTGROUP, TAG_OPTION, TAG_OUTPUT, TAG_P, TAG_PARAM, TAG_PICTURE, TAG_PLAINTEXT,
    TAG_PRE, TAG_PROGRESS, TAG_Q, TAG_RB, TAG_RP, TAG_RT, TAG_RTC, TAG_RUBY, TAG_S, TAG_SAMP, TAG_SCRIPT, TAG_SEARCH, TAG_SECTION, TAG_SELECT,
    TAG_SLOT, TAG_SMALL, TAG_SOURCE, TAG_SPAN, TAG_STRIKE, TAG_STRONG, TAG_STYLE, TAG_SUB, TAG_SUMMARY, TAG_SUP,
    TAG_SVG, TAG_TABLE, TAG_TBODY, TAG_TD, TAG_TEMPLATE, TAG_TEXTAREA, TAG_TFOOT, TAG_TH, TAG_THEAD, TAG_TIME,
    TAG_TITLE, TAG_TR, TAG_TRACK, TAG_TT, TAG_U, TAG_UL, TAG_VAR, TAG_VIDEO, TAG_WBR, TAG_XMP,
    TAG_COUNT
} TagId;

typedef struct Node {
    uint32_t parent;
    uint32_t first_child;
    uint32_t last_child;
    uint32_t next_sibling;
    uint32_t previous_sibling;
    uint8_t kind;           // NodeKind
    uint8_t flags;          // NODE_FLAG_*; sits in what was padding, Node is still 40 bytes
    uint16_t tag;           // TagId, elements only
    // Elements: the lowercase tag name (only stored for TAG_UNKNOWN; known tags use
    // tag_name()). Text and comments: their data. Doctype: its name.
    uint32_t data_offset;
    uint32_t data_length;
    uint32_t first_attribute;  // index into Document.attributes
    uint32_t attribute_count;
} Node;

// Set by script through element.style.display = 'none' (the only style hook there is);
// layout skips the element and everything inside it.
#define NODE_FLAG_DISPLAY_NONE 1u
// In the SVG namespace (createElementNS): the name is kept as written ("linearGradient"),
// tagName is not upper-cased, and the wrapper is an SVGElement. Never laid out: <svg> is
// display:none here until SVG is drawn.
#define NODE_FLAG_SVG 2u
// Shadow DOM (milestone 8). A shadow root is a NODE_DOCUMENT_FRAGMENT with
// NODE_FLAG_SHADOW_ROOT whose data_offset holds its host's index (fragments have no data);
// its parent is NODE_NONE, so nothing that walks the document from the top finds it. The
// host has NODE_FLAG_SHADOW_HOST and finds its root through Document.shadow_roots.
// Layout and style walk the composed tree: a host's shadow children instead of its own
// (no <slot> distribution yet: light children are not rendered).
#define NODE_FLAG_SHADOW_ROOT 4u
#define NODE_FLAG_SHADOW_CLOSED 8u
#define NODE_FLAG_SHADOW_HOST 16u
// In the MathML namespace (the parser's foreign content, m9): name kept as written,
// never laid out (math is not drawn).
#define NODE_FLAG_MATHML 32u
// A <script> or <link> made by createElement whose resource has not been started (m10).
// Parser-made ones and ones from innerHTML never get it: the shell runs and loads those
// by its ordinal lists (or never, for innerHTML scripts, as the standard has it). Cleared
// when an insertion connects it and the prelude starts it.
#define NODE_FLAG_SCRIPT_PENDING 64u
// The element's style attribute text is behind its inline declaration block (#113): a CSSOM
// write changed the block and nothing has read the text since. document_style_flush writes
// the text and clears the flag.
#define NODE_FLAG_STYLE_STALE 128u

// An element's inline style once a script has written it through CSSOM (#113): a run of
// declarations in Document.inline_declarations. Names and values point into the string
// pool; a value is overwritten in place when the new one fits value_capacity. Before the
// first CSSOM write, and again after any write of the attribute itself, the attribute text
// is the only truth and there is no block.
typedef struct InlineDeclaration {
    uint32_t name_offset;
    uint32_t name_length;
    uint32_t value_offset;
    uint32_t value_length;
    uint32_t value_capacity;
    uint32_t important;
} InlineDeclaration;

typedef struct InlineStyle {
    uint32_t node;      // NODE_NONE once dropped (the slot is garbage until the page dies)
    uint32_t first;     // index into Document.inline_declarations
    uint32_t count;
    uint32_t capacity;  // the run's reserved length
} InlineStyle;

typedef struct Attribute {
    uint32_t name_offset;
    uint32_t name_length;
    uint32_t value_offset;
    uint32_t value_length;
} Attribute;

// What layout needs to draw one media element (#89), written by the media core
// (media_player.c) and read by layout: page arena, one per player.
typedef struct DocumentMedia {
    uint32_t node;
    uint32_t surface;          // the skin's frame store key (platform.h video_frame), 0: none yet
    uint32_t natural_width;    // the video's size once known, 0 before
    uint32_t natural_height;
    uint8_t has_frame;         // a decoded frame was handed to the skin: draw the surface, not the poster
    uint8_t paused;            // for the controls' play/pause glyph
} DocumentMedia;

typedef struct Document {
    // Page lifetime. The Document struct itself lives inside it.
    Arena *arena;
    Node *nodes;
    uint32_t node_count;
    uint32_t node_capacity;
    // Dead nodes document_add_node hands out again before it grows the array: the holder,
    // context element and html root an innerHTML parse leaves behind (document_set_inner_html),
    // which nothing can reach once the content has moved out. Without this every innerHTML
    // set cost three nodes more than its content, and the sticky node cap (DOM_MAXIMUM_NODES)
    // came four times sooner for a ticker (bug hunt m17 F14).
    uint32_t spare_nodes[3];
    uint32_t spare_count;
    Attribute *attributes;
    uint32_t attribute_count;
    uint32_t attribute_capacity;
    char *strings;
    size_t string_length;
    size_t string_capacity;
    // Set when an allocation failed during parsing. The document is still a valid tree,
    // just missing whatever did not fit.
    int out_of_memory;
    // Bumped by every change that can move a box (style_invalidate*, image sizes): a cached
    // layout answer is good while this has not changed.
    uint32_t layout_generation;

    // Form state (form.c), page lifetime like the rest. Nothing here is allocated until
    // something asks for a control. node_controls maps a node index to its control's
    // index + 1 (0: none) and only grows to cover the nodes asked about.
    struct FormControl *controls;
    uint32_t control_count;
    uint32_t control_capacity;
    uint32_t *node_controls;
    uint32_t node_controls_capacity;
    uint32_t focused;  // the element with focus, NODE_NONE when none
    // Computed values handed out by form_value (option text, textarea text); one buffer
    // reused, so the pointer form_value returns lives until the next form call.
    char *form_scratch;
    size_t form_scratch_capacity;

    // Images (image.c), page lifetime. The table and the node -> image index map are in
    // the arena; each image's pixel buffer is not (see image.h for why), and
    // document_destroy frees those first.
    struct PageImage *images;
    uint32_t image_count;
    uint32_t image_capacity;
    uint32_t *node_images;  // node -> image index + 1, 0 for none
    uint32_t node_images_capacity;
    // CSS background images (m11), node -> image index + 1 like node_images: an element's
    // background is its own entry even when the element is an <img> too.
    uint32_t *node_backgrounds;
    uint32_t node_backgrounds_capacity;
    size_t decoded_bytes;
    size_t decoded_cap;        // 0: IMAGE_DEFAULT_DECODED_CAP
    float device_pixel_ratio;  // 0: 1
    float viewport_top;
    float viewport_bottom;     // < viewport_top: not told yet
    uint32_t *evicted;         // indices evicted since the shell last asked
    uint32_t evicted_count;
    uint32_t evicted_capacity;

    // Shadow roots by host (pairs at the same index), page arena. Searched linearly, and
    // only for nodes flagged NODE_FLAG_SHADOW_HOST: a page has tens to hundreds of hosts.
    uint32_t *shadow_hosts;
    uint32_t *shadow_roots;
    uint32_t shadow_count;
    uint32_t shadow_capacity;

    // CSS (style.c, milestone 7): sheets, rule buckets and computed styles, page arena.
    struct StyleSet *style;
    // The script page (js_seam.c JsPage) running this document, NULL when none does. It
    // lives in this document's own arena, so it can never outlive it. Layout uses it to find
    // the documents shown in this document's iframes (layout_set_frame_resolver).
    void *script_page;
    // Inline style blocks (#113), page lifetime, nothing allocated until a script writes a
    // style through CSSOM. node_inline_styles maps a node to its block's index + 1 (0: none)
    // and only grows to cover the nodes asked about. A run that must grow and is not at the
    // end of inline_declarations is copied there; the old run is garbage, as attributes are.
    InlineStyle *inline_styles;
    uint32_t inline_style_count;
    uint32_t inline_style_capacity;
    uint32_t *node_inline_styles;
    uint32_t node_inline_styles_capacity;
    InlineDeclaration *inline_declarations;
    uint32_t inline_declaration_count;
    uint32_t inline_declaration_capacity;
    uint32_t stale_styles;  // elements flagged NODE_FLAG_STYLE_STALE
    // Quirks mode from the DOCTYPE (tree builder): 1 when the document is in quirks mode.
    // Only the parser reads it so far (a <table> does not close an open <p> in quirks).
    uint8_t quirks_mode;
    // Parsed with the scripting flag off (#86: the page's site has JavaScript off): noscript
    // is ordinary content, and style shows it (the user-agent sheet hides it otherwise).
    uint8_t scripting_disabled;
    // Set only while style_compute walks the tree (see selector.h); NULL otherwise.
    const struct SelectorCache *selector_cache;
    // Media elements (#89): <video> and <audio> nodes ever made here, counted by
    // document_add_node so the media core walks the nodes only when one appeared; and the
    // drawing state of each element that has a player.
    uint32_t media_elements_made;
    DocumentMedia *media;
    uint32_t media_count;
    uint32_t media_capacity;
} Document;

// The drawing state of a media element, NULL when it has none (no player yet).
const DocumentMedia *document_media_for(const Document *document, uint32_t node);

// Parse UTF-8 HTML into a new document (and its new page arena). NULL only if the first
// allocations fail.
Document *html_parse(const char *input, size_t length);
// The same with the scripting flag off (#86: JavaScript off for the page's site): <noscript>
// is parsed as markup and shown.
Document *html_parse_without_scripting(const char *input, size_t length, int xhtml);
// A document served as application/xhtml+xml. There is no XML parser: this is the HTML
// parser plus the XML rules that change what the page looks like -- self-closed elements
// are empty, and <style>/<script> text loses its CDATA markers and comments and has
// character references decoded. Namespaces, case and well-formedness are HTML's.
Document *xhtml_parse(const char *input, size_t length);
// The fragment parsing algorithm (innerHTML): input parsed as if inside an element named
// context_name in namespace context_namespace (0 HTML, 1 SVG, 2 MathML). The result is a
// new document whose <html> root element holds the fragment's nodes.
Document *html_parse_fragment(const char *input, size_t length, const char *context_name, size_t context_length, int context_namespace);
// The same parse built straight into document, under a detached holder: returns the html
// root whose children are the fragment, or NODE_NONE (out of memory). innerHTML's parse.
// *context gets the context element the parse made (never inserted), for the caller to retire.
uint32_t html_parse_fragment_into(Document *document, const char *input, size_t length, const char *context_name, size_t context_length,
                                  int context_namespace, uint32_t *context);
// Frees the document's arena: the document and everything else allocated in it.
void document_destroy(Document *document);
// Gives back a buffer one of the functions below returned (they allocate in the
// document's arena, not with malloc).
void document_release(const Document *document, void *buffer);

// Arena primitives (dom.c). Each returns NODE_NONE / 0 on allocation failure and sets
// document->out_of_memory.
Document *document_create(void);
uint32_t document_add_node(Document *document, NodeKind kind, TagId tag, const char *data, size_t data_length);
void document_append_child(Document *document, uint32_t parent, uint32_t child);
// Appends bytes to the pool; returns their offset, or UINT32_MAX on failure.
uint32_t document_store_string(Document *document, const char *bytes, size_t length);

TagId tag_lookup(const char *name, size_t length);
const char *tag_name(TagId tag);

// The value of the named attribute on an element, or NULL when it has none. *length gets
// the value's byte length. Not NUL-terminated.
const char *document_attribute(const Document *document, uint32_t node, const char *name, size_t *length);
int document_has_attribute(const Document *document, uint32_t node, const char *name);

// First element with this tag in document order, or NODE_NONE.
uint32_t document_find_first(const Document *document, TagId tag);

// The page facts the shell needs once per load. Each returns a buffer in the document's
// arena that the caller gives back with document_release, or NULL (with *length = 0) when
// there is nothing.
//   title: text of the first <title>, whitespace runs collapsed to one space, trimmed.
//   base href: raw href of the first <base href>, unresolved (Java resolves URLs).
char *document_title(const Document *document, size_t *length);
char *document_base_href(const Document *document, size_t *length);
float document_viewport_width(const Document *document);

// ---- mutation (milestone 3: what the JS bindings do to the tree) ---------------------
//
// Nodes are never freed one by one. A removed node stays in the arena, detached, until the
// whole document dies: script may still hold it and re-insert it, and an index must keep
// meaning the same node for the page's lifetime. The cost is that a page rewriting
// innerHTML in a loop grows its arena until navigation. Attribute blocks moved by
// set_attribute and replaced string bytes are garbage of the same kind.

// Unlinks child from its parent. No-op for a detached node.
void document_remove_child(Document *document, uint32_t child);

// Errors from document_insert_before, so the bindings can name the DOM exception.
enum {
    DOM_OK = 0,
    DOM_HIERARCHY_ERROR = -1,   // child is the document, an ancestor of parent, or parent is a leaf
    DOM_NOT_FOUND = -2,         // reference is not a child of parent
    DOM_TOO_DEEP = -3,          // the result would nest deeper than DOM_MAXIMUM_DEPTH
    DOM_OUT_OF_MEMORY = -4,
};

// Moves child (detaching it first) to just before reference under parent; reference
// NODE_NONE appends. Refuses anything that would make a cycle or a tree deeper than the
// cap the parser keeps, because layout and the serializer walk the tree by recursion.
int document_insert_before(Document *document, uint32_t parent, uint32_t child, uint32_t reference);

// A copy of node with no parent: its kind, tag, data and attributes, and with deep its
// descendants too. Form state (typed values) is not copied, only the attributes it starts
// from. NODE_NONE when the page is out of memory or node is the document.
uint32_t document_clone_node(Document *document, uint32_t node, int deep);

// 1 when ancestor is node or one of its ancestors.
int document_is_inclusive_ancestor(const Document *document, uint32_t ancestor, uint32_t node);

// Number of ancestors (the document node has depth 0).
uint32_t document_depth(const Document *document, uint32_t node);

// Lowercase local name of an element and its length; "" for other nodes.
const char *document_element_name(const Document *document, uint32_t node, size_t *length);

// Sets (adding when missing) the attribute. Names are stored as given; the bindings
// lowercase them first. Returns DOM_OK or DOM_OUT_OF_MEMORY.
int document_set_attribute(Document *document, uint32_t node, const char *name, size_t name_length, const char *value,
                           size_t value_length);
void document_remove_attribute(Document *document, uint32_t node, const char *name, size_t name_length);

// Inline style (#113). set: value_length 0 removes the declaration; otherwise it replaces
// the declaration of that name (which moves to the end, as the text-based code did) or is
// appended. Makes the block from the attribute text on the first call. The text is written
// only when read: document_style_flush (one element) or document_style_flush_all (every
// stale one) before anything reads the style attribute's text. get: the value without its
// priority, from the block when there is one, else from the text; NULL when not declared.
int document_style_set(Document *document, uint32_t node, const char *name, size_t name_length, const char *value, size_t value_length,
                       int important);
const char *document_style_get(const Document *document, uint32_t node, const char *name, size_t name_length, size_t *value_length,
                               int *important);
int document_style_flush(Document *document, uint32_t node);
void document_style_flush_all(Document *document);

// textContent: concatenated descendant text in tree order (document_release it; never
// NULL unless allocation failed). The setter replaces all children with one text node
// (none for ""), or replaces the data of a text or comment node.
char *document_text_content(const Document *document, uint32_t node, size_t *length);
int document_set_text_content(Document *document, uint32_t node, const char *text, size_t length);

// Cross-document adoption (m10): a copy of source's subtree at root (a shadow host's
// shadow tree included) made in target, detached. pairs gets (source node, copy) for every
// node copied, up to capacity pairs (document_subtree_size says how many there are).
uint32_t document_subtree_size(const Document *document, uint32_t root);
uint32_t document_import_subtree(Document *target, const Document *source, uint32_t root, uint32_t *pairs, uint32_t capacity, uint32_t *count);

// innerHTML getter: the children serialized as HTML (document_release it).
char *document_serialize_children(const Document *document, uint32_t node, size_t *length);
// The node itself and its subtree (outerHTML). Same buffer rules as above.
char *document_serialize_node(const Document *document, uint32_t node, size_t *length);

// innerHTML setter: parses html with the full-document tree builder, then moves what it
// put in <body> under parent, replacing parent's children. Scripts in it never run (the
// spec says the same). Returns DOM_OK, DOM_TOO_DEEP or DOM_OUT_OF_MEMORY; on failure the
// children are left as they were.
int document_set_inner_html(Document *document, uint32_t parent, const char *html, size_t length);

// The <html> and <body> elements, or NODE_NONE.
uint32_t document_html_element(const Document *document);
uint32_t document_body_element(const Document *document);

// Pre-order successor of node within the subtree rooted at root, or NODE_NONE at its end.
uint32_t document_next_in_subtree(const Document *document, uint32_t root, uint32_t node);
// The same walk minus the inside of <template> elements: their children are the template's
// content (a separate fragment in the DOM spec), never matched by querySelector or
// getElementById from outside.
uint32_t document_next_queryable(const Document *document, uint32_t root, uint32_t node);

// ---- shadow DOM ------------------------------------------------------------------------
// A new shadow root for host (closed: mode "closed"), or NODE_NONE when host already has
// one or memory ran out.
uint32_t document_attach_shadow(Document *document, uint32_t host, int closed);
// host's shadow root, NODE_NONE when it has none (open or closed alike).
uint32_t document_shadow_root(const Document *document, uint32_t host);
// root's host, NODE_NONE when root is not a shadow root.
uint32_t document_shadow_host(const Document *document, uint32_t root);
// The parent in the composed tree: a shadow root's children have the host above the root.
uint32_t document_composed_parent(const Document *document, uint32_t node);
// Whether node is in the document, through any number of shadow roots.
int document_is_connected(const Document *document, uint32_t node);
// The composed tree in pre-order from the document: a host's shadow children replace its
// own. For layout and style, which render what the user sees.
uint32_t document_composed_first_child(const Document *document, uint32_t node);
uint32_t document_next_composed(const Document *document, uint32_t node);
// The same walk, staying inside root's composed subtree.
uint32_t document_next_composed_in(const Document *document, uint32_t root, uint32_t node);

// document.title setter: replaces the text of the first <title>, creating one in <head>
// (or as the first child of <html>) when the page has none.
int document_set_title(Document *document, const char *text, size_t length);

// Every script in the order it runs, packed little-endian as
//   u32 count, then per script: u8 kind (0 inline, 1 external), u8 flags (bit 0 deferred,
//   bit 1 module), u32 byte length, bytes (the inline source, or the raw src attribute)
// Parser-blocking scripts run first in document order, then defer/async ones and modules
// in document order (async is treated as defer). nomodule scripts are left out. NULL with
// *length = 0 when there are none.
char *document_scripts(const Document *document, size_t *length);
// The <script> elements of document_scripts' list (same order, same filters): the first
// capacity of them go into nodes, and the count is returned. document.currentScript while
// the shell runs entry number ordinal.
uint32_t document_script_nodes(const Document *document, uint32_t *nodes, uint32_t capacity);

#endif
