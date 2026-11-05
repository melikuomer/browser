// The cascade and computed styles. See style.h.
//
// Per element: candidate rules come from buckets keyed by the rightmost compound (its id,
// else its first class, else its tag, else "universal"), each candidate's selector and
// media are checked, the matches are applied in cascade order onto a copy of the parent's
// inherited values, and var() is substituted from the custom-property chain on the way.
// Values are parsed from declaration text when applied: a page's thousands of rules are
// parsed once into text slices, and only the winners are ever read as numbers.
#include "style.h"
#include "timing.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include "layout.h"

// ---- the user-agent sheet ----------------------------------------------------------------
//
// HTML's rendering section, cut to what layout draws. It replaces the defaults milestone 2
// hard-coded in layout.c (block list, heading sizes, margins, list indent, monospace).

static const char user_agent_sheet[] =
    "html, address, blockquote, body, center, dialog, div, figure, figcaption, footer, form, header, hr, legend, listing, main, p,"
    " plaintext, pre, search, xmp, article, aside, h1, h2, h3, h4, h5, h6, hgroup, nav, section, details, summary, dl, dt, dd,"
    " ol, ul, menu, dir, fieldset, optgroup { display: block }\n"
    "head, script, style, template, title, meta, link, base, noscript, noembed, noframes, param, source, track, area, rp,"
    " datalist, object, embed, audio:not([controls]), canvas, dialog:not([open]), option { display: none }\n"
    "[hidden] { display: none }\n"
    "details:not([open]) > :not(summary) { display: none }\n"
    "summary::before { content: '\\25B8\\00A0' }\n"
    "details[open] > summary::before { content: '\\25BE\\00A0' }\n"
    "li { display: list-item }\n"
    "td, th { display: table-cell; padding: 1px; vertical-align: middle }\n"
    "th { text-align: center }\n"
    "tbody { display: table-row-group }\n"
    "thead { display: table-header-group }\n"
    "tfoot { display: table-footer-group }\n"
    "caption { display: table-caption; text-align: center }\n"
    "col { display: table-column }\n"
    "colgroup { display: table-column-group }\n"
    "tr { display: table-row }\n"
    "input, button, select, textarea, img, iframe { display: inline-block }\n"
    "progress { display: inline-block; width: 10em; height: 1em; background-color: #e0e0e0 }\n"
    "body { margin: 8px }\n"
    "p, dl, multicol, blockquote, figure, pre, listing, xmp, plaintext { margin-top: 1em; margin-bottom: 1em }\n"
    "blockquote, figure { margin-left: 40px; margin-right: 40px }\n"
    "dd { margin-left: 40px }\n"
    "h1 { font-size: 2em; margin-top: 0.67em; margin-bottom: 0.67em; font-weight: bold }\n"
    "h2 { font-size: 1.5em; margin-top: 0.83em; margin-bottom: 0.83em; font-weight: bold }\n"
    "h3 { font-size: 1.17em; margin-top: 1em; margin-bottom: 1em; font-weight: bold }\n"
    "h4 { font-size: 1em; margin-top: 1.33em; margin-bottom: 1.33em; font-weight: bold }\n"
    "h5 { font-size: 0.83em; margin-top: 1.67em; margin-bottom: 1.67em; font-weight: bold }\n"
    "h6 { font-size: 0.67em; margin-top: 2.33em; margin-bottom: 2.33em; font-weight: bold }\n"
    "ul, ol, menu, dir { margin-top: 1em; margin-bottom: 1em; padding-left: 40px }\n"
    "ul ul, ol ul, ul ol, ol ol, menu ul, ul menu { margin-top: 0; margin-bottom: 0 }\n"
    "ol { list-style-type: decimal }\n"
    "ul ul, ol ul { list-style-type: circle }\n"
    "ul ul ul, ul ol ul, ol ul ul, ol ol ul { list-style-type: square }\n"
    "hr { margin-top: 0.5em; margin-bottom: 0.5em; border: 1px solid #888 }\n"
    "b, strong, th, dt, summary, legend { font-weight: bold }\n"
    "i, em, cite, var, dfn, address { font-style: italic }\n"
    "u, ins { text-decoration: underline }\n"
    "s, strike, del { text-decoration: line-through }\n"
    "small, sub, sup { font-size: 0.83em }\n"
    "big { font-size: 1.2em }\n"
    "code, kbd, samp, tt, pre, listing, xmp, plaintext { font-family: monospace; font-size: 0.8125em }\n"
    "pre code, pre kbd, pre samp, pre tt { font-size: 1em }\n"
    "pre, listing, xmp, plaintext { white-space: pre }\n"
    "a:link { color: #0000ee; text-decoration: underline }\n"
    "center { text-align: center }\n"
    "fieldset { margin-left: 2px; margin-right: 2px; padding: 0.35em 0.75em 0.625em; border: 2px solid #c0c0c0 }\n"
    "table { display: table; border-spacing: 2px; text-align: start }\n";

static Arena *user_agent_arena;
static CssStyle user_agent;
static int user_agent_ready;

const CssStyle *style_user_agent(void)
{
    if (!user_agent_ready) {
        // Process lifetime: built once, never freed (it is the same for every page).
        user_agent_arena = arena_create(64 * 1024);
        css_style_init(&user_agent, user_agent_arena);
        css_parse_sheet(&user_agent, user_agent_sheet, sizeof user_agent_sheet - 1, CSS_ORIGIN_USER_AGENT);
        user_agent_ready = 1;
    }
    return &user_agent;
}

static int is_space(char character);
static int keyword(const char *text, size_t length, const char *word);

// ---- the page's style set ------------------------------------------------------------------

// A rule reference: which sheet set (0 user agent, 1 page) and which rule.
// An ancestor filter: two bits per feature (tag name, id, class), case-folded so it
// is a superset whatever case rules the matcher applies. A rule whose ancestor compounds
// need a feature no ancestor has cannot match, and is dropped before the matcher walks the
// ancestor chain (which, with class tests per ancestor, was most of the cascade's time).
// 2048 bits per open element. The first version had 256 bits and filled up on wikipedia's
// deep, class-heavy chains: most candidates that passed it then failed in the matcher.
#define FILTER_WORDS 32
typedef struct AncestorFilter {
    uint64_t bits[FILTER_WORDS];
} AncestorFilter;

// A rule's ancestor needs as bit positions in an AncestorFilter (NEED_NONE: unused). Two
// positions per feature; past NEED_LIMIT positions the rest are not checked, which only lets
// more candidates through to the real matcher. 12 bytes instead of a 256-byte mask copy.
#define NEED_LIMIT 6
#define NEED_NONE 0xFFFF
typedef struct AncestorNeeds {
    uint16_t positions[NEED_LIMIT];
} AncestorNeeds;

// Everything the candidate loop tests before it needs the rule itself: most candidates are
// turned away by the ancestor filter or the media query (wikipedia: 75K of 107K per page),
// and reading them here saves a load from the rule array for each.
typedef struct RuleReference {
    uint8_t sheet;
    uint8_t list;          // 0 the element, 1 ::before, 2 ::after
    uint32_t rule;
    uint32_t media;        // the rule's CssMedia index
    uint64_t self_needs;   // self_bit()s of the rightmost compound's tag, id and classes
    AncestorNeeds needs;   // features some ancestor must have
} RuleReference;

typedef struct Bucket {
    const char *key;
    uint32_t key_length;
    uint32_t first;  // into StyleSet.bucket_rules
    uint32_t count;
} Bucket;

// A custom property in an element's inherited chain (page arena, shared by descendants):
// an element's own entries pushed on top of its parent's chain, nearest first.
//
// Design systems declare thousands of these on one ancestor (Spectrum's .spectrum: ~2,300),
// and every var() below it used to walk the whole list with a memcmp per entry: 74M nodes
// visited for 67k lookups in TodoMVC-Lit-Complex-DOM, half of its style time (#62). So a
// chain that has grown CUSTOM_INDEX_RUN entries past the last index gets a hash index at its
// head, covering that entry and everything below it. A lookup walks the few entries above
// the nearest index, then probes it. Indexes are built at most once per CUSTOM_INDEX_RUN
// pushed entries along any chain, so the building cost stays proportional to the pushes.
typedef struct CustomIndex {
    const struct CustomProperty **slots;  // open addressing on hash; the nearest entry per name
    uint32_t mask;                        // capacity - 1
    uint32_t count;
} CustomIndex;

typedef struct CustomProperty {
    const char *name;
    uint32_t name_length;
    uint32_t hash;
    const char *value;
    uint32_t value_length;
    uint32_t unindexed;  // this entry and those below it down to the nearest index (exclusive)
    struct CustomProperty *next;
    const CustomIndex *index;  // non-NULL: finds this entry and every one below it
} CustomProperty;

#define CUSTOM_INDEX_RUN 32

typedef struct PseudoStyle {
    uint32_t element;
    uint8_t after;
    const char *content;
    uint32_t content_length;
    ComputedStyle style;
} PseudoStyle;

typedef struct ParsedRun {
    uint64_t hash;  // 0: empty slot
    uint32_t first; // into sheets.declarations
    uint32_t count;
} ParsedRun;

// How many changed nodes a restyle tracks before it gives up and does the whole tree.
#define STYLE_DIRTY_LIMIT 1024

struct StyleSet {
    Document *document;
    CssStyle sheets;
    int collected;        // <style> elements parsed
    int buckets_stale;    // sheets changed since the buckets were built
    int styles_stale;
    MediaEnvironment environment;
    // Buckets (open addressing, power-of-two sizes) by id, class, tag; plus universal rules.
    Bucket *buckets[3];
    uint32_t bucket_capacity[3];
    RuleReference *bucket_rules;
    uint32_t bucket_rule_count;
    RuleReference *universal;
    uint32_t universal_count;
    const AncestorFilter *ancestors;  // of the element being matched (style_compute's walk)
    uint64_t self_bits;               // self_bit()s of the element being matched
    uint8_t *media_results[2];  // per CssMedia index of each sheet set: matches
    ComputedStyle *styles;      // per node
    uint32_t style_capacity;    // per-node arrays' size (slot, customs, inline, hints)
    // Styles are per element, not per node: half of a page's nodes are text, and a style is
    // 384 bytes. slot[node] indexes styles; UINT32_MAX for anything style_compute did not
    // reach (text, comments, detached nodes).
    uint32_t *slot;
    uint32_t unique_style_count;
    CustomProperty **customs;   // per node: the chain in effect
    // The chains and their indexes live here, not in the page arena: a restyled element
    // pushes a new chain and its old one is garbage, and the page arena only frees at
    // navigation (bug hunt m17 F8: 13.7 KB more per toggle of a class on <html> with 200
    // custom properties on :root, for the page's life). A full restyle builds every chain
    // again in a fresh arena and destroys the old one; a partial one pushes on top, and once
    // the pushes outgrow what the last full restyle left by CUSTOM_GARBAGE_SLACK and twice
    // over, the next restyle is a full one. Made on the first push; NULL on pages without
    // custom properties. Destroyed with the document (style_destroy).
    Arena *custom_arena;
    size_t custom_live_bytes;  // custom_arena's pushes right after the last full restyle
    // Style attributes and presentational-hint texts, parsed once per distinct text: a
    // table keyed by a 64-bit hash of the text (a collision would apply another text's
    // declarations; odds about 2^-64 per pair). Per-node arrays for this cost 28 bytes for
    // every node, text nodes included (wikipedia: 138 KB); pages have few distinct texts.
    struct ParsedRun *runs;
    uint32_t run_capacity;  // power of two
    uint32_t run_count;
    // background-image URLs, copied once into the page arena: a declaration's value may sit
    // in a var() substitution buffer on the stack. Few per page, searched linearly; a
    // restyle finds its URL again instead of copying it again.
    const char **urls;
    uint32_t *url_lengths;
    uint32_t url_count;
    uint32_t url_capacity;
    // Grid values (#125): parsed track lists and area maps keyed by their interned text and the
    // font sizes em and rem took, and the interned GridStyles. Few per page, searched linearly.
    struct GridParsed *grid_parsed;
    uint32_t grid_parsed_count;
    uint32_t grid_parsed_capacity;
    const GridStyle **grid_styles;
    uint32_t grid_style_count;
    uint32_t grid_style_capacity;
    PseudoStyle *pseudos;
    uint32_t pseudo_count;
    uint32_t pseudo_capacity;
    uint32_t first_letter_count;  // of the pseudos, ::first-letter ones (layout skips the lookup at 0)
    // Some ::before/::after content has counter()/counters()/attr()/quotes: layout runs its
    // counter pass (layout.c generated_pass) only then. Counter properties alone do not set
    // it: nothing shows their values.
    int uses_counters;
    // <link rel=stylesheet> texts the shell fetched, by link ordinal (document order),
    // waiting to be parsed in their place among the <style> elements.
    char **link_texts;
    size_t *link_lengths;
    uint32_t link_capacity;
    // Constructed sheets adopted per tree scope (style_adopt_sheets): the document
    // (DOCUMENT_NODE_INDEX) or a shadow root. Few scopes per page, few sheets per scope.
    struct AdoptedList *adopted;
    uint32_t adopted_count;
    uint32_t adopted_capacity;
    // The element being matched: the shadow root whose tree it is in (NODE_NONE: the
    // document's), and its own shadow root when it is a host (for :host rules).
    uint32_t element_scope;
    uint32_t element_shadow_root;
    // <style> elements inside shadow trees (#126): their sheet id and the shadow root whose tree
    // they style. A <style> missing here styles the document's tree. Page arena, few per page
    // (one per component instance at worst), searched linearly.
    struct ShadowSheet *shadow_sheets;
    uint32_t shadow_sheet_count;
    uint32_t shadow_sheet_capacity;
    // Incremental restyle (style_invalidate_node): nodes changed since the last compute,
    // unless full_restyle says everything is stale anyway.
    uint32_t dirty_nodes[STYLE_DIRTY_LIMIT];
    uint32_t dirty_count;
    int full_restyle;
    uint32_t slot_valid_count;  // slot[] entries initialised (nodes made since are past it)
    float root_font_size;       // rem, from the last compute that styled the root element
    // From build_buckets: some rule has a sibling combinator (+, ~) / a :has(); the first
    // widens a node's restyle to its later siblings, the second forces full restyles.
    uint8_t has_sibling_rules;
    uint8_t has_has_rules;
    uint32_t last_restyled;     // elements the last compute styled (style_last_restyled)
    // The viewport sides (VIEWPORT_WIDTH, VIEWPORT_HEIGHT) a value of the last full compute (or a
    // partial one since) resolved against: a change of that side changes styles even when no media
    // query result flips (#128). A width drag on a page with only vh keeps its styles.
    uint8_t viewport_dependent;
    // Per node, which pseudos it has (bit 1 << after: ::before, ::after, ::first-letter), so
    // layout's two questions per element answer "none" without the binary search (#128: 7 % of a
    // desktop Wikipedia resize step). Page arena, rebuilt with the pseudo list.
    uint8_t *pseudo_bits;
    uint32_t pseudo_bits_capacity;
};


#define ADOPTED_LIMIT 16

typedef struct AdoptedList {
    uint32_t scope;
    uint32_t count;
    uint32_t ids[ADOPTED_LIMIT];
} AdoptedList;

static Arena *arena_of(StyleSet *set)
{
    return set->document->arena;
}

#define CUSTOM_ARENA_CHUNK (16 * 1024)
#define CUSTOM_GARBAGE_SLACK (64 * 1024)

static void *custom_push(StyleSet *set, size_t size)
{
    if (!set->custom_arena)
        set->custom_arena = arena_create(CUSTOM_ARENA_CHUNK);
    return set->custom_arena ? arena_push(set->custom_arena, size) : NULL;
}

void style_destroy(Document *document)
{
    if (document->style)
        arena_destroy(document->style->custom_arena);
}

size_t style_custom_bytes(const Document *document)
{
    const StyleSet *set = document->style;
    return set && set->custom_arena ? set->custom_arena->reserved_bytes : 0;
}

const Arena *style_custom_arena(const Document *document)
{
    return document->style ? document->style->custom_arena : NULL;
}

const Arena *style_user_agent_arena(void)
{
    return user_agent_arena;
}

StyleSet *style_set(Document *document)
{
    if (document->style)
        return document->style;
    StyleSet *set = arena_alloc(document->arena, sizeof *set);
    if (!set)
        return NULL;
    memset(set, 0, sizeof *set);
    set->document = document;
    css_style_init(&set->sheets, document->arena);
    set->buckets_stale = 1;
    set->styles_stale = 1;
    document->style = set;
    return set;
}

CssStyle *style_sheets(StyleSet *set)
{
    return &set->sheets;
}

int style_add_sheet(Document *document, const char *text, size_t length)
{
    StyleSet *set = style_set(document);
    if (!set)
        return -1;
    set->buckets_stale = 1;
    set->styles_stale = 1;
    return css_parse_sheet(&set->sheets, text, length, CSS_ORIGIN_AUTHOR);
}

static int is_stylesheet_link(const Document *document, uint32_t node)
{
    if (document->nodes[node].kind != NODE_ELEMENT || document->nodes[node].tag != TAG_LINK)
        return 0;
    size_t length;
    const char *rel = document_attribute(document, node, "rel", &length);
    if (!rel || !document_has_attribute(document, node, "href"))
        return 0;
    // rel is a token list: "stylesheet", "preload stylesheet"; "alternate stylesheet" is off.
    int stylesheet = 0;
    int alternate = 0;
    size_t position = 0;
    while (position < length) {
        while (position < length && is_space(rel[position]))
            position++;
        size_t start = position;
        while (position < length && !is_space(rel[position]))
            position++;
        stylesheet |= keyword(rel + start, position - start, "stylesheet");
        alternate |= keyword(rel + start, position - start, "alternate");
    }
    return stylesheet && !alternate;
}

char *style_link_hrefs(Document *document, size_t *length)
{
    // u32 count, then per link: u32 byte length, href bytes (raw, the shell resolves them).
    *length = 0;
    uint32_t count = 0;
    size_t total = 4;
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        if (!is_stylesheet_link(document, node))
            continue;
        size_t href_length;
        document_attribute(document, node, "href", &href_length);
        total += 4 + href_length;
        count++;
    }
    if (count == 0)
        return NULL;
    char *packed = arena_alloc(document->arena, total);
    if (!packed)
        return NULL;
    memcpy(packed, &count, 4);
    size_t at = 4;
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        if (!is_stylesheet_link(document, node))
            continue;
        size_t href_length;
        const char *href = document_attribute(document, node, "href", &href_length);
        uint32_t stored = (uint32_t)href_length;
        memcpy(packed + at, &stored, 4);
        memcpy(packed + at + 4, href, href_length);
        at += 4 + href_length;
    }
    *length = at;
    return packed;
}

int style_set_link_sheet(Document *document, uint32_t ordinal, const char *text, size_t length)
{
    StyleSet *set = style_set(document);
    if (!set || ordinal > 4096)
        return -1;
    if (ordinal >= set->link_capacity) {
        uint32_t capacity = ordinal + 8;
        char **texts = arena_resize(document->arena, set->link_texts, capacity * sizeof *texts);
        size_t *lengths = arena_resize(document->arena, set->link_lengths, capacity * sizeof *lengths);
        if (!texts || !lengths)
            return -1;
        memset(texts + set->link_capacity, 0, (capacity - set->link_capacity) * sizeof *texts);
        memset(lengths + set->link_capacity, 0, (capacity - set->link_capacity) * sizeof *lengths);
        set->link_texts = texts;
        set->link_lengths = lengths;
        set->link_capacity = capacity;
    }
    char *copy = arena_alloc(document->arena, length ? length : 1);
    if (!copy)
        return -1;
    memcpy(copy, text, length);
    set->link_texts[ordinal] = copy;
    set->link_lengths[ordinal] = length;
    if (set->collected) {
        // Late (after the first layout): appended, so it cascades after every earlier sheet.
        style_add_sheet(document, copy, length);
    }
    return 0;
}

int style_define_sheet(Document *document, uint32_t id, const char *text, size_t length)
{
    StyleSet *set = style_set(document);
    if (!set || id == 0 || id == CSS_SHEET_DEAD)
        return -1;
    // A redefinition (replaceSync on an adopted sheet): the old rules stay in the arrays but
    // never match again.
    for (uint32_t index = 0; index < set->sheets.rule_count; index++) {
        if (set->sheets.rules[index].sheet_id == id)
            set->sheets.rules[index].sheet_id = CSS_SHEET_DEAD;
    }
    set->sheets.parse_sheet_id = id;
    int status = css_parse_sheet(&set->sheets, text, length, CSS_ORIGIN_AUTHOR);
    set->sheets.parse_sheet_id = 0;
    set->buckets_stale = 1;
    set->styles_stale = 1;
    return status;
}

int style_adopt_sheets(Document *document, uint32_t scope, const uint32_t *ids, uint32_t count)
{
    StyleSet *set = style_set(document);
    if (!set)
        return -1;
    AdoptedList *list = NULL;
    for (uint32_t index = 0; index < set->adopted_count && !list; index++) {
        if (set->adopted[index].scope == scope)
            list = &set->adopted[index];
    }
    if (!list) {
        if (set->adopted_count == set->adopted_capacity) {
            uint32_t capacity = set->adopted_capacity ? set->adopted_capacity * 2 : 8;
            AdoptedList *grown = arena_resize(document->arena, set->adopted, (size_t)capacity * sizeof *grown);
            if (!grown)
                return -1;
            set->adopted = grown;
            set->adopted_capacity = capacity;
        }
        list = &set->adopted[set->adopted_count++];
        list->scope = scope;
    }
    list->count = count < ADOPTED_LIMIT ? count : ADOPTED_LIMIT;
    memcpy(list->ids, ids, list->count * sizeof *ids);
    set->styles_stale = 1;
    set->full_restyle = 1;
    return 0;
}

static int adopted_in(const StyleSet *set, uint32_t scope, uint32_t id)
{
    for (uint32_t index = 0; index < set->adopted_count; index++) {
        const AdoptedList *list = &set->adopted[index];
        if (list->scope != scope)
            continue;
        for (uint32_t position = 0; position < list->count; position++) {
            if (list->ids[position] == id)
                return 1;
        }
        return 0;
    }
    return 0;
}

typedef struct ShadowSheet {
    uint32_t id;     // STYLE_ELEMENT_SHEET(owner)
    uint32_t scope;  // the shadow root the owner sits in
} ShadowSheet;

// In the document, counting shadow trees whose hosts are (a <style> in a detached tree or a
// shadow root nobody hosts styles nothing).
static int shadow_including_connected(const Document *document, uint32_t node)
{
    while (node != NODE_NONE) {
        if (node == DOCUMENT_NODE_INDEX)
            return 1;
        uint32_t parent = document->nodes[node].parent;
        if (parent == NODE_NONE && (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT))
            parent = document_shadow_host(document, node);
        node = parent;
    }
    return 0;
}

// The shadow root a node's tree hangs from, NODE_NONE for the document's tree.
static uint32_t owner_tree_scope(const Document *document, uint32_t node)
{
    while (node != NODE_NONE) {
        uint32_t parent = document->nodes[node].parent;
        if (parent == NODE_NONE)
            return (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT) ? node : NODE_NONE;
        node = parent;
    }
    return NODE_NONE;
}

// Records which tree the <style> owner styles before its rules are parsed. 0, or -1 when the
// record could not grow (its rules then style nothing rather than the wrong tree).
static int note_sheet_scope(Document *document, StyleSet *set, uint32_t owner)
{
    uint32_t id = STYLE_ELEMENT_SHEET(owner);
    uint32_t scope = owner_tree_scope(document, owner);
    for (uint32_t index = 0; index < set->shadow_sheet_count; index++) {
        if (set->shadow_sheets[index].id == id) {
            set->shadow_sheets[index].scope = scope;
            return 0;
        }
    }
    if (scope == NODE_NONE)
        return 0;
    if (set->shadow_sheet_count == set->shadow_sheet_capacity) {
        uint32_t capacity = set->shadow_sheet_capacity ? set->shadow_sheet_capacity * 2 : 16;
        ShadowSheet *grown = arena_resize(document->arena, set->shadow_sheets, (size_t)capacity * sizeof *grown);
        if (!grown)
            return -1;
        set->shadow_sheets = grown;
        set->shadow_sheet_capacity = capacity;
    }
    set->shadow_sheets[set->shadow_sheet_count++] = (ShadowSheet){id, scope};
    return 0;
}

static uint32_t element_sheet_scope(const StyleSet *set, uint32_t id)
{
    for (uint32_t index = 0; index < set->shadow_sheet_count; index++) {
        if (set->shadow_sheets[index].id == id)
            return set->shadow_sheets[index].scope;
    }
    return NODE_NONE;
}

// Whether the rule's subject (its last compound) has a :host part: the only rules of a
// shadow tree's sheets that can match its host.
static int subject_has_host(const CssStyle *sheets, const CssRule *rule)
{
    const SelectorComplex *complex = &sheets->complexes[rule->complex];
    if (complex->compound_count == 0)
        return 0;
    const SelectorCompound *compound = &sheets->compounds[complex->first_compound + complex->compound_count - 1];
    for (uint32_t part = 0; part < compound->part_count; part++) {
        if (sheets->parts[compound->first_part + part].kind == SELECTOR_HOST)
            return 1;
    }
    return 0;
}

void style_collect_inline_sheets(Document *document)
{
    StyleSet *set = style_set(document);
    if (!set || set->collected)
        return;
    set->collected = 1;
    int batched = css_scratch_begin(&set->sheets) == 0;
    // <style> elements and fetched <link rel=stylesheet> sheets, in document order: that
    // order is part of the cascade.
    uint32_t link_ordinal = 0;
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        if (is_stylesheet_link(document, node)) {
            if (link_ordinal < set->link_capacity && set->link_texts[link_ordinal]) {
                // The link text is this set's own copy: comments are blanked in place.
                set->buckets_stale = 1;
                set->styles_stale = 1;
                css_parse_sheet_in_place(&set->sheets, set->link_texts[link_ordinal], set->link_lengths[link_ordinal], CSS_ORIGIN_AUTHOR);
            }
            link_ordinal++;
            continue;
        }
        if (document->nodes[node].kind != NODE_ELEMENT || document->nodes[node].tag != TAG_STYLE)
            continue;
        size_t length;
        char *text = document_text_content(document, node, &length);
        if (!text)
            continue;
        // text is a fresh page-arena copy: the parsed sheet points into it, so it is kept
        // (and its comments blanked in place) instead of copied once more and released.
        set->buckets_stale = 1;
        set->styles_stale = 1;
        set->sheets.parse_sheet_id = STYLE_ELEMENT_SHEET(node);
        css_parse_sheet_in_place(&set->sheets, text, length, CSS_ORIGIN_AUTHOR);
        set->sheets.parse_sheet_id = 0;
    }
    // <style> elements in shadow trees: the walk above stays in the document's tree. Each
    // connected shadow root's tree, after the document's sheets (the scopes never compete).
    for (uint32_t root = 0; root < document->node_count; root++) {
        if (!(document->nodes[root].flags & NODE_FLAG_SHADOW_ROOT) || !shadow_including_connected(document, root))
            continue;
        for (uint32_t node = document_next_in_subtree(document, root, root); node != NODE_NONE; node = document_next_in_subtree(document, root, node)) {
            if (document->nodes[node].kind != NODE_ELEMENT || document->nodes[node].tag != TAG_STYLE)
                continue;
            if (note_sheet_scope(document, set, node) != 0)
                continue;
            size_t length;
            char *text = document_text_content(document, node, &length);
            if (!text)
                continue;
            set->buckets_stale = 1;
            set->styles_stale = 1;
            set->sheets.parse_sheet_id = STYLE_ELEMENT_SHEET(node);
            css_parse_sheet_in_place(&set->sheets, text, length, CSS_ORIGIN_AUTHOR);
            set->sheets.parse_sheet_id = 0;
        }
    }
    if (batched)
        css_scratch_commit(&set->sheets);
}

// A <style> element's rules again, after script changed it (inserted, removed, its text
// changed): the old ones are killed by their sheet id, and a connected element's text is
// parsed anew. The new rules go after every other sheet, so a changed <style> cascades
// last instead of at its place in the document (close enough for the CSS-in-JS case,
// which appends). Before the first collection there is nothing to do: it reads them all.
static void refresh_style_element(Document *document, uint32_t node)
{
    StyleSet *set = document->style;
    uint32_t id = STYLE_ELEMENT_SHEET(node);
    for (uint32_t index = 0; index < set->sheets.rule_count; index++) {
        if (set->sheets.rules[index].sheet_id == id)
            set->sheets.rules[index].sheet_id = CSS_SHEET_DEAD;
    }
    if (shadow_including_connected(document, node) && note_sheet_scope(document, set, node) == 0) {
        size_t length;
        char *text = document_text_content(document, node, &length);
        if (text) {
            set->sheets.parse_sheet_id = id;
            css_parse_sheet_in_place(&set->sheets, text, length, CSS_ORIGIN_AUTHOR);
            set->sheets.parse_sheet_id = 0;
        }
    }
    set->buckets_stale = 1;
    set->styles_stale = 1;
    set->full_restyle = 1;
    document->layout_generation++;
}

int style_set_element_sheet(Document *document, uint32_t node, const char *text, size_t length)
{
    StyleSet *set = style_set(document);
    if (!set || node >= document->node_count)
        return -1;
    uint32_t id = STYLE_ELEMENT_SHEET(node);
    for (uint32_t index = 0; index < set->sheets.rule_count; index++) {
        if (set->sheets.rules[index].sheet_id == id)
            set->sheets.rules[index].sheet_id = CSS_SHEET_DEAD;
    }
    if (note_sheet_scope(document, set, node) != 0)
        return -1;
    char *copy = arena_alloc(document->arena, length ? length : 1);
    if (!copy)
        return -1;
    memcpy(copy, text, length);
    set->sheets.parse_sheet_id = id;
    int status = css_parse_sheet_in_place(&set->sheets, copy, length, CSS_ORIGIN_AUTHOR);
    set->sheets.parse_sheet_id = 0;
    set->buckets_stale = 1;
    set->styles_stale = 1;
    set->full_restyle = 1;
    document->layout_generation++;
    return status;
}

void style_note_element(Document *document, uint32_t node)
{
    if (!document->style || !document->style->collected || node >= document->node_count)
        return;
    if (document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == TAG_STYLE)
        refresh_style_element(document, node);
}

void style_note_subtree(Document *document, uint32_t root)
{
    if (!document->style || !document->style->collected || root >= document->node_count)
        return;
    uint32_t parent = document->nodes[root].parent;
    if (parent != NODE_NONE)
        style_note_element(document, parent);
    // A shadow root is walked too: innerHTML on it is how components bring their <style>.
    if (document->nodes[root].kind != NODE_ELEMENT && !(document->nodes[root].flags & NODE_FLAG_SHADOW_ROOT))
        return;
    for (uint32_t node = root; node != NODE_NONE; node = document_next_in_subtree(document, root, node)) {
        if (document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == TAG_STYLE)
            refresh_style_element(document, node);
    }
}

void style_invalidate(Document *document)
{
    document->layout_generation++;
    if (document->style) {
        document->style->styles_stale = 1;
        document->style->full_restyle = 1;
    }
}

void style_invalidate_node(Document *document, uint32_t node)
{
    document->layout_generation++;
    StyleSet *set = document->style;
    if (!set)
        return;  // nothing computed yet: the first compute does everything anyway
    set->styles_stale = 1;
    if (set->full_restyle)
        return;
    if (node == NODE_NONE)
        return;  // a change under no parent (a detached node's text): nothing renders it
    if (node >= document->node_count) {
        set->full_restyle = 1;
        return;
    }
    // A node in no tree (a subtree being built before insertion) renders nothing; inserting
    // it marks its new parent. Building 100 todo items would otherwise overflow the list.
    if (!document_is_connected(document, node))
        return;
    // The same node marked again (a loop of appendChild into one list): once is enough.
    for (uint32_t index = set->dirty_count; index > 0 && index + 8 > set->dirty_count; index--) {
        if (set->dirty_nodes[index - 1] == node)
            return;
    }
    if (set->dirty_count == STYLE_DIRTY_LIMIT) {
        set->full_restyle = 1;  // dirty_count stays at the limit: the reason, for timing.h
        return;
    }
    set->dirty_nodes[set->dirty_count++] = node;
}

// ---- small parsing helpers -------------------------------------------------------------------

static char lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

static int is_space(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f';
}

static int keyword(const char *text, size_t length, const char *word)
{
    size_t word_length = strlen(word);
    if (length != word_length)
        return 0;
    for (size_t index = 0; index < length; index++) {
        if (lower(text[index]) != word[index])
            return 0;
    }
    return 1;
}

// Splits text into whitespace-separated tokens (parentheses kept together). Returns count.
static int split_tokens(const char *text, size_t length, const char **starts, size_t *lengths, int capacity)
{
    int count = 0;
    size_t position = 0;
    while (position < length && count < capacity) {
        while (position < length && (is_space(text[position]) || text[position] == ','))
            position++;
        if (position >= length)
            break;
        size_t start = position;
        int depth = 0;
        char quote = 0;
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
            } else if (depth <= 0 && (is_space(character) || character == ',')) {
                break;
            }
            position++;
        }
        starts[count] = text + start;
        lengths[count] = position - start;
        count++;
    }
    return count;
}

// ---- colors ------------------------------------------------------------------------------

static const struct {
    const char *name;
    uint32_t rgb;
} named_colors[] = {
    {"black", 0x000000}, {"white", 0xffffff}, {"red", 0xff0000}, {"green", 0x008000}, {"blue", 0x0000ff}, {"yellow", 0xffff00},
    {"gray", 0x808080}, {"grey", 0x808080}, {"silver", 0xc0c0c0}, {"maroon", 0x800000}, {"purple", 0x800080}, {"fuchsia", 0xff00ff},
    {"magenta", 0xff00ff}, {"lime", 0x00ff00}, {"olive", 0x808000}, {"navy", 0x000080}, {"teal", 0x008080}, {"aqua", 0x00ffff},
    {"cyan", 0x00ffff}, {"orange", 0xffa500}, {"pink", 0xffc0cb}, {"brown", 0xa52a2a}, {"gold", 0xffd700}, {"indigo", 0x4b0082},
    {"violet", 0xee82ee}, {"lightgray", 0xd3d3d3}, {"lightgrey", 0xd3d3d3}, {"darkgray", 0xa9a9a9}, {"darkgrey", 0xa9a9a9},
    {"dimgray", 0x696969}, {"gainsboro", 0xdcdcdc}, {"whitesmoke", 0xf5f5f5}, {"darkblue", 0x00008b}, {"darkred", 0x8b0000},
    {"darkgreen", 0x006400}, {"lightblue", 0xadd8e6}, {"skyblue", 0x87ceeb}, {"steelblue", 0x4682b4}, {"royalblue", 0x4169e1},
    {"dodgerblue", 0x1e90ff}, {"crimson", 0xdc143c}, {"tomato", 0xff6347}, {"coral", 0xff7f50}, {"salmon", 0xfa8072},
    {"beige", 0xf5f5dc}, {"ivory", 0xfffff0}, {"khaki", 0xf0e68c}, {"lavender", 0xe6e6fa}, {"linen", 0xfaf0e6},
    {"aliceblue", 0xf0f8ff}, {"ghostwhite", 0xf8f8ff}, {"slategray", 0x708090}, {"darkslategray", 0x2f4f4f}, {"tan", 0xd2b48c},
    {"orangered", 0xff4500}, {"seagreen", 0x2e8b57}, {"forestgreen", 0x228b22}, {"limegreen", 0x32cd32}, {"turquoise", 0x40e0d0},
    {"chocolate", 0xd2691e}, {"firebrick", 0xb22222}, {"midnightblue", 0x191970}, {"rebeccapurple", 0x663399},
};

static float parse_number_prefix(const char *text, size_t length, size_t *used)
{
    char buffer[48];
    size_t copy = length < sizeof buffer - 1 ? length : sizeof buffer - 1;
    memcpy(buffer, text, copy);
    buffer[copy] = 0;
    char *end;
    float value = strtof(buffer, &end);
    *used = (size_t)(end - buffer);
    return value;
}

static int clamp_byte(float value)
{
    return value < 0 ? 0 : value > 255 ? 255 : (int)(value + 0.5f);
}

// The numbers inside rgb()/hsl(): commas, spaces and "/" all separate; % kept per item.
static int function_arguments(const char *text, size_t length, float *values, int *percent, int capacity)
{
    int count = 0;
    size_t position = 0;
    while (position < length && count < capacity) {
        while (position < length && (is_space(text[position]) || text[position] == ',' || text[position] == '/'))
            position++;
        if (position >= length)
            break;
        size_t used;
        float value = parse_number_prefix(text + position, length - position, &used);
        if (used == 0) {
            if (keyword(text + position, length - position < 4 ? length - position : 4, "none")) {
                values[count] = 0;
                percent[count++] = 0;
                position += 4;
                continue;
            }
            return -1;
        }
        position += used;
        percent[count] = position < length && text[position] == '%';
        if (percent[count])
            position++;
        while (position < length && !is_space(text[position]) && text[position] != ',' && text[position] != '/')
            position++;  // units like "deg"
        values[count++] = value;
    }
    return count;
}

static float hue_to_rgb(float p, float q, float t)
{
    if (t < 0)
        t += 1;
    if (t > 1)
        t -= 1;
    if (t < 1.0f / 6)
        return p + (q - p) * 6 * t;
    if (t < 0.5f)
        return q;
    if (t < 2.0f / 3)
        return p + (q - p) * (2.0f / 3 - t) * 6;
    return p;
}

int style_parse_color(const char *text, size_t length, uint32_t *argb)
{
    while (length && is_space(text[0])) {
        text++;
        length--;
    }
    while (length && is_space(text[length - 1]))
        length--;
    if (length == 0)
        return 0;
    if (text[0] == '#') {
        uint32_t digits[8];
        size_t count = length - 1;
        if (count != 3 && count != 4 && count != 6 && count != 8)
            return 0;
        for (size_t index = 0; index < count; index++) {
            char character = lower(text[index + 1]);
            if (character >= '0' && character <= '9')
                digits[index] = (uint32_t)(character - '0');
            else if (character >= 'a' && character <= 'f')
                digits[index] = (uint32_t)(character - 'a' + 10);
            else
                return 0;
        }
        uint32_t red, green, blue, alpha = 255;
        if (count <= 4) {
            red = digits[0] * 17;
            green = digits[1] * 17;
            blue = digits[2] * 17;
            if (count == 4)
                alpha = digits[3] * 17;
        } else {
            red = digits[0] * 16 + digits[1];
            green = digits[2] * 16 + digits[3];
            blue = digits[4] * 16 + digits[5];
            if (count == 8)
                alpha = digits[6] * 16 + digits[7];
        }
        *argb = alpha << 24 | red << 16 | green << 8 | blue;
        return 1;
    }
    size_t open = 0;
    while (open < length && text[open] != '(')
        open++;
    if (open < length && text[length - 1] == ')') {
        float values[4];
        int percent[4];
        int count = function_arguments(text + open + 1, length - open - 2, values, percent, 4);
        if (count < 3)
            return 0;
        float alpha = count == 4 ? (percent[3] ? values[3] / 100 : values[3]) : 1;
        if (keyword(text, open, "rgb") || keyword(text, open, "rgba")) {
            int channels[3];
            for (int index = 0; index < 3; index++)
                channels[index] = clamp_byte(percent[index] ? values[index] * 2.55f : values[index]);
            *argb = (uint32_t)clamp_byte(alpha * 255) << 24 | (uint32_t)channels[0] << 16 | (uint32_t)channels[1] << 8 | (uint32_t)channels[2];
            return 1;
        }
        if (keyword(text, open, "hsl") || keyword(text, open, "hsla")) {
            float hue = fmodf(values[0], 360) / 360;
            if (hue < 0)
                hue += 1;
            float saturation = values[1] / 100;
            float lightness = values[2] / 100;
            float q = lightness < 0.5f ? lightness * (1 + saturation) : lightness + saturation - lightness * saturation;
            float p = 2 * lightness - q;
            *argb = (uint32_t)clamp_byte(alpha * 255) << 24 | (uint32_t)clamp_byte(hue_to_rgb(p, q, hue + 1.0f / 3) * 255) << 16 |
                    (uint32_t)clamp_byte(hue_to_rgb(p, q, hue) * 255) << 8 | (uint32_t)clamp_byte(hue_to_rgb(p, q, hue - 1.0f / 3) * 255);
            return 1;
        }
        return 0;
    }
    if (keyword(text, length, "transparent")) {
        *argb = 0;
        return 1;
    }
    for (size_t index = 0; index < sizeof named_colors / sizeof named_colors[0]; index++) {
        if (keyword(text, length, named_colors[index].name)) {
            *argb = 0xFF000000u | named_colors[index].rgb;
            return 1;
        }
    }
    return 0;
}

// ---- lengths and calc() ----------------------------------------------------------------------

// What relative units resolve against for one element.
// Which viewport sides lengths resolved against since compute_styles cleared it: VIEWPORT_WIDTH
// (vw), VIEWPORT_HEIGHT (vh and its d/s/l forms), both (vmin, vmax). compute_styles keeps it in
// StyleSet.viewport_dependent. Per thread, like the rest of the style scratch.
enum { VIEWPORT_WIDTH = 1, VIEWPORT_HEIGHT = 2 };
static _Thread_local int viewport_units_used;

typedef struct UnitContext {
    float font_size;       // em
    float root_font_size;  // rem
    float viewport_width;
    float viewport_height;
} UnitContext;

typedef struct CalcParser {
    const char *text;
    size_t length;
    size_t position;
    const UnitContext *units;
    int failed;
} CalcParser;

// A calc value: px + percent, or a bare number (unitless) when number is set.
typedef struct CalcValue {
    float px;
    float percent;
    int number;  // unitless (only valid as a multiplier/divisor)
} CalcValue;

static void calc_skip(CalcParser *parser)
{
    while (parser->position < parser->length && is_space(parser->text[parser->position]))
        parser->position++;
}

static CalcValue calc_sum(CalcParser *parser);

static CalcValue unit_value(float number, const char *unit, size_t unit_length, const UnitContext *units, int *ok)
{
    CalcValue value = {0, 0, 0};
    *ok = 1;
    if (unit_length == 0) {
        value.px = number;
        value.number = 1;
    } else if (keyword(unit, unit_length, "px")) {
        value.px = number;
    } else if (unit_length == 1 && unit[0] == '%') {
        value.percent = number;
    } else if (keyword(unit, unit_length, "em")) {
        value.px = number * units->font_size;
    } else if (keyword(unit, unit_length, "rem")) {
        value.px = number * units->root_font_size;
    } else if (keyword(unit, unit_length, "vw")) {
        value.px = number * units->viewport_width / 100;
        viewport_units_used |= VIEWPORT_WIDTH;
    } else if (keyword(unit, unit_length, "vh") || keyword(unit, unit_length, "dvh") || keyword(unit, unit_length, "svh") ||
               keyword(unit, unit_length, "lvh")) {
        value.px = number * units->viewport_height / 100;
        viewport_units_used |= VIEWPORT_HEIGHT;
    } else if (keyword(unit, unit_length, "vmin")) {
        value.px = number * fminf(units->viewport_width, units->viewport_height) / 100;
        viewport_units_used |= VIEWPORT_WIDTH | VIEWPORT_HEIGHT;
    } else if (keyword(unit, unit_length, "vmax")) {
        value.px = number * fmaxf(units->viewport_width, units->viewport_height) / 100;
        viewport_units_used |= VIEWPORT_WIDTH | VIEWPORT_HEIGHT;
    } else if (keyword(unit, unit_length, "pt")) {
        value.px = number * 4.0f / 3;
    } else if (keyword(unit, unit_length, "pc")) {
        value.px = number * 16;
    } else if (keyword(unit, unit_length, "in")) {
        value.px = number * 96;
    } else if (keyword(unit, unit_length, "cm")) {
        value.px = number * 96 / 2.54f;
    } else if (keyword(unit, unit_length, "mm")) {
        value.px = number * 96 / 25.4f;
    } else if (keyword(unit, unit_length, "ch") || keyword(unit, unit_length, "ex")) {
        value.px = number * units->font_size * 0.5f;
    } else {
        *ok = 0;
    }
    return value;
}

static CalcValue calc_primary(CalcParser *parser)
{
    calc_skip(parser);
    CalcValue zero = {0, 0, 0};
    if (parser->position >= parser->length) {
        parser->failed = 1;
        return zero;
    }
    const char *text = parser->text + parser->position;
    size_t remaining = parser->length - parser->position;
    if (text[0] == '(') {
        parser->position++;
        CalcValue inner = calc_sum(parser);
        calc_skip(parser);
        if (parser->position >= parser->length || parser->text[parser->position] != ')')
            parser->failed = 1;
        parser->position++;
        return inner;
    }
    if (remaining > 5 && keyword(text, 5, "calc(")) {
        parser->position += 4;
        return calc_primary(parser);
    }
    // min()/max()/clamp(): compared here when every argument is absolute (px, em, vw...).
    // An argument with a percentage cannot be compared before layout; then the first
    // argument (clamp: the preferred one) stands in, which is what this did before m8.3.
    int is_min = remaining > 4 && keyword(text, 4, "min(");
    int is_max = remaining > 4 && keyword(text, 4, "max(");
    int is_clamp = remaining > 6 && keyword(text, 6, "clamp(");
    if (is_min || is_max || is_clamp) {
        parser->position += is_clamp ? 6 : 4;
        CalcValue arguments[8];
        int count = 0;
        int absolute = 1;
        int numbers = 1;
        for (;;) {
            CalcValue argument = calc_sum(parser);
            if (count < 8)
                arguments[count++] = argument;
            absolute = absolute && argument.percent == 0;
            numbers = numbers && argument.number;
            calc_skip(parser);
            if (parser->position < parser->length && parser->text[parser->position] == ',') {
                parser->position++;
                continue;
            }
            break;
        }
        if (parser->position >= parser->length || parser->text[parser->position] != ')' || (is_clamp && count != 3)) {
            parser->failed = 1;
            return zero;
        }
        parser->position++;
        CalcValue result = arguments[is_clamp ? 1 : 0];
        if (absolute) {
            if (is_clamp) {
                float value = fminf(arguments[1].px, arguments[2].px);
                result.px = fmaxf(arguments[0].px, value);
            } else {
                for (int index = 1; index < count; index++)
                    result.px = is_min ? fminf(result.px, arguments[index].px) : fmaxf(result.px, arguments[index].px);
            }
        }
        result.number = numbers;
        return result;
    }
    size_t used;
    float number = parse_number_prefix(text, remaining, &used);
    if (used == 0) {
        parser->failed = 1;
        return zero;
    }
    size_t unit_start = used;
    size_t unit_end = unit_start;
    while (unit_end < remaining && ((text[unit_end] >= 'a' && text[unit_end] <= 'z') || (text[unit_end] >= 'A' && text[unit_end] <= 'Z') ||
                                    text[unit_end] == '%'))
        unit_end++;
    int ok;
    CalcValue value = unit_value(number, text + unit_start, unit_end - unit_start, parser->units, &ok);
    if (!ok)
        parser->failed = 1;
    parser->position += unit_end;
    return value;
}

static CalcValue calc_product(CalcParser *parser)
{
    CalcValue left = calc_primary(parser);
    for (;;) {
        calc_skip(parser);
        if (parser->position >= parser->length)
            return left;
        char operator = parser->text[parser->position];
        if (operator != '*' && operator != '/')
            return left;
        parser->position++;
        CalcValue right = calc_primary(parser);
        if (operator == '*') {
            if (right.number) {
                left.px *= right.px;
                left.percent *= right.px;
            } else if (left.number) {
                float factor = left.px;
                left = right;
                left.px *= factor;
                left.percent *= factor;
            } else {
                parser->failed = 1;
            }
        } else {
            if (!right.number || right.px == 0) {
                parser->failed = 1;
            } else {
                left.px /= right.px;
                left.percent /= right.px;
            }
        }
    }
}

static CalcValue calc_sum(CalcParser *parser)
{
    CalcValue left = calc_product(parser);
    for (;;) {
        calc_skip(parser);
        if (parser->position >= parser->length)
            return left;
        char operator = parser->text[parser->position];
        if (operator != '+' && operator != '-')
            return left;
        parser->position++;
        CalcValue right = calc_product(parser);
        float sign = operator == '+' ? 1 : -1;
        left.px += sign * right.px;
        left.percent += sign * right.percent;
        left.number = left.number && right.number;
    }
}

// A length (or percentage, or calc(), or auto/none when allowed). Returns 0 when invalid.
static int parse_length(const char *text, size_t length, const UnitContext *units, Length *output, int allow_auto, int allow_none)
{
    while (length && is_space(text[0])) {
        text++;
        length--;
    }
    while (length && is_space(text[length - 1]))
        length--;
    if (allow_auto && keyword(text, length, "auto")) {
        output->kind = LENGTH_AUTO;
        output->px = 0;
        output->percent = 0;
        return 1;
    }
    if (allow_none && keyword(text, length, "none")) {
        output->kind = LENGTH_NONE;
        output->px = 0;
        output->percent = 0;
        return 1;
    }
    // stretch fills the containing block: as 100 % (its margins are not taken off, a
    // known simplification).
    if (allow_auto && (keyword(text, length, "stretch") || keyword(text, length, "-webkit-fill-available") ||
                       keyword(text, length, "-moz-available"))) {
        output->kind = LENGTH_FIXED;
        output->px = 0;
        output->percent = 100;
        return 1;
    }
    if (keyword(text, length, "fit-content") || keyword(text, length, "max-content") || keyword(text, length, "min-content")) {
        if (!allow_auto)
            return 0;
        output->kind = LENGTH_AUTO;
        return 1;
    }
    CalcParser parser = {text, length, 0, units, 0};
    CalcValue value = calc_sum(&parser);
    calc_skip(&parser);
    if (parser.failed || parser.position != length)
        return 0;
    // A bare number is only a length when it is 0 ("margin: 0").
    if (value.number && value.px != 0)
        return 0;
    output->kind = LENGTH_FIXED;
    output->px = value.px;
    output->percent = value.percent;
    return 1;
}

// ---- media queries -----------------------------------------------------------------------------

// One side of a range comparison: a dimension name (its value in px) or a length.
static int media_range_operand(const char *text, size_t length, const MediaEnvironment *environment, float *value)
{
    while (length && is_space(text[0])) {
        text++;
        length--;
    }
    while (length && is_space(text[length - 1]))
        length--;
    if (keyword(text, length, "width") || keyword(text, length, "device-width")) {
        *value = environment->width;
        return 1;
    }
    if (keyword(text, length, "height") || keyword(text, length, "device-height")) {
        *value = environment->height;
        return 1;
    }
    UnitContext units = {16, 16, environment->width, environment->height};
    Length measured;
    if (!parse_length(text, length, &units, &measured, 0, 0) || measured.percent != 0)
        return 0;
    *value = measured.px;
    return 1;
}

// Range syntax, Media Queries 4: "width <= 767px", "768px <= width <= 1011px". Operators are
// <, <=, >, >=, =; a chain of two compares the middle operand with both ends.
static int media_range(const char *text, size_t length, const MediaEnvironment *environment)
{
    float operands[3];
    char operators[2];
    int orequal[2];
    int count = 0;
    size_t start = 0;
    size_t position = 0;
    while (position <= length) {
        char character = position < length ? text[position] : 0;
        if (position == length || character == '<' || character == '>' || character == '=') {
            if (count == 3 || !media_range_operand(text + start, position - start, environment, &operands[count]))
                return 0;
            count++;
            if (position == length)
                break;
            if (count == 3)
                return 0;
            operators[count - 1] = character;
            orequal[count - 1] = 0;
            position++;
            if (character != '=' && position < length && text[position] == '=') {
                orequal[count - 1] = 1;
                position++;
            }
            start = position;
            continue;
        }
        position++;
    }
    if (count < 2)
        return 0;
    for (int index = 0; index + 1 < count; index++) {
        float left = operands[index];
        float right = operands[index + 1];
        int holds = operators[index] == '=' ? left == right
                    : operators[index] == '<' ? (orequal[index] ? left <= right : left < right)
                                              : (orequal[index] ? left >= right : left > right);
        if (!holds)
            return 0;
    }
    return 1;
}

static int media_feature(const char *text, size_t length, const MediaEnvironment *environment)
{
    for (size_t index = 0; index < length; index++) {
        if (text[index] == ':')
            break;
        if (text[index] == '<' || text[index] == '>' || text[index] == '=')
            return media_range(text, length, environment);
    }
    // "(name: value)" or "(name)".
    size_t colon = 0;
    while (colon < length && text[colon] != ':')
        colon++;
    size_t name_start = 0;
    size_t name_end = colon;
    while (name_start < name_end && is_space(text[name_start]))
        name_start++;
    while (name_end > name_start && is_space(text[name_end - 1]))
        name_end--;
    const char *name = text + name_start;
    size_t name_length = name_end - name_start;
    const char *value = colon < length ? text + colon + 1 : "";
    size_t value_length = colon < length ? length - colon - 1 : 0;
    while (value_length && is_space(value[0])) {
        value++;
        value_length--;
    }
    while (value_length && is_space(value[value_length - 1]))
        value_length--;
    UnitContext units = {16, 16, environment->width, environment->height};
    Length measured;
    int prefix = 0;  // -1 min, 1 max
    if (name_length > 4 && keyword(name, 4, "min-")) {
        prefix = -1;
        name += 4;
        name_length -= 4;
    } else if (name_length > 4 && keyword(name, 4, "max-")) {
        prefix = 1;
        name += 4;
        name_length -= 4;
    }
    if (keyword(name, name_length, "width") || keyword(name, name_length, "height") || keyword(name, name_length, "device-width") ||
        keyword(name, name_length, "device-height")) {
        float actual = (name[0] == 'w' || name[0] == 'W' || (name_length > 7 && lower(name[7]) == 'w')) ? environment->width : environment->height;
        if (value_length == 0)
            return actual > 0;
        if (!parse_length(value, value_length, &units, &measured, 0, 0) || measured.percent != 0)
            return 0;
        return prefix < 0 ? actual >= measured.px : prefix > 0 ? actual <= measured.px : actual == measured.px;
    }
    if (keyword(name, name_length, "orientation"))
        return keyword(value, value_length, environment->height >= environment->width ? "portrait" : "landscape");
    if (keyword(name, name_length, "prefers-color-scheme"))
        return keyword(value, value_length, "light");
    if (keyword(name, name_length, "prefers-reduced-motion"))
        return keyword(value, value_length, "no-preference");
    if (keyword(name, name_length, "hover") || keyword(name, name_length, "any-hover"))
        return value_length == 0 ? 0 : keyword(value, value_length, "none");
    if (keyword(name, name_length, "pointer") || keyword(name, name_length, "any-pointer"))
        return value_length == 0 ? 1 : keyword(value, value_length, "coarse");
    if (keyword(name, name_length, "resolution") || keyword(name, name_length, "-webkit-device-pixel-ratio")) {
        size_t used;
        float number = parse_number_prefix(value, value_length, &used);
        if (used == 0)
            return 0;
        const char *unit = value + used;
        size_t unit_length = value_length - used;
        float dppx = keyword(unit, unit_length, "dpi") ? number / 96 : keyword(unit, unit_length, "dpcm") ? number * 2.54f / 96 : number;
        return prefix < 0 ? environment->resolution >= dppx : prefix > 0 ? environment->resolution <= dppx : environment->resolution == dppx;
    }
    if (keyword(name, name_length, "-webkit-min-device-pixel-ratio")) {
        size_t used;
        float number = parse_number_prefix(value, value_length, &used);
        return used > 0 && environment->resolution >= number;
    }
    if (keyword(name, name_length, "-webkit-max-device-pixel-ratio")) {
        size_t used;
        float number = parse_number_prefix(value, value_length, &used);
        return used > 0 && environment->resolution <= number;
    }
    return 0;  // unknown features never match
}

// One query: [not|only] [type] [and (feature)]...
static int media_query(const char *text, size_t length, const MediaEnvironment *environment)
{
    int negate = 0;
    int result = 1;
    size_t position = 0;
    int first = 1;
    while (position < length) {
        while (position < length && is_space(text[position]))
            position++;
        if (position >= length)
            break;
        if (text[position] == '(') {
            size_t end = position;
            int depth = 0;
            while (end < length) {
                depth += text[end] == '(';
                depth -= text[end] == ')';
                end++;
                if (depth == 0)
                    break;
            }
            result = result && media_feature(text + position + 1, end - position - 2, environment);
            position = end;
            first = 0;
            continue;
        }
        size_t end = position;
        while (end < length && !is_space(text[end]) && text[end] != '(')
            end++;
        const char *word = text + position;
        size_t word_length = end - position;
        if (keyword(word, word_length, "not") && first)
            negate = 1;
        else if (keyword(word, word_length, "only") || keyword(word, word_length, "and"))
            ;
        else if (keyword(word, word_length, "screen") || keyword(word, word_length, "all"))
            ;
        else
            result = 0;  // print, speech, tv... and unknown media types
        first = 0;
        position = end;
    }
    return negate ? !result : result;
}

int style_media_matches(const char *text, size_t length, const MediaEnvironment *environment)
{
    // A comma list: any query.
    size_t start = 0;
    int depth = 0;
    for (size_t index = 0; index <= length; index++) {
        if (index < length && text[index] == '(')
            depth++;
        if (index < length && text[index] == ')')
            depth--;
        if (index == length || (text[index] == ',' && depth == 0)) {
            if (media_query(text + start, index - start, environment))
                return 1;
            start = index + 1;
        }
    }
    return 0;
}

// ---- buckets ---------------------------------------------------------------------------------

static uint32_t hash_key(const char *key, size_t length)
{
    uint32_t hash = 2166136261u;
    for (size_t index = 0; index < length; index++) {
        hash ^= (unsigned char)lower(key[index]);
        hash *= 16777619u;
    }
    return hash;
}

enum { BUCKET_ID = 0, BUCKET_CLASS, BUCKET_TAG };

static Bucket *bucket_find(StyleSet *set, int kind, const char *key, size_t length, int create)
{
    uint32_t capacity = set->bucket_capacity[kind];
    if (capacity == 0)
        return NULL;
    uint32_t slot = hash_key(key, length) & (capacity - 1);
    for (;;) {
        Bucket *bucket = &set->buckets[kind][slot];
        if (!bucket->key) {
            if (!create)
                return NULL;
            bucket->key = key;
            bucket->key_length = (uint32_t)length;
            return bucket;
        }
        // ids and classes are case-sensitive, tags are not.
        if (bucket->key_length == length) {
            int same = 1;
            for (size_t index = 0; index < length && same; index++)
                same = kind == BUCKET_TAG ? lower(bucket->key[index]) == lower(key[index]) : bucket->key[index] == key[index];
            if (same)
                return bucket;
        }
        slot = (slot + 1) & (capacity - 1);
    }
}

// The bucket a rule goes in: its rightmost compound's id, first class, or tag.
static int rule_key(const CssStyle *sheets, const CssRule *rule, int *kind, const char **key, uint32_t *length)
{
    const SelectorComplex *complex = &sheets->complexes[rule->complex];
    const SelectorCompound *compound = &sheets->compounds[complex->first_compound + complex->compound_count - 1u];
    int found = 0;
    for (uint32_t index = 0; index < compound->part_count; index++) {
        const SelectorPart *part = &sheets->parts[compound->first_part + index];
        if (part->kind == SELECTOR_NOT) {
            index += (uint32_t)part->b;
            continue;
        }
        int candidate = part->kind == SELECTOR_ID ? BUCKET_ID : part->kind == SELECTOR_CLASS ? BUCKET_CLASS : part->kind == SELECTOR_TAG ? BUCKET_TAG : -1;
        if (candidate < 0 || (found && candidate >= *kind))
            continue;
        *kind = candidate;
        *key = part->name;
        *length = part->name_length;
        found = 1;
    }
    return found;
}

static uint32_t filter_hash(const char *name, size_t length)
{
    uint32_t hash = 2166136261u;
    for (size_t index = 0; index < length; index++)
        hash = (hash ^ (unsigned char)lower(name[index])) * 16777619u;
    // FNV's low bits are weak; spread them before taking positions.
    hash ^= hash >> 15;
    hash *= 0x2C1B3C6Du;
    hash ^= hash >> 12;
    return hash;
}

static void filter_add(AncestorFilter *filter, const char *name, size_t length)
{
    uint32_t hash = filter_hash(name, length);
    uint32_t first = hash & (FILTER_WORDS * 64 - 1);
    uint32_t second = (hash >> 16) & (FILTER_WORDS * 64 - 1);
    filter->bits[first >> 6] |= 1ull << (first & 63);
    filter->bits[second >> 6] |= 1ull << (second & 63);
}

static void needs_add(AncestorNeeds *needs, const char *name, size_t length)
{
    uint32_t hash = filter_hash(name, length);
    uint16_t positions[2] = {(uint16_t)(hash & (FILTER_WORDS * 64 - 1)), (uint16_t)((hash >> 16) & (FILTER_WORDS * 64 - 1))};
    for (int which = 0; which < 2; which++) {
        for (int slot = 0; slot < NEED_LIMIT; slot++) {
            if (needs->positions[slot] == positions[which])
                break;
            if (needs->positions[slot] == NEED_NONE) {
                needs->positions[slot] = positions[which];
                break;
            }
        }
    }
}

// What the compounds left of the rightmost need from ancestors: only through descendant and
// child combinators (a sibling compound is not an ancestor; the walk stops there).
static AncestorNeeds rule_needs(const CssStyle *sheets, const CssRule *rule)
{
    AncestorNeeds needs;
    for (int slot = 0; slot < NEED_LIMIT; slot++)
        needs.positions[slot] = NEED_NONE;
    const SelectorComplex *complex = &sheets->complexes[rule->complex];
    for (uint32_t index = complex->compound_count; index > 1; index--) {
        const SelectorCompound *right = &sheets->compounds[complex->first_compound + index - 1];
        if (right->combinator != COMBINATOR_DESCENDANT && right->combinator != COMBINATOR_CHILD)
            break;
        const SelectorCompound *left = &sheets->compounds[complex->first_compound + index - 2];
        for (uint32_t position = 0; position < left->part_count; position++) {
            const SelectorPart *part = &sheets->parts[left->first_part + position];
            if (part->kind == SELECTOR_NOT) {
                position += (uint32_t)part->b;
                continue;
            }
            if (part->kind == SELECTOR_TAG || part->kind == SELECTOR_ID || part->kind == SELECTOR_CLASS)
                needs_add(&needs, part->name, part->name_length);
        }
    }
    return needs;
}

// One bit of a 64-bit set for a tag, id or class name (by its selector_name_hash). An element
// has the bits of its own tag, id and classes; a rule whose rightmost compound needs a bit the
// element lacks cannot match it, and is turned away before the matcher runs. kind keeps
// "#a" and ".a" apart.
static uint64_t self_bit(int kind, uint32_t hash)
{
    uint64_t mixed = ((uint64_t)hash ^ ((uint64_t)kind << 32)) * 0x9E3779B97F4A7C15ull;
    return 1ull << (mixed >> 58);
}

static uint32_t lowercase_hash(const char *name, size_t length)
{
    char lowered[64];
    if (length > sizeof lowered)
        length = sizeof lowered;  // longer tag names share the bit of their prefix: still sound
    for (size_t index = 0; index < length; index++)
        lowered[index] = lower(name[index]);
    return selector_name_hash(lowered, length);
}

static uint64_t rule_self_needs(const CssStyle *sheets, const CssRule *rule)
{
    const SelectorComplex *complex = &sheets->complexes[rule->complex];
    if (complex->compound_count == 0)
        return 0;
    const SelectorCompound *compound = &sheets->compounds[complex->first_compound + complex->compound_count - 1u];
    uint64_t needs = 0;
    for (uint32_t position = 0; position < compound->part_count; position++) {
        const SelectorPart *part = &sheets->parts[compound->first_part + position];
        if (part->kind == SELECTOR_NOT) {
            position += (uint32_t)part->b;
            continue;
        }
        if (part->kind == SELECTOR_TAG)
            needs |= self_bit(BUCKET_TAG, lowercase_hash(part->name, part->name_length));
        else if (part->kind == SELECTOR_ID)
            needs |= self_bit(BUCKET_ID, selector_name_hash(part->name, part->name_length));
        else if (part->kind == SELECTOR_CLASS)
            needs |= self_bit(BUCKET_CLASS, part->hash);
    }
    return needs;
}

// :hover, :focus, :visited... (SELECTOR_NEVER) anywhere outside :not() mean the rule cannot
// match in this browser; it stays out of the buckets (about 8% of wikipedia's rules).
static int rule_never_matches(const CssStyle *sheets, const CssRule *rule)
{
    const SelectorComplex *complex = &sheets->complexes[rule->complex];
    for (uint32_t index = 0; index < complex->compound_count; index++) {
        const SelectorCompound *compound = &sheets->compounds[complex->first_compound + index];
        for (uint32_t position = 0; position < compound->part_count; position++) {
            const SelectorPart *part = &sheets->parts[compound->first_part + position];
            if (part->kind == SELECTOR_NOT) {
                position += (uint32_t)part->b;
                continue;
            }
            if (part->kind == SELECTOR_NEVER)
                return 1;
        }
    }
    return 0;
}

// The element's own features (tag, id, classes) added to filter.
static void filter_add_element(const Document *document, uint32_t element, AncestorFilter *filter)
{
    size_t length;
    const char *name = document_element_name(document, element, &length);
    if (name)
        filter_add(filter, name, length);
    const char *id = document_attribute(document, element, "id", &length);
    if (id && length)
        filter_add(filter, id, length);
    const char *classes = document_attribute(document, element, "class", &length);
    size_t position = 0;
    while (classes && position < length) {
        while (position < length && is_space(classes[position]))
            position++;
        size_t start = position;
        while (position < length && !is_space(classes[position]))
            position++;
        if (position > start)
            filter_add(filter, classes + start, position - start);
    }
}

static void build_buckets(StyleSet *set)
{
    const CssStyle *sheet_sets[2] = {style_user_agent(), &set->sheets};
    // What incremental restyle has to respect (style_invalidate_node).
    set->has_sibling_rules = 0;
    set->has_has_rules = 0;
    for (int sheet = 0; sheet < 2; sheet++) {
        const CssStyle *sheets = sheet_sets[sheet];
        for (uint32_t index = 0; index < sheets->compound_count; index++) {
            uint8_t combinator = sheets->compounds[index].combinator;
            if (combinator == COMBINATOR_ADJACENT || combinator == COMBINATOR_SIBLING)
                set->has_sibling_rules = 1;
        }
        for (uint32_t index = 0; index < sheets->part_count; index++) {
            if (sheets->parts[index].kind == SELECTOR_HAS)
                set->has_has_rules = 1;
        }
    }
    // Each kind's table is sized by the rules keyed by that kind (a load of at most 2/3):
    // sizing all three by the total rule count cost wikipedia ~300 KB of empty slots.
    uint32_t per_kind[3] = {0, 0, 0};
    for (int sheet = 0; sheet < 2; sheet++) {
        for (uint32_t index = 0; index < sheet_sets[sheet]->rule_count; index++) {
            int kind = 0;
            const char *key = NULL;
            uint32_t length = 0;
            if (rule_key(sheet_sets[sheet], &sheet_sets[sheet]->rules[index], &kind, &key, &length))
                per_kind[kind]++;
        }
    }
    Arena *arena = arena_of(set);
    for (int kind = 0; kind < 3; kind++) {
        uint32_t capacity = 16;
        while (capacity < per_kind[kind] + per_kind[kind] / 2)
            capacity *= 2;
        set->buckets[kind] = arena_resize(arena, set->buckets[kind], capacity * sizeof(Bucket));
        if (!set->buckets[kind]) {
            set->bucket_capacity[kind] = 0;
            continue;
        }
        memset(set->buckets[kind], 0, capacity * sizeof(Bucket));
        set->bucket_capacity[kind] = capacity;
    }
    // Pass 1: counts per bucket. Pass 2: offsets. Pass 3: fill (keeps rules in source order).
    set->universal_count = 0;
    for (int pass = 0; pass < 3; pass++) {
        uint32_t universal = 0;
        for (int sheet = 0; sheet < 2; sheet++) {
            for (uint32_t index = 0; index < sheet_sets[sheet]->rule_count; index++) {
                const CssRule *rule = &sheet_sets[sheet]->rules[index];
                int kind = 0;
                const char *key = NULL;
                uint32_t length = 0;
                if (rule_never_matches(sheet_sets[sheet], rule))
                    continue;
                uint8_t list = rule->pseudo_element == SELECTOR_PSEUDO_BEFORE ? 1 : rule->pseudo_element == SELECTOR_PSEUDO_AFTER ? 2
                               : rule->pseudo_element == SELECTOR_PSEUDO_FIRST_LETTER ? 3 : 0;
                RuleReference reference = {(uint8_t)sheet, list, index, rule->media, 0, {{NEED_NONE, NEED_NONE, NEED_NONE, NEED_NONE, NEED_NONE, NEED_NONE}}};
                if (pass == 2) {
                    reference.needs = rule_needs(sheet_sets[sheet], rule);
                    reference.self_needs = rule_self_needs(sheet_sets[sheet], rule);
                }
                if (!rule_key(sheet_sets[sheet], rule, &kind, &key, &length)) {
                    if (pass == 2)
                        set->universal[universal] = reference;
                    universal++;
                    continue;
                }
                Bucket *bucket = bucket_find(set, kind, key, length, pass == 0);
                if (!bucket)
                    continue;
                if (pass == 0)
                    bucket->count++;
                else if (pass == 2)
                    set->bucket_rules[bucket->first + bucket->count++] = reference;
            }
        }
        if (pass == 0) {
            uint32_t offset = 0;
            for (int kind = 0; kind < 3; kind++) {
                for (uint32_t slot = 0; slot < set->bucket_capacity[kind]; slot++) {
                    Bucket *bucket = &set->buckets[kind][slot];
                    if (!bucket->key)
                        continue;
                    bucket->first = offset;
                    offset += bucket->count;
                    bucket->count = 0;
                }
            }
            set->bucket_rules = arena_resize(arena, set->bucket_rules, (size_t)(offset ? offset : 1) * sizeof(RuleReference));
            set->bucket_rule_count = offset;
            set->universal = arena_resize(arena, set->universal, (size_t)(universal ? universal : 1) * sizeof(RuleReference));
            set->universal_count = universal;
            pass = 1;  // the offsets are set: skip straight to the fill pass
        }
    }
    // Media results, per sheet set.
    for (int sheet = 0; sheet < 2; sheet++) {
        set->media_results[sheet] = arena_resize(arena, set->media_results[sheet], sheet_sets[sheet]->media_count + 1);
    }
    set->buckets_stale = 0;
}

static void evaluate_media(StyleSet *set)
{
    const CssStyle *sheet_sets[2] = {style_user_agent(), &set->sheets};
    for (int sheet = 0; sheet < 2; sheet++) {
        uint8_t *results = set->media_results[sheet];
        if (!results)
            continue;
        results[0] = 1;
        for (uint32_t index = 1; index < sheet_sets[sheet]->media_count; index++) {
            const CssMedia *media = &sheet_sets[sheet]->media[index];
            // Parents come first (nested @media is appended after its parent).
            results[index] = (uint8_t)(results[media->parent] && style_media_matches(media->text, media->length, &set->environment));
        }
    }
}

// ---- applying declarations -------------------------------------------------------------------

// Custom property names are case-sensitive: hashed as written.
static uint32_t custom_hash(const char *name, size_t length)
{
    uint32_t hash = 2166136261u;
    for (size_t index = 0; index < length; index++) {
        hash ^= (unsigned char)name[index];
        hash *= 16777619u;
    }
    return hash;
}

static const CustomProperty *custom_lookup(const CustomProperty *chain, const char *name, size_t length)
{
    TIMING_COUNT(custom_lookups, 1);
    uint32_t hash = custom_hash(name, length);
    for (; chain; chain = chain->next) {
        TIMING_COUNT(custom_nodes_walked, 1);
        if (chain->index) {
            const CustomIndex *index = chain->index;
            for (uint32_t slot = hash & index->mask;; slot = (slot + 1) & index->mask) {
                const CustomProperty *entry = index->slots[slot];
                if (!entry)
                    return NULL;
                if (entry->hash == hash && entry->name_length == length && memcmp(entry->name, name, length) == 0)
                    return entry;
            }
        }
        if (chain->hash == hash && chain->name_length == length && memcmp(chain->name, name, length) == 0)
            return chain;
    }
    return NULL;
}

// Inserts entry unless its name is already there (callers insert nearest first).
static void custom_index_insert(CustomIndex *index, const CustomProperty *entry)
{
    for (uint32_t slot = entry->hash & index->mask;; slot = (slot + 1) & index->mask) {
        const CustomProperty *present = index->slots[slot];
        if (!present) {
            index->slots[slot] = entry;
            index->count++;
            return;
        }
        if (present->hash == entry->hash && present->name_length == entry->name_length &&
            memcmp(present->name, entry->name, entry->name_length) == 0)
            return;
    }
}

// The index for head: its unindexed run, then the next index down copied in under it.
static void custom_index_build(StyleSet *set, CustomProperty *head)
{
    const CustomProperty *below = head;
    while (below && !below->index)
        below = below->next;
    uint32_t total = head->unindexed + (below ? below->index->count : 0);
    uint32_t capacity = 64;
    while (capacity < total * 2)
        capacity *= 2;
    CustomIndex *index = custom_push(set, sizeof *index);
    const CustomProperty **slots = custom_push(set, (size_t)capacity * sizeof *slots);
    if (!index || !slots)
        return;  // lookups keep walking: slower, still right
    memset(slots, 0, (size_t)capacity * sizeof *slots);
    index->slots = slots;
    index->mask = capacity - 1;
    index->count = 0;
    for (const CustomProperty *entry = head; entry != below; entry = entry->next)
        custom_index_insert(index, entry);
    if (below) {
        const CustomIndex *older = below->index;
        for (uint32_t slot = 0; slot <= older->mask; slot++) {
            if (older->slots[slot])
                custom_index_insert(index, older->slots[slot]);
        }
    }
    head->index = index;
}

// Substitutes var(--x[, fallback]) into output (bounded). Returns 0 when a var() has no
// value and no fallback (the declaration is then invalid at computed-value time).
static int substitute(const char *text, size_t length, const CustomProperty *chain, char *output, size_t capacity, size_t *written,
                      int depth)
{
    if (depth > 8)
        return 0;
    size_t position = 0;
    while (position < length) {
        if (position + 4 <= length && keyword(text + position, 4, "var(")) {
            size_t open = position + 4;
            size_t end = open;
            int nesting = 0;
            size_t comma = 0;
            while (end < length) {
                if (text[end] == '(')
                    nesting++;
                else if (text[end] == ')') {
                    if (nesting == 0)
                        break;
                    nesting--;
                } else if (text[end] == ',' && nesting == 0 && !comma)
                    comma = end;
                end++;
            }
            size_t name_start = open;
            size_t name_end = comma ? comma : end;
            while (name_start < name_end && is_space(text[name_start]))
                name_start++;
            while (name_end > name_start && is_space(text[name_end - 1]))
                name_end--;
            const CustomProperty *found = custom_lookup(chain, text + name_start, name_end - name_start);
            if (found && found->value_length) {
                if (!substitute(found->value, found->value_length, chain, output, capacity, written, depth + 1))
                    return 0;
            } else if (comma) {
                if (!substitute(text + comma + 1, end - comma - 1, chain, output, capacity, written, depth + 1))
                    return 0;
            } else {
                return 0;
            }
            position = end + 1;
            continue;
        }
        if (*written + 1 < capacity)
            output[(*written)++] = text[position];
        position++;
    }
    return 1;
}

typedef struct ApplyContext {
    ComputedStyle *style;
    const ComputedStyle *parent;
    UnitContext units;
    int font_only;  // first cascade pass: only font-size and font
    const struct Hints *hints;  // presentational attributes, NULL for pseudo-elements
    struct StyleSet *set;
    int author;     // the declarations being applied are the page's (rules, hints, style attribute)
} ApplyContext;

typedef struct Hints {
    const CssDeclaration *declarations;
    uint32_t count;
} Hints;

static void set_sides(Length *sides, const Length *values, int count)
{
    // 1: all; 2: vertical horizontal; 3: top horizontal bottom; 4: top right bottom left.
    sides[SIDE_TOP] = values[0];
    sides[SIDE_RIGHT] = values[count > 1 ? 1 : 0];
    sides[SIDE_BOTTOM] = values[count > 2 ? 2 : 0];
    sides[SIDE_LEFT] = values[count > 3 ? 3 : count > 1 ? 1 : 0];
}

static int border_style_value(const char *text, size_t length)
{
    if (keyword(text, length, "solid"))
        return BORDER_SOLID;
    if (keyword(text, length, "groove"))
        return BORDER_GROOVE;
    if (keyword(text, length, "ridge"))
        return BORDER_RIDGE;
    if (keyword(text, length, "inset"))
        return BORDER_INSET;
    if (keyword(text, length, "outset"))
        return BORDER_OUTSET;
    if (keyword(text, length, "dashed"))
        return BORDER_DASHED;
    if (keyword(text, length, "dotted"))
        return BORDER_DOTTED;
    if (keyword(text, length, "double"))
        return BORDER_DOUBLE;
    if (keyword(text, length, "none"))
        return BORDER_NONE;
    if (keyword(text, length, "hidden"))
        return BORDER_HIDDEN;
    return -1;
}

static int border_width_value(const char *text, size_t length, const UnitContext *units, float *width)
{
    if (keyword(text, length, "thin")) {
        *width = 1;
        return 1;
    }
    if (keyword(text, length, "medium")) {
        *width = 3;
        return 1;
    }
    if (keyword(text, length, "thick")) {
        *width = 5;
        return 1;
    }
    Length length_value;
    if (parse_length(text, length, units, &length_value, 0, 0) && length_value.percent == 0) {
        *width = length_value.px;
        return 1;
    }
    return 0;
}

// "border" and its sides: width, style and color in any order.
static void apply_border(ApplyContext *context, const char *text, size_t length, int first_side, int side_count)
{
    const char *starts[6];
    size_t lengths[6];
    int count = split_tokens(text, length, starts, lengths, 6);
    float width = 3;
    int style = BORDER_NONE;
    uint32_t color = STYLE_CURRENT_COLOR;
    for (int index = 0; index < count; index++) {
        int found_style = border_style_value(starts[index], lengths[index]);
        uint32_t found_color;
        float found_width;
        if (found_style >= 0)
            style = found_style;
        else if (border_width_value(starts[index], lengths[index], &context->units, &found_width))
            width = found_width;
        else if (keyword(starts[index], lengths[index], "currentcolor"))
            color = STYLE_CURRENT_COLOR;
        else if (style_parse_color(starts[index], lengths[index], &found_color))
            color = found_color;
    }
    for (int side = first_side; side < first_side + side_count; side++) {
        context->style->border_style[side] = (uint8_t)style;
        context->style->border_width[side] = width;
        context->style->border_color[side] = color;
    }
}

static int font_size_value(ApplyContext *context, const char *text, size_t length, float *size)
{
    static const struct {
        const char *name;
        float px;
    } sizes[] = {{"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24}, {"xx-large", 32}, {"xxx-large", 48}};
    for (size_t index = 0; index < sizeof sizes / sizeof sizes[0]; index++) {
        if (keyword(text, length, sizes[index].name)) {
            *size = sizes[index].px;
            return 1;
        }
    }
    if (keyword(text, length, "smaller")) {
        *size = context->parent->font_size / 1.2f;
        return 1;
    }
    if (keyword(text, length, "larger")) {
        *size = context->parent->font_size * 1.2f;
        return 1;
    }
    // em and % are relative to the parent's font size here.
    UnitContext units = context->units;
    units.font_size = context->parent->font_size;
    Length value;
    if (!parse_length(text, length, &units, &value, 0, 0))
        return 0;
    *size = value.px + value.percent * context->parent->font_size / 100;
    return *size >= 0;
}

static int font_weight_value(const ComputedStyle *parent, const char *text, size_t length, uint16_t *weight)
{
    if (keyword(text, length, "normal")) {
        *weight = 400;
        return 1;
    }
    if (keyword(text, length, "bold")) {
        *weight = 700;
        return 1;
    }
    if (keyword(text, length, "bolder")) {
        *weight = parent->font_weight < 600 ? 700 : 900;
        return 1;
    }
    if (keyword(text, length, "lighter")) {
        *weight = parent->font_weight > 500 ? 400 : 100;
        return 1;
    }
    size_t used;
    float number = parse_number_prefix(text, length, &used);
    if (used != length || number < 1 || number > 1000)
        return 0;
    *weight = (uint16_t)number;
    return 1;
}

static int family_value(const char *text, size_t length)
{
    // The first generic family named wins; specific families map by a guess at their kind.
    const char *starts[16];
    size_t lengths[16];
    int count = split_tokens(text, length, starts, lengths, 16);
    for (int index = 0; index < count; index++) {
        const char *word = starts[index];
        size_t word_length = lengths[index];
        if (word_length >= 2 && (word[0] == '"' || word[0] == '\'')) {
            word++;
            word_length -= 2;
        }
        if (keyword(word, word_length, "ahem"))
            return FAMILY_AHEM;
        if (keyword(word, word_length, "monospace") || keyword(word, word_length, "ui-monospace") || keyword(word, word_length, "courier") ||
            keyword(word, word_length, "consolas") || keyword(word, word_length, "menlo") || keyword(word, word_length, "monaco"))
            return FAMILY_MONOSPACE;
        if (keyword(word, word_length, "serif") || keyword(word, word_length, "georgia") || keyword(word, word_length, "times") ||
            keyword(word, word_length, "times new roman"))
            return FAMILY_SERIF;
        if (keyword(word, word_length, "sans-serif") || keyword(word, word_length, "system-ui") || keyword(word, word_length, "arial") ||
            keyword(word, word_length, "helvetica") || keyword(word, word_length, "roboto") || keyword(word, word_length, "-apple-system"))
            return FAMILY_SANS_SERIF;
    }
    return -1;
}

static uint8_t align_value(const char *text, size_t length)
{
    static const struct {
        const char *name;
        uint8_t value;
    } values[] = {{"stretch", ALIGN_STRETCH},         {"flex-start", ALIGN_FLEX_START}, {"start", ALIGN_FLEX_START},
                  {"self-start", ALIGN_FLEX_START},   {"left", ALIGN_FLEX_START},       {"flex-end", ALIGN_FLEX_END},
                  {"end", ALIGN_FLEX_END},            {"self-end", ALIGN_FLEX_END},     {"right", ALIGN_FLEX_END},
                  {"center", ALIGN_CENTER},           {"baseline", ALIGN_BASELINE},     {"space-between", ALIGN_SPACE_BETWEEN},
                  {"space-around", ALIGN_SPACE_AROUND}, {"space-evenly", ALIGN_SPACE_EVENLY}, {"normal", ALIGN_AUTO}, {"auto", ALIGN_AUTO}};
    // "safe center", "first baseline": the last word decides.
    const char *starts[4];
    size_t lengths[4];
    int count = split_tokens(text, length, starts, lengths, 4);
    if (count == 0)
        return 255;
    for (size_t index = 0; index < sizeof values / sizeof values[0]; index++) {
        if (keyword(starts[count - 1], lengths[count - 1], values[index].name))
            return values[index].value;
    }
    return 255;
}

static void initial_style(ComputedStyle *style)
{
    memset(style, 0, sizeof *style);
    style->display = STYLE_DISPLAY_INLINE;
    style->visible = 1;
    style->font_weight = 400;
    style->color = 0xFF000000u;
    style->font_size = 16;
    style->line_height = -1;
    style->line_height_number = -1;
    style->opacity = 1;
    style->flex_shrink = 1;
    style->z_index_auto = 1;
    style->fill_kind = PAINT_COLOR;
    style->fill_color = 0xFF000000u;
    style->stroke_width = 1;
    style->fill_opacity = 1;
    style->stroke_opacity = 1;
    style->list_style = LIST_DISC;
    for (int side = 0; side < 4; side++) {
        style->border_width[side] = 3;  // medium; computes to 0 while the style is none
        style->border_color[side] = STYLE_CURRENT_COLOR;
        style->inset[side].kind = LENGTH_AUTO;
        style->margin[side].kind = LENGTH_FIXED;
        style->padding[side].kind = LENGTH_FIXED;
    }
    style->width.kind = LENGTH_AUTO;
    style->height.kind = LENGTH_AUTO;
    style->min_width.kind = LENGTH_FIXED;
    style->min_height.kind = LENGTH_FIXED;
    style->max_width.kind = LENGTH_NONE;
    style->max_height.kind = LENGTH_NONE;
    style->flex_basis.kind = LENGTH_AUTO;
    style->background_repeat = BACKGROUND_REPEAT_X | BACKGROUND_REPEAT_Y;
    style->background_position[0].kind = LENGTH_FIXED;
    style->background_position[1].kind = LENGTH_FIXED;
    style->row_gap.kind = LENGTH_FIXED;
    style->column_gap.kind = LENGTH_FIXED;
}

// After the cascade: border widths are 0 where the style is none (CSS computed value
// rule), currentColor becomes the element's final color, and a unitless line height
// meets the final font size.
static void finish_borders(ComputedStyle *style)
{
    // Font size is final now: an inherited unitless line height applies to it.
    if (style->line_height_number >= 0)
        style->line_height = style->line_height_number * style->font_size;
    for (int side = 0; side < 4; side++) {
        if (style->border_style[side] == BORDER_NONE || style->border_style[side] == BORDER_HIDDEN)
            style->border_width[side] = 0;
        if (style->border_color[side] == STYLE_CURRENT_COLOR)
            style->border_color[side] = style->color;
    }
}

// ---- backgrounds -------------------------------------------------------------------------


// The page-arena copy of a URL (see StyleSet.urls), NULL when out of memory.
static const char *intern_url(struct StyleSet *set, const char *text, size_t length)
{
    for (uint32_t index = 0; index < set->url_count; index++) {
        if (set->url_lengths[index] == length && memcmp(set->urls[index], text, length) == 0)
            return set->urls[index];
    }
    if (set->url_count == set->url_capacity) {
        uint32_t capacity = set->url_capacity ? set->url_capacity * 2 : 8;
        const char **urls = arena_alloc(arena_of(set), (size_t)capacity * (sizeof *urls + sizeof(uint32_t)));
        if (!urls)
            return NULL;
        uint32_t *lengths = (uint32_t *)(urls + capacity);
        if (set->url_count) {
            memcpy(urls, set->urls, (size_t)set->url_count * sizeof *urls);
            memcpy(lengths, set->url_lengths, (size_t)set->url_count * sizeof *lengths);
        }
        set->urls = urls;
        set->url_lengths = lengths;
        set->url_capacity = capacity;
    }
    char *copy = arena_alloc(arena_of(set), length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, text, length);
    copy[length] = 0;
    set->urls[set->url_count] = copy;
    set->url_lengths[set->url_count] = (uint32_t)length;
    set->url_count++;
    return copy;
}

// ---- grid (#125) -------------------------------------------------------------------------

typedef struct GridParsed {
    const char *text;  // interned (intern_url): the key, with the font sizes
    float font_size;
    float root_font_size;
    uint8_t areas;     // a GridAreas, else a GridTracks
    const void *value;
} GridParsed;

#define GRID_STYLE_SEARCH_LIMIT 1024u  // past this many distinct GridStyles, new ones are not shared

static int grid_size(const char *text, size_t length, const UnitContext *units, GridSize *size)
{
    memset(size, 0, sizeof *size);
    if (keyword(text, length, "auto")) {
        size->kind = GRID_SIZE_AUTO;
        return 1;
    }
    if (keyword(text, length, "min-content")) {
        size->kind = GRID_SIZE_MIN_CONTENT;
        return 1;
    }
    if (keyword(text, length, "max-content")) {
        size->kind = GRID_SIZE_MAX_CONTENT;
        return 1;
    }
    if (length > 2 && lower(text[length - 2]) == 'f' && lower(text[length - 1]) == 'r') {
        size_t used;
        float factor = parse_number_prefix(text, length - 2, &used);
        if (used != length - 2 || factor < 0)
            return 0;
        size->kind = GRID_SIZE_FR;
        size->px = factor;
        return 1;
    }
    Length measured;
    if (!parse_length(text, length, units, &measured, 0, 0) || measured.kind != LENGTH_FIXED)
        return 0;
    size->kind = GRID_SIZE_FIXED;
    size->px = measured.px;
    size->percent = measured.percent;
    return 1;
}

// The text inside "name(...)" when token is that function, else NULL.
static const char *grid_function(const char *token, size_t length, const char *name, size_t *inner_length)
{
    size_t name_length = strlen(name);
    if (length < name_length + 2 || token[length - 1] != ')' || token[name_length] != '(' || !keyword(token, name_length, name))
        return NULL;
    *inner_length = length - name_length - 2;
    return token + name_length + 1;
}

// One track: a size, minmax(min, max) or fit-content(limit) (taken as auto: the content up to
// the space there is).
static int grid_track(const char *token, size_t length, const UnitContext *units, GridTrack *track)
{
    size_t inner_length;
    const char *inner = grid_function(token, length, "minmax", &inner_length);
    if (inner) {
        const char *parts[3];
        size_t part_lengths[3];
        if (split_tokens(inner, inner_length, parts, part_lengths, 3) != 2)
            return 0;
        if (!grid_size(parts[0], part_lengths[0], units, &track->minimum) || !grid_size(parts[1], part_lengths[1], units, &track->maximum))
            return 0;
        // A flexible minimum is invalid; auto stands in.
        if (track->minimum.kind == GRID_SIZE_FR)
            track->minimum.kind = GRID_SIZE_AUTO;
        return 1;
    }
    if (grid_function(token, length, "fit-content", &inner_length)) {
        track->minimum.kind = GRID_SIZE_AUTO;
        track->maximum.kind = GRID_SIZE_MAX_CONTENT;
        return 1;
    }
    if (!grid_size(token, length, units, &track->maximum))
        return 0;
    track->minimum = track->maximum;
    if (track->maximum.kind == GRID_SIZE_FR) {
        memset(&track->minimum, 0, sizeof track->minimum);
        track->minimum.kind = GRID_SIZE_AUTO;
    }
    return 1;
}

// A track list: sizes, minmax(), repeat(N, ...), repeat(auto-fill | auto-fit, ...); line
// names ([a b]) are skipped. 0 when invalid or over GRID_TRACK_LIMIT.
static int grid_track_list(const char *text, size_t length, const UnitContext *units, GridTracks *tracks)
{
    memset(tracks, 0, sizeof *tracks);
    const char *tokens[GRID_TRACK_LIMIT * 2];
    size_t token_lengths[GRID_TRACK_LIMIT * 2];
    int count = split_tokens(text, length, tokens, token_lengths, GRID_TRACK_LIMIT * 2);
    for (int index = 0; index < count; index++) {
        const char *token = tokens[index];
        size_t token_length = token_lengths[index];
        if (token_length > 0 && token[0] == '[') {
            // A name list can hold spaces: skip tokens to its closing bracket.
            while (index < count && tokens[index][token_lengths[index] - 1] != ']')
                index++;
            continue;
        }
        size_t inner_length;
        const char *inner = grid_function(token, token_length, "repeat", &inner_length);
        if (!inner) {
            if (tracks->count == GRID_TRACK_LIMIT || !grid_track(token, token_length, units, &tracks->tracks[tracks->count]))
                return 0;
            tracks->count++;
            continue;
        }
        size_t comma = 0;
        int depth = 0;
        while (comma < inner_length && !(inner[comma] == ',' && depth == 0)) {
            depth += inner[comma] == '(';
            depth -= inner[comma] == ')';
            comma++;
        }
        if (comma == inner_length)
            return 0;
        const char *what = inner;
        size_t what_length = comma;
        while (what_length && is_space(what[0])) {
            what++;
            what_length--;
        }
        while (what_length && is_space(what[what_length - 1]))
            what_length--;
        int automatic = keyword(what, what_length, "auto-fill") || keyword(what, what_length, "auto-fit");
        size_t used = 0;
        float repetitions = automatic ? 1 : parse_number_prefix(what, what_length, &used);
        if (!automatic && (used != what_length || repetitions < 1 || repetitions != (float)(int)repetitions))
            return 0;
        if (automatic && tracks->repeat_count)
            return 0;  // one automatic repeat per list
        GridTracks inner_tracks;
        if (!grid_track_list(inner + comma + 1, inner_length - comma - 1, units, &inner_tracks) || inner_tracks.count == 0 || inner_tracks.repeat_count)
            return 0;
        if (automatic) {
            tracks->repeat_start = (uint8_t)tracks->count;
            tracks->repeat_count = (uint8_t)inner_tracks.count;
        }
        for (int repetition = 0; repetition < (int)repetitions; repetition++) {
            if (tracks->count + inner_tracks.count > GRID_TRACK_LIMIT)
                return 0;
            memcpy(&tracks->tracks[tracks->count], inner_tracks.tracks, inner_tracks.count * sizeof inner_tracks.tracks[0]);
            tracks->count += inner_tracks.count;
        }
    }
    return 1;
}

// One row of grid-template-areas (the text inside the quotes) into cells: a name, or "" for a
// run of dots. Returns the cell count, -1 past the limit. Whitespace is optional between
// tokens ("menu.main.aside" is three cells; minifiers write it that way), so a name ends at a
// dot as well as at a space.
static int grid_area_row(const char *text, size_t length, const char **cells, size_t *cell_lengths)
{
    int count = 0;
    size_t position = 0;
    while (position < length) {
        while (position < length && is_space(text[position]))
            position++;
        if (position >= length)
            break;
        size_t start = position;
        int dots = text[position] == '.';
        while (position < length && !is_space(text[position]) && (text[position] == '.') == dots)
            position++;
        if (count == GRID_TRACK_LIMIT)
            return -1;
        cells[count] = text + start;
        cell_lengths[count] = dots ? 0 : position - start;
        count++;
    }
    return count;
}

// The strings of grid-template-areas (or of the grid-template shorthand, where a row size may
// follow each string: those go to rows when it is not NULL). 0 when invalid.
static int grid_area_map(StyleSet *set, const char *text, size_t length, const UnitContext *units, GridAreas *areas, GridTracks *rows)
{
    memset(areas, 0, sizeof *areas);
    if (rows)
        memset(rows, 0, sizeof *rows);
    size_t position = 0;
    while (position < length) {
        while (position < length && is_space(text[position]))
            position++;
        if (position >= length)
            break;
        char quote = text[position];
        if (quote != '"' && quote != '\'') {
            // A row size after a string (grid-template only).
            size_t start = position;
            int depth = 0;
            while (position < length && (depth > 0 || !is_space(text[position]))) {
                depth += text[position] == '(';
                depth -= text[position] == ')';
                position++;
            }
            if (!rows || rows->count == 0 || !grid_track(text + start, position - start, units, &rows->tracks[rows->count - 1]))
                return 0;
            continue;
        }
        size_t start = ++position;
        while (position < length && text[position] != quote)
            position++;
        if (position >= length || areas->rows == GRID_TRACK_LIMIT)
            return 0;
        const char *cells[GRID_TRACK_LIMIT];
        size_t cell_lengths[GRID_TRACK_LIMIT];
        int cell_count = grid_area_row(text + start, position - start, cells, cell_lengths);
        position++;
        if (cell_count <= 0 || (areas->rows > 0 && (uint32_t)cell_count != areas->columns))
            return 0;
        areas->columns = (uint32_t)cell_count;
        uint32_t row = areas->rows++;
        if (rows) {
            rows->tracks[rows->count].minimum.kind = GRID_SIZE_AUTO;
            rows->tracks[rows->count].maximum.kind = GRID_SIZE_AUTO;
            rows->count++;
        }
        for (int column = 0; column < cell_count; column++) {
            if (cell_lengths[column] == 0)
                continue;
            uint32_t index = 0;
            while (index < areas->count && !(strlen(areas->areas[index].name) == cell_lengths[column] &&
                                              memcmp(areas->areas[index].name, cells[column], cell_lengths[column]) == 0))
                index++;
            if (index == areas->count) {
                if (areas->count == GRID_TRACK_LIMIT)
                    return 0;
                const char *name = intern_url(set, cells[column], cell_lengths[column]);
                if (!name)
                    return 0;
                GridArea *area = &areas->areas[areas->count++];
                area->name = name;
                area->row_start = (uint8_t)row;
                area->row_end = (uint8_t)(row + 1);
                area->column_start = (uint8_t)column;
                area->column_end = (uint8_t)(column + 1);
                continue;
            }
            // Areas are rectangles: grow to cover this cell (a non-rectangle is not refused).
            GridArea *area = &areas->areas[index];
            if (row + 1 > area->row_end)
                area->row_end = (uint8_t)(row + 1);
            if ((uint32_t)column < area->column_start)
                area->column_start = (uint8_t)column;
            if ((uint32_t)column + 1 > area->column_end)
                area->column_end = (uint8_t)(column + 1);
        }
    }
    return areas->rows > 0;
}

// A parsed track list (areas 0) or area map (areas 1) for this text, from the page's cache.
// NULL for none or an invalid value.
static const void *grid_parsed(StyleSet *set, const char *text, size_t length, const UnitContext *units, int areas)
{
    if (keyword(text, length, "none") || length == 0)
        return NULL;
    const char *key = intern_url(set, text, length);
    if (!key)
        return NULL;
    for (uint32_t index = 0; index < set->grid_parsed_count; index++) {
        GridParsed *entry = &set->grid_parsed[index];
        if (entry->text == key && entry->areas == areas && entry->font_size == units->font_size && entry->root_font_size == units->root_font_size)
            return entry->value;
    }
    void *value = arena_alloc(arena_of(set), areas ? sizeof(GridAreas) : sizeof(GridTracks));
    if (!value)
        return NULL;
    int valid = areas ? grid_area_map(set, text, length, units, value, NULL) : grid_track_list(text, length, units, value);
    if (!valid) {
        arena_release(arena_of(set), value);
        value = NULL;
    }
    if (set->grid_parsed_count == set->grid_parsed_capacity) {
        uint32_t capacity = set->grid_parsed_capacity ? set->grid_parsed_capacity * 2 : 8;
        GridParsed *grown = arena_resize(arena_of(set), set->grid_parsed, capacity * sizeof *grown);
        if (!grown)
            return value;
        set->grid_parsed = grown;
        set->grid_parsed_capacity = capacity;
    }
    set->grid_parsed[set->grid_parsed_count++] = (GridParsed){key, units->font_size, units->root_font_size, (uint8_t)areas, value};
    return value;
}

// The shared copy of a GridStyle (see GridStyle). NULL when it has nothing set.
static const GridStyle *intern_grid(StyleSet *set, const GridStyle *grid)
{
    static const GridStyle empty;
    if (memcmp(grid, &empty, sizeof empty) == 0)
        return NULL;
    uint32_t searched = set->grid_style_count < GRID_STYLE_SEARCH_LIMIT ? set->grid_style_count : GRID_STYLE_SEARCH_LIMIT;
    for (uint32_t index = 0; index < searched; index++) {
        if (memcmp(set->grid_styles[index], grid, sizeof *grid) == 0)
            return set->grid_styles[index];
    }
    GridStyle *copy = arena_alloc(arena_of(set), sizeof *copy);
    if (!copy)
        return NULL;
    memcpy(copy, grid, sizeof *copy);
    if (set->grid_style_count < GRID_STYLE_SEARCH_LIMIT) {
        if (set->grid_style_count == set->grid_style_capacity) {
            uint32_t capacity = set->grid_style_capacity ? set->grid_style_capacity * 2 : 8;
            const GridStyle **grown = arena_resize(arena_of(set), set->grid_styles, capacity * sizeof *grown);
            if (!grown)
                return copy;
            set->grid_styles = grown;
            set->grid_style_capacity = capacity;
        }
        set->grid_styles[set->grid_style_count++] = copy;
    }
    return copy;
}

// One grid line: auto, an integer (negative from the end), "span N" / "N span". 0 when it is
// none of those (a named line: taken as auto).
static int grid_line(const char *text, size_t length, int16_t *line, uint8_t *span)
{
    *line = 0;
    *span = 0;
    const char *tokens[2];
    size_t token_lengths[2];
    int count = split_tokens(text, length, tokens, token_lengths, 2);
    if (count == 0 || (count == 1 && keyword(tokens[0], token_lengths[0], "auto")))
        return 1;
    int spanned = 0;
    const char *number = NULL;
    size_t number_length = 0;
    for (int index = 0; index < count; index++) {
        if (keyword(tokens[index], token_lengths[index], "span"))
            spanned = 1;
        else {
            number = tokens[index];
            number_length = token_lengths[index];
        }
    }
    size_t used = 0;
    float value = number ? parse_number_prefix(number, number_length, &used) : 1;
    if ((number && used != number_length) || value != (float)(int)value || value == 0 || value > 1000 || value < -1000)
        return 0;
    if (spanned) {
        if (value < 1)
            return 0;
        *span = (uint8_t)(value > 255 ? 255 : value);
        return 1;
    }
    *line = (int16_t)value;
    return 1;
}

// grid-template's "rows / columns", or its area form ("'a b' 40px 'c d' / 1fr 2fr").
static void grid_template_shorthand(StyleSet *set, const char *value, size_t length, const UnitContext *units, GridStyle *grid)
{
    grid->columns = NULL;
    grid->rows = NULL;
    grid->areas = NULL;
    if (keyword(value, length, "none"))
        return;
    size_t slash = 0;
    int depth = 0;
    char quote = 0;
    while (slash < length) {
        char character = value[slash];
        if (quote)
            quote = character == quote ? 0 : quote;
        else if (character == '"' || character == '\'')
            quote = character;
        else if (character == '(')
            depth++;
        else if (character == ')')
            depth--;
        else if (character == '/' && depth == 0)
            break;
        slash++;
    }
    const char *after = slash < length ? value + slash + 1 : "";
    size_t after_length = slash < length ? length - slash - 1 : 0;
    grid->columns = grid_parsed(set, after, after_length, units, 0);
    if (!memchr(value, '"', slash) && !memchr(value, '\'', slash)) {
        grid->rows = grid_parsed(set, value, slash, units, 0);
        return;
    }
    // The area form: the strings make the areas and the rows (a size after a string sizes its
    // row). Not cached: grid-template with strings is rare.
    GridAreas *areas = arena_alloc(arena_of(set), sizeof *areas);
    GridTracks *rows = arena_alloc(arena_of(set), sizeof *rows);
    if (!areas || !rows || !grid_area_map(set, value, slash, units, areas, rows)) {
        arena_release(arena_of(set), rows);
        arena_release(arena_of(set), areas);
        return;
    }
    grid->areas = areas;
    grid->rows = rows;
}

// A grid property's declaration into style->grid_style.
static void apply_grid(ApplyContext *context, CssProperty property, const char *value, size_t length)
{
    ComputedStyle *style = context->style;
    GridStyle grid;
    if (style->grid_style)
        grid = *style->grid_style;
    else
        memset(&grid, 0, sizeof grid);
    const UnitContext *units = &context->units;
    const char *parts[4] = {value, "", "", ""};
    size_t part_lengths[4] = {length, 0, 0, 0};
    int part_count = 1;
    if (property == CSS_GRID_AREA || property == CSS_GRID_ROW || property == CSS_GRID_COLUMN) {
        part_count = 0;
        size_t start = 0;
        for (size_t index = 0; index <= length && part_count < 4; index++) {
            if (index == length || value[index] == '/') {
                parts[part_count] = value + start;
                part_lengths[part_count] = index - start;
                part_count++;
                start = index + 1;
            }
        }
    }
    switch (property) {
    case CSS_GRID_TEMPLATE_COLUMNS:
        grid.columns = grid_parsed(context->set, value, length, units, 0);
        break;
    case CSS_GRID_TEMPLATE_ROWS:
        grid.rows = grid_parsed(context->set, value, length, units, 0);
        break;
    case CSS_GRID_TEMPLATE_AREAS:
        grid.areas = grid_parsed(context->set, value, length, units, 1);
        break;
    case CSS_GRID_TEMPLATE:
        grid_template_shorthand(context->set, value, length, units, &grid);
        break;
    case CSS_GRID_AREA: {
        const char *first = parts[0];
        size_t first_length = part_lengths[0];
        while (first_length && is_space(first[0])) {
            first++;
            first_length--;
        }
        while (first_length && is_space(first[first_length - 1]))
            first_length--;
        int16_t line;
        uint8_t span;
        memset(grid.lines, 0, sizeof grid.lines);
        memset(grid.spans, 0, sizeof grid.spans);
        grid.area_name = NULL;
        if (part_count == 1 && first_length > 0 && !grid_line(first, first_length, &line, &span)) {
            grid.area_name = intern_url(context->set, first, first_length);
            break;
        }
        for (int index = 0; index < part_count; index++)
            grid_line(parts[index], part_lengths[index], &grid.lines[index], &grid.spans[index]);
        break;
    }
    case CSS_GRID_ROW:
    case CSS_GRID_COLUMN: {
        int start_side = property == CSS_GRID_ROW ? GRID_ROW_START : GRID_COLUMN_START;
        grid_line(parts[0], part_lengths[0], &grid.lines[start_side], &grid.spans[start_side]);
        grid.lines[start_side + 2] = 0;
        grid.spans[start_side + 2] = 0;
        if (part_count > 1)
            grid_line(parts[1], part_lengths[1], &grid.lines[start_side + 2], &grid.spans[start_side + 2]);
        grid.area_name = NULL;
        break;
    }
    case CSS_GRID_ROW_START:
    case CSS_GRID_COLUMN_START:
    case CSS_GRID_ROW_END:
    case CSS_GRID_COLUMN_END: {
        int side = property == CSS_GRID_ROW_START ? GRID_ROW_START : property == CSS_GRID_COLUMN_START ? GRID_COLUMN_START
                 : property == CSS_GRID_ROW_END ? GRID_ROW_END : GRID_COLUMN_END;
        grid_line(value, length, &grid.lines[side], &grid.spans[side]);
        grid.area_name = NULL;
        break;
    }
    default:
        return;
    }
    style->grid_style = intern_grid(context->set, &grid);
}

// A url(...) token: the URL inside, spaces and quotes trimmed. 0 for anything else.
static int url_value(const char *text, size_t length, const char **url, size_t *url_length)
{
    if (length < 5 || lower(text[0]) != 'u' || lower(text[1]) != 'r' || lower(text[2]) != 'l' || text[3] != '(' || text[length - 1] != ')')
        return 0;
    const char *start = text + 4;
    const char *end = text + length - 1;
    while (start < end && is_space(*start))
        start++;
    while (end > start && is_space(end[-1]))
        end--;
    if (end - start >= 2 && (*start == '"' || *start == '\'') && end[-1] == *start) {
        start++;
        end--;
    }
    *url = start;
    *url_length = (size_t)(end - start);
    return 1;
}

// One repeat keyword: X and Y bits, or -1.
static int repeat_value(const char *text, size_t length)
{
    if (keyword(text, length, "repeat") || keyword(text, length, "space") || keyword(text, length, "round"))
        return BACKGROUND_REPEAT_X | BACKGROUND_REPEAT_Y;
    if (keyword(text, length, "repeat-x"))
        return BACKGROUND_REPEAT_X;
    if (keyword(text, length, "repeat-y"))
        return BACKGROUND_REPEAT_Y;
    if (keyword(text, length, "no-repeat"))
        return 0;
    return -1;
}

// A position keyword: its percent and axis (0 x, 1 y, 2 either), or 0 when it is none.
static int position_keyword(const char *text, size_t length, float *percent, int *axis)
{
    static const struct {
        const char *name;
        float percent;
        int axis;
    } keywords[] = {{"left", 0, 0}, {"right", 100, 0}, {"top", 0, 1}, {"bottom", 100, 1}, {"center", 50, 2}};
    for (size_t index = 0; index < sizeof keywords / sizeof keywords[0]; index++) {
        if (keyword(text, length, keywords[index].name)) {
            *percent = keywords[index].percent;
            *axis = keywords[index].axis;
            return 1;
        }
    }
    return 0;
}

// background-position from 1-4 tokens (CSS Backgrounds 3): one or two values in x, y order
// (keywords may come y first), or keywords each followed by an offset from that edge.
static int position_value(const char *const *starts, const size_t *lengths, int count, const UnitContext *units, Length position[2])
{
    Length result[2];
    int set[2] = {0, 0};
    for (int axis = 0; axis < 2; axis++) {
        result[axis].kind = LENGTH_FIXED;
        result[axis].px = 0;
        result[axis].percent = 50;
    }
    if (count < 1 || count > 4)
        return 0;
    int pending_axis = -1;  // the axis of the last edge keyword, for an offset after it
    float pending_percent = 0;
    int centers = 0;
    int next_plain = 0;     // where a bare length goes: x first, then y
    for (int index = 0; index < count; index++) {
        float percent;
        int axis;
        Length offset;
        if (position_keyword(starts[index], lengths[index], &percent, &axis)) {
            if (axis == 2) {
                centers++;
                pending_axis = -1;
                continue;
            }
            if (set[axis])
                return 0;
            set[axis] = 1;
            result[axis].px = 0;
            result[axis].percent = percent;
            pending_axis = axis;
            pending_percent = percent;
            next_plain = axis == 0 ? 1 : 0;
            continue;
        }
        if (!parse_length(starts[index], lengths[index], units, &offset, 0, 0))
            return 0;
        if (count > 2 && pending_axis >= 0) {
            // "right 10px": 10px in from the right edge.
            result[pending_axis].px = pending_percent == 100 ? -offset.px : offset.px;
            result[pending_axis].percent = pending_percent == 100 ? 100 - offset.percent : offset.percent;
            pending_axis = -1;
            continue;
        }
        int axis_for = set[0] && !set[1] ? 1 : next_plain;
        if (set[axis_for])
            return 0;
        set[axis_for] = 1;
        result[axis_for] = offset;
        next_plain = 1;
        pending_axis = -1;
    }
    (void)centers;
    position[0] = result[0];
    position[1] = result[1];
    return 1;
}

static int is_position_token(const char *text, size_t length, const UnitContext *units)
{
    float percent;
    int axis;
    Length unused;
    return position_keyword(text, length, &percent, &axis) || parse_length(text, length, units, &unused, 0, 0);
}

// The SVG paint properties, all inherited: inherit_from and the CSS-wide keywords.
static void copy_svg_paint(ComputedStyle *style, const ComputedStyle *source)
{
    style->fill_kind = source->fill_kind;
    style->stroke_kind = source->stroke_kind;
    style->stroke_linecap = source->stroke_linecap;
    style->stroke_linejoin = source->stroke_linejoin;
    style->fill_evenodd = source->fill_evenodd;
    style->fill_color = source->fill_color;
    style->stroke_color = source->stroke_color;
    style->fill_url = source->fill_url;
    style->stroke_url = source->stroke_url;
    style->stroke_width = source->stroke_width;
    style->fill_opacity = source->fill_opacity;
    style->stroke_opacity = source->stroke_opacity;
}

// Inherited properties come from the parent; the rest start at their initial values.
static void inherit_from(ComputedStyle *style, const ComputedStyle *parent)
{
    initial_style(style);
    style->visible = parent->visible;
    style->pointer_events_none = parent->pointer_events_none;
    style->text_align = parent->text_align;
    style->white_space = parent->white_space;
    style->text_transform = parent->text_transform;
    style->italic = parent->italic;
    style->family = parent->family;
    style->list_style = parent->list_style;
    style->font_weight = parent->font_weight;
    style->color = parent->color;
    style->font_size = parent->font_size;
    style->line_height = parent->line_height;
    style->line_height_number = parent->line_height_number;
    style->letter_spacing = parent->letter_spacing;
    style->border_spacing = parent->border_spacing;
    style->caption_side = parent->caption_side;
    style->border_collapse = parent->border_collapse;
    style->empty_cells_hide = parent->empty_cells_hide;
    // text-decoration is not inherited in CSS, but it propagates to the text inside the
    // box, which is what layout needs: carried down here.
    style->decoration = parent->decoration;
    style->word_break = parent->word_break;
    style->line_break = parent->line_break;
    copy_svg_paint(style, parent);
}

// Applies one declaration's (substituted) value.
static void apply(ApplyContext *context, CssProperty property, const char *value, size_t length)
{
    ComputedStyle *style = context->style;
    const ComputedStyle *parent = context->parent;
    UnitContext *units = &context->units;
    // Any page background or border on a control drops its native look, as in browsers
    // (layout.c draws icon buttons natively only without one).
    if (context->author && (property == CSS_BACKGROUND || property == CSS_BACKGROUND_COLOR || property == CSS_BACKGROUND_IMAGE ||
                            (property >= CSS_BORDER && property <= CSS_BORDER_LEFT_COLOR) || property == CSS_APPEARANCE ||
                            property == CSS_WEBKIT_APPEARANCE))
        style->author_box = 1;
    // CSS-wide keywords.
    if (keyword(value, length, "inherit") || keyword(value, length, "unset") || keyword(value, length, "revert") ||
        keyword(value, length, "revert-layer") || keyword(value, length, "initial")) {
        // unset/revert (there are no user sheets or layers here, so revert is unset): the
        // parent's value for inherited properties, the initial value for the rest.
        ComputedStyle initial;
        initial_style(&initial);
        int inherited_property = property == CSS_COLOR || property == CSS_FONT || property == CSS_FONT_SIZE || property == CSS_FONT_WEIGHT ||
                                 property == CSS_FONT_STYLE || property == CSS_FONT_FAMILY || property == CSS_LINE_HEIGHT ||
                                 property == CSS_TEXT_ALIGN || property == CSS_TEXT_TRANSFORM || property == CSS_WHITE_SPACE ||
                                 property == CSS_LETTER_SPACING || property == CSS_VISIBILITY || property == CSS_LIST_STYLE ||
                                 property == CSS_LIST_STYLE_TYPE || property == CSS_BORDER_SPACING || property == CSS_WORD_BREAK ||
                                 property == CSS_LINE_BREAK || property == CSS_CAPTION_SIDE || property == CSS_BORDER_COLLAPSE ||
                                 property == CSS_EMPTY_CELLS || property == CSS_POINTER_EVENTS || (property >= CSS_FILL && property <= CSS_STROKE_OPACITY);
        int inherit = keyword(value, length, "inherit") || (inherited_property && !keyword(value, length, "initial"));
        const ComputedStyle *source = inherit ? parent : &initial;
        switch (property) {
        case CSS_GRID_TEMPLATE_COLUMNS:
        case CSS_GRID_TEMPLATE_ROWS:
        case CSS_GRID_TEMPLATE_AREAS:
        case CSS_GRID_TEMPLATE:
        case CSS_GRID_AREA:
        case CSS_GRID_ROW:
        case CSS_GRID_COLUMN:
        case CSS_GRID_ROW_START:
        case CSS_GRID_COLUMN_START:
        case CSS_GRID_ROW_END:
        case CSS_GRID_COLUMN_END: {
            static const GridStyle none;
            GridStyle grid = style->grid_style ? *style->grid_style : none;
            const GridStyle *from = source->grid_style ? source->grid_style : &none;
            if (property == CSS_GRID_TEMPLATE_COLUMNS || property == CSS_GRID_TEMPLATE)
                grid.columns = from->columns;
            if (property == CSS_GRID_TEMPLATE_ROWS || property == CSS_GRID_TEMPLATE)
                grid.rows = from->rows;
            if (property == CSS_GRID_TEMPLATE_AREAS || property == CSS_GRID_TEMPLATE)
                grid.areas = from->areas;
            for (int side = 0; side < 4; side++) {
                int row_side = side == GRID_ROW_START || side == GRID_ROW_END;
                int start_side = side == GRID_ROW_START || side == GRID_COLUMN_START;
                int takes = property == CSS_GRID_AREA || (property == CSS_GRID_ROW && row_side) || (property == CSS_GRID_COLUMN && !row_side) ||
                            (property == CSS_GRID_ROW_START && row_side && start_side) || (property == CSS_GRID_ROW_END && row_side && !start_side) ||
                            (property == CSS_GRID_COLUMN_START && !row_side && start_side) ||
                            (property == CSS_GRID_COLUMN_END && !row_side && !start_side);
                if (takes) {
                    grid.lines[side] = from->lines[side];
                    grid.spans[side] = from->spans[side];
                }
            }
            if (property == CSS_GRID_AREA)
                grid.area_name = from->area_name;
            style->grid_style = intern_grid(context->set, &grid);
            return;
        }
        case CSS_COLOR:
            style->color = source->color;
            return;
        case CSS_FONT_SIZE:
            style->font_size = source->font_size;
            units->font_size = style->font_size;
            return;
        case CSS_LINE_HEIGHT:
            style->line_height = source->line_height;
            style->line_height_number = source->line_height_number;
            return;
        case CSS_CAPTION_SIDE:
            style->caption_side = source->caption_side;
            return;
        case CSS_TABLE_LAYOUT:
            style->table_layout_fixed = source->table_layout_fixed;
            return;
        case CSS_BORDER_COLLAPSE:
            style->border_collapse = source->border_collapse;
            return;
        case CSS_EMPTY_CELLS:
            style->empty_cells_hide = source->empty_cells_hide;
            return;
        case CSS_ANIMATION:
        case CSS_ANIMATION_NAME:
            style->animated = source->animated;
            return;
        case CSS_ASPECT_RATIO:
            style->aspect_ratio = source->aspect_ratio;
            return;
        case CSS_DISPLAY:
            style->display = source->display;
            return;
        case CSS_BACKGROUND:
            style->background_color = source->background_color;
            style->background_image = source->background_image;
            style->background_image_length = source->background_image_length;
            style->background_repeat = source->background_repeat;
            style->background_fixed = source->background_fixed;
            style->background_position[0] = source->background_position[0];
            style->background_position[1] = source->background_position[1];
            return;
        case CSS_BACKGROUND_COLOR:
            style->background_color = source->background_color;
            return;
        case CSS_BACKGROUND_IMAGE:
            style->background_image = source->background_image;
            style->background_image_length = source->background_image_length;
            return;
        case CSS_BACKGROUND_REPEAT:
            style->background_repeat = source->background_repeat;
            return;
        case CSS_BACKGROUND_ATTACHMENT:
            style->background_fixed = source->background_fixed;
            return;
        case CSS_BACKGROUND_POSITION:
            style->background_position[0] = source->background_position[0];
            style->background_position[1] = source->background_position[1];
            return;
        case CSS_BOX_SIZING:
            style->border_box = source->border_box;
            return;
        default:
            break;
        }
        // The rest: the fields each property owns, from the parent (inherit) or the initial
        // style (the others). Shorthands copy all their longhands.
        if (property == CSS_FONT || property == CSS_FONT_STYLE)
            style->italic = source->italic;
        if (property == CSS_FONT || property == CSS_FONT_WEIGHT)
            style->font_weight = source->font_weight;
        if (property == CSS_FONT || property == CSS_FONT_FAMILY)
            style->family = source->family;
        if (property == CSS_FONT) {
            style->font_size = source->font_size;
            units->font_size = style->font_size;
            style->line_height = source->line_height;
            style->line_height_number = source->line_height_number;
        }
        int first_side = 0;
        int side_count = 4;
        if (property >= CSS_MARGIN_TOP && property <= CSS_MARGIN_LEFT) {
            first_side = property - CSS_MARGIN_TOP;
            side_count = 1;
        } else if (property >= CSS_PADDING_TOP && property <= CSS_PADDING_LEFT) {
            first_side = property - CSS_PADDING_TOP;
            side_count = 1;
        } else if (property >= CSS_BORDER_TOP && property <= CSS_BORDER_LEFT) {
            first_side = property - CSS_BORDER_TOP;
            side_count = 1;
        } else if (property >= CSS_BORDER_TOP_WIDTH && property <= CSS_BORDER_LEFT_WIDTH) {
            first_side = property - CSS_BORDER_TOP_WIDTH;
            side_count = 1;
        } else if (property >= CSS_BORDER_TOP_STYLE && property <= CSS_BORDER_LEFT_STYLE) {
            first_side = property - CSS_BORDER_TOP_STYLE;
            side_count = 1;
        } else if (property >= CSS_BORDER_TOP_COLOR && property <= CSS_BORDER_LEFT_COLOR) {
            first_side = property - CSS_BORDER_TOP_COLOR;
            side_count = 1;
        } else if (property >= CSS_TOP && property <= CSS_LEFT) {
            first_side = property - CSS_TOP;
            side_count = 1;
        }
        for (int side = first_side; side < first_side + side_count; side++) {
            if (property == CSS_MARGIN || (property >= CSS_MARGIN_TOP && property <= CSS_MARGIN_LEFT))
                style->margin[side] = source->margin[side];
            if (property == CSS_PADDING || (property >= CSS_PADDING_TOP && property <= CSS_PADDING_LEFT))
                style->padding[side] = source->padding[side];
            if (property == CSS_INSET || (property >= CSS_TOP && property <= CSS_LEFT))
                style->inset[side] = source->inset[side];
            int border_all = property == CSS_BORDER || (property >= CSS_BORDER_TOP && property <= CSS_BORDER_LEFT);
            if (border_all || property == CSS_BORDER_WIDTH || (property >= CSS_BORDER_TOP_WIDTH && property <= CSS_BORDER_LEFT_WIDTH))
                style->border_width[side] = source->border_width[side];
            if (border_all || property == CSS_BORDER_STYLE || (property >= CSS_BORDER_TOP_STYLE && property <= CSS_BORDER_LEFT_STYLE))
                style->border_style[side] = source->border_style[side];
            if (border_all || property == CSS_BORDER_COLOR || (property >= CSS_BORDER_TOP_COLOR && property <= CSS_BORDER_LEFT_COLOR))
                style->border_color[side] = source->border_color[side];
        }
        switch (property) {
        case CSS_WIDTH:
            style->width = source->width;
            break;
        case CSS_HEIGHT:
            style->height = source->height;
            break;
        case CSS_MIN_WIDTH:
            style->min_width = source->min_width;
            break;
        case CSS_MAX_WIDTH:
            style->max_width = source->max_width;
            break;
        case CSS_MIN_HEIGHT:
            style->min_height = source->min_height;
            break;
        case CSS_MAX_HEIGHT:
            style->max_height = source->max_height;
            break;
        case CSS_POSITION:
            style->position = source->position;
            break;
        case CSS_FLOAT:
            style->float_side = source->float_side;
            break;
        case CSS_CLEAR:
            style->clear_side = source->clear_side;
            break;
        case CSS_WORD_BREAK:
            style->word_break = source->word_break;
            break;
        case CSS_COUNTER_RESET:
            style->counter_reset = source->counter_reset;
            break;
        case CSS_COUNTER_INCREMENT:
            style->counter_increment = source->counter_increment;
            break;
        case CSS_COUNTER_SET:
            style->counter_set = source->counter_set;
            break;
        case CSS_FILL:
        case CSS_STROKE:
        case CSS_STROKE_WIDTH:
        case CSS_STROKE_LINECAP:
        case CSS_STROKE_LINEJOIN:
        case CSS_FILL_RULE:
        case CSS_FILL_OPACITY:
        case CSS_STROKE_OPACITY:
            // One property at a time would be exact; all of them is what inherit means for
            // the common case (an icon's <g fill="inherit">) and initial is rare here.
            copy_svg_paint(style, source);
            break;
        case CSS_CLIP:
            style->clip_rect = source->clip_rect;
            style->clip_rect_auto = source->clip_rect_auto;
            memcpy(style->clip_rect_edges, source->clip_rect_edges, sizeof style->clip_rect_edges);
            break;
        case CSS_CLIP_PATH:
            style->clip_path_inset = source->clip_path_inset;
            memcpy(style->clip_path, source->clip_path, sizeof style->clip_path);
            break;
        case CSS_APPEARANCE:
        case CSS_WEBKIT_APPEARANCE:
            style->appearance_none = source->appearance_none;
            break;
        case CSS_LINE_BREAK:
            style->line_break = source->line_break;
            break;
        case CSS_VERTICAL_ALIGN:
            style->vertical_align = source->vertical_align;
            break;
        case CSS_ALIGN_SELF:
            style->align_self = source->align_self;
            break;
        case CSS_ALIGN_ITEMS:
            style->align_items = source->align_items;
            break;
        case CSS_JUSTIFY_CONTENT:
            style->justify_content = source->justify_content;
            break;
        case CSS_OVERFLOW:
            style->overflow_x = source->overflow_x;
            style->overflow_y = source->overflow_y;
            break;
        // #57: these had no case, so unset/initial/inherit left the earlier value
        // (Kagi's mobile `flex-wrap: unset` kept the desktop sheet's wrap).
        case CSS_OVERFLOW_X:
            style->overflow_x = source->overflow_x;
            break;
        case CSS_TEXT_OVERFLOW:
            style->text_overflow_ellipsis = source->text_overflow_ellipsis;
            break;
        case CSS_OVERFLOW_Y:
            style->overflow_y = source->overflow_y;
            break;
        case CSS_FLEX_WRAP:
            style->flex_wrap = source->flex_wrap;
            break;
        case CSS_FLEX_DIRECTION:
            style->flex_direction = source->flex_direction;
            break;
        case CSS_FLEX_FLOW:
            style->flex_wrap = source->flex_wrap;
            style->flex_direction = source->flex_direction;
            break;
        case CSS_FLEX:
            style->flex_grow = source->flex_grow;
            style->flex_shrink = source->flex_shrink;
            style->flex_basis = source->flex_basis;
            break;
        case CSS_FLEX_GROW:
            style->flex_grow = source->flex_grow;
            break;
        case CSS_FLEX_SHRINK:
            style->flex_shrink = source->flex_shrink;
            break;
        case CSS_FLEX_BASIS:
            style->flex_basis = source->flex_basis;
            break;
        case CSS_ORDER:
            style->order = source->order;
            break;
        case CSS_GAP:
            style->row_gap = source->row_gap;
            style->column_gap = source->column_gap;
            break;
        case CSS_ROW_GAP:
            style->row_gap = source->row_gap;
            break;
        case CSS_COLUMN_GAP:
            style->column_gap = source->column_gap;
            break;
        case CSS_BORDER_RADIUS:
            style->border_radius = source->border_radius;
            break;
        case CSS_TRANSFORM:
            style->translate_x = source->translate_x;
            style->translate_y = source->translate_y;
            style->transformed = source->transformed;
            break;
        case CSS_Z_INDEX:
            style->z_index = source->z_index;
            style->z_index_auto = source->z_index_auto;
            break;
        case CSS_TEXT_ALIGN:
            style->text_align = source->text_align;
            break;
        case CSS_WHITE_SPACE:
            style->white_space = source->white_space;
            break;
        case CSS_LETTER_SPACING:
            style->letter_spacing = source->letter_spacing;
            break;
        case CSS_TEXT_TRANSFORM:
            style->text_transform = source->text_transform;
            break;
        case CSS_VISIBILITY:
            style->visible = source->visible;
            break;
        case CSS_POINTER_EVENTS:
            style->pointer_events_none = source->pointer_events_none;
            break;
        case CSS_LIST_STYLE:
        case CSS_LIST_STYLE_TYPE:
            style->list_style = source->list_style;
            break;
        case CSS_OPACITY:
            style->opacity = source->opacity;
            break;
        default:
            break;
        }
        return;
    }
    Length lengths[4];
    const char *starts[8];
    size_t token_lengths[8];
    switch (property) {
    case CSS_GRID_TEMPLATE_COLUMNS:
    case CSS_GRID_TEMPLATE_ROWS:
    case CSS_GRID_TEMPLATE_AREAS:
    case CSS_GRID_TEMPLATE:
    case CSS_GRID_AREA:
    case CSS_GRID_ROW:
    case CSS_GRID_COLUMN:
    case CSS_GRID_ROW_START:
    case CSS_GRID_COLUMN_START:
    case CSS_GRID_ROW_END:
    case CSS_GRID_COLUMN_END:
        apply_grid(context, property, value, length);
        return;
    case CSS_DISPLAY: {
        // "block flex" two-value syntax: the inner value decides here.
        int count = split_tokens(value, length, starts, token_lengths, 2);
        const char *word = starts[count - 1];
        size_t word_length = token_lengths[count - 1];
        int outer_inline = count == 2 && keyword(starts[0], token_lengths[0], "inline");
        // flow-root and grid (laid out as blocks) start formatting contexts of their own.
        style->display_root = keyword(word, word_length, "flow-root") || keyword(word, word_length, "grid");
        style->grid = keyword(word, word_length, "grid") || keyword(word, word_length, "inline-grid");
        if (keyword(word, word_length, "none"))
            style->display = STYLE_DISPLAY_NONE;
        else if (keyword(word, word_length, "block") || keyword(word, word_length, "flow-root") || keyword(word, word_length, "grid") ||
                 keyword(word, word_length, "flow"))
            style->display = outer_inline ? STYLE_DISPLAY_INLINE_BLOCK : STYLE_DISPLAY_BLOCK;  // grid: a block whose children layout_grid places
        else if (keyword(word, word_length, "table"))
            style->display = outer_inline ? STYLE_DISPLAY_INLINE_TABLE : STYLE_DISPLAY_TABLE;
        else if (keyword(word, word_length, "inline"))
            style->display = STYLE_DISPLAY_INLINE;
        else if (keyword(word, word_length, "inline-table"))
            style->display = STYLE_DISPLAY_INLINE_TABLE;
        else if (keyword(word, word_length, "inline-block") || keyword(word, word_length, "inline-grid"))
            style->display = STYLE_DISPLAY_INLINE_BLOCK;
        else if (keyword(word, word_length, "list-item"))
            style->display = STYLE_DISPLAY_LIST_ITEM;
        else if (keyword(word, word_length, "flex"))
            style->display = outer_inline ? STYLE_DISPLAY_INLINE_FLEX : STYLE_DISPLAY_FLEX;
        else if (keyword(word, word_length, "inline-flex"))
            style->display = STYLE_DISPLAY_INLINE_FLEX;
        else if (keyword(word, word_length, "table-row"))
            style->display = STYLE_DISPLAY_TABLE_ROW;
        else if (keyword(word, word_length, "table-cell"))
            style->display = STYLE_DISPLAY_TABLE_CELL;
        else if (keyword(word, word_length, "contents"))
            style->display = STYLE_DISPLAY_INLINE;  // approximation: children flow in place
        else if (keyword(word, word_length, "table-row-group"))
            style->display = STYLE_DISPLAY_TABLE_ROW_GROUP;
        else if (keyword(word, word_length, "table-header-group"))
            style->display = STYLE_DISPLAY_TABLE_HEADER_GROUP;
        else if (keyword(word, word_length, "table-footer-group"))
            style->display = STYLE_DISPLAY_TABLE_FOOTER_GROUP;
        else if (keyword(word, word_length, "table-caption"))
            style->display = STYLE_DISPLAY_TABLE_CAPTION;
        else if (keyword(word, word_length, "table-column"))
            style->display = STYLE_DISPLAY_TABLE_COLUMN;
        else if (keyword(word, word_length, "table-column-group"))
            style->display = STYLE_DISPLAY_TABLE_COLUMN_GROUP;
        return;
    }
    case CSS_VISIBILITY:
        style->visible = keyword(value, length, "visible") ? 1 : keyword(value, length, "hidden") || keyword(value, length, "collapse") ? 0 : style->visible;
        return;
    case CSS_POINTER_EVENTS: {
        // CSS UI 4 has auto and none; the SVG values (visiblePainted, fill, all...) choose which
        // parts of a graphic take events, and for an HTML box they all behave as auto.
        static const char *const svg_values[] = {"auto", "visiblepainted", "visiblefill", "visiblestroke", "visible", "painted", "fill", "stroke",
                                                 "all", "bounding-box"};
        if (keyword(value, length, "none")) {
            style->pointer_events_none = 1;
            return;
        }
        for (size_t index = 0; index < sizeof svg_values / sizeof svg_values[0]; index++) {
            if (keyword(value, length, svg_values[index])) {
                style->pointer_events_none = 0;
                return;
            }
        }
        return;
    }
    case CSS_COLOR: {
        uint32_t color;
        if (keyword(value, length, "currentcolor"))
            style->color = parent->color;
        else if (style_parse_color(value, length, &color))
            style->color = color;
        return;
    }
    case CSS_BACKGROUND_COLOR: {
        uint32_t color;
        int count = split_tokens(value, length, starts, token_lengths, 8);
        for (int index = 0; index < count; index++) {
            if (keyword(starts[index], token_lengths[index], "currentcolor"))
                style->background_color = style->color;
            else if (style_parse_color(starts[index], token_lengths[index], &color))
                style->background_color = color;
        }
        return;
    }
    case CSS_BACKGROUND: {
        // The shorthand sets every longhand, so what it does not name goes back to initial.
        // Only url() images are drawn; a gradient leaves the box its color (never a color
        // stop picked out of it: split_tokens keeps a function as one token). With several
        // layers, the first url() (the top layer) is the one shown.
        int count = split_tokens(value, length, starts, token_lengths, 8);
        uint32_t color = 0;
        const char *image = NULL;
        size_t image_length = 0;
        int repeat = BACKGROUND_REPEAT_X | BACKGROUND_REPEAT_Y;
        int repeat_count = 0;
        int fixed = 0;
        const char *position_starts[4];
        size_t position_lengths[4];
        int position_count = 0;
        int invalid = 0;
        for (int index = 0; index < count; index++) {
            const char *word = starts[index];
            size_t word_length = token_lengths[index];
            uint32_t found_color;
            const char *url;
            size_t url_length;
            int found_repeat = repeat_value(word, word_length);
            if (word_length >= 1 && word[0] == '/') {
                // "/ size": background-size is not drawn; skip it and what follows of it.
                while (index + 1 < count && is_position_token(starts[index + 1], token_lengths[index + 1], units))
                    index++;
            } else if (keyword(word, word_length, "currentcolor")) {
                color = style->color;
            } else if (style_parse_color(word, word_length, &found_color)) {
                color = found_color;
            } else if (url_value(word, word_length, &url, &url_length)) {
                if (!image) {
                    image = url;
                    image_length = url_length;
                }
            } else if (found_repeat >= 0) {
                // "repeat no-repeat": x then y.
                repeat = repeat_count == 0 ? found_repeat
                                           : (int)((repeat & BACKGROUND_REPEAT_X) | (found_repeat & BACKGROUND_REPEAT_X ? BACKGROUND_REPEAT_Y : 0));
                repeat_count++;
            } else if (keyword(word, word_length, "fixed")) {
                fixed = 1;
            } else if (keyword(word, word_length, "scroll") || keyword(word, word_length, "local") || keyword(word, word_length, "none") ||
                       keyword(word, word_length, "border-box") || keyword(word, word_length, "padding-box") ||
                       keyword(word, word_length, "content-box") || keyword(word, word_length, "text")) {
            } else if (is_position_token(word, word_length, units) && position_count < 4) {
                position_starts[position_count] = word;
                position_lengths[position_count] = word_length;
                position_count++;
            } else if (word_length > 0 && word[word_length - 1] == ')') {
                // gradients and other image functions: not drawn
            } else {
                invalid = 1;
            }
        }
        Length position[2] = {{0, 0, LENGTH_FIXED}, {0, 0, LENGTH_FIXED}};
        if (position_count > 0 && !position_value(position_starts, position_lengths, position_count, units, position))
            invalid = 1;
        if (invalid)
            return;  // an invalid shorthand changes nothing
        style->background_color = color;
        style->background_image = image ? intern_url(context->set, image, image_length) : NULL;
        style->background_image_length = style->background_image ? (uint32_t)image_length : 0;
        style->background_repeat = (uint8_t)repeat;
        style->background_fixed = (uint8_t)fixed;
        style->background_position[0] = position[0];
        style->background_position[1] = position[1];
        return;
    }
    case CSS_BACKGROUND_IMAGE: {
        int count = split_tokens(value, length, starts, token_lengths, 8);
        const char *url;
        size_t url_length;
        if (count >= 1 && url_value(starts[0], token_lengths[0], &url, &url_length)) {
            style->background_image = intern_url(context->set, url, url_length);
            style->background_image_length = style->background_image ? (uint32_t)url_length : 0;
        } else if (count >= 1) {
            style->background_image = NULL;  // none, or a gradient (not drawn)
            style->background_image_length = 0;
        }
        return;
    }
    case CSS_BACKGROUND_REPEAT: {
        int count = split_tokens(value, length, starts, token_lengths, 2);
        int first = count >= 1 ? repeat_value(starts[0], token_lengths[0]) : -1;
        if (first < 0)
            return;
        if (count == 2) {
            int second = repeat_value(starts[1], token_lengths[1]);
            if (second < 0 || first == BACKGROUND_REPEAT_X || first == BACKGROUND_REPEAT_Y || second == BACKGROUND_REPEAT_X ||
                second == BACKGROUND_REPEAT_Y)
                return;
            first = (first ? BACKGROUND_REPEAT_X : 0) | (second ? BACKGROUND_REPEAT_Y : 0);
        }
        style->background_repeat = (uint8_t)first;
        return;
    }
    case CSS_BACKGROUND_ATTACHMENT:
        if (keyword(value, length, "fixed"))
            style->background_fixed = 1;
        else if (keyword(value, length, "scroll") || keyword(value, length, "local"))
            style->background_fixed = 0;
        return;
    case CSS_BACKGROUND_POSITION: {
        int count = split_tokens(value, length, starts, token_lengths, 5);
        Length position[2];
        if (count <= 4 && position_value(starts, token_lengths, count, units, position)) {
            style->background_position[0] = position[0];
            style->background_position[1] = position[1];
        }
        return;
    }
    case CSS_FONT_SIZE: {
        float size;
        if (font_size_value(context, value, length, &size)) {
            style->font_size = size;
            units->font_size = size;
        }
        return;
    }
    case CSS_FONT_WEIGHT: {
        uint16_t weight;
        if (font_weight_value(parent, value, length, &weight))
            style->font_weight = weight;
        return;
    }
    case CSS_FONT_STYLE:
        style->italic = keyword(value, length, "italic") || (length >= 7 && keyword(value, 7, "oblique"));
        return;
    case CSS_FONT_FAMILY: {
        int family = family_value(value, length);
        if (family >= 0)
            style->family = (uint8_t)family;
        return;
    }
    case CSS_FONT: {
        // [style] [weight] size[/line-height] family: the size token is the one that parses
        // as a font size and comes before the family.
        int count = split_tokens(value, length, starts, token_lengths, 8);
        // A shorthand sets every longhand: what the value leaves out goes back to initial.
        uint8_t saved_italic = style->italic;
        uint16_t saved_weight = style->font_weight;
        style->italic = 0;
        style->font_weight = 400;
        for (int index = 0; index < count; index++) {
            const char *word = starts[index];
            size_t word_length = token_lengths[index];
            uint16_t weight;
            if (keyword(word, word_length, "italic") || keyword(word, word_length, "oblique")) {
                style->italic = 1;
                continue;
            }
            if (font_weight_value(parent, word, word_length, &weight) && !keyword(word, word_length, "normal")) {
                style->font_weight = weight;
                continue;
            }
            size_t slash = 0;
            while (slash < word_length && word[slash] != '/')
                slash++;
            float size;
            if (font_size_value(context, word, slash, &size)) {
                style->font_size = size;
                units->font_size = size;
                if (slash < word_length) {
                    apply(context, CSS_LINE_HEIGHT, word + slash + 1, word_length - slash - 1);
                } else {
                    style->line_height = -1;
                    style->line_height_number = -1;
                }
                int family = family_value(starts[index + 1 < count ? index + 1 : index], (size_t)(value + length - starts[index + 1 < count ? index + 1 : index]));
                if (family >= 0)
                    style->family = (uint8_t)family;
                return;
            }
        }
        // No size: not a valid font shorthand (or a system font keyword), nothing changes.
        style->italic = saved_italic;
        style->font_weight = saved_weight;
        return;
    }
    case CSS_LINE_HEIGHT: {
        if (keyword(value, length, "normal")) {
            style->line_height = -1;
            style->line_height_number = -1;
            return;
        }
        size_t used;
        float number = parse_number_prefix(value, length, &used);
        // Negative values are invalid: the declaration is dropped, not read as normal (which
        // is what the -1 sentinel would make of it). 0 is a valid line height.
        if (used == length && used > 0) {
            if (number >= 0) {
                style->line_height = number * style->font_size;
                style->line_height_number = number;
            }
            return;
        }
        Length line;
        if (parse_length(value, length, units, &line, 0, 0) && line.px + line.percent * style->font_size / 100 >= 0) {
            style->line_height = line.px + line.percent * style->font_size / 100;
            style->line_height_number = -1;
        }
        return;
    }
    case CSS_TEXT_ALIGN:
        if (keyword(value, length, "left"))
            style->text_align = TEXT_ALIGN_LEFT;
        else if (keyword(value, length, "right") || keyword(value, length, "end"))
            style->text_align = TEXT_ALIGN_RIGHT;
        else if (keyword(value, length, "center") || keyword(value, length, "-webkit-center"))
            style->text_align = TEXT_ALIGN_CENTER;
        else if (keyword(value, length, "justify"))
            style->text_align = TEXT_ALIGN_JUSTIFY;
        else if (keyword(value, length, "start"))
            style->text_align = TEXT_ALIGN_START;
        return;
    case CSS_TEXT_DECORATION:
    case CSS_TEXT_DECORATION_LINE: {
        int count = split_tokens(value, length, starts, token_lengths, 8);
        uint8_t decoration = 0;
        int any = 0;
        for (int index = 0; index < count; index++) {
            if (keyword(starts[index], token_lengths[index], "underline"))
                decoration |= DECORATION_UNDERLINE;
            else if (keyword(starts[index], token_lengths[index], "line-through"))
                decoration |= DECORATION_LINE_THROUGH;
            else if (keyword(starts[index], token_lengths[index], "overline"))
                decoration |= DECORATION_OVERLINE;
            else if (keyword(starts[index], token_lengths[index], "none"))
                any = 1;
            else
                continue;
            any = 1;
        }
        if (any)
            style->decoration = decoration;
        return;
    }
    case CSS_TEXT_TRANSFORM:
        style->text_transform = keyword(value, length, "uppercase") ? TRANSFORM_UPPERCASE
                                : keyword(value, length, "lowercase") ? TRANSFORM_LOWERCASE
                                : keyword(value, length, "capitalize") ? TRANSFORM_CAPITALIZE
                                                                       : TRANSFORM_NONE;
        return;
    case CSS_WHITE_SPACE:
        style->white_space = keyword(value, length, "nowrap") ? WHITE_SPACE_NOWRAP
                             : keyword(value, length, "pre") ? WHITE_SPACE_PRE
                             : keyword(value, length, "pre-wrap") || keyword(value, length, "break-spaces") ? WHITE_SPACE_PRE_WRAP
                             : keyword(value, length, "pre-line") ? WHITE_SPACE_PRE_LINE
                                                                  : WHITE_SPACE_NORMAL;
        return;
    case CSS_BORDER_SPACING: {
        Length spacing;
        if (parse_length(value, length, units, &spacing, 0, 0))
            style->border_spacing = spacing.px;  // "h v": the first value for both (one gap)
        else if (split_tokens(value, length, starts, token_lengths, 2) == 2 && parse_length(starts[0], token_lengths[0], units, &spacing, 0, 0))
            style->border_spacing = spacing.px;
        return;
    }
    case CSS_TABLE_LAYOUT:
        if (keyword(value, length, "fixed") || keyword(value, length, "auto"))
            style->table_layout_fixed = keyword(value, length, "fixed");
        return;
    case CSS_BORDER_COLLAPSE:
        if (keyword(value, length, "collapse") || keyword(value, length, "separate"))
            style->border_collapse = keyword(value, length, "collapse");
        return;
    case CSS_EMPTY_CELLS:
        if (keyword(value, length, "hide") || keyword(value, length, "show"))
            style->empty_cells_hide = keyword(value, length, "hide");
        return;
    case CSS_ANIMATION:
    case CSS_ANIMATION_NAME:
        style->animated = length > 0 && !keyword(value, length, "none");
        return;
    case CSS_ASPECT_RATIO: {
        // auto | <ratio> | auto && <ratio>, a ratio being "<number> [/ <number>]" (#126). The
        // auto part only matters for replaced elements, which keep their natural ratio here
        // anyway, so it is skipped. Anything else leaves the declaration out.
        size_t position = 0;
        float numbers[2] = {0, 1};
        int count = 0;
        int slash = 0;
        while (position < length) {
            while (position < length && (value[position] == ' ' || value[position] == '\t' || value[position] == '\n'))
                position++;
            if (position >= length)
                break;
            if (length - position >= 4 && keyword(value + position, 4, "auto")) {
                position += 4;
                continue;
            }
            if (value[position] == '/') {
                if (count != 1 || slash)
                    return;
                slash = 1;
                position++;
                continue;
            }
            size_t used;
            float number = parse_number_prefix(value + position, length - position, &used);
            if (used == 0 || count == 2 || (count == 1 && !slash))
                return;
            numbers[count++] = number;
            position += used;
        }
        if (count == 0) {
            style->aspect_ratio = 0;  // auto
            return;
        }
        if ((slash && count != 2) || numbers[0] < 0 || numbers[1] < 0)
            return;
        // A degenerate ratio (either side 0) behaves as auto.
        style->aspect_ratio = numbers[0] > 0 && numbers[1] > 0 ? numbers[0] / numbers[1] : 0;
        return;
    }
    case CSS_CAPTION_SIDE:
        // block-start / block-end are top / bottom in horizontal writing (the only mode here).
        if (keyword(value, length, "top") || keyword(value, length, "block-start"))
            style->caption_side = 0;
        else if (keyword(value, length, "bottom") || keyword(value, length, "block-end"))
            style->caption_side = 1;
        return;
    case CSS_VERTICAL_ALIGN:
        style->vertical_align = keyword(value, length, "top") || keyword(value, length, "text-top") ? VALIGN_TOP
                                : keyword(value, length, "middle") ? VALIGN_MIDDLE
                                : keyword(value, length, "bottom") || keyword(value, length, "text-bottom") ? VALIGN_BOTTOM
                                                                                                          : VALIGN_BASELINE;
        return;
    case CSS_LETTER_SPACING: {
        Length spacing;
        if (keyword(value, length, "normal"))
            style->letter_spacing = 0;
        else if (parse_length(value, length, units, &spacing, 0, 0))
            style->letter_spacing = spacing.px;
        return;
    }
    case CSS_MARGIN:
    case CSS_PADDING:
    case CSS_INSET: {
        int count = split_tokens(value, length, starts, token_lengths, 4);
        for (int index = 0; index < count; index++) {
            if (!parse_length(starts[index], token_lengths[index], units, &lengths[index], property != CSS_PADDING, 0))
                return;
        }
        if (count > 0)
            set_sides(property == CSS_MARGIN ? style->margin : property == CSS_PADDING ? style->padding : style->inset, lengths, count);
        return;
    }
    case CSS_MARGIN_TOP:
    case CSS_MARGIN_RIGHT:
    case CSS_MARGIN_BOTTOM:
    case CSS_MARGIN_LEFT:
        parse_length(value, length, units, &style->margin[property - CSS_MARGIN_TOP], 1, 0);
        return;
    case CSS_PADDING_TOP:
    case CSS_PADDING_RIGHT:
    case CSS_PADDING_BOTTOM:
    case CSS_PADDING_LEFT:
        parse_length(value, length, units, &style->padding[property - CSS_PADDING_TOP], 0, 0);
        return;
    case CSS_TOP:
    case CSS_RIGHT:
    case CSS_BOTTOM:
    case CSS_LEFT:
        parse_length(value, length, units, &style->inset[property - CSS_TOP], 1, 0);
        return;
    case CSS_BORDER:
        apply_border(context, value, length, 0, 4);
        return;
    case CSS_BORDER_TOP:
    case CSS_BORDER_RIGHT:
    case CSS_BORDER_BOTTOM:
    case CSS_BORDER_LEFT:
        apply_border(context, value, length, property - CSS_BORDER_TOP, 1);
        return;
    case CSS_BORDER_WIDTH:
    case CSS_BORDER_STYLE:
    case CSS_BORDER_COLOR: {
        int count = split_tokens(value, length, starts, token_lengths, 4);
        if (count == 0)
            return;
        int map[4][4] = {{0, 0, 0, 0}, {0, 1, 0, 1}, {0, 1, 2, 1}, {0, 1, 2, 3}};
        for (int side = 0; side < 4; side++) {
            int source = map[count - 1][side];
            if (property == CSS_BORDER_WIDTH)
                border_width_value(starts[source], token_lengths[source], units, &style->border_width[side]);
            else if (property == CSS_BORDER_STYLE) {
                int found = border_style_value(starts[source], token_lengths[source]);
                if (found >= 0)
                    style->border_style[side] = (uint8_t)found;
            } else {
                uint32_t color;
                if (keyword(starts[source], token_lengths[source], "currentcolor"))
                    style->border_color[side] = STYLE_CURRENT_COLOR;
                else if (style_parse_color(starts[source], token_lengths[source], &color))
                    style->border_color[side] = color;
            }
        }
        return;
    }
    case CSS_BORDER_TOP_WIDTH:
    case CSS_BORDER_RIGHT_WIDTH:
    case CSS_BORDER_BOTTOM_WIDTH:
    case CSS_BORDER_LEFT_WIDTH:
        border_width_value(value, length, units, &style->border_width[property - CSS_BORDER_TOP_WIDTH]);
        return;
    case CSS_BORDER_TOP_STYLE:
    case CSS_BORDER_RIGHT_STYLE:
    case CSS_BORDER_BOTTOM_STYLE:
    case CSS_BORDER_LEFT_STYLE: {
        int found = border_style_value(value, length);
        if (found >= 0)
            style->border_style[property - CSS_BORDER_TOP_STYLE] = (uint8_t)found;
        return;
    }
    case CSS_BORDER_TOP_COLOR:
    case CSS_BORDER_RIGHT_COLOR:
    case CSS_BORDER_BOTTOM_COLOR:
    case CSS_BORDER_LEFT_COLOR: {
        uint32_t color;
        if (keyword(value, length, "currentcolor"))
            style->border_color[property - CSS_BORDER_TOP_COLOR] = STYLE_CURRENT_COLOR;
        else if (style_parse_color(value, length, &color))
            style->border_color[property - CSS_BORDER_TOP_COLOR] = color;
        return;
    }
    case CSS_BORDER_RADIUS: {
        int count = split_tokens(value, length, starts, token_lengths, 1);
        Length radius;
        if (count && parse_length(starts[0], token_lengths[0], units, &radius, 0, 0))
            style->border_radius = radius.px;  // percent radii are not supported
        return;
    }
    case CSS_WIDTH:
        parse_length(value, length, units, &style->width, 1, 0);
        return;
    case CSS_HEIGHT:
        parse_length(value, length, units, &style->height, 1, 0);
        return;
    case CSS_MIN_WIDTH:
        parse_length(value, length, units, &style->min_width, 1, 0);
        return;
    case CSS_MAX_WIDTH:
        parse_length(value, length, units, &style->max_width, 0, 1);
        return;
    case CSS_MIN_HEIGHT:
        parse_length(value, length, units, &style->min_height, 1, 0);
        return;
    case CSS_MAX_HEIGHT:
        parse_length(value, length, units, &style->max_height, 0, 1);
        return;
    case CSS_BOX_SIZING:
        style->border_box = keyword(value, length, "border-box");
        return;
    case CSS_OVERFLOW:
    case CSS_OVERFLOW_X:
    case CSS_OVERFLOW_Y: {
        int count = split_tokens(value, length, starts, token_lengths, 2);
        for (int index = 0; index < count; index++) {
            const char *word = starts[index];
            size_t word_length = token_lengths[index];
            uint8_t overflow = keyword(word, word_length, "hidden") ? OVERFLOW_HIDDEN
                               : keyword(word, word_length, "auto") ? OVERFLOW_AUTO
                               : keyword(word, word_length, "scroll") ? OVERFLOW_SCROLL
                               : keyword(word, word_length, "clip") ? OVERFLOW_CLIP
                                                                     : OVERFLOW_VISIBLE;
            if (property == CSS_OVERFLOW_X || (property == CSS_OVERFLOW && index == 0))
                style->overflow_x = overflow;
            if (property == CSS_OVERFLOW_Y || (property == CSS_OVERFLOW && (index == 1 || count == 1)))
                style->overflow_y = overflow;
        }
        return;
    }
    case CSS_LIST_STYLE:
    case CSS_LIST_STYLE_TYPE: {
        static const struct {
            const char *name;
            uint8_t value;
        } types[] = {{"disc", LIST_DISC},           {"circle", LIST_CIRCLE},          {"square", LIST_SQUARE},
                     {"decimal", LIST_DECIMAL},     {"lower-alpha", LIST_LOWER_ALPHA}, {"lower-latin", LIST_LOWER_ALPHA},
                     {"upper-alpha", LIST_UPPER_ALPHA}, {"upper-latin", LIST_UPPER_ALPHA}, {"lower-roman", LIST_LOWER_ROMAN},
                     {"upper-roman", LIST_UPPER_ROMAN}, {"none", LIST_NONE}};
        int count = split_tokens(value, length, starts, token_lengths, 4);
        for (int index = 0; index < count; index++) {
            for (size_t type = 0; type < sizeof types / sizeof types[0]; type++) {
                if (keyword(starts[index], token_lengths[index], types[type].name))
                    style->list_style = types[type].value;
            }
        }
        return;
    }
    case CSS_OPACITY: {
        size_t used;
        float number = parse_number_prefix(value, length, &used);
        if (used == 0)
            return;
        if (used < length && value[used] == '%')
            number /= 100;
        style->opacity = number < 0 ? 0 : number > 1 ? 1 : number;
        return;
    }
    case CSS_POSITION:
        style->position = keyword(value, length, "relative") ? POSITION_RELATIVE
                          : keyword(value, length, "absolute") ? POSITION_ABSOLUTE
                          : keyword(value, length, "fixed") ? POSITION_FIXED
                          : keyword(value, length, "sticky") || keyword(value, length, "-webkit-sticky") ? POSITION_STICKY
                                                                                                          : POSITION_STATIC;
        return;
    case CSS_Z_INDEX: {
        if (keyword(value, length, "auto")) {
            style->z_index_auto = 1;
            return;
        }
        size_t used;
        float number = parse_number_prefix(value, length, &used);
        if (used == length && used > 0) {
            // Clamped, not cast: CSS Values 4 clamps an integer outside the supported range, and
            // a float past int32 cast to int32_t is undefined (x86 gives INT32_MIN, which put
            // myanimelist's consent overlay at z-index 99999999999999 under the whole page, #155).
            style->z_index = number >= 2147483647.0f ? INT32_MAX : number <= -2147483648.0f ? INT32_MIN : (int32_t)number;
            style->z_index_auto = 0;
        }
        return;
    }
    case CSS_FLEX_DIRECTION:
        style->flex_direction = keyword(value, length, "row-reverse") ? FLEX_ROW_REVERSE
                                : keyword(value, length, "column") ? FLEX_COLUMN
                                : keyword(value, length, "column-reverse") ? FLEX_COLUMN_REVERSE
                                                                           : FLEX_ROW;
        return;
    case CSS_FLEX_WRAP:
        style->flex_wrap = keyword(value, length, "wrap") ? 1 : keyword(value, length, "wrap-reverse") ? 2 : 0;
        return;
    case CSS_FLEX_FLOW: {
        int count = split_tokens(value, length, starts, token_lengths, 2);
        for (int index = 0; index < count; index++) {
            if (keyword(starts[index], token_lengths[index], "wrap") || keyword(starts[index], token_lengths[index], "nowrap") ||
                keyword(starts[index], token_lengths[index], "wrap-reverse"))
                apply(context, CSS_FLEX_WRAP, starts[index], token_lengths[index]);
            else
                apply(context, CSS_FLEX_DIRECTION, starts[index], token_lengths[index]);
        }
        return;
    }
    case CSS_JUSTIFY_CONTENT:
    case CSS_ALIGN_ITEMS:
    case CSS_ALIGN_SELF: {
        uint8_t align = align_value(value, length);
        if (align == 255)
            return;
        if (property == CSS_JUSTIFY_CONTENT)
            style->justify_content = align;
        else if (property == CSS_ALIGN_ITEMS)
            style->align_items = align;
        else
            style->align_self = align;
        return;
    }
    case CSS_GAP: {
        int count = split_tokens(value, length, starts, token_lengths, 2);
        if (count >= 1 && parse_length(starts[0], token_lengths[0], units, &style->row_gap, 0, 0))
            style->column_gap = style->row_gap;
        if (count == 2)
            parse_length(starts[1], token_lengths[1], units, &style->column_gap, 0, 0);
        return;
    }
    case CSS_ROW_GAP:
        parse_length(value, length, units, &style->row_gap, 0, 0);
        return;
    case CSS_COLUMN_GAP:
        parse_length(value, length, units, &style->column_gap, 0, 0);
        return;
    case CSS_FLEX: {
        if (keyword(value, length, "none")) {
            style->flex_grow = 0;
            style->flex_shrink = 0;
            style->flex_basis.kind = LENGTH_AUTO;
            return;
        }
        if (keyword(value, length, "auto")) {
            style->flex_grow = 1;
            style->flex_shrink = 1;
            style->flex_basis.kind = LENGTH_AUTO;
            return;
        }
        int count = split_tokens(value, length, starts, token_lengths, 3);
        int numbers = 0;
        int basis_set = 0;
        for (int index = 0; index < count; index++) {
            size_t used;
            float number = parse_number_prefix(starts[index], token_lengths[index], &used);
            if (used == token_lengths[index] && used > 0 && numbers < 2) {
                if (numbers == 0)
                    style->flex_grow = number;
                else
                    style->flex_shrink = number;
                numbers++;
            } else if (parse_length(starts[index], token_lengths[index], units, &style->flex_basis, 1, 0)) {
                basis_set = 1;
            }
        }
        // "flex: 1" means grow 1, shrink 1, basis 0.
        if (!basis_set && numbers > 0) {
            style->flex_basis.kind = LENGTH_FIXED;
            style->flex_basis.px = 0;
            style->flex_basis.percent = 0;
        }
        if (numbers == 1)
            style->flex_shrink = 1;
        return;
    }
    case CSS_FLEX_GROW:
    case CSS_FLEX_SHRINK:
    case CSS_ORDER: {
        size_t used;
        float number = parse_number_prefix(value, length, &used);
        if (used != length || used == 0)
            return;
        if (property == CSS_FLEX_GROW) {
            style->flex_grow = number;
            return;
        }
        if (property == CSS_FLEX_SHRINK) {
            style->flex_shrink = number;
            return;
        }
        // order is an <integer>: "1.5" or "1e0" is invalid and the declaration is dropped.
        for (size_t index = 0; index < length; index++) {
            char character = value[index];
            if (!(character >= '0' && character <= '9') && !(index == 0 && (character == '-' || character == '+')))
                return;
        }
        style->order = (int32_t)number;
        return;
    }
    case CSS_FLEX_BASIS:
        if (!keyword(value, length, "content"))
            parse_length(value, length, units, &style->flex_basis, 1, 0);
        return;
    case CSS_TRANSFORM: {
        // translate(x[, y]), translateX(x), translateY(y), translate3d(x, y, z); several
        // functions in a row add up. Anything else (scale, rotate, matrix) is ignored.
        style->translate_x.kind = LENGTH_FIXED;
        style->translate_x.px = style->translate_x.percent = 0;
        style->translate_y = style->translate_x;
        style->transformed = !keyword(value, length, "none");
        size_t position = 0;
        while (position < length) {
            size_t open = position;
            while (open < length && value[open] != '(')
                open++;
            size_t close = open;
            while (close < length && value[close] != ')')
                close++;
            if (close >= length)
                break;
            size_t name_start = position;
            while (name_start < open && is_space(value[name_start]))
                name_start++;
            const char *name = value + name_start;
            size_t name_length = open - name_start;
            int count = split_tokens(value + open + 1, close - open - 1, starts, token_lengths, 3);
            Length first = {0, 0, LENGTH_FIXED};
            Length second = {0, 0, LENGTH_FIXED};
            if (count >= 1)
                parse_length(starts[0], token_lengths[0], units, &first, 0, 0);
            if (count >= 2)
                parse_length(starts[1], token_lengths[1], units, &second, 0, 0);
            if (keyword(name, name_length, "translate") || keyword(name, name_length, "translate3d")) {
                style->translate_x.px += first.px;
                style->translate_x.percent += first.percent;
                style->translate_y.px += second.px;
                style->translate_y.percent += second.percent;
            } else if (keyword(name, name_length, "translatex")) {
                style->translate_x.px += first.px;
                style->translate_x.percent += first.percent;
            } else if (keyword(name, name_length, "translatey")) {
                style->translate_y.px += first.px;
                style->translate_y.percent += first.percent;
            }
            position = close + 1;
        }
        return;
    }
    case CSS_FLOAT:
        if (keyword(value, length, "left") || keyword(value, length, "inline-start"))
            style->float_side = 1;
        else if (keyword(value, length, "right") || keyword(value, length, "inline-end"))
            style->float_side = 2;
        else if (keyword(value, length, "none"))
            style->float_side = 0;
        return;
    case CSS_COUNTER_RESET:
    case CSS_COUNTER_INCREMENT:
    case CSS_COUNTER_SET: {
        const char *text = keyword(value, length, "none") ? NULL : intern_url(context->set, value, length);
        if (property == CSS_COUNTER_RESET)
            style->counter_reset = text;
        else if (property == CSS_COUNTER_INCREMENT)
            style->counter_increment = text;
        else
            style->counter_set = text;
        return;
    }
    case CSS_CLIP: {
        // rect(top, right, bottom, left), commas or (legacy) spaces between; auto, else none.
        style->clip_rect = 0;
        if (length < 6 || lower(value[0]) != 'r' || lower(value[1]) != 'e' || lower(value[2]) != 'c' || lower(value[3]) != 't' ||
            value[4] != '(' || value[length - 1] != ')')
            return;
        int count = split_tokens(value + 5, length - 6, starts, token_lengths, 5);
        if (count != 4)
            return;
        uint8_t automatic = 0;
        float edges[4];
        for (int side = 0; side < 4; side++) {
            Length edge;
            if (keyword(starts[side], token_lengths[side], "auto")) {
                automatic |= (uint8_t)(1u << side);
                edges[side] = 0;
                continue;
            }
            if (!parse_length(starts[side], token_lengths[side], units, &edge, 0, 0) || edge.percent != 0)
                return;  // rect() takes lengths only
            edges[side] = edge.px;
        }
        style->clip_rect = 1;
        style->clip_rect_auto = automatic;
        memcpy(style->clip_rect_edges, edges, sizeof edges);
        return;
    }
    case CSS_CLIP_PATH: {
        // inset(<length-percentage>{1,4} [round ...]?): the box shrunk by the sides, as
        // margin's 1-4 value shorthand. Rounded corners are dropped (a square clip).
        style->clip_path_inset = 0;
        if (length < 7 || !keyword(value, 6, "inset(") || value[length - 1] != ')')
            return;
        int count = split_tokens(value + 6, length - 7, starts, token_lengths, 8);
        Length sides[4];
        int given = 0;
        for (int index = 0; index < count && given < 4; index++) {
            if (keyword(starts[index], token_lengths[index], "round"))
                break;
            if (!parse_length(starts[index], token_lengths[index], units, &sides[given], 0, 0))
                return;
            given++;
        }
        if (given == 0)
            return;
        if (given < 2)
            sides[SIDE_RIGHT] = sides[SIDE_TOP];
        if (given < 3)
            sides[SIDE_BOTTOM] = sides[SIDE_TOP];
        if (given < 4)
            sides[SIDE_LEFT] = sides[SIDE_RIGHT];
        style->clip_path_inset = 1;
        memcpy(style->clip_path, sides, sizeof sides);
        return;
    }
    case CSS_APPEARANCE:
    case CSS_WEBKIT_APPEARANCE:
        style->appearance_none = keyword(value, length, "none");
        return;
    case CSS_TEXT_OVERFLOW:
        style->text_overflow_ellipsis = keyword(value, length, "ellipsis");
        return;
    case CSS_FILL:
    case CSS_STROKE: {
        // none | <color> | currentColor | url(#id) [fallback]; context-fill and the like
        // are not supported and leave the value as it was.
        uint8_t kind;
        uint32_t color = 0;
        const char *url = NULL;
        if (keyword(value, length, "none")) {
            kind = PAINT_NONE;
        } else if (keyword(value, length, "currentcolor")) {
            kind = PAINT_CURRENT_COLOR;
        } else if (length > 5 && lower(value[0]) == 'u' && lower(value[1]) == 'r' && lower(value[2]) == 'l' && value[3] == '(') {
            int count = split_tokens(value, length, starts, token_lengths, 2);
            const char *inside = value + 4;
            size_t inside_length = token_lengths[0] > 5 ? token_lengths[0] - 5 : 0;
            while (inside_length > 0 && (*inside == '"' || *inside == '\'' || is_space(*inside))) {
                inside++;
                inside_length--;
            }
            while (inside_length > 0 && (inside[inside_length - 1] == '"' || inside[inside_length - 1] == '\'' || is_space(inside[inside_length - 1])))
                inside_length--;
            url = inside_length ? intern_url(context->set, inside, inside_length) : NULL;
            kind = PAINT_URL;
            if (count == 2) {
                if (keyword(starts[1], token_lengths[1], "none"))
                    color = 0;
                else if (!style_parse_color(starts[1], token_lengths[1], &color))
                    color = 0;
            }
        } else if (style_parse_color(value, length, &color)) {
            kind = PAINT_COLOR;
        } else {
            return;
        }
        if (property == CSS_FILL) {
            style->fill_kind = kind;
            style->fill_color = color;
            style->fill_url = url;
        } else {
            style->stroke_kind = kind;
            style->stroke_color = color;
            style->stroke_url = url;
        }
        return;
    }
    case CSS_STROKE_WIDTH: {
        // A number is user units; px the same; other lengths through the usual parser.
        size_t used;
        float number = parse_number_prefix(value, length, &used);
        if (used > 0 && (used == length || keyword(value + used, length - used, "px"))) {
            if (number >= 0)
                style->stroke_width = number;
            return;
        }
        Length width;
        if (parse_length(value, length, units, &width, 0, 0) && width.percent == 0 && width.px >= 0)
            style->stroke_width = width.px;
        return;
    }
    case CSS_STROKE_LINECAP:
        style->stroke_linecap = keyword(value, length, "round") ? LINECAP_ROUND : keyword(value, length, "square") ? LINECAP_SQUARE : LINECAP_BUTT;
        return;
    case CSS_STROKE_LINEJOIN:
        style->stroke_linejoin = keyword(value, length, "round") ? LINEJOIN_ROUND : keyword(value, length, "bevel") ? LINEJOIN_BEVEL : LINEJOIN_MITER;
        return;
    case CSS_FILL_RULE:
        style->fill_evenodd = keyword(value, length, "evenodd");
        return;
    case CSS_FILL_OPACITY:
    case CSS_STROKE_OPACITY: {
        size_t used;
        float number = parse_number_prefix(value, length, &used);
        if (used == 0)
            return;
        if (used < length && value[used] == '%')
            number /= 100;
        number = number < 0 ? 0 : number > 1 ? 1 : number;
        if (property == CSS_FILL_OPACITY)
            style->fill_opacity = number;
        else
            style->stroke_opacity = number;
        return;
    }
    case CSS_WORD_BREAK:
        // break-word is the legacy spelling of overflow-wrap: anywhere; long words already
        // break wherever they must here.
        if (keyword(value, length, "normal") || keyword(value, length, "break-word"))
            style->word_break = WORD_BREAK_NORMAL;
        else if (keyword(value, length, "break-all"))
            style->word_break = WORD_BREAK_BREAK_ALL;
        else if (keyword(value, length, "keep-all"))
            style->word_break = WORD_BREAK_KEEP_ALL;
        return;
    case CSS_LINE_BREAK:
        if (keyword(value, length, "auto") || keyword(value, length, "normal"))
            style->line_break = LINE_BREAK_AUTO;
        else if (keyword(value, length, "loose"))
            style->line_break = LINE_BREAK_LOOSE;
        else if (keyword(value, length, "strict"))
            style->line_break = LINE_BREAK_STRICT;
        else if (keyword(value, length, "anywhere"))
            style->line_break = LINE_BREAK_ANYWHERE;
        return;
    case CSS_CLEAR:
        if (keyword(value, length, "left") || keyword(value, length, "inline-start"))
            style->clear_side = 1;
        else if (keyword(value, length, "right") || keyword(value, length, "inline-end"))
            style->clear_side = 2;
        else if (keyword(value, length, "both"))
            style->clear_side = 3;
        else if (keyword(value, length, "none"))
            style->clear_side = 0;
        return;
    default:
        return;  // content (pseudo-elements, handled by the caller)
    }
}

// ---- the cascade -----------------------------------------------------------------------------

typedef struct Matched {
    const CssStyle *sheets;
    const CssRule *rule;
} Matched;

#define MATCHED_LIMIT 512

static int compare_matched(const Matched *left, const Matched *right)
{
    if (left->rule->origin != right->rule->origin)
        return left->rule->origin < right->rule->origin ? -1 : 1;
    if (left->rule->specificity != right->rule->specificity)
        return left->rule->specificity < right->rule->specificity ? -1 : 1;
    if (left->sheets != right->sheets)
        return left->sheets->rules == style_user_agent()->rules ? -1 : 1;
    return left->rule->order < right->rule->order ? -1 : left->rule->order > right->rule->order;
}

// Insertion sort: matched lists are short (tens) and already nearly ordered.
static void sort_matched(Matched *matched, uint32_t count)
{
    for (uint32_t index = 1; index < count; index++) {
        Matched item = matched[index];
        uint32_t position = index;
        while (position > 0 && compare_matched(&matched[position - 1], &item) > 0) {
            matched[position] = matched[position - 1];
            position--;
        }
        matched[position] = item;
    }
}

// The rules matching one element, in one candidate pass: the element's own (list 0), its
// ::before (1), its ::after (2) and its ::first-letter (3).
typedef struct MatchLists {
    Matched lists[4][MATCHED_LIMIT];
    uint32_t counts[4];
} MatchLists;

static void consider(StyleSet *set, const CssStyle *sheets, int sheet, const RuleReference *reference, uint32_t element, MatchLists *matches)
{
    if (reference->self_needs & ~set->self_bits)
        return;
    if (set->ancestors) {
        for (int slot = 0; slot < NEED_LIMIT; slot++) {
            uint16_t position = reference->needs.positions[slot];
            if (position == NEED_NONE)
                break;
            if (!(set->ancestors->bits[position >> 6] & (1ull << (position & 63))))
                return;
        }
    }
    if (set->media_results[sheet] && !set->media_results[sheet][reference->media])
        return;
    int list = reference->list;
    if (matches->counts[list] >= MATCHED_LIMIT)
        return;
    const CssRule *rule = &sheets->rules[reference->rule];
    // Tree scopes (shadow DOM): the document's sheets style the document's tree, a shadow
    // root's adopted sheets style its tree and, through :host rules, its host. The UA sheet
    // styles everything.
    uint32_t shadow_host = NODE_NONE;
    if (sheet == 1) {
        uint32_t id = rule->sheet_id;
        uint32_t scope = set->element_scope;
        if (id == CSS_SHEET_DEAD)
            return;
        if (id == 0 || STYLE_IS_ELEMENT_SHEET(id)) {
            // A <style>'s rules style its own tree, and from a shadow tree its host via :host.
            uint32_t owner_scope = id == 0 || set->shadow_sheet_count == 0 ? NODE_NONE : element_sheet_scope(set, id);
            if (owner_scope == scope)
                shadow_host = scope == NODE_NONE ? NODE_NONE : document_shadow_host(set->document, scope);
            else if (owner_scope != NODE_NONE && owner_scope == set->element_shadow_root && subject_has_host(sheets, rule))
                shadow_host = element;
            else
                return;
        } else if (adopted_in(set, scope == NODE_NONE ? DOCUMENT_NODE_INDEX : scope, id)) {
            shadow_host = scope == NODE_NONE ? NODE_NONE : document_shadow_host(set->document, scope);
        } else if (set->element_shadow_root != NODE_NONE && adopted_in(set, set->element_shadow_root, id) && subject_has_host(sheets, rule)) {
            shadow_host = element;
        } else {
            return;
        }
    }
    if (!selector_complex_matches_in(set->document, sheets->parts, sheets->compounds, &sheets->complexes[rule->complex], element,
                                     shadow_host))
        return;
    matches->lists[list][matches->counts[list]++] = (Matched){sheets, rule};
}

static void consider_bucket(StyleSet *set, int kind, const char *key, size_t length, uint32_t element, MatchLists *matches)
{
    const Bucket *bucket = bucket_find(set, kind, key, length, 0);
    if (!bucket)
        return;
    const CssStyle *sheet_sets[2] = {style_user_agent(), &set->sheets};
    for (uint32_t index = 0; index < bucket->count; index++) {
        const RuleReference *reference = &set->bucket_rules[bucket->first + index];
        consider(set, sheet_sets[reference->sheet], reference->sheet, reference, element, matches);
    }
}

static void match_rules(StyleSet *set, uint32_t element, MatchLists *matches)
{
    const Document *document = set->document;
    matches->counts[0] = 0;
    matches->counts[1] = 0;
    matches->counts[2] = 0;
    matches->counts[3] = 0;
    const CssStyle *sheet_sets[2] = {style_user_agent(), &set->sheets};
    {
        size_t name_length;
        const char *name = document_element_name(document, element, &name_length);
        uint64_t bits = name ? self_bit(BUCKET_TAG, lowercase_hash(name, name_length)) : 0;
        const SelectorCache *cache = document->selector_cache;
        if (cache) {
            if (cache->id_value[element] && cache->id_length[element])
                bits |= self_bit(BUCKET_ID, selector_name_hash(cache->id_value[element], cache->id_length[element]));
            for (uint32_t index = 0; index < cache->class_count[element]; index++)
                bits |= self_bit(BUCKET_CLASS, cache->class_hashes[cache->class_first[element] + index]);
        } else {
            bits = ~0ull;  // no cache (not inside style_compute's walk): no self filtering
        }
        set->self_bits = bits;
    }
    for (uint32_t index = 0; index < set->universal_count; index++) {
        const RuleReference *reference = &set->universal[index];
        consider(set, sheet_sets[reference->sheet], reference->sheet, reference, element, matches);
    }
    size_t length;
    const char *name = document_element_name(document, element, &length);
    consider_bucket(set, BUCKET_TAG, name, length, element, matches);
    const char *id = document_attribute(document, element, "id", &length);
    if (id && length)
        consider_bucket(set, BUCKET_ID, id, length, element, matches);
    const char *classes = document_attribute(document, element, "class", &length);
    size_t position = 0;
    while (classes && position < length) {
        while (position < length && is_space(classes[position]))
            position++;
        size_t start = position;
        while (position < length && !is_space(classes[position]))
            position++;
        if (position > start) {
            // A class listed twice must not apply its rules twice.
            int repeated = 0;
            size_t scan = 0;
            while (scan < start && !repeated) {
                while (scan < start && is_space(classes[scan]))
                    scan++;
                size_t other = scan;
                while (scan < start && !is_space(classes[scan]))
                    scan++;
                repeated = scan - other == position - start && memcmp(classes + other, classes + start, position - start) == 0;
            }
            if (!repeated)
                consider_bucket(set, BUCKET_CLASS, classes + start, position - start, element, matches);
        }
    }
    for (int list = 0; list < 4; list++)
        sort_matched(matches->lists[list], matches->counts[list]);
}

// Applies matched rules' declarations (one importance pass) and the inline ones.
static void apply_declarations(StyleSet *set, ApplyContext *context, const CssDeclaration *declarations, uint32_t count, int important,
                               const CustomProperty *customs)
{
    (void)set;
    char substituted[2048];
    for (uint32_t index = 0; index < count; index++) {
        const CssDeclaration *declaration = &declarations[index];
        if (declaration->important != important || declaration->property == CSS_CUSTOM)
            continue;
        if (context->font_only && declaration->property != CSS_FONT_SIZE && declaration->property != CSS_FONT)
            continue;
        const char *value = declaration->value;
        size_t length = declaration->value_length;
        if (declaration->has_var) {
            size_t written = 0;
            if (!substitute(value, length, customs, substituted, sizeof substituted, &written, 0))
                continue;  // invalid at computed-value time: the property keeps what it had
            value = substituted;
            length = written;
        }
        apply(context, (CssProperty)declaration->property, value, length);
    }
}

// Custom properties of the matched rules (and inline), on top of the parent's chain.
static CustomProperty *collect_customs(StyleSet *set, const Matched *matched, uint32_t count, const CssDeclaration *inline_declarations,
                                       uint32_t inline_count, CustomProperty *parent)
{
    CustomProperty *chain = parent;
    for (int important = 0; important < 2; important++) {
        for (uint32_t index = 0; index <= count; index++) {
            const CssDeclaration *declarations = index < count ? &matched[index].sheets->declarations[matched[index].rule->first_declaration] : inline_declarations;
            uint32_t declaration_count = index < count ? matched[index].rule->declaration_count : inline_count;
            for (uint32_t position = 0; position < declaration_count; position++) {
                const CssDeclaration *declaration = &declarations[position];
                if (declaration->property != CSS_CUSTOM || declaration->important != important)
                    continue;
                CustomProperty *entry = custom_push(set, sizeof *entry);
                if (!entry)
                    return chain;
                TIMING_COUNT(custom_pushes, 1);
                entry->name = declaration->name;
                entry->name_length = declaration->name_length;
                entry->hash = custom_hash(declaration->name, declaration->name_length);
                entry->value = declaration->value;
                entry->value_length = declaration->value_length;
                entry->unindexed = 1 + (chain && !chain->index ? chain->unindexed : 0);
                entry->next = chain;
                entry->index = NULL;
                chain = entry;
            }
        }
    }
    if (chain != parent && chain->unindexed >= CUSTOM_INDEX_RUN)
        custom_index_build(set, chain);
    return chain;
}

static void cascade_pass(StyleSet *set, ApplyContext *context, const Matched *matched, uint32_t count, const CssDeclaration *inline_declarations,
                         uint32_t inline_count, const CustomProperty *customs);

// Font size first: every em in the element's other properties means its own computed font
// size, whatever order the declarations came in (the UA sheet sets pre's margin before its
// font size, for one). Then the whole cascade, which applies the same font size again.
static void cascade(StyleSet *set, ApplyContext *context, const Matched *matched, uint32_t count, const CssDeclaration *inline_declarations,
                    uint32_t inline_count, const CustomProperty *customs)
{
    context->font_only = 1;
    cascade_pass(set, context, matched, count, inline_declarations, inline_count, customs);
    context->font_only = 0;
    context->units.font_size = context->style->font_size;
    cascade_pass(set, context, matched, count, inline_declarations, inline_count, customs);
}

static void cascade_pass(StyleSet *set, ApplyContext *context, const Matched *matched, uint32_t count, const CssDeclaration *inline_declarations,
                         uint32_t inline_count, const CustomProperty *customs)
{
    // Normal declarations: UA then author (matched is sorted by origin, specificity,
    // order), then the style attribute. Important ones: author, style attribute, then UA.
    // Presentational attributes sit between the two: after the last UA rule.
    int hints_done = !context->hints || context->hints->count == 0;
    for (uint32_t index = 0; index < count; index++) {
        if (!hints_done && matched[index].rule->origin != CSS_ORIGIN_USER_AGENT) {
            context->author = 1;
            apply_declarations(set, context, context->hints->declarations, context->hints->count, 0, customs);
            hints_done = 1;
        }
        context->author = matched[index].rule->origin != CSS_ORIGIN_USER_AGENT;
        apply_declarations(set, context, &matched[index].sheets->declarations[matched[index].rule->first_declaration],
                           matched[index].rule->declaration_count, 0, customs);
    }
    context->author = 1;
    if (!hints_done)
        apply_declarations(set, context, context->hints->declarations, context->hints->count, 0, customs);
    apply_declarations(set, context, inline_declarations, inline_count, 0, customs);
    for (uint32_t index = 0; index < count; index++) {
        if (matched[index].rule->origin == CSS_ORIGIN_AUTHOR)
            apply_declarations(set, context, &matched[index].sheets->declarations[matched[index].rule->first_declaration],
                               matched[index].rule->declaration_count, 1, customs);
    }
    apply_declarations(set, context, inline_declarations, inline_count, 1, customs);
    context->author = 0;
    for (uint32_t index = 0; index < count; index++) {
        if (matched[index].rule->origin == CSS_ORIGIN_USER_AGENT)
            apply_declarations(set, context, &matched[index].sheets->declarations[matched[index].rule->first_declaration],
                               matched[index].rule->declaration_count, 1, customs);
    }
}

// The pseudo-element's content property, unquoted (and \XXXX escapes decoded) into the arena.
// Part of a CSS identifier: a function name preceded by one is not that function
// ("my-counter(" is not counter()).
static int is_name_character(char character)
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') ||
           character == '-' || character == '_' || (unsigned char)character >= 0x80;
}

static int content_of(StyleSet *set, const Matched *matched, uint32_t count, const CustomProperty *customs, const char **content,
                      uint32_t *content_length)
{
    const CssDeclaration *winner = NULL;
    for (int important = 0; important < 2; important++) {
        for (uint32_t index = 0; index < count; index++) {
            const CssDeclaration *declarations = &matched[index].sheets->declarations[matched[index].rule->first_declaration];
            for (uint32_t position = 0; position < matched[index].rule->declaration_count; position++) {
                if (declarations[position].property == CSS_CONTENT && declarations[position].important == important)
                    winner = &declarations[position];
            }
        }
    }
    if (!winner)
        return 0;
    char substituted[1024];
    size_t length = winner->value_length;
    const char *value = winner->value;
    if (winner->has_var) {
        length = 0;
        if (!substitute(winner->value, winner->value_length, customs, substituted, sizeof substituted, &length, 0))
            return 0;
        value = substituted;
    }
    if (keyword(value, length, "none") || keyword(value, length, "normal"))
        return 0;
    // Strings are decoded here. counter(), counters(), attr() and the quote keywords depend
    // on where the element is, so they stay as markers for layout's counter pass:
    // 0x01, a kind letter (C counter, S counters, A attr, O/Q open/close quote, o/q no-open/
    // no-close quote), the function's arguments as written, 0x02. Images are dropped.
    char *output = arena_alloc(arena_of(set), length + 3);
    if (!output)
        return 0;
    size_t written = 0;
    size_t position = 0;
    int any_string = 0;
    while (position < length) {
        char quote = value[position];
        if (quote != '"' && quote != '\'') {
            static const struct {
                const char *name;
                char kind;
            } functions[] = {{"counter(", 'C'}, {"counters(", 'S'}, {"attr(", 'A'}, {"open-quote", 'O'}, {"close-quote", 'Q'},
                             {"no-open-quote", 'o'}, {"no-close-quote", 'q'}};
            int matched = 0;
            for (size_t index = 0; index < sizeof functions / sizeof functions[0] && !matched; index++) {
                size_t name_length = strlen(functions[index].name);
                if (position + name_length > length)
                    continue;
                int same = 1;
                for (size_t at = 0; at < name_length && same; at++)
                    same = lower(value[position + at]) == functions[index].name[at];
                if (!same || (position > 0 && (is_name_character(value[position - 1]))))
                    continue;
                matched = 1;
                any_string = 1;
                set->uses_counters = 1;
                position += name_length;
                size_t start = position;
                if (functions[index].name[name_length - 1] == '(') {
                    while (position < length && value[position] != ')')
                        position++;
                }
                // The marker and its arguments (never longer than the text they replace:
                // the function name it drops is at least 4 bytes, the marker adds 3).
                output[written++] = 0x01;
                output[written++] = functions[index].kind;
                memcpy(output + written, value + start, position - start);
                written += position - start;
                output[written++] = 0x02;
                if (position < length && value[position] == ')')
                    position++;
            }
            if (!matched)
                position++;
            continue;
        }
        any_string = 1;
        position++;
        while (position < length && value[position] != quote) {
            if (value[position] == '\\' && position + 1 < length) {
                // \XXXX hex escape (up to 6 digits, optional space after), else the next byte.
                size_t digits = 0;
                uint32_t code_point = 0;
                while (digits < 6 && position + 1 + digits < length) {
                    char character = lower(value[position + 1 + digits]);
                    if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f')))
                        break;
                    code_point = code_point * 16 + (uint32_t)(character <= '9' ? character - '0' : character - 'a' + 10);
                    digits++;
                }
                if (digits) {
                    position += 1 + digits;
                    if (position < length && value[position] == ' ')
                        position++;
                    if (code_point == 0 || code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF))
                        code_point = 0xFFFD;
                    // UTF-8 never takes more bytes than the escape's own text took.
                    if (code_point < 0x80) {
                        output[written++] = (char)code_point;
                    } else if (code_point < 0x800) {
                        output[written++] = (char)(0xC0 | (code_point >> 6));
                        output[written++] = (char)(0x80 | (code_point & 63));
                    } else if (code_point < 0x10000) {
                        output[written++] = (char)(0xE0 | (code_point >> 12));
                        output[written++] = (char)(0x80 | ((code_point >> 6) & 63));
                        output[written++] = (char)(0x80 | (code_point & 63));
                    } else {
                        output[written++] = (char)(0xF0 | (code_point >> 18));
                        output[written++] = (char)(0x80 | ((code_point >> 12) & 63));
                        output[written++] = (char)(0x80 | ((code_point >> 6) & 63));
                        output[written++] = (char)(0x80 | (code_point & 63));
                    }
                    continue;
                }
                position++;
            }
            output[written++] = value[position++];
        }
        position++;
    }
    if (!any_string) {
        arena_release(arena_of(set), output);
        return 0;
    }
    *content = output;
    *content_length = (uint32_t)written;
    return 1;
}

static int grow_per_node(StyleSet *set, uint32_t node_count)
{
    if (node_count <= set->style_capacity)
        return 0;
    Arena *arena = arena_of(set);
    // Sized to the tree with an eighth to spare (scripts add nodes).
    uint32_t capacity = node_count + node_count / 8 + 16;
    uint32_t *slots = arena_resize(arena, set->slot, (size_t)capacity * sizeof *slots);
    if (slots)
        set->slot = slots;
    CustomProperty **customs = arena_resize(arena, set->customs, (size_t)capacity * sizeof *customs);
    if (customs)
        set->customs = customs;
    if (!slots || !customs)
        return -1;
    set->style_capacity = capacity;
    return 0;
}

static uint64_t text_hash(const char *text, size_t length)
{
    uint64_t hash = 1469598103934665603ull ^ length;
    for (size_t index = 0; index < length; index++)
        hash = (hash ^ (unsigned char)text[index]) * 1099511628211ull;
    return hash ? hash : 1;
}

// The declarations of a style attribute's or hint's text: parsed on first sight, then
// looked up. *first/*count are indices into sheets.declarations. Returns the text's hash.
static uint64_t parsed_run(StyleSet *set, const char *text, size_t length, uint32_t *first, uint32_t *count)
{
    *first = 0;
    *count = 0;
    uint64_t hash = text_hash(text, length);
    if (set->run_count * 2 >= set->run_capacity) {
        uint32_t capacity = set->run_capacity ? set->run_capacity * 2 : 64;
        ParsedRun *runs = arena_alloc(arena_of(set), (size_t)capacity * sizeof *runs);
        if (!runs)
            return hash;
        memset(runs, 0, (size_t)capacity * sizeof *runs);
        for (uint32_t index = 0; index < set->run_capacity; index++) {
            if (!set->runs[index].hash)
                continue;
            uint32_t at = (uint32_t)set->runs[index].hash & (capacity - 1);
            while (runs[at].hash)
                at = (at + 1) & (capacity - 1);
            runs[at] = set->runs[index];
        }
        if (set->runs)
            arena_release(arena_of(set), set->runs);
        set->runs = runs;
        set->run_capacity = capacity;
    }
    uint32_t at = (uint32_t)hash & (set->run_capacity - 1);
    while (set->runs[at].hash && set->runs[at].hash != hash)
        at = (at + 1) & (set->run_capacity - 1);
    if (!set->runs[at].hash) {
        if (css_parse_inline(&set->sheets, text, length, &set->runs[at].first, &set->runs[at].count) != 0)
            return hash;  // out of memory: not cached, nothing applied
        set->runs[at].hash = hash;
        set->run_count++;
    }
    *first = set->runs[at].first;
    *count = set->runs[at].count;
    return hash;
}

// ---- presentational attributes -----------------------------------------------------------
//
// HTML's legacy attributes (bgcolor, width, align, cellpadding, <font size>...) are author
// declarations of zero specificity that sort before every author rule. They are generated
// as CSS text per element and parsed like a style attribute, so they get the same value
// parsing for free. Attribute values are untrusted page text going into a CSS parser:
// anything that could end the declaration or open a block (; { } ! \ quotes) drops that
// hint rather than being escaped.

typedef struct HintText {
    char *bytes;
    size_t length;
    size_t capacity;
} HintText;

static void hint_append(HintText *text, const char *bytes, size_t length)
{
    if (text->length + length >= text->capacity)
        return;  // a full buffer just loses the last hints
    memcpy(text->bytes + text->length, bytes, length);
    text->length += length;
    text->bytes[text->length] = 0;
}

static int hint_value_safe(const char *value, size_t length)
{
    for (size_t index = 0; index < length; index++) {
        char character = value[index];
        if (character == ';' || character == '{' || character == '}' || character == '!' || character == '\\' || character == '"' ||
            character == '\'' || character == '<' || (unsigned char)character < 0x20)
            return 0;
    }
    return length > 0 && length < 128;
}

static void hint_declaration(HintText *text, const char *property, const char *value, size_t length)
{
    if (!hint_value_safe(value, length))
        return;
    hint_append(text, property, strlen(property));
    hint_append(text, ":", 1);
    hint_append(text, value, length);
    hint_append(text, ";", 1);
}

// A legacy color: "#rrggbb", a name, or bare hex digits (bgcolor=ff6600, common in old HTML).
static void hint_color(HintText *text, const char *property, const char *value, size_t length)
{
    while (length > 0 && is_space(*value)) {
        value++;
        length--;
    }
    while (length > 0 && is_space(value[length - 1]))
        length--;
    int bare_hex = (length == 3 || length == 6) && value[0] != '#';
    for (size_t index = 0; bare_hex && index < length; index++) {
        char character = lower(value[index]);
        if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f')))
            bare_hex = 0;
    }
    if (bare_hex) {
        char prefixed[8];
        prefixed[0] = '#';
        memcpy(prefixed + 1, value, length);
        hint_declaration(text, property, prefixed, length + 1);
        return;
    }
    hint_declaration(text, property, value, length);
}

// width="85%" / width="18" / height="10px": a non-negative number, then % or px (or nothing).
static void hint_dimension(HintText *text, const char *property, const char *value, size_t length, int allow_percent)
{
    size_t index = 0;
    while (index < length && is_space(value[index]))
        index++;
    size_t start = index;
    while (index < length && ((value[index] >= '0' && value[index] <= '9') || value[index] == '.'))
        index++;
    if (index == start)
        return;
    char output[48];
    size_t digits = index - start;
    if (digits > 32)
        return;
    memcpy(output, value + start, digits);
    int percent = index < length && value[index] == '%';
    if (percent && !allow_percent)
        return;
    memcpy(output + digits, percent ? "%" : "px", percent ? 1 : 2);
    hint_declaration(text, property, output, digits + (percent ? 1 : 2));
}

static const char *attribute(const Document *document, uint32_t element, const char *name, size_t *length)
{
    return document_attribute(document, element, name, length);
}

// The table an element (a cell, a row) belongs to: the nearest table ancestor.
static uint32_t owning_table(const Document *document, uint32_t element)
{
    uint32_t node = document->nodes[element].parent;
    for (int depth = 0; depth < 4 && node != NODE_NONE && node != DOCUMENT_NODE_INDEX; depth++) {
        if (document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == TAG_TABLE)
            return node;
        node = document->nodes[node].parent;
    }
    return NODE_NONE;
}

static void presentational_hints(const Document *document, uint32_t element, HintText *text)
{
    TagId tag = (TagId)document->nodes[element].tag;
    size_t length;
    const char *value;
    if (document->nodes[element].flags & NODE_FLAG_SVG) {
        // SVG presentation attributes are the same zero-specificity declarations (SVG 2,
        // 6.6), named as the properties. <svg>'s own width/height size its box.
        static const char *const presentation[] = {"fill", "stroke", "stroke-width", "stroke-linecap", "stroke-linejoin", "fill-rule",
                                                   "fill-opacity", "stroke-opacity", "color", "display", "visibility", "opacity"};
        for (size_t index = 0; index < sizeof presentation / sizeof presentation[0]; index++) {
            if ((value = attribute(document, element, presentation[index], &length)))
                hint_declaration(text, presentation[index], value, length);
        }
        if (tag == TAG_SVG) {
            if ((value = attribute(document, element, "width", &length)))
                hint_dimension(text, "width", value, length, 1);
            if ((value = attribute(document, element, "height", &length)))
                hint_dimension(text, "height", value, length, 1);
        }
        return;
    }
    // A document without scripting (#86) shows its noscript: the user-agent sheet's display:none
    // is only right while scripts run, and a hint outweighs it while any author rule still wins.
    if (tag == TAG_NOSCRIPT && document->scripting_disabled)
        hint_declaration(text, "display", "inline", 6);
    int cell = tag == TAG_TD || tag == TAG_TH;
    int row_part = tag == TAG_TR || tag == TAG_THEAD || tag == TAG_TBODY || tag == TAG_TFOOT;
    if (cell || row_part || tag == TAG_TABLE || tag == TAG_BODY) {
        if ((value = attribute(document, element, "bgcolor", &length)))
            hint_color(text, "background-color", value, length);
    }
    if (tag == TAG_BODY && (value = attribute(document, element, "text", &length)))
        hint_color(text, "color", value, length);
    if (cell || tag == TAG_TABLE || tag == TAG_IMG || tag == TAG_HR || tag == TAG_COL || tag == TAG_IFRAME || tag == TAG_CANVAS) {
        if ((value = attribute(document, element, "width", &length)))
            hint_dimension(text, "width", value, length, tag != TAG_CANVAS);
    }
    if (cell || tag == TAG_TR || tag == TAG_TABLE || tag == TAG_IMG || tag == TAG_IFRAME || tag == TAG_CANVAS) {
        if ((value = attribute(document, element, "height", &length)))
            hint_dimension(text, "height", value, length, tag != TAG_CANVAS);
    }
    if (cell || row_part || tag == TAG_DIV || tag == TAG_P || tag == TAG_CAPTION || (tag >= TAG_H1 && tag <= TAG_H6)) {
        if ((value = attribute(document, element, "align", &length))) {
            if (keyword(value, length, "left") || keyword(value, length, "right") || keyword(value, length, "center") ||
                keyword(value, length, "justify"))
                hint_declaration(text, "text-align", value, length);
            else if (keyword(value, length, "middle"))
                hint_declaration(text, "text-align", "center", 6);
        }
    }
    if (cell || row_part) {
        // valign on a row reaches its cells (the cell's own wins).
        value = attribute(document, element, "valign", &length);
        if (!value && cell && document->nodes[element].parent != NODE_NONE)
            value = attribute(document, document->nodes[element].parent, "valign", &length);
        if (value && (keyword(value, length, "top") || keyword(value, length, "middle") || keyword(value, length, "bottom") ||
                      keyword(value, length, "baseline")))
            hint_declaration(text, "vertical-align", value, length);
    }
    if (cell && attribute(document, element, "nowrap", &length))
        hint_declaration(text, "white-space", "nowrap", 6);
    if (tag == TAG_TABLE) {
        if ((value = attribute(document, element, "cellspacing", &length)))
            hint_dimension(text, "border-spacing", value, length, 0);
        if ((value = attribute(document, element, "border", &length))) {
            float width = length ? strtof(value, NULL) : 1;  // a bare "border" means 1
            if (width > 0 && width < 1000) {
                char border[48];
                int written = snprintf(border, sizeof border, "%gpx solid #808080", (double)width);
                hint_declaration(text, "border", border, (size_t)written);
            }
        }
        // align=center, or a table inside <center> / <div align=center>: centered by auto
        // margins (what -webkit-center does for block children).
        uint32_t parent = document->nodes[element].parent;
        size_t parent_length;
        const char *parent_align = parent != NODE_NONE ? attribute(document, parent, "align", &parent_length) : NULL;
        if (((value = attribute(document, element, "align", &length)) && keyword(value, length, "center")) ||
            (parent != NODE_NONE && document->nodes[parent].kind == NODE_ELEMENT &&
             (document->nodes[parent].tag == TAG_CENTER || (parent_align && keyword(parent_align, parent_length, "center")))))
            hint_append(text, "margin-left:auto;margin-right:auto;", 35);
    }
    if (cell) {
        uint32_t table = owning_table(document, element);
        if (table != NODE_NONE) {
            if ((value = attribute(document, table, "cellpadding", &length)))
                hint_dimension(text, "padding", value, length, 1);
            if ((value = attribute(document, table, "border", &length)) && (length == 0 || strtof(value, NULL) > 0))
                hint_append(text, "border:1px solid #808080;", 25);
        }
    }
    if (tag == TAG_IMG && (value = attribute(document, element, "border", &length))) {
        char border[48];
        float width = strtof(value, NULL);
        if (width >= 0 && width < 1000) {
            int written = snprintf(border, sizeof border, "%gpx solid", (double)width);
            hint_declaration(text, "border", border, (size_t)written);
        }
    }
    if (tag == TAG_FONT && document->nodes[element].kind == NODE_ELEMENT) {
        if ((value = attribute(document, element, "color", &length)))
            hint_color(text, "color", value, length);
        if ((value = attribute(document, element, "face", &length)))
            hint_declaration(text, "font-family", value, length);
        if ((value = attribute(document, element, "size", &length)) && length > 0) {
            // size=1..7, or +n / -n from 3: x-small .. xxx-large.
            static const char *const sizes[] = {"10px", "13px", "16px", "18px", "24px", "32px", "48px"};
            int relative = value[0] == '+' || value[0] == '-';
            long number = strtol(value, NULL, 10);
            long index = relative ? 3 + number : number;
            if (index < 1)
                index = 1;
            if (index > 7)
                index = 7;
            hint_declaration(text, "font-size", sizes[index - 1], strlen(sizes[index - 1]));
        }
    }
}

// Style sharing. Two elements with the same parent style, the same matched rules, the same
// presentational-hint text and no style attribute get the same computed style, so the second
// one takes the first one's slot instead of running the cascade again. Siblings in lists,
// tables and navs are mostly like that (wikipedia: 2294 elements, see NOTES.md for how many
// unique styles). The key carries a 64-bit hash of the matched rule list rather than the list
// itself: a collision would hand an element a stranger's style, at odds of about 2^-64 per
// pair. Elements with ::before/::after content never share (their pseudo styles are per
// element). The table is per thread and per style_compute (a generation stamp clears it).
enum { SHARE_TABLE_SIZE = 4096 };

typedef struct ShareEntry {
    uint64_t rules_hash;
    const CustomProperty *parent_customs;
    CustomProperty *customs;
    uint64_t hint_hash;
    uint32_t parent_slot;
    uint32_t rule_count;
    uint32_t slot;
    uint32_t generation;
    uint32_t display_none;
} ShareEntry;

static _Thread_local ShareEntry share_table[SHARE_TABLE_SIZE];
static _Thread_local uint32_t share_generation;

static uint64_t matched_hash(const Matched *matched, uint32_t count)
{
    uint64_t hash = 1469598103934665603ull;
    for (uint32_t index = 0; index < count; index++) {
        hash = (hash ^ (uint64_t)(uintptr_t)matched[index].rule) * 1099511628211ull;
        hash = (hash ^ (hash >> 29)) * 0xBF58476D1CE4E5B9ull;
    }
    return hash;
}

// Returns the slot the element's style went into: a fresh one (*next_slot advanced) or a
// shared one.
static uint32_t compute_element(StyleSet *set, uint32_t element, uint32_t parent_slot, const ComputedStyle *parent_style,
                                CustomProperty *parent_customs, float root_font_size, uint32_t *next_slot)
{
    Document *document = set->document;
    // Static: 24 KB is too much stack for a JNI thread, and style_compute never re-enters.
    static _Thread_local MatchLists matches;
    match_rules(set, element, &matches);
    const Matched *matched = matches.lists[0];
    uint32_t count = matches.counts[0];
    size_t inline_length = 0;
    const char *inline_text = document_attribute(document, element, "style", &inline_length);
    uint32_t inline_first = 0;
    uint32_t inline_count = 0;
    if (inline_text)
        parsed_run(set, inline_text, inline_length, &inline_first, &inline_count);
    char hint_bytes[1024];
    HintText hint_text = {hint_bytes, 0, sizeof hint_bytes};
    hint_bytes[0] = 0;
    presentational_hints(document, element, &hint_text);
    uint32_t hint_first = 0;
    uint32_t hint_count = 0;
    uint64_t hash = hint_text.length ? parsed_run(set, hint_bytes, hint_text.length, &hint_first, &hint_count) : 1;
    uint32_t display_none = (document->nodes[element].flags & NODE_FLAG_DISPLAY_NONE) != 0;
    ShareEntry *share = NULL;
    uint64_t rules_hash = 0;
    if (!inline_text) {
        // ::before/::after rules are in the key too; an element whose pseudo rules produced
        // content is never stored as a representative (below), since pseudos are per element.
        rules_hash = matched_hash(matched, count) ^ (matched_hash(matches.lists[1], matches.counts[1]) * 3) ^
                     (matched_hash(matches.lists[2], matches.counts[2]) * 5) ^ (matched_hash(matches.lists[3], matches.counts[3]) * 7) ^
                     ((uint64_t)matches.counts[1] << 40) ^ ((uint64_t)matches.counts[2] << 50) ^ ((uint64_t)matches.counts[3] << 56);
        uint64_t key = rules_hash ^ ((uint64_t)parent_slot * 0x9E3779B97F4A7C15ull) ^ (hash << 17) ^ display_none;
        share = &share_table[(key ^ (key >> 32)) & (SHARE_TABLE_SIZE - 1)];
        if (share->generation == share_generation && share->rules_hash == rules_hash && share->parent_slot == parent_slot &&
            share->parent_customs == parent_customs && share->hint_hash == hash && share->rule_count == count &&
            share->display_none == display_none) {
            set->customs[element] = share->customs;
            return share->slot;
        }
    }
    uint32_t slot = (*next_slot)++;
    // Both lists live in sheets.declarations, which either parse may have moved.
    const CssDeclaration *inline_declarations = set->sheets.declarations ? &set->sheets.declarations[inline_first] : NULL;
    if (!inline_declarations)
        inline_count = 0;
    Hints hints;
    hints.declarations = set->sheets.declarations ? &set->sheets.declarations[hint_first] : NULL;
    hints.count = hints.declarations ? hint_count : 0;
    CustomProperty *customs = collect_customs(set, matched, count, inline_declarations, inline_count, parent_customs);
    set->customs[element] = customs;
    ComputedStyle *style = &set->styles[slot];
    inherit_from(style, parent_style);
    ApplyContext context = {style, parent_style, {parent_style->font_size, root_font_size, set->environment.width, set->environment.height}, 0, NULL, set, 0};
    context.hints = &hints;
    cascade(set, &context, matched, count, inline_declarations, inline_count, customs);
    // The milestone 3 hook: element.style.display = 'none' still wins (it is script's
    // inline style, kept as a node flag).
    if (display_none)
        style->display = STYLE_DISPLAY_NONE;
    finish_borders(style);
    ShareEntry entry = {rules_hash, parent_customs, customs, hash, parent_slot, count, slot, share_generation, display_none};
    if (style->display == STYLE_DISPLAY_NONE) {
        if (share)
            *share = entry;
        return slot;
    }
    uint32_t pseudos_before = set->pseudo_count;
    // ::before and ::after (which exist only with content), and ::first-letter (pseudo
    // kind 2, no content: layout gives it the first letter of the element's first line).
    for (int after = 0; after < 3; after++) {
        const Matched *pseudo_matched = matches.lists[after + 1];
        uint32_t pseudo_count = matches.counts[after + 1];
        if (pseudo_count == 0)
            continue;
        const char *content = NULL;
        uint32_t content_length = 0;
        if (after < 2 && !content_of(set, pseudo_matched, pseudo_count, customs, &content, &content_length))
            continue;
        // Scratch during the walk (style_compute copies them out at their exact count).
        if (set->pseudo_count == set->pseudo_capacity) {
            uint32_t capacity = set->pseudo_capacity ? set->pseudo_capacity * 2 : 32;
            PseudoStyle *grown = realloc(set->pseudos, (size_t)capacity * sizeof *grown);
            if (!grown)
                continue;
            set->pseudos = grown;
            set->pseudo_capacity = capacity;
        }
        PseudoStyle *pseudo = &set->pseudos[set->pseudo_count++];
        pseudo->element = element;
        pseudo->after = (uint8_t)after;
        pseudo->content = content;
        pseudo->content_length = content_length;
        inherit_from(&pseudo->style, style);
        ApplyContext pseudo_context = {&pseudo->style, style, {style->font_size, root_font_size, set->environment.width, set->environment.height}, 0, NULL, set, 0};
        cascade(set, &pseudo_context, pseudo_matched, pseudo_count, NULL, 0, customs);
        finish_borders(&pseudo->style);
    }
    if (share && set->pseudo_count == pseudos_before)
        *share = entry;
    return slot;
}

static void compute_styles(Document *document, StyleSet *set, const MediaEnvironment *environment, int partial);
static int same_styles_at(StyleSet *set, const MediaEnvironment *environment);

#ifdef BROWSER_TIMING
PhaseTimes phase_times;
#endif

void style_compute(Document *document, const MediaEnvironment *environment)
{
    // Selectors and the cascade read style attribute text: inline style blocks that scripts
    // changed since the last pass are written out once here, not on every write (#113).
    document_style_flush_all(document);
    StyleSet *set = style_set(document);
    if (!set)
        return;
    style_collect_inline_sheets(document);
    int environment_changed = memcmp(&set->environment, environment, sizeof *environment) != 0;
    if (environment_changed && same_styles_at(set, environment)) {
        environment_changed = 0;
        if (!set->styles_stale)
            set->last_restyled = 0;
    }
    if (!set->styles_stale && !set->buckets_stale && !environment_changed)
        return;
    // Only what changed when that is safe: same rules, same environment, a previous result
    // to keep, and no :has() (whose subject is an ancestor of the change).
    int partial = !set->full_restyle && set->dirty_count > 0 && !set->buckets_stale && !environment_changed && set->styles &&
                  !set->has_has_rules && set->slot_valid_count > 0;
#ifdef BROWSER_TIMING
    if (!partial) {
        if (set->buckets_stale || environment_changed || !set->styles) {
            phase_times.full_rules++;
            if (getenv("BROWSER_TIMING_VERBOSE"))
                fprintf(stderr, "full restyle: buckets %d environment %d (%.1f x %.1f @%.2f -> %.1f x %.1f @%.2f) styles %d\n", set->buckets_stale,
                        environment_changed, set->environment.width, set->environment.height, set->environment.resolution,
                        environment->width, environment->height, environment->resolution, set->styles != NULL);
        }
        else if (set->has_has_rules)
            phase_times.full_has++;
        else if (set->full_restyle && set->dirty_count == STYLE_DIRTY_LIMIT)
            phase_times.full_overflow++;
        else
            phase_times.full_marked++;
    }
#endif
    TIMING_START(started);
    TIMING_PHASE_ENTER(TIMING_PHASE_STYLE);
    compute_styles(document, set, environment, partial);
    TIMING_ADD(started, style_ms, style_runs);
    TIMING_PHASE_LEAVE();
    set->dirty_count = 0;
    set->full_restyle = 0;
}

// ---- the restyle walk ------------------------------------------------------------------

// Per-thread scratch of the walk, process lifetime like the style scratch: the ancestor
// filter stack, each node's tree scope, and for a partial restyle the marks and roots.
enum { FILTER_DEPTH = 256, RESTYLE_ROOT_LIMIT = 512 };
static _Thread_local struct {
    uint32_t node;
    AncestorFilter with_self;
} filter_stack[FILTER_DEPTH];
static _Thread_local uint32_t *scope_of;
static _Thread_local uint32_t scope_capacity;
static _Thread_local uint8_t *restyle_mark;
static _Thread_local uint32_t mark_capacity;
static _Thread_local uint32_t restyle_roots[RESTYLE_ROOT_LIMIT];
static _Thread_local uint32_t restyle_root_count;

typedef struct StyleWalk {
    StyleSet *set;
    Document *document;
    const ComputedStyle *initial;  // the root element's parent style
    float *root_font_size;
    uint32_t *next_slot;
    int scoped;                    // the document has shadow roots: track tree scopes
} StyleWalk;

static int grow_pseudos(StyleSet *set)
{
    uint32_t capacity = set->pseudo_capacity ? set->pseudo_capacity * 2 : 32;
    PseudoStyle *grown = realloc(set->pseudos, (size_t)capacity * sizeof *grown);
    if (!grown)
        return -1;
    set->pseudos = grown;
    set->pseudo_capacity = capacity;
    return 0;
}

// The shadow root of the tree node is in, NODE_NONE for the document's tree.
static uint32_t tree_scope(const Document *document, uint32_t node)
{
    while (node != NODE_NONE) {
        uint32_t parent = document->nodes[node].parent;
        if (parent == NODE_NONE)
            return (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT) ? node : NODE_NONE;
        node = parent;
    }
    return NODE_NONE;
}

// Styles root's composed subtree in pre-order (every parent before its children; the whole
// document when root is DOCUMENT_NODE_INDEX). above: the ancestor filter of everything above
// root. The filters ride on a stack by depth: entry n holds the n-th open element and the
// features of it and everything above it; deeper than the stack, no filtering.
static void style_subtree(StyleWalk *walk, uint32_t root, const AncestorFilter *above)
{
    StyleSet *set = walk->set;
    Document *document = walk->document;
    AncestorFilter everything;
    memset(&everything, 0xFF, sizeof everything);
    uint32_t depth = 0;
    uint32_t first = root == DOCUMENT_NODE_INDEX ? document_next_composed(document, DOCUMENT_NODE_INDEX) : root;
    for (uint32_t node = first; node != NODE_NONE; node = document_next_composed_in(document, root, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT)
            continue;
        uint32_t parent = document_composed_parent(document, node);
        set->element_scope = NODE_NONE;
        set->element_shadow_root = NODE_NONE;
        if (walk->scoped) {
            uint32_t tree_parent = document->nodes[node].parent;
            if (node == root)
                scope_of[node] = tree_scope(document, node);
            else if (tree_parent != NODE_NONE && (document->nodes[tree_parent].flags & NODE_FLAG_SHADOW_ROOT))
                scope_of[node] = tree_parent;
            else if (tree_parent != NODE_NONE && document->nodes[tree_parent].kind == NODE_ELEMENT)
                scope_of[node] = scope_of[tree_parent];
            else
                scope_of[node] = NODE_NONE;
            set->element_scope = scope_of[node];
            if (document->nodes[node].flags & NODE_FLAG_SHADOW_HOST)
                set->element_shadow_root = document_shadow_root(document, node);
        }
        while (depth > 0 && filter_stack[depth - 1].node != parent)
            depth--;
        AncestorFilter ancestors = depth == 0 ? *above : filter_stack[depth - 1].with_self;
        if (depth == 0 && node != root && parent != DOCUMENT_NODE_INDEX && parent != NODE_NONE && document->nodes[parent].kind == NODE_ELEMENT)
            ancestors = everything;  // the parent fell off a full stack
        set->ancestors = &ancestors;
        int parent_is_element = parent != NODE_NONE && document->nodes[parent].kind == NODE_ELEMENT;
        const ComputedStyle *parent_style = parent_is_element ? &set->styles[set->slot[parent]] : walk->initial;
        CustomProperty *parent_customs = parent_is_element ? set->customs[parent] : NULL;
        set->slot[node] = compute_element(set, node, parent_is_element ? set->slot[parent] : UINT32_MAX, parent_style, parent_customs,
                                          *walk->root_font_size, walk->next_slot);
        set->last_restyled++;
        if (!parent_is_element)
            *walk->root_font_size = set->styles[set->slot[node]].font_size;  // rem is the root element's font size
        if (depth < FILTER_DEPTH) {
            filter_stack[depth].node = node;
            filter_stack[depth].with_self = ancestors;
            filter_add_element(document, node, &filter_stack[depth].with_self);
            depth++;
        }
    }
}

// Which elements a partial restyle redoes: the composed subtrees of the changed nodes (and
// of their later siblings when sibling combinators exist). They are marked, so the old
// pseudo styles of exactly those elements can be dropped and a root inside another root's
// subtree is walked once. Returns 0, or -1 when only a full restyle will do.
static int plan_restyle(StyleSet *set, Document *document)
{
    restyle_root_count = 0;
    if (mark_capacity < document->node_count) {
        uint8_t *grown = realloc(restyle_mark, document->node_count);
        if (!grown)
            return -1;
        restyle_mark = grown;
        mark_capacity = document->node_count;
    }
    memset(restyle_mark, 0, document->node_count);
    for (uint32_t index = 0; index < set->dirty_count; index++) {
        uint32_t node = set->dirty_nodes[index];
        if (node >= document->node_count)
            continue;
        if (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT)
            node = document_shadow_host(document, node);
        else if (node_kind_has_data(document->nodes[node].kind))
            node = document->nodes[node].parent;
        if (node == DOCUMENT_NODE_INDEX)
            return -1;
        if (node == NODE_NONE || node >= document->node_count || document->nodes[node].kind != NODE_ELEMENT ||
            !document_is_connected(document, node))
            continue;  // detached: styled when it is inserted (which marks again)
        for (uint32_t sibling = node; sibling != NODE_NONE; sibling = set->has_sibling_rules ? document->nodes[sibling].next_sibling : NODE_NONE) {
            if (document->nodes[sibling].kind != NODE_ELEMENT || restyle_mark[sibling])
                continue;
            if (restyle_root_count == RESTYLE_ROOT_LIMIT)
                return -1;
            restyle_roots[restyle_root_count++] = sibling;
            for (uint32_t inside = sibling; inside != NODE_NONE; inside = document_next_composed_in(document, sibling, inside))
                restyle_mark[inside] = 1;
        }
    }
    return 0;
}

// style_compute's work, when something changed.
// compute_styles' per-thread scratch: the styles of a walk before the unique ones go to the
// page arena, the matcher's per-element cache, and the walk's pseudo styles. Grown to the
// largest page the thread has styled; style_release_thread_scratch gives it back when the
// thread is done with pages (the core thread, at browser_destroy).
static _Thread_local ComputedStyle *scratch;
static _Thread_local uint32_t scratch_capacity;
static _Thread_local struct {
    const char **id_value;
    uint32_t *id_length;
    const char **class_value;
    uint32_t *class_length;
    uint32_t *class_first;
    uint32_t *class_count;
    uint32_t *class_hashes;
    uint32_t node_capacity;
    uint32_t hash_capacity;
} selector_scratch;
static _Thread_local PseudoStyle *pseudo_scratch;
static _Thread_local uint32_t pseudo_scratch_capacity;

void style_release_thread_scratch(void)
{
    free(scratch);
    scratch = NULL;
    scratch_capacity = 0;
    free(selector_scratch.id_value);
    free(selector_scratch.id_length);
    free(selector_scratch.class_value);
    free(selector_scratch.class_length);
    free(selector_scratch.class_first);
    free(selector_scratch.class_count);
    free(selector_scratch.class_hashes);
    memset(&selector_scratch, 0, sizeof selector_scratch);
    free(pseudo_scratch);
    pseudo_scratch = NULL;
    pseudo_scratch_capacity = 0;
    free(scope_of);
    scope_of = NULL;
    scope_capacity = 0;
    free(restyle_mark);
    restyle_mark = NULL;
    mark_capacity = 0;
    restyle_root_count = 0;
}

static void compute_styles(Document *document, StyleSet *set, const MediaEnvironment *environment, int partial)
{
    if (set->buckets_stale)
        build_buckets(set);
    set->environment = *environment;
    evaluate_media(set);
    if (grow_per_node(set, document->node_count) != 0)
        return;
    viewport_units_used = 0;
    if (partial && plan_restyle(set, document) != 0)
        partial = 0;
    if (partial && set->custom_arena && set->custom_arena->pushed_bytes > 2 * set->custom_live_bytes + CUSTOM_GARBAGE_SLACK)
        partial = 0;
    uint32_t element_count = 0;
    for (uint32_t node = 0; node < document->node_count; node++)
        element_count += document->nodes[node].kind == NODE_ELEMENT;
    // A partial restyle appends its new styles after the old ones (whose slots the untouched
    // elements keep); the old entries nobody uses any more are garbage until the next full
    // restyle, which happens once they outnumber the elements.
    uint32_t old_count = partial ? set->unique_style_count : 0;
    if (partial && old_count > 2 * element_count + 64) {
        partial = 0;
        old_count = 0;
    }
    uint32_t needed = old_count + element_count;
    // Styles are computed into a per-thread scratch array sized for every element (parents'
    // styles must stay put while children read them), then the unique ones are copied into
    // the page arena at their exact count. One malloc when a page has more elements than any
    // before it on this thread.
    if (needed > scratch_capacity) {
        uint32_t capacity = needed + needed / 4 + 64;
        ComputedStyle *grown = realloc(scratch, (size_t)capacity * sizeof *grown);
        if (!grown)
            return;
        scratch = grown;
        scratch_capacity = capacity;
    }
    if (partial)
        memcpy(scratch, set->styles, (size_t)old_count * sizeof *scratch);
    if (set->styles)
        arena_release(arena_of(set), set->styles);
    set->styles = scratch;
    share_generation++;
    if (share_generation == 0) {
        memset(share_table, 0, sizeof share_table);
        share_generation = 1;
    }
    // The matcher's per-element cache (selector.h): ids, class strings and class-name
    // hashes, read once here instead of once per selector test. Per-thread scratch like the
    // styles: grown to the largest page seen.
    if (document->node_count > selector_scratch.node_capacity) {
        uint32_t capacity = document->node_count + document->node_count / 4 + 64;
        const char **id_value = realloc(selector_scratch.id_value, (size_t)capacity * sizeof *id_value);
        if (id_value)
            selector_scratch.id_value = id_value;
        uint32_t *id_length = realloc(selector_scratch.id_length, (size_t)capacity * sizeof *id_length);
        if (id_length)
            selector_scratch.id_length = id_length;
        const char **class_value = realloc(selector_scratch.class_value, (size_t)capacity * sizeof *class_value);
        if (class_value)
            selector_scratch.class_value = class_value;
        uint32_t *class_length = realloc(selector_scratch.class_length, (size_t)capacity * sizeof *class_length);
        if (class_length)
            selector_scratch.class_length = class_length;
        uint32_t *class_first = realloc(selector_scratch.class_first, (size_t)capacity * sizeof *class_first);
        if (class_first)
            selector_scratch.class_first = class_first;
        uint32_t *class_count = realloc(selector_scratch.class_count, (size_t)capacity * sizeof *class_count);
        if (class_count)
            selector_scratch.class_count = class_count;
        if (!id_value || !id_length || !class_value || !class_length || !class_first || !class_count)
            return;
        selector_scratch.node_capacity = capacity;
    }
    uint32_t hash_count = 0;
    for (uint32_t node = 0; node < document->node_count; node++) {
        selector_scratch.id_value[node] = NULL;
        selector_scratch.id_length[node] = 0;
        selector_scratch.class_value[node] = NULL;
        selector_scratch.class_length[node] = 0;
        selector_scratch.class_first[node] = hash_count;
        selector_scratch.class_count[node] = 0;
        if (document->nodes[node].kind != NODE_ELEMENT)
            continue;
        size_t length;
        selector_scratch.id_value[node] = document_attribute(document, node, "id", &length);
        selector_scratch.id_length[node] = (uint32_t)length;
        const char *classes = document_attribute(document, node, "class", &length);
        selector_scratch.class_value[node] = classes;
        selector_scratch.class_length[node] = (uint32_t)length;
        size_t position = 0;
        while (classes && position < length) {
            while (position < length && is_space(classes[position]))
                position++;
            size_t start = position;
            while (position < length && !is_space(classes[position]))
                position++;
            if (position == start)
                continue;
            if (hash_count == selector_scratch.hash_capacity) {
                uint32_t capacity = selector_scratch.hash_capacity ? selector_scratch.hash_capacity * 2 : 4096;
                uint32_t *grown = realloc(selector_scratch.class_hashes, (size_t)capacity * sizeof *grown);
                if (!grown)
                    return;
                selector_scratch.class_hashes = grown;
                selector_scratch.hash_capacity = capacity;
            }
            selector_scratch.class_hashes[hash_count++] = selector_name_hash(classes + start, position - start);
            selector_scratch.class_count[node]++;
        }
    }
    SelectorCache selector_cache = {selector_scratch.id_value, selector_scratch.id_length, selector_scratch.class_value, selector_scratch.class_length, selector_scratch.class_first,
                                    selector_scratch.class_count, selector_scratch.class_hashes};
    document->selector_cache = &selector_cache;
    // Slots of nodes made since the last compute start empty; a full restyle empties all.
    uint32_t first_unset = partial ? set->slot_valid_count : 0;
    if (first_unset < document->node_count)
        memset(set->slot + first_unset, 0xFF, (size_t)(document->node_count - first_unset) * sizeof *set->slot);
    set->slot_valid_count = document->node_count;
    uint32_t next_slot = old_count;
    // Pseudo styles go to per-thread scratch for the walk, like the element styles.
    PseudoStyle *old_pseudos = set->pseudos;
    uint32_t old_pseudo_count = partial ? set->pseudo_count : 0;
    set->pseudos = pseudo_scratch;
    set->pseudo_capacity = pseudo_scratch_capacity;
    set->pseudo_count = 0;
    ComputedStyle root;
    initial_style(&root);
    float root_font_size = partial ? set->root_font_size : 16;
    StyleWalk walk = {set, document, &root, &root_font_size, &next_slot, 0};
    set->last_restyled = 0;
    // scope_of[node]: the shadow root of the tree node is in (NODE_NONE for the document's),
    // filled in walk order, so a parent's entry is always ready.
    if (document->shadow_count > 0 && scope_capacity < document->node_count) {
        uint32_t *grown = realloc(scope_of, (size_t)document->node_count * sizeof *grown);
        if (grown) {
            scope_of = grown;
            scope_capacity = document->node_count;
        }
    }
    walk.scoped = document->shadow_count > 0 && scope_capacity >= document->node_count;
    AncestorFilter none;
    memset(&none, 0, sizeof none);
    // A full restyle gives every styled element a new chain: the old arena goes after the
    // walk. Elements the walk does not reach (detached ones) get no chain instead of one
    // into freed memory; nothing reads theirs before they are styled again.
    Arena *old_customs = NULL;
    if (!partial) {
        old_customs = set->custom_arena;
        set->custom_arena = NULL;
        memset(set->customs, 0, (size_t)document->node_count * sizeof *set->customs);
    }
    if (!partial) {
        style_subtree(&walk, DOCUMENT_NODE_INDEX, &none);
    } else {
        // Old pseudo styles of elements not being restyled stay.
        for (uint32_t index = 0; index < old_pseudo_count; index++) {
            if (restyle_mark[old_pseudos[index].element])
                continue;
            if (set->pseudo_count == set->pseudo_capacity && grow_pseudos(set) != 0)
                break;
            set->pseudos[set->pseudo_count++] = old_pseudos[index];
        }
        for (uint32_t index = 0; index < restyle_root_count; index++) {
            uint32_t node = restyle_roots[index];
            // Inside another root's subtree: that walk covers it.
            int nested = 0;
            for (uint32_t above = document_composed_parent(document, node); above != NODE_NONE && above != DOCUMENT_NODE_INDEX && !nested;
                 above = document_composed_parent(document, above))
                nested = restyle_mark[above];
            if (nested)
                continue;
            // A root whose parent never got a style (it came into the tree some way that did
            // not mark it) starts from the highest such ancestor instead.
            for (uint32_t parent = document_composed_parent(document, node);
                 parent != NODE_NONE && parent != DOCUMENT_NODE_INDEX && document->nodes[parent].kind == NODE_ELEMENT &&
                 set->slot[parent] == UINT32_MAX;
                 parent = document_composed_parent(document, node))
                node = parent;
            // The ancestor filter of everything above the root, as the full walk's stack
            // would have built it.
            AncestorFilter above_filter;
            memset(&above_filter, 0, sizeof above_filter);
            for (uint32_t above = document_composed_parent(document, node); above != NODE_NONE && above != DOCUMENT_NODE_INDEX;
                 above = document_composed_parent(document, above)) {
                if (document->nodes[above].kind == NODE_ELEMENT)
                    filter_add_element(document, above, &above_filter);
            }
            style_subtree(&walk, node, &above_filter);
        }
    }
    if (old_pseudos && old_pseudos != set->pseudos)
        arena_release(arena_of(set), old_pseudos);
    arena_destroy(old_customs);
    if (!partial)
        set->custom_live_bytes = set->custom_arena ? set->custom_arena->pushed_bytes : 0;
    set->root_font_size = root_font_size;
    set->ancestors = NULL;
    document->selector_cache = NULL;
    ComputedStyle *unique = arena_alloc(arena_of(set), (size_t)(next_slot ? next_slot : 1) * sizeof *unique);
    pseudo_scratch = set->pseudos;
    pseudo_scratch_capacity = set->pseudo_capacity;
    if (!unique) {
        set->styles = NULL;
        set->unique_style_count = 0;
        set->pseudos = NULL;
        set->pseudo_count = 0;
        set->pseudo_capacity = 0;
        return;
    }
    memcpy(unique, scratch, (size_t)next_slot * sizeof *unique);
    PseudoStyle *pseudos = set->pseudo_count ? arena_alloc(arena_of(set), (size_t)set->pseudo_count * sizeof *pseudos) : NULL;
    if (pseudos) {
        // Sorted by (element, after) for style_pseudo's binary search: layout asks for both
        // pseudos of every element it lays out, and a linear scan made that elements x pseudos.
        // The walk's order is tree order, which is node order for a parsed page, so this
        // insertion sort is near linear; scripts' insertions only cost it a little.
        set->first_letter_count = 0;
        for (uint32_t index = 0; index < set->pseudo_count; index++) {
            const PseudoStyle *item = &pseudo_scratch[index];
            set->first_letter_count += item->after == 2;
            uint32_t position = index;
            while (position > 0 && (pseudos[position - 1].element > item->element ||
                                    (pseudos[position - 1].element == item->element && pseudos[position - 1].after > item->after))) {
                pseudos[position] = pseudos[position - 1];
                position--;
            }
            pseudos[position] = *item;
        }
    } else
        set->pseudo_count = 0;
    set->pseudos = pseudos;
    set->pseudo_capacity = set->pseudo_count;
    if (set->pseudo_bits_capacity < document->node_count) {
        uint8_t *grown = arena_resize(arena_of(set), set->pseudo_bits, document->node_count);
        set->pseudo_bits = grown;
        set->pseudo_bits_capacity = grown ? document->node_count : 0;
    }
    if (set->pseudo_bits) {
        memset(set->pseudo_bits, 0, set->pseudo_bits_capacity);
        for (uint32_t index = 0; index < set->pseudo_count; index++) {
            uint32_t element = set->pseudos[index].element;
            if (element < set->pseudo_bits_capacity)
                set->pseudo_bits[element] |= (uint8_t)(1u << set->pseudos[index].after);
        }
    }
    set->styles = unique;
    set->unique_style_count = next_slot;
    set->styles_stale = 0;
    // A partial pass saw only part of the page: what it found joins what the full one did.
    set->viewport_dependent = (uint8_t)(viewport_units_used | (partial ? set->viewport_dependent : 0));
}

// A new viewport (a window resize, a rotation) with the same media query results and no value
// that read a viewport unit gives every element the style it has: only the environment moves.
// Evaluates the queries at the new environment and keeps it when they all agree; otherwise
// puts the old one back for the full compute that follows. A drag-resize was a full restyle per
// step (#128: 6.4 of 9.2 ms a step on mobile Wikipedia, 8.5 of 14.3 on desktop).
static int same_styles_at(StyleSet *set, const MediaEnvironment *environment)
{
    int sides = (environment->width != set->environment.width ? VIEWPORT_WIDTH : 0) | (environment->height != set->environment.height ? VIEWPORT_HEIGHT : 0);
    if ((set->viewport_dependent & sides) || !set->styles || set->buckets_stale || !set->media_results[0] || !set->media_results[1])
        return 0;
    const CssStyle *sheet_sets[2] = {style_user_agent(), &set->sheets};
    uint32_t counts[2] = {sheet_sets[0]->media_count, sheet_sets[1]->media_count};
    uint8_t stack_copy[512];
    size_t needed = (size_t)counts[0] + counts[1] + 2;
    uint8_t *old = needed <= sizeof stack_copy ? stack_copy : malloc(needed);
    if (!old)
        return 0;
    memcpy(old, set->media_results[0], counts[0] + 1);
    memcpy(old + counts[0] + 1, set->media_results[1], counts[1] + 1);
    MediaEnvironment previous = set->environment;
    set->environment = *environment;
    evaluate_media(set);
    int same = memcmp(old, set->media_results[0], counts[0]) == 0 && memcmp(old + counts[0] + 1, set->media_results[1], counts[1]) == 0;
    if (!same) {
        set->environment = previous;
        memcpy(set->media_results[0], old, counts[0] + 1);
        memcpy(set->media_results[1], old + counts[0] + 1, counts[1] + 1);
    }
    if (old != stack_copy)
        free(old);
    return same;
}

uint32_t style_last_restyled(const Document *document)
{
    return document->style ? document->style->last_restyled : 0;
}

uint32_t style_unique_count(const Document *document)
{
    return document->style ? document->style->unique_style_count : 0;
}

const ComputedStyle *style_of(const Document *document, uint32_t node)
{
    const StyleSet *set = document->style;
    // Slots past slot_valid_count belong to nodes made since the last compute (a detached
    // createElement does not make styles stale): never written, so not read.
    if (!set || !set->styles || !set->slot || node >= document->node_count || node >= set->slot_valid_count)
        return NULL;
    if (document->nodes[node].kind != NODE_ELEMENT) {
        node = document_composed_parent(document, node);
        if (node == NODE_NONE || node >= set->slot_valid_count || document->nodes[node].kind != NODE_ELEMENT)
            return NULL;
    }
    return set->slot[node] == UINT32_MAX ? NULL : &set->styles[set->slot[node]];
}

const ComputedStyle *style_pseudo_walk(const Document *document, uint32_t element, int after, uint32_t *cursor, const char **content,
                                       size_t *content_length)
{
    const StyleSet *set = document->style;
    if (!set || !set->pseudos)
        return NULL;
    uint64_t wanted = (uint64_t)element << 2 | (uint64_t)after;
    // In document order the next wanted pseudo is at or a little past the cursor. When the
    // walk is not in node order (a tree scripts built), the entry before the cursor is not
    // below the wanted key: then search.
    int ordered = *cursor == 0 || ((uint64_t)set->pseudos[*cursor - 1].element << 2 | set->pseudos[*cursor - 1].after) < wanted;
    for (uint32_t index = *cursor; ordered && index < set->pseudo_count && index < *cursor + 8; index++) {
        const PseudoStyle *pseudo = &set->pseudos[index];
        uint64_t key = (uint64_t)pseudo->element << 2 | pseudo->after;
        if (key == wanted) {
            *cursor = index + 1;
            *content = pseudo->content;
            *content_length = pseudo->content_length;
            return &pseudo->style;
        }
        if (key > wanted)
            return NULL;  // none for this element: the cursor stays for the next one
    }
    const ComputedStyle *found = style_pseudo(document, element, after, content, content_length);
    if (found)
        *cursor = (uint32_t)((const PseudoStyle *)((const char *)found - offsetof(PseudoStyle, style)) - set->pseudos) + 1;
    return found;
}

int style_uses_counters(const Document *document)
{
    return document->style && document->style->uses_counters;
}

int style_has_first_letter(const Document *document)
{
    return document->style && document->style->pseudos && document->style->first_letter_count > 0;
}

const ComputedStyle *style_pseudo(const Document *document, uint32_t element, int after, const char **content, size_t *content_length)
{
    const StyleSet *set = document->style;
    if (!set)
        return NULL;
    // Nodes made after the last compute are past the bits: they take the search.
    if (set->pseudo_bits && element < set->pseudo_bits_capacity && !(set->pseudo_bits[element] & (1u << after)))
        return NULL;
    uint32_t low = 0;
    uint32_t high = set->pseudo_count;
    uint64_t wanted = (uint64_t)element << 2 | (uint64_t)after;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        const PseudoStyle *pseudo = &set->pseudos[middle];
        uint64_t key = (uint64_t)pseudo->element << 2 | pseudo->after;
        if (key == wanted) {
            *content = pseudo->content;
            *content_length = pseudo->content_length;
            return &pseudo->style;
        }
        if (key < wanted)
            low = middle + 1;
        else
            high = middle;
    }
    return NULL;
}

// ---- getComputedStyle ----------------------------------------------------------------------------

static void color_text(uint32_t argb, char *output, size_t capacity)
{
    uint32_t alpha = argb >> 24;
    if (alpha == 255)
        snprintf(output, capacity, "rgb(%u, %u, %u)", (argb >> 16) & 255, (argb >> 8) & 255, argb & 255);
    else
        snprintf(output, capacity, "rgba(%u, %u, %u, %g)", (argb >> 16) & 255, (argb >> 8) & 255, argb & 255, alpha / 255.0);
}

static void length_text(const Length *length, char *output, size_t capacity)
{
    if (length->kind == LENGTH_AUTO)
        snprintf(output, capacity, "auto");
    else if (length->kind == LENGTH_NONE)
        snprintf(output, capacity, "none");
    else if (length->percent != 0 && length->px == 0)
        snprintf(output, capacity, "%g%%", length->percent);
    else if (length->percent != 0)
        snprintf(output, capacity, "calc(%g%% + %gpx)", length->percent, length->px);
    else
        snprintf(output, capacity, "%gpx", length->px);
}

int style_value_text(const ComputedStyle *style, CssProperty property, char *output, size_t capacity)
{
    static const char *const displays[] = {"inline", "block", "inline-block", "list-item", "flex", "inline-flex", "none", "table-row", "table-cell", "table",
                                           "table-row-group", "inline-table", "table-header-group", "table-footer-group", "table-caption",
                                           "table-column", "table-column-group"};
    static const char *const positions[] = {"static", "relative", "absolute", "fixed", "sticky"};
    static const char *const aligns[] = {"start", "left", "right", "center", "justify"};
    switch (property) {
    case CSS_DISPLAY:
        snprintf(output, capacity, "%s", displays[style->display]);
        return 1;
    case CSS_VISIBILITY:
        snprintf(output, capacity, "%s", style->visible ? "visible" : "hidden");
        return 1;
    case CSS_POINTER_EVENTS:
        snprintf(output, capacity, "%s", style->pointer_events_none ? "none" : "auto");
        return 1;
    case CSS_WHITE_SPACE: {
        static const char *const spaces[] = {"normal", "nowrap", "pre", "pre-wrap", "pre-line"};
        snprintf(output, capacity, "%s", spaces[style->white_space]);
        return 1;
    }
    case CSS_COLOR:
        color_text(style->color, output, capacity);
        return 1;
    case CSS_BACKGROUND_COLOR:
        color_text(style->background_color, output, capacity);
        return 1;
    case CSS_FONT_SIZE:
        snprintf(output, capacity, "%gpx", style->font_size);
        return 1;
    case CSS_FONT_WEIGHT:
        snprintf(output, capacity, "%u", style->font_weight);
        return 1;
    case CSS_FONT_STYLE:
        snprintf(output, capacity, "%s", style->italic ? "italic" : "normal");
        return 1;
    case CSS_POSITION:
        snprintf(output, capacity, "%s", positions[style->position]);
        return 1;
    case CSS_TEXT_ALIGN:
        snprintf(output, capacity, "%s", aligns[style->text_align]);
        return 1;
    case CSS_OPACITY:
        snprintf(output, capacity, "%g", style->opacity);
        return 1;
    case CSS_WIDTH:
        length_text(&style->width, output, capacity);
        return 1;
    case CSS_HEIGHT:
        length_text(&style->height, output, capacity);
        return 1;
    case CSS_MARGIN_TOP:
    case CSS_MARGIN_RIGHT:
    case CSS_MARGIN_BOTTOM:
    case CSS_MARGIN_LEFT:
        length_text(&style->margin[property - CSS_MARGIN_TOP], output, capacity);
        return 1;
    case CSS_PADDING_TOP:
    case CSS_PADDING_RIGHT:
    case CSS_PADDING_BOTTOM:
    case CSS_PADDING_LEFT:
        length_text(&style->padding[property - CSS_PADDING_TOP], output, capacity);
        return 1;
    case CSS_BORDER_TOP_WIDTH:
    case CSS_BORDER_RIGHT_WIDTH:
    case CSS_BORDER_BOTTOM_WIDTH:
    case CSS_BORDER_LEFT_WIDTH:
        snprintf(output, capacity, "%gpx", style->border_width[property - CSS_BORDER_TOP_WIDTH]);
        return 1;
    case CSS_BOX_SIZING:
        snprintf(output, capacity, "%s", style->border_box ? "border-box" : "content-box");
        return 1;
    case CSS_LINE_HEIGHT:
        if (style->line_height < 0)
            snprintf(output, capacity, "normal");
        else
            snprintf(output, capacity, "%gpx", style->line_height);
        return 1;
    default:
        return 0;
    }
}
