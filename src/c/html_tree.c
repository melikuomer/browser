// Tree builder: tokens in, a Document out, following the WHATWG tree construction stage
// (milestone 9, measured against html5lib-tests: tests/html5lib.py). Insertion modes,
// the stack of open elements with its scopes, the list of active formatting elements with
// reconstruction and the adoption agency algorithm, foster parenting for content that
// lands directly in tables, implied tbody/tr/colgroup, select, template contents (a
// template's children ARE its content here; dom.h document_next_queryable keeps them out
// of queries), frameset, foreign content (svg and math with their case fixes and
// integration points), quirks mode from the DOCTYPE, and fragment parsing with a context
// element (innerHTML).
//
// The scripting flag is on unless the page is parsed for a site with JavaScript off (#86,
// html_parse_without_scripting): then noscript is ordinary content, in head through the "in
// head noscript" mode. No script runs while parsing either way (there is no
// document.write); the tokenizer's raw text states are set from here (html_tokenizer.h:
// standalone).
//
// Depth: at DOM_MAXIMUM_DEPTH open elements, the deepest one is closed before the next
// element goes in, so the tree never gets deeper than the cap (see dom.h).
//
// Lifetime: the builder is page-load scratch in the tokenizer's arena, gone when the
// parse returns; only the Document survives.
#include <stdlib.h>
#include <string.h>

#include "dom.h"
#include "html_tokenizer.h"

typedef enum InsertionMode {
    MODE_INITIAL,
    MODE_BEFORE_HTML,
    MODE_BEFORE_HEAD,
    MODE_IN_HEAD,
    MODE_IN_HEAD_NOSCRIPT,
    MODE_AFTER_HEAD,
    MODE_IN_BODY,
    MODE_TEXT,
    MODE_IN_TABLE,
    MODE_IN_CAPTION,
    MODE_IN_COLUMN_GROUP,
    MODE_IN_TABLE_BODY,
    MODE_IN_ROW,
    MODE_IN_CELL,
    MODE_IN_TEMPLATE,
    MODE_AFTER_BODY,
    MODE_IN_FRAMESET,
    MODE_AFTER_FRAMESET,
    MODE_AFTER_AFTER_BODY,
    MODE_AFTER_AFTER_FRAMESET,
} InsertionMode;

typedef enum Namespace { NAMESPACE_HTML = 0, NAMESPACE_SVG, NAMESPACE_MATHML } Namespace;

typedef enum Scope { SCOPE_DEFAULT, SCOPE_LIST_ITEM, SCOPE_BUTTON, SCOPE_TABLE, SCOPE_SELECT } Scope;

#define FORMATTING_MARKER (UINT32_MAX - 1)
#define FORMATTING_LIMIT 1024
#define TEMPLATE_MODE_LIMIT 256

typedef struct TreeBuilder {
    Document *document;
    HtmlTokenizer *tokenizer;
    InsertionMode mode;
    InsertionMode original_mode;
    // The stack of open elements, bottom (html) first. Fixed size because of the depth cap.
    uint32_t open[DOM_MAXIMUM_DEPTH + 1];
    uint32_t open_count;
    // Active formatting elements: element indexes, FORMATTING_MARKER for markers.
    uint32_t formatting[FORMATTING_LIMIT];
    uint32_t formatting_count;
    InsertionMode template_modes[TEMPLATE_MODE_LIMIT];
    uint32_t template_mode_count;
    uint32_t head;
    uint32_t form;
    int frameset_ok;
    int scripting;  // the scripting flag: 1 unless the page's site has JavaScript off
    int foster_parenting;
    int quirks;
    // A newline right after <pre>, <listing> or <textarea> is not content: set to 2 by the
    // start tag, counted down once per token, so it covers exactly the next token.
    int skip_next_newline;
    // Fragment parsing: the context element (in this document, never inserted), or
    // NODE_NONE for a whole document.
    uint32_t context;
    // What stands in for the Document node: DOCUMENT_NODE_INDEX, or for a fragment parsed
    // straight into a live page (html_parse_fragment_into) a detached holder node, so
    // nothing the parse makes is ever attached to the page's own Document node.
    uint32_t root;
    // A <selectedcontent> was inserted: the end of the parse copies the selected option in.
    int saw_selectedcontent;
    // The document came as application/xhtml+xml (xhtml_parse): "<div/>" closes the div.
    int xhtml;
} TreeBuilder;

// ---- names -------------------------------------------------------------------------------

static int bytes_equal(const char *bytes, size_t length, const char *word)
{
    size_t word_length = strlen(word);
    return length == word_length && memcmp(bytes, word, length) == 0;
}

static int is_whitespace(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\f' || character == '\r';
}

// One of the space-separated words in list.
static int name_in(const char *name, size_t length, const char *list)
{
    const char *at = list;
    for (;;) {
        const char *end = strchr(at, ' ');
        size_t word_length = end ? (size_t)(end - at) : strlen(at);
        if (word_length == length && memcmp(at, name, length) == 0)
            return 1;
        if (!end)
            return 0;
        at = end + 1;
    }
}

static int token_is(const Token *token, const char *name)
{
    return bytes_equal(token->data, token->length, name);
}

static int token_in(const Token *token, const char *list)
{
    return name_in(token->data, token->length, list);
}

static Namespace node_namespace(const TreeBuilder *builder, uint32_t node)
{
    uint8_t flags = builder->document->nodes[node].flags;
    if (flags & NODE_FLAG_SVG)
        return NAMESPACE_SVG;
    if (flags & NODE_FLAG_MATHML)
        return NAMESPACE_MATHML;
    return NAMESPACE_HTML;
}

static int is_element(const TreeBuilder *builder, uint32_t node)
{
    return node < builder->document->node_count && builder->document->nodes[node].kind == NODE_ELEMENT;
}

static int is_html(const TreeBuilder *builder, uint32_t node)
{
    return is_element(builder, node) && node_namespace(builder, node) == NAMESPACE_HTML;
}

// An HTML element with this TagId (not a foreign one that shares it, like svg <a>).
static int node_is(const TreeBuilder *builder, uint32_t node, TagId tag)
{
    return is_html(builder, node) && builder->document->nodes[node].tag == tag;
}

// An element in namespace ns whose local name is one of the words in list.
static int node_in_namespace(const TreeBuilder *builder, uint32_t node, Namespace ns, const char *list)
{
    if (!is_element(builder, node) || node_namespace(builder, node) != ns)
        return 0;
    size_t length;
    const char *local = document_element_name(builder->document, node, &length);
    return name_in(local, length, list);
}

static int node_in(const TreeBuilder *builder, uint32_t node, const char *list)
{
    return node_in_namespace(builder, node, NAMESPACE_HTML, list);
}

static int node_named(const TreeBuilder *builder, uint32_t node, const char *name)
{
    if (!is_html(builder, node))
        return 0;
    size_t length;
    const char *local = document_element_name(builder->document, node, &length);
    return bytes_equal(local, length, name);
}

// An HTML element with the token's tag name.
static int same_name(const TreeBuilder *builder, uint32_t node, const Token *token)
{
    if (!is_html(builder, node))
        return 0;
    size_t length;
    const char *local = document_element_name(builder->document, node, &length);
    return length == token->length && memcmp(local, token->data, length) == 0;
}

// The element's TagId when it is an HTML element; TAG_COUNT for foreign elements and
// anything that is not an element. The hot predicates below switch on it: string lists
// cost a strchr per word, and a start tag used to walk ~150 of them (m9 measured the
// tree builder at +50 % parse time before this).
static TagId html_tag(const TreeBuilder *builder, uint32_t node)
{
    if (node >= builder->document->node_count)
        return TAG_COUNT;
    const Node *element = &builder->document->nodes[node];
    if (element->kind != NODE_ELEMENT || (element->flags & (NODE_FLAG_SVG | NODE_FLAG_MATHML)))
        return TAG_COUNT;
    return (TagId)element->tag;
}

static int is_special_tag(TagId tag)
{
    switch (tag) {
    case TAG_ADDRESS: case TAG_APPLET: case TAG_AREA: case TAG_ARTICLE: case TAG_ASIDE: case TAG_BASE: case TAG_BASEFONT:
    case TAG_BGSOUND: case TAG_BLOCKQUOTE: case TAG_BODY: case TAG_BR: case TAG_BUTTON: case TAG_CAPTION: case TAG_CENTER:
    case TAG_COL: case TAG_COLGROUP: case TAG_DD: case TAG_DETAILS: case TAG_DIR: case TAG_DIV: case TAG_DL: case TAG_DT:
    case TAG_EMBED: case TAG_FIELDSET: case TAG_FIGCAPTION: case TAG_FIGURE: case TAG_FOOTER: case TAG_FORM: case TAG_FRAME:
    case TAG_FRAMESET: case TAG_H1: case TAG_H2: case TAG_H3: case TAG_H4: case TAG_H5: case TAG_H6: case TAG_HEAD:
    case TAG_HEADER: case TAG_HGROUP: case TAG_HR: case TAG_HTML: case TAG_IFRAME: case TAG_IMG: case TAG_INPUT: case TAG_KEYGEN:
    case TAG_LI: case TAG_LINK: case TAG_LISTING: case TAG_MAIN: case TAG_MARQUEE: case TAG_MENU: case TAG_META: case TAG_NAV:
    case TAG_NOEMBED: case TAG_NOFRAMES: case TAG_NOSCRIPT: case TAG_OBJECT: case TAG_OL: case TAG_P: case TAG_PARAM:
    case TAG_PLAINTEXT: case TAG_PRE: case TAG_SCRIPT: case TAG_SEARCH: case TAG_SECTION: case TAG_SELECT: case TAG_SOURCE:
    case TAG_STYLE: case TAG_SUMMARY: case TAG_TABLE: case TAG_TBODY: case TAG_TD: case TAG_TEMPLATE: case TAG_TEXTAREA:
    case TAG_TFOOT: case TAG_TH: case TAG_THEAD: case TAG_TITLE: case TAG_TR: case TAG_TRACK: case TAG_UL: case TAG_WBR: case TAG_XMP:
        return 1;
    default:
        return 0;
    }
}

static int is_special(const TreeBuilder *builder, uint32_t node)
{
    TagId tag = html_tag(builder, node);
    if (tag != TAG_COUNT)
        return is_special_tag(tag);
    return node_in_namespace(builder, node, NAMESPACE_MATHML, "mi mo mn ms mtext annotation-xml") ||
           node_in_namespace(builder, node, NAMESPACE_SVG, "foreignObject desc title");
}

static int is_heading_tag(TagId tag)
{
    return tag == TAG_H1 || tag == TAG_H2 || tag == TAG_H3 || tag == TAG_H4 || tag == TAG_H5 || tag == TAG_H6;
}

static int is_heading_node(const TreeBuilder *builder, uint32_t node)
{
    return is_heading_tag(html_tag(builder, node));
}

// ---- the stack of open elements ----------------------------------------------------------

static uint32_t current_node(const TreeBuilder *builder)
{
    return builder->open_count ? builder->open[builder->open_count - 1] : NODE_NONE;
}

// The context element stands in for the root when only the root is open (fragments).
static uint32_t adjusted_current_node(const TreeBuilder *builder)
{
    if (builder->context != NODE_NONE && builder->open_count == 1)
        return builder->context;
    return current_node(builder);
}

static void push(TreeBuilder *builder, uint32_t node)
{
    if (builder->open_count < DOM_MAXIMUM_DEPTH)
        builder->open[builder->open_count++] = node;
}

static void pop(TreeBuilder *builder)
{
    if (builder->open_count > 0)
        builder->open_count--;
}

static int64_t stack_index(const TreeBuilder *builder, uint32_t node)
{
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        if (builder->open[index] == node)
            return index;
    }
    return -1;
}

static void remove_from_stack(TreeBuilder *builder, uint32_t node)
{
    int64_t index = stack_index(builder, node);
    if (index < 0)
        return;
    memmove(&builder->open[index], &builder->open[index + 1], (builder->open_count - (uint32_t)index - 1) * sizeof builder->open[0]);
    builder->open_count--;
}

// Pops until an HTML element with this tag has been popped.
static void pop_until(TreeBuilder *builder, TagId tag)
{
    while (builder->open_count > 0) {
        uint32_t node = current_node(builder);
        pop(builder);
        if (html_tag(builder, node) == tag)
            return;
    }
}

static int scope_boundary(const TreeBuilder *builder, uint32_t node, Scope scope)
{
    TagId tag = html_tag(builder, node);
    if (scope == SCOPE_SELECT)
        return tag != TAG_OPTGROUP && tag != TAG_OPTION;
    if (scope == SCOPE_TABLE)
        return tag == TAG_HTML || tag == TAG_TABLE || tag == TAG_TEMPLATE;
    switch (tag) {
    // select joined the list with the 2025 select parsing change: a formatting end tag
    // inside a select no longer reaches (and restructures around) elements outside it.
    case TAG_APPLET: case TAG_CAPTION: case TAG_HTML: case TAG_TABLE: case TAG_TD: case TAG_TH: case TAG_MARQUEE:
    case TAG_OBJECT: case TAG_SELECT: case TAG_TEMPLATE:
        return 1;
    case TAG_OL: case TAG_UL:
        return scope == SCOPE_LIST_ITEM;
    case TAG_BUTTON:
        return scope == SCOPE_BUTTON;
    case TAG_COUNT:
        return node_in_namespace(builder, node, NAMESPACE_MATHML, "mi mo mn ms mtext annotation-xml") ||
               node_in_namespace(builder, node, NAMESPACE_SVG, "foreignObject desc title");
    default:
        return 0;
    }
}

// An HTML element with this tag in the given scope: its stack index, or -1.
static int64_t in_scope(const TreeBuilder *builder, TagId tag, Scope scope)
{
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        uint32_t node = builder->open[index];
        if (html_tag(builder, node) == tag)
            return index;
        if (scope_boundary(builder, node, scope))
            return -1;
    }
    return -1;
}

static int node_in_scope(const TreeBuilder *builder, uint32_t target, Scope scope)
{
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        uint32_t node = builder->open[index];
        if (node == target)
            return 1;
        if (scope_boundary(builder, node, scope))
            return 0;
    }
    return 0;
}

static int heading_in_scope(const TreeBuilder *builder)
{
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        uint32_t node = builder->open[index];
        if (is_heading_node(builder, node))
            return 1;
        if (scope_boundary(builder, node, SCOPE_DEFAULT))
            return 0;
    }
    return 0;
}

static int has_open(const TreeBuilder *builder, TagId tag)
{
    for (uint32_t index = 0; index < builder->open_count; index++) {
        if (node_is(builder, builder->open[index], tag))
            return 1;
    }
    return 0;
}

static int is_implied_end_tag(TagId tag)
{
    switch (tag) {
    case TAG_DD: case TAG_DT: case TAG_LI: case TAG_OPTGROUP: case TAG_OPTION: case TAG_P: case TAG_RB: case TAG_RP: case TAG_RT: case TAG_RTC:
        return 1;
    default:
        return 0;
    }
}

// except: a tag that stops it, or TAG_COUNT for none.
static void generate_implied_end_tags(TreeBuilder *builder, TagId except)
{
    while (builder->open_count > 0) {
        TagId tag = html_tag(builder, current_node(builder));
        if (!is_implied_end_tag(tag) || tag == except)
            return;
        pop(builder);
    }
}

static void generate_all_implied_end_tags(TreeBuilder *builder)
{
    while (builder->open_count > 0) {
        TagId tag = html_tag(builder, current_node(builder));
        if (!is_implied_end_tag(tag) && tag != TAG_CAPTION && tag != TAG_COLGROUP && tag != TAG_TBODY && tag != TAG_TD && tag != TAG_TFOOT &&
            tag != TAG_TH && tag != TAG_THEAD && tag != TAG_TR)
            return;
        pop(builder);
    }
}


// ---- making nodes ------------------------------------------------------------------------

static const char *const svg_tag_fixes[][2] = {
    {"altglyph", "altGlyph"}, {"altglyphdef", "altGlyphDef"}, {"altglyphitem", "altGlyphItem"}, {"animatecolor", "animateColor"},
    {"animatemotion", "animateMotion"}, {"animatetransform", "animateTransform"}, {"clippath", "clipPath"}, {"feblend", "feBlend"},
    {"fecolormatrix", "feColorMatrix"}, {"fecomponenttransfer", "feComponentTransfer"}, {"fecomposite", "feComposite"},
    {"feconvolvematrix", "feConvolveMatrix"}, {"fediffuselighting", "feDiffuseLighting"}, {"fedisplacementmap", "feDisplacementMap"},
    {"fedistantlight", "feDistantLight"}, {"fedropshadow", "feDropShadow"}, {"feflood", "feFlood"}, {"fefunca", "feFuncA"},
    {"fefuncb", "feFuncB"}, {"fefuncg", "feFuncG"}, {"fefuncr", "feFuncR"}, {"fegaussianblur", "feGaussianBlur"}, {"feimage", "feImage"},
    {"femerge", "feMerge"}, {"femergenode", "feMergeNode"}, {"femorphology", "feMorphology"}, {"feoffset", "feOffset"},
    {"fepointlight", "fePointLight"}, {"fespecularlighting", "feSpecularLighting"}, {"fespotlight", "feSpotLight"}, {"fetile", "feTile"},
    {"feturbulence", "feTurbulence"}, {"foreignobject", "foreignObject"}, {"glyphref", "glyphRef"}, {"lineargradient", "linearGradient"},
    {"radialgradient", "radialGradient"}, {"textpath", "textPath"},
};

static const char *const svg_attribute_fixes[][2] = {
    {"attributename", "attributeName"}, {"attributetype", "attributeType"}, {"basefrequency", "baseFrequency"},
    {"baseprofile", "baseProfile"}, {"calcmode", "calcMode"}, {"clippathunits", "clipPathUnits"}, {"diffuseconstant", "diffuseConstant"},
    {"edgemode", "edgeMode"}, {"filterunits", "filterUnits"}, {"glyphref", "glyphRef"}, {"gradienttransform", "gradientTransform"},
    {"gradientunits", "gradientUnits"}, {"kernelmatrix", "kernelMatrix"}, {"kernelunitlength", "kernelUnitLength"},
    {"keypoints", "keyPoints"}, {"keysplines", "keySplines"}, {"keytimes", "keyTimes"}, {"lengthadjust", "lengthAdjust"},
    {"limitingconeangle", "limitingConeAngle"}, {"markerheight", "markerHeight"}, {"markerunits", "markerUnits"},
    {"markerwidth", "markerWidth"}, {"maskcontentunits", "maskContentUnits"}, {"maskunits", "maskUnits"}, {"numoctaves", "numOctaves"},
    {"pathlength", "pathLength"}, {"patterncontentunits", "patternContentUnits"}, {"patterntransform", "patternTransform"},
    {"patternunits", "patternUnits"}, {"pointsatx", "pointsAtX"}, {"pointsaty", "pointsAtY"}, {"pointsatz", "pointsAtZ"},
    {"preservealpha", "preserveAlpha"}, {"preserveaspectratio", "preserveAspectRatio"}, {"primitiveunits", "primitiveUnits"},
    {"refx", "refX"}, {"refy", "refY"}, {"repeatcount", "repeatCount"}, {"repeatdur", "repeatDur"},
    {"requiredextensions", "requiredExtensions"}, {"requiredfeatures", "requiredFeatures"}, {"specularconstant", "specularConstant"},
    {"specularexponent", "specularExponent"}, {"spreadmethod", "spreadMethod"}, {"startoffset", "startOffset"},
    {"stddeviation", "stdDeviation"}, {"stitchtiles", "stitchTiles"}, {"surfacescale", "surfaceScale"},
    {"systemlanguage", "systemLanguage"}, {"tablevalues", "tableValues"}, {"targetx", "targetX"}, {"targety", "targetY"},
    {"textlength", "textLength"}, {"viewbox", "viewBox"}, {"viewtarget", "viewTarget"}, {"xchannelselector", "xChannelSelector"},
    {"ychannelselector", "yChannelSelector"}, {"zoomandpan", "zoomAndPan"},
};

static const char *fixed_name(const char *const table[][2], size_t count, const char *name, size_t length)
{
    for (size_t index = 0; index < count; index++) {
        if (bytes_equal(name, length, table[index][0]))
            return table[index][1];
    }
    return NULL;
}

static void store_attributes(Document *document, uint32_t node, const Token *token, Namespace ns)
{
    if (!token || token->attribute_count == 0)
        return;
    if (document->attribute_count > UINT32_MAX / 2 - token->attribute_count) {
        document->out_of_memory = 1;
        return;
    }
    uint32_t needed = document->attribute_count + token->attribute_count;
    if (needed > document->attribute_capacity) {
        uint32_t capacity = document->attribute_capacity ? document->attribute_capacity : 64;
        while (capacity < needed)
            capacity *= 2;
        Attribute *grown = arena_resize(document->arena, document->attributes, (size_t)capacity * sizeof *grown);
        if (!grown) {
            document->out_of_memory = 1;
            return;
        }
        document->attributes = grown;
        document->attribute_capacity = capacity;
    }
    uint32_t first = document->attribute_count;
    for (uint32_t index = 0; index < token->attribute_count; index++) {
        const TokenAttribute *source = &token->attributes[index];
        const char *name = token->buffer + source->name_offset;
        size_t name_length = source->name_length;
        const char *fixed = NULL;
        if (ns == NAMESPACE_SVG)
            fixed = fixed_name(svg_attribute_fixes, sizeof svg_attribute_fixes / sizeof svg_attribute_fixes[0], name, name_length);
        else if (ns == NAMESPACE_MATHML && bytes_equal(name, name_length, "definitionurl"))
            fixed = "definitionURL";
        if (fixed) {
            name = fixed;
            name_length = strlen(fixed);
        }
        uint32_t name_offset = document_store_string(document, name, name_length);
        uint32_t value_offset = document_store_string(document, token->buffer + source->value_offset, source->value_length);
        if (name_offset == UINT32_MAX || value_offset == UINT32_MAX)
            break;
        Attribute *attribute = &document->attributes[document->attribute_count];
        attribute->name_offset = name_offset;
        attribute->name_length = (uint32_t)name_length;
        attribute->value_offset = value_offset;
        attribute->value_length = source->value_length;
        document->attribute_count++;
    }
    document->nodes[node].first_attribute = first;
    document->nodes[node].attribute_count = document->attribute_count - first;
}

// An element for the token in namespace ns. HTML names that are TagIds are named by
// tag_name(); others spend pool bytes. SVG keeps the spec's camelCase names and gets
// NODE_FLAG_SVG; <svg> itself is TAG_SVG, and svg <a>/<script>/<style> keep those TagIds
// (links, scripts and sheets inside SVG work as the HTML ones do here); everything else
// foreign is TAG_UNKNOWN, so an svg <title> never becomes the page title.
static uint32_t create_element(TreeBuilder *builder, const Token *token, Namespace ns, const char *name, size_t length)
{
    Document *document = builder->document;
    TagId tag = TAG_UNKNOWN;
    if (ns == NAMESPACE_HTML) {
        // The run loop looked the token's tag up already (the common case).
        tag = token && name == token->data ? (TagId)token->tag : tag_lookup(name, length);
    } else if (ns == NAMESPACE_SVG) {
        const char *fixed = fixed_name(svg_tag_fixes, sizeof svg_tag_fixes / sizeof svg_tag_fixes[0], name, length);
        if (fixed) {
            name = fixed;
            length = strlen(fixed);
        }
        if (name_in(name, length, "svg a script style"))
            tag = tag_lookup(name, length);
    }
    uint32_t node = document_add_node(document, NODE_ELEMENT, tag, tag == TAG_UNKNOWN ? name : NULL, tag == TAG_UNKNOWN ? length : 0);
    if (node == NODE_NONE)
        return NODE_NONE;
    if (ns == NAMESPACE_SVG)
        document->nodes[node].flags |= NODE_FLAG_SVG;
    else if (ns == NAMESPACE_MATHML)
        document->nodes[node].flags |= NODE_FLAG_MATHML;
    store_attributes(document, node, token, ns);
    return node;
}

typedef struct Place {
    uint32_t parent;
    uint32_t before;  // NODE_NONE: append
} Place;

// The spec's "appropriate place for inserting a node", foster parenting included.
static Place appropriate_place(const TreeBuilder *builder, uint32_t target)
{
    Place place = {target, NODE_NONE};
    if (!builder->foster_parenting || !node_in(builder, target, "table tbody tfoot thead tr"))
        return place;
    int64_t last_template = -1;
    int64_t last_table = -1;
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        if (last_template < 0 && node_is(builder, builder->open[index], TAG_TEMPLATE))
            last_template = index;
        if (last_table < 0 && node_is(builder, builder->open[index], TAG_TABLE))
            last_table = index;
    }
    if (last_template >= 0 && (last_table < 0 || last_template > last_table)) {
        place.parent = builder->open[last_template];
        return place;
    }
    if (last_table < 0) {
        place.parent = builder->open[0];
        return place;
    }
    uint32_t table = builder->open[last_table];
    uint32_t parent = builder->document->nodes[table].parent;
    if (parent != NODE_NONE) {
        place.parent = parent;
        place.before = table;
        return place;
    }
    place.parent = builder->open[last_table - 1];
    return place;
}

static void insert_at(TreeBuilder *builder, Place place, uint32_t node)
{
    if (place.parent == NODE_NONE || node == NODE_NONE)
        return;
    if (place.before == NODE_NONE && builder->document->nodes[node].parent == NODE_NONE) {
        document_append_child(builder->document, place.parent, node);
        return;
    }
    document_insert_before(builder->document, place.parent, node, place.before);
}

static uint32_t insert_element_in(TreeBuilder *builder, const Token *token, Namespace ns)
{
    // At the depth cap the deepest element is closed first (dom.h DOM_MAXIMUM_DEPTH).
    if (builder->open_count >= DOM_MAXIMUM_DEPTH)
        pop(builder);
    uint32_t node = create_element(builder, token, ns, token->data, token->length);
    if (node == NODE_NONE)
        return NODE_NONE;
    insert_at(builder, appropriate_place(builder, current_node(builder)), node);
    push(builder, node);
    if (ns == NAMESPACE_HTML && token_is(token, "selectedcontent"))
        builder->saw_selectedcontent = 1;
    return node;
}

static uint32_t insert_html_element(TreeBuilder *builder, const Token *token)
{
    return insert_element_in(builder, token, NAMESPACE_HTML);
}

// An element the spec inserts with no token of its own (the <tbody> for a bare <tr>).
static uint32_t insert_implied(TreeBuilder *builder, const char *name)
{
    Token token;
    memset(&token, 0, sizeof token);
    token.kind = TOKEN_START_TAG;
    token.data = name;
    token.length = strlen(name);
    token.tag = (uint16_t)tag_lookup(name, token.length);
    return insert_html_element(builder, &token);
}

static void insert_text_at(TreeBuilder *builder, Place place, const char *text, size_t length)
{
    Document *document = builder->document;
    if (length == 0 || place.parent == NODE_NONE || document->nodes[place.parent].kind == NODE_DOCUMENT)
        return;
    uint32_t previous = place.before == NODE_NONE ? document->nodes[place.parent].last_child : document->nodes[place.before].previous_sibling;
    if (previous != NODE_NONE && document->nodes[previous].kind == NODE_TEXT && (size_t)document->nodes[previous].data_length + length < UINT32_MAX) {
        Node last = document->nodes[previous];
        if ((size_t)last.data_offset + last.data_length == document->string_length) {
            // The previous text ends the pool: extend it in place (the common case).
            if (document_store_string(document, text, length) != UINT32_MAX)
                document->nodes[previous].data_length += (uint32_t)length;
            return;
        }
        // Text met again after other nodes were made (foster parenting, a table between):
        // one new string with both parts; the old bytes stay as arena garbage.
        uint32_t offset = document_store_string(document, document->strings + last.data_offset, last.data_length);
        if (offset == UINT32_MAX || document_store_string(document, text, length) == UINT32_MAX)
            return;
        document->nodes[previous].data_offset = offset;
        document->nodes[previous].data_length = last.data_length + (uint32_t)length;
        return;
    }
    uint32_t node = document_add_node(document, NODE_TEXT, TAG_UNKNOWN, text, length);
    insert_at(builder, place, node);
}

static void insert_text(TreeBuilder *builder, const char *text, size_t length)
{
    insert_text_at(builder, appropriate_place(builder, current_node(builder)), text, length);
}

// Text with NUL dropped (body, select, table whitespace).
static void insert_text_without_nul(TreeBuilder *builder, const char *text, size_t length)
{
    size_t start = 0;
    for (size_t index = 0; index <= length; index++) {
        if (index == length || text[index] == 0) {
            insert_text(builder, text + start, index - start);
            start = index + 1;
        }
    }
}

static void insert_comment_at(TreeBuilder *builder, Place place, const Token *token)
{
    uint32_t node = document_add_node(builder->document, NODE_COMMENT, TAG_UNKNOWN, token->data, token->length);
    insert_at(builder, place, node);
}

static void insert_comment(TreeBuilder *builder, const Token *token)
{
    insert_comment_at(builder, appropriate_place(builder, current_node(builder)), token);
}

// Attributes the element lacks, from a repeated <html> or <body> start tag.
static void merge_attributes(TreeBuilder *builder, uint32_t node, const Token *token)
{
    for (uint32_t index = 0; index < token->attribute_count; index++) {
        const TokenAttribute *attribute = &token->attributes[index];
        char name[256];
        if (attribute->name_length >= sizeof name)
            continue;
        memcpy(name, token->buffer + attribute->name_offset, attribute->name_length);
        name[attribute->name_length] = 0;
        if (document_has_attribute(builder->document, node, name))
            continue;
        document_set_attribute(builder->document, node, name, attribute->name_length, token->buffer + attribute->value_offset,
                               attribute->value_length);
    }
}

static const char *token_attribute(const Token *token, const char *name, size_t *length)
{
    for (uint32_t index = 0; index < token->attribute_count; index++) {
        const TokenAttribute *attribute = &token->attributes[index];
        if (bytes_equal(token->buffer + attribute->name_offset, attribute->name_length, name)) {
            *length = attribute->value_length;
            return token->buffer + attribute->value_offset;
        }
    }
    *length = 0;
    return NULL;
}

static int is_hidden_input(const Token *token)
{
    size_t length;
    const char *type = token_attribute(token, "type", &length);
    if (!type || length != 6)
        return 0;
    for (size_t index = 0; index < 6; index++) {
        if ((type[index] | 32) != "hidden"[index])
            return 0;
    }
    return 1;
}

// ---- tokenizer switches --------------------------------------------------------------

static void switch_tokenizer(TreeBuilder *builder, TokenizerState state, const Token *token)
{
    HtmlTokenizer *tokenizer = builder->tokenizer;
    tokenizer->state = state;
    size_t length = token->length < sizeof tokenizer->raw_end_tag ? token->length : 0;
    memcpy(tokenizer->raw_end_tag, token->data, length);
    tokenizer->raw_end_tag_length = length;
}

// The spec's generic raw text / RCDATA element parsing.
static void parse_text_element(TreeBuilder *builder, const Token *token, TokenizerState state)
{
    insert_html_element(builder, token);
    switch_tokenizer(builder, state, token);
    builder->original_mode = builder->mode;
    builder->mode = MODE_TEXT;
}

// ---- active formatting elements ------------------------------------------------------

static int same_attributes(const TreeBuilder *builder, uint32_t left, uint32_t right)
{
    const Document *document = builder->document;
    const Node *a = &document->nodes[left];
    const Node *b = &document->nodes[right];
    if (a->attribute_count != b->attribute_count)
        return 0;
    for (uint32_t index = 0; index < a->attribute_count; index++) {
        const Attribute *attribute = &document->attributes[a->first_attribute + index];
        char name[256];
        if (attribute->name_length >= sizeof name)
            return 0;
        memcpy(name, document->strings + attribute->name_offset, attribute->name_length);
        name[attribute->name_length] = 0;
        size_t length;
        const char *value = document_attribute(document, right, name, &length);
        if (!value || length != attribute->value_length || memcmp(value, document->strings + attribute->value_offset, length) != 0)
            return 0;
    }
    return 1;
}

static int same_element_kind(const TreeBuilder *builder, uint32_t left, uint32_t right)
{
    size_t left_length;
    size_t right_length;
    const char *left_name = document_element_name(builder->document, left, &left_length);
    const char *right_name = document_element_name(builder->document, right, &right_length);
    return left_length == right_length && memcmp(left_name, right_name, left_length) == 0 &&
           node_namespace(builder, left) == node_namespace(builder, right) && same_attributes(builder, left, right);
}

static void remove_formatting_at(TreeBuilder *builder, uint32_t index)
{
    memmove(&builder->formatting[index], &builder->formatting[index + 1], (builder->formatting_count - index - 1) * sizeof builder->formatting[0]);
    builder->formatting_count--;
}

static int64_t formatting_index(const TreeBuilder *builder, uint32_t node)
{
    for (int64_t index = (int64_t)builder->formatting_count - 1; index >= 0; index--) {
        if (builder->formatting[index] == node)
            return index;
    }
    return -1;
}

static void push_formatting(TreeBuilder *builder, uint32_t node)
{
    if (node == NODE_NONE)
        return;
    // Noah's Ark: at most three equal elements after the last marker.
    uint32_t equal = 0;
    int64_t earliest = -1;
    for (int64_t index = (int64_t)builder->formatting_count - 1; index >= 0; index--) {
        uint32_t entry = builder->formatting[index];
        if (entry == FORMATTING_MARKER)
            break;
        if (same_element_kind(builder, entry, node)) {
            equal++;
            earliest = index;
        }
    }
    if (equal >= 3)
        remove_formatting_at(builder, (uint32_t)earliest);
    if (builder->formatting_count == FORMATTING_LIMIT)
        remove_formatting_at(builder, 0);
    builder->formatting[builder->formatting_count++] = node;
}

static void push_marker(TreeBuilder *builder)
{
    if (builder->formatting_count < FORMATTING_LIMIT)
        builder->formatting[builder->formatting_count++] = FORMATTING_MARKER;
}

static void clear_to_last_marker(TreeBuilder *builder)
{
    while (builder->formatting_count > 0) {
        uint32_t entry = builder->formatting[--builder->formatting_count];
        if (entry == FORMATTING_MARKER)
            return;
    }
}

// "Create an element for the token for which the element was created": a shallow copy
// (name, namespace flags, attributes) of the element is the same thing.
static uint32_t reopen_copy(TreeBuilder *builder, uint32_t node)
{
    return document_clone_node(builder->document, node, 0);
}

static void reconstruct_formatting(TreeBuilder *builder)
{
    if (builder->formatting_count == 0)
        return;
    uint32_t last = builder->formatting[builder->formatting_count - 1];
    if (last == FORMATTING_MARKER || stack_index(builder, last) >= 0)
        return;
    int64_t index = (int64_t)builder->formatting_count - 1;
    while (index > 0) {
        uint32_t entry = builder->formatting[index - 1];
        if (entry == FORMATTING_MARKER || stack_index(builder, entry) >= 0)
            break;
        index--;
    }
    for (; index < (int64_t)builder->formatting_count; index++) {
        if (builder->open_count >= DOM_MAXIMUM_DEPTH)
            pop(builder);
        uint32_t copy = reopen_copy(builder, builder->formatting[index]);
        if (copy == NODE_NONE)
            return;
        insert_at(builder, appropriate_place(builder, current_node(builder)), copy);
        push(builder, copy);
        builder->formatting[index] = copy;
    }
}

// "Any other end tag" in body.
static void any_other_end_tag(TreeBuilder *builder, const Token *token)
{
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        uint32_t node = builder->open[index];
        if (same_name(builder, node, token)) {
            generate_implied_end_tags(builder, (TagId)token->tag);
            if ((int64_t)builder->open_count > index)
                builder->open_count = (uint32_t)index;
            return;
        }
        if (is_special(builder, node))
            return;
    }
}

// The adoption agency algorithm (misnested formatting: "<b>1<p>2</b>3</p>"), step for
// step as the spec writes it. Returns 1 when the caller must act as "any other end tag".
static int adoption_agency(TreeBuilder *builder, const Token *token)
{
    Document *document = builder->document;
    uint32_t current = current_node(builder);
    if (same_name(builder, current, token) && formatting_index(builder, current) < 0) {
        pop(builder);
        return 0;
    }
    for (int outer = 0; outer < 8; outer++) {
        int64_t formatting_position = -1;
        for (int64_t index = (int64_t)builder->formatting_count - 1; index >= 0; index--) {
            uint32_t entry = builder->formatting[index];
            if (entry == FORMATTING_MARKER)
                break;
            if (same_name(builder, entry, token)) {
                formatting_position = index;
                break;
            }
        }
        if (formatting_position < 0)
            return 1;
        uint32_t formatting_element = builder->formatting[formatting_position];
        int64_t stack_position = stack_index(builder, formatting_element);
        if (stack_position < 0) {
            remove_formatting_at(builder, (uint32_t)formatting_position);
            return 0;
        }
        if (!node_in_scope(builder, formatting_element, SCOPE_DEFAULT))
            return 0;
        int64_t furthest_position = -1;
        for (int64_t index = stack_position + 1; index < (int64_t)builder->open_count; index++) {
            if (is_special(builder, builder->open[index])) {
                furthest_position = index;
                break;
            }
        }
        if (furthest_position < 0) {
            builder->open_count = (uint32_t)stack_position;
            remove_formatting_at(builder, (uint32_t)formatting_position);
            return 0;
        }
        uint32_t furthest_block = builder->open[furthest_position];
        uint32_t common_ancestor = builder->open[stack_position - 1];
        int64_t bookmark = formatting_position;
        uint32_t last_node = furthest_block;
        int64_t node_position = furthest_position;
        for (int inner = 1;; inner++) {
            node_position--;
            uint32_t node = builder->open[node_position];
            if (node == formatting_element)
                break;
            int64_t node_formatting = formatting_index(builder, node);
            if (inner > 3 && node_formatting >= 0) {
                remove_formatting_at(builder, (uint32_t)node_formatting);
                if (node_formatting < bookmark)
                    bookmark--;
                node_formatting = -1;
            }
            if (node_formatting < 0) {
                remove_from_stack(builder, node);
                continue;
            }
            uint32_t copy = reopen_copy(builder, node);
            if (copy == NODE_NONE)
                return 0;
            builder->formatting[node_formatting] = copy;
            builder->open[node_position] = copy;
            if (last_node == furthest_block)
                bookmark = node_formatting + 1;
            document_insert_before(document, copy, last_node, NODE_NONE);
            last_node = copy;
        }
        insert_at(builder, appropriate_place(builder, common_ancestor), last_node);
        uint32_t copy = reopen_copy(builder, formatting_element);
        if (copy == NODE_NONE)
            return 0;
        // The furthest block's children move under the new element, which goes in it.
        while (document->nodes[furthest_block].first_child != NODE_NONE) {
            uint32_t child = document->nodes[furthest_block].first_child;
            document_remove_child(document, child);
            document_append_child(document, copy, child);
        }
        document_append_child(document, furthest_block, copy);
        int64_t old_position = formatting_index(builder, formatting_element);
        if (old_position >= 0) {
            remove_formatting_at(builder, (uint32_t)old_position);
            if (old_position < bookmark)
                bookmark--;
        }
        if (bookmark > (int64_t)builder->formatting_count)
            bookmark = builder->formatting_count;
        if (builder->formatting_count < FORMATTING_LIMIT) {
            memmove(&builder->formatting[bookmark + 1], &builder->formatting[bookmark],
                    (builder->formatting_count - (uint32_t)bookmark) * sizeof builder->formatting[0]);
            builder->formatting[bookmark] = copy;
            builder->formatting_count++;
        }
        remove_from_stack(builder, formatting_element);
        int64_t block_position = stack_index(builder, furthest_block);
        if (block_position >= 0 && builder->open_count < DOM_MAXIMUM_DEPTH) {
            memmove(&builder->open[block_position + 2], &builder->open[block_position + 1],
                    (builder->open_count - (uint32_t)block_position - 1) * sizeof builder->open[0]);
            builder->open[block_position + 1] = copy;
            builder->open_count++;
        }
    }
    return 0;
}

// ---- insertion mode helpers ----------------------------------------------------------

static void reset_insertion_mode(TreeBuilder *builder)
{
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        uint32_t node = builder->open[index];
        int last = index == 0;
        if (last && builder->context != NODE_NONE)
            node = builder->context;
        if ((node_is(builder, node, TAG_TD) || node_is(builder, node, TAG_TH)) && !last) {
            builder->mode = MODE_IN_CELL;
            return;
        }
        if (node_is(builder, node, TAG_TR)) {
            builder->mode = MODE_IN_ROW;
            return;
        }
        if (node_in(builder, node, "tbody thead tfoot")) {
            builder->mode = MODE_IN_TABLE_BODY;
            return;
        }
        if (node_is(builder, node, TAG_CAPTION)) {
            builder->mode = MODE_IN_CAPTION;
            return;
        }
        if (node_is(builder, node, TAG_COLGROUP)) {
            builder->mode = MODE_IN_COLUMN_GROUP;
            return;
        }
        if (node_is(builder, node, TAG_TABLE)) {
            builder->mode = MODE_IN_TABLE;
            return;
        }
        if (node_is(builder, node, TAG_TEMPLATE)) {
            builder->mode = builder->template_mode_count ? builder->template_modes[builder->template_mode_count - 1] : MODE_IN_TEMPLATE;
            return;
        }
        if (node_is(builder, node, TAG_HEAD) && !last) {
            builder->mode = MODE_IN_HEAD;
            return;
        }
        if (node_is(builder, node, TAG_BODY)) {
            builder->mode = MODE_IN_BODY;
            return;
        }
        if (node_is(builder, node, TAG_FRAMESET)) {
            builder->mode = MODE_IN_FRAMESET;
            return;
        }
        if (node_is(builder, node, TAG_HTML)) {
            builder->mode = builder->head == NODE_NONE ? MODE_BEFORE_HEAD : MODE_AFTER_HEAD;
            return;
        }
        if (last)
            break;
    }
    builder->mode = MODE_IN_BODY;
}

static void close_paragraph(TreeBuilder *builder)
{
    if (in_scope(builder, TAG_P, SCOPE_BUTTON) < 0)
        return;
    generate_implied_end_tags(builder, TAG_P);
    pop_until(builder, TAG_P);
}

static void push_template_mode(TreeBuilder *builder, InsertionMode mode)
{
    if (builder->template_mode_count < TEMPLATE_MODE_LIMIT)
        builder->template_modes[builder->template_mode_count++] = mode;
}

static void pop_template_mode(TreeBuilder *builder)
{
    if (builder->template_mode_count > 0)
        builder->template_mode_count--;
}

static void clear_to_table_context(TreeBuilder *builder, const char *names)
{
    while (builder->open_count > 0 && !node_in(builder, current_node(builder), names))
        pop(builder);
}

static void close_cell(TreeBuilder *builder)
{
    generate_implied_end_tags(builder, TAG_COUNT);
    while (builder->open_count > 0) {
        uint32_t node = current_node(builder);
        pop(builder);
        if (node_is(builder, node, TAG_TD) || node_is(builder, node, TAG_TH))
            break;
    }
    clear_to_last_marker(builder);
    builder->mode = MODE_IN_ROW;
}

// ---- foreign content -------------------------------------------------------------------

static int is_mathml_text_integration_point(const TreeBuilder *builder, uint32_t node)
{
    return node_in_namespace(builder, node, NAMESPACE_MATHML, "mi mo mn ms mtext");
}

static int is_html_integration_point(const TreeBuilder *builder, uint32_t node)
{
    if (node_in_namespace(builder, node, NAMESPACE_MATHML, "annotation-xml")) {
        size_t length;
        const char *encoding = document_attribute(builder->document, node, "encoding", &length);
        char lowered[32];
        if (!encoding || length >= sizeof lowered)
            return 0;
        for (size_t index = 0; index < length; index++)
            lowered[index] = (char)(encoding[index] >= 'A' && encoding[index] <= 'Z' ? encoding[index] + 32 : encoding[index]);
        return bytes_equal(lowered, length, "text/html") || bytes_equal(lowered, length, "application/xhtml+xml");
    }
    return node_in_namespace(builder, node, NAMESPACE_SVG, "foreignObject desc title");
}

// Whether the token goes through the rules for foreign content instead of the mode's.
static int use_foreign_rules(const TreeBuilder *builder, const Token *token)
{
    if (builder->open_count == 0 || token->kind == TOKEN_END_OF_FILE)
        return 0;
    uint32_t node = adjusted_current_node(builder);
    if (!is_element(builder, node) || node_namespace(builder, node) == NAMESPACE_HTML)
        return 0;
    int start = token->kind == TOKEN_START_TAG;
    if (is_mathml_text_integration_point(builder, node) && ((start && !token_in(token, "mglyph malignmark")) || token->kind == TOKEN_TEXT))
        return 0;
    if (start && token_is(token, "svg") && node_in_namespace(builder, node, NAMESPACE_MATHML, "annotation-xml"))
        return 0;
    if (is_html_integration_point(builder, node) && (start || token->kind == TOKEN_TEXT))
        return 0;
    return 1;
}

static void process(TreeBuilder *builder, const Token *token);

// Pops foreign elements until the current node is HTML or an integration point.
static void pop_to_html_content(TreeBuilder *builder)
{
    while (builder->open_count > 1) {
        uint32_t node = current_node(builder);
        if (is_html(builder, node) || is_mathml_text_integration_point(builder, node) || is_html_integration_point(builder, node))
            break;
        pop(builder);
    }
}

// Returns 1 when the token still needs the current mode's HTML rules.
static int foreign_content(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_TEXT) {
        // NUL becomes U+FFFD; any non-whitespace turns frameset-ok off.
        size_t start = 0;
        for (size_t index = 0; index <= token->length; index++) {
            if (index < token->length && token->data[index] != 0 && !is_whitespace(token->data[index]))
                builder->frameset_ok = 0;
            if (index == token->length || token->data[index] == 0) {
                insert_text(builder, token->data + start, index - start);
                if (index < token->length)
                    insert_text(builder, "\xEF\xBF\xBD", 3);
                start = index + 1;
            }
        }
        return 0;
    }
    if (token->kind == TOKEN_COMMENT) {
        insert_comment(builder, token);
        return 0;
    }
    if (token->kind == TOKEN_DOCTYPE)
        return 0;
    if (token->kind == TOKEN_START_TAG) {
        int breakout = token_in(token,
                                "b big blockquote body br center code dd div dl dt em embed h1 h2 h3 h4 h5 h6 head hr i img li listing menu meta "
                                "nobr ol p pre ruby s small span strong strike sub sup table tt u ul var");
        if (token_is(token, "font")) {
            size_t length;
            breakout = token_attribute(token, "color", &length) || token_attribute(token, "face", &length) || token_attribute(token, "size", &length);
        }
        if (breakout) {
            pop_to_html_content(builder);
            return 1;
        }
        Namespace ns = node_namespace(builder, adjusted_current_node(builder));
        insert_element_in(builder, token, ns);
        if (token->self_closing)
            pop(builder);
        return 0;
    }
    // End tags. </br> and </p> leave foreign content first (spec, 2024).
    if (token_in(token, "br p")) {
        pop_to_html_content(builder);
        return 1;
    }
    // Down the stack comparing names ASCII case-insensitively; an HTML element on the way
    // hands the token to the current mode.
    for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
        uint32_t node = builder->open[index];
        if (index == 0)
            return 0;
        size_t length;
        const char *name = document_element_name(builder->document, node, &length);
        int match = length == token->length;
        for (size_t at = 0; match && at < length; at++) {
            char character = name[at];
            if (character >= 'A' && character <= 'Z')
                character = (char)(character + 32);
            match = character == token->data[at];
        }
        if (match) {
            builder->open_count = (uint32_t)index;
            return 0;
        }
        if (is_html(builder, builder->open[index - 1]))
            return 1;
    }
    return 0;
}


// ---- DOCTYPE and quirks --------------------------------------------------------------

static int quirky_doctype(const Token *token)
{
    if (token->force_quirks || !bytes_equal(token->data, token->length, "html"))
        return 1;
    char system_id[64];
    size_t system_length = token->has_system && token->system_length < sizeof system_id ? token->system_length : 0;
    for (size_t index = 0; index < system_length; index++) {
        char character = token->buffer[token->system_offset + index];
        system_id[index] = (char)(character >= 'A' && character <= 'Z' ? character + 32 : character);
    }
    system_id[system_length] = 0;
    if (strcmp(system_id, "http://www.ibm.com/data/dtd/v11/ibmxhtml1-transitional.dtd") == 0)
        return 1;
    if (!token->has_public)
        return 0;
    char public_id[256];
    size_t length = token->public_length < sizeof public_id - 1 ? token->public_length : sizeof public_id - 1;
    for (size_t index = 0; index < length; index++) {
        char character = token->buffer[token->public_offset + index];
        public_id[index] = (char)(character >= 'A' && character <= 'Z' ? character + 32 : character);
    }
    public_id[length] = 0;
    if (strcmp(public_id, "-//w3o//dtd w3 html strict 3.0//en//") == 0 || strcmp(public_id, "-/w3c/dtd html 4.0 transitional/en") == 0 ||
        strcmp(public_id, "html") == 0)
        return 1;
    static const char *const prefixes[] = {
        "+//silmaril//dtd html pro v0r11 19970101//", "-//as//dtd html 3.0 aswedit + extensions//",
        "-//advasoft ltd//dtd html 3.0 aswedit + extensions//", "-//ietf//dtd html 2.0 level 1//", "-//ietf//dtd html 2.0 level 2//",
        "-//ietf//dtd html 2.0 strict level 1//", "-//ietf//dtd html 2.0 strict level 2//", "-//ietf//dtd html 2.0 strict//",
        "-//ietf//dtd html 2.0//", "-//ietf//dtd html 2.1e//", "-//ietf//dtd html 3.0//", "-//ietf//dtd html 3.2 final//",
        "-//ietf//dtd html 3.2//", "-//ietf//dtd html 3//", "-//ietf//dtd html level 0//", "-//ietf//dtd html level 1//",
        "-//ietf//dtd html level 2//", "-//ietf//dtd html level 3//", "-//ietf//dtd html strict level 0//",
        "-//ietf//dtd html strict level 1//", "-//ietf//dtd html strict level 2//", "-//ietf//dtd html strict level 3//",
        "-//ietf//dtd html strict//", "-//ietf//dtd html//", "-//metrius//dtd metrius presentational//",
        "-//microsoft//dtd internet explorer 2.0 html strict//", "-//microsoft//dtd internet explorer 2.0 html//",
        "-//microsoft//dtd internet explorer 2.0 tables//", "-//microsoft//dtd internet explorer 3.0 html strict//",
        "-//microsoft//dtd internet explorer 3.0 html//", "-//microsoft//dtd internet explorer 3.0 tables//",
        "-//netscape comm. corp.//dtd html//", "-//netscape comm. corp.//dtd strict html//", "-//o'reilly and associates//dtd html 2.0//",
        "-//o'reilly and associates//dtd html extended 1.0//", "-//o'reilly and associates//dtd html extended relaxed 1.0//",
        "-//sq//dtd html 2.0 hotmetal + extensions//",
        "-//softquad software//dtd hotmetal pro 6.0::19990601::extensions to html 4.0//",
        "-//softquad//dtd hotmetal pro 4.0::19971010::extensions to html 4.0//", "-//spyglass//dtd html 2.0 extended//",
        "-//sun microsystems corp.//dtd hotjava html//", "-//sun microsystems corp.//dtd hotjava strict html//",
        "-//w3c//dtd html 3 1995-03-24//", "-//w3c//dtd html 3.2 draft//", "-//w3c//dtd html 3.2 final//", "-//w3c//dtd html 3.2//",
        "-//w3c//dtd html 3.2s draft//", "-//w3c//dtd html 4.0 frameset//", "-//w3c//dtd html 4.0 transitional//",
        "-//w3c//dtd html experimental 19960712//", "-//w3c//dtd html experimental 970421//", "-//w3c//dtd w3 html//",
        "-//w3o//dtd w3 html 3.0//", "-//webtechs//dtd mozilla html 2.0//", "-//webtechs//dtd mozilla html//",
    };
    for (size_t index = 0; index < sizeof prefixes / sizeof prefixes[0]; index++) {
        if (strncmp(public_id, prefixes[index], strlen(prefixes[index])) == 0)
            return 1;
    }
    if (!token->has_system && (strncmp(public_id, "-//w3c//dtd html 4.01 frameset//", 32) == 0 ||
                               strncmp(public_id, "-//w3c//dtd html 4.01 transitional//", 36) == 0))
        return 1;
    return 0;
}

static void insert_doctype(TreeBuilder *builder, const Token *token)
{
    Document *document = builder->document;
    uint32_t node = document_add_node(document, NODE_DOCTYPE, TAG_UNKNOWN, token->data, token->length);
    if (node == NODE_NONE)
        return;
    document_append_child(document, builder->root, node);
    // The identifiers ride as attributes of the doctype node (publicId, systemId): no other
    // node kind needs them, and Node stays 40 bytes. Written as a token's attributes would
    // be (document_set_attribute only takes elements).
    if (!token->has_public && !token->has_system)
        return;
    char names[] = "publicIdsystemId";
    char *buffer = arena_alloc(builder->tokenizer->arena, 16 + token->public_length + token->system_length);
    if (!buffer)
        return;
    memcpy(buffer, names, 16);
    memcpy(buffer + 16, token->buffer + token->public_offset, token->public_length);
    memcpy(buffer + 16 + token->public_length, token->buffer + token->system_offset, token->system_length);
    TokenAttribute identifiers[2];
    uint32_t count = 0;
    if (token->has_public)
        identifiers[count++] = (TokenAttribute){0, 8, 16, token->public_length};
    if (token->has_system)
        identifiers[count++] = (TokenAttribute){8, 8, 16 + token->public_length, token->system_length};
    Token carrier = *token;
    carrier.buffer = buffer;
    carrier.attributes = identifiers;
    carrier.attribute_count = count;
    store_attributes(document, node, &carrier, NAMESPACE_HTML);
}

static size_t leading_whitespace(const Token *token)
{
    size_t count = 0;
    while (count < token->length && is_whitespace(token->data[count]))
        count++;
    return count;
}

// A text token cut at the front (the part a mode did not take).
static Token rest_of(const Token *token, size_t skip)
{
    Token rest = *token;
    rest.data = token->data + skip;
    rest.length = token->length - skip;
    return rest;
}

static Token text_token(const char *data, size_t length)
{
    Token token;
    memset(&token, 0, sizeof token);
    token.kind = TOKEN_TEXT;
    token.data = data;
    token.length = length;
    return token;
}

// ---- the modes ---------------------------------------------------------------------------

static void in_body(TreeBuilder *builder, const Token *token);

static void initial(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_TEXT) {
        size_t skip = leading_whitespace(token);
        if (skip == token->length)
            return;
        Token rest = rest_of(token, skip);
        builder->quirks = 1;
        builder->document->quirks_mode = 1;
        builder->mode = MODE_BEFORE_HTML;
        process(builder, &rest);
        return;
    }
    if (token->kind == TOKEN_COMMENT) {
        insert_comment_at(builder, (Place){builder->root, NODE_NONE}, token);
        return;
    }
    if (token->kind == TOKEN_DOCTYPE) {
        insert_doctype(builder, token);
        builder->quirks = quirky_doctype(token);
        builder->document->quirks_mode = (uint8_t)builder->quirks;
        builder->mode = MODE_BEFORE_HTML;
        return;
    }
    builder->quirks = 1;
    builder->document->quirks_mode = 1;
    builder->mode = MODE_BEFORE_HTML;
    process(builder, token);
}

static void insert_html_root(TreeBuilder *builder, const Token *token)
{
    uint32_t html = create_element(builder, token, NAMESPACE_HTML, "html", 4);
    if (html == NODE_NONE)
        return;
    document_append_child(builder->document, builder->root, html);
    push(builder, html);
}

static void before_html(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_DOCTYPE)
        return;
    if (token->kind == TOKEN_COMMENT) {
        insert_comment_at(builder, (Place){builder->root, NODE_NONE}, token);
        return;
    }
    if (token->kind == TOKEN_TEXT) {
        size_t skip = leading_whitespace(token);
        if (skip == token->length)
            return;
        Token rest = rest_of(token, skip);
        insert_html_root(builder, NULL);
        builder->mode = MODE_BEFORE_HEAD;
        process(builder, &rest);
        return;
    }
    if (token->kind == TOKEN_START_TAG && token_is(token, "html")) {
        insert_html_root(builder, token);
        builder->mode = MODE_BEFORE_HEAD;
        return;
    }
    if (token->kind == TOKEN_END_TAG && !token_in(token, "head body html br"))
        return;
    insert_html_root(builder, NULL);
    builder->mode = MODE_BEFORE_HEAD;
    process(builder, token);
}

static void before_head(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_TEXT) {
        size_t skip = leading_whitespace(token);
        if (skip == token->length)
            return;
        Token rest = rest_of(token, skip);
        builder->head = insert_implied(builder, "head");
        builder->mode = MODE_IN_HEAD;
        process(builder, &rest);
        return;
    }
    if (token->kind == TOKEN_COMMENT) {
        insert_comment(builder, token);
        return;
    }
    if (token->kind == TOKEN_DOCTYPE)
        return;
    if (token->kind == TOKEN_START_TAG && token_is(token, "html")) {
        in_body(builder, token);
        return;
    }
    if (token->kind == TOKEN_START_TAG && token_is(token, "head")) {
        builder->head = insert_html_element(builder, token);
        builder->mode = MODE_IN_HEAD;
        return;
    }
    if (token->kind == TOKEN_END_TAG && !token_in(token, "head body html br"))
        return;
    builder->head = insert_implied(builder, "head");
    builder->mode = MODE_IN_HEAD;
    process(builder, token);
}

static void end_template(TreeBuilder *builder)
{
    if (!has_open(builder, TAG_TEMPLATE))
        return;
    generate_all_implied_end_tags(builder);
    pop_until(builder, TAG_TEMPLATE);
    clear_to_last_marker(builder);
    pop_template_mode(builder);
    reset_insertion_mode(builder);
}

static void in_head(TreeBuilder *builder, const Token *token)
{
    TagId tag = token->kind == TOKEN_START_TAG || token->kind == TOKEN_END_TAG ? (TagId)token->tag : TAG_COUNT;
    if (token->kind == TOKEN_TEXT) {
        size_t skip = leading_whitespace(token);
        insert_text(builder, token->data, skip);
        if (skip == token->length)
            return;
        Token rest = rest_of(token, skip);
        pop(builder);
        builder->mode = MODE_AFTER_HEAD;
        process(builder, &rest);
        return;
    }
    if (token->kind == TOKEN_COMMENT) {
        insert_comment(builder, token);
        return;
    }
    if (token->kind == TOKEN_DOCTYPE)
        return;
    if (token->kind == TOKEN_START_TAG) {
        if (tag == TAG_HTML) {
            in_body(builder, token);
            return;
        }
        if ((tag == TAG_BASE || tag == TAG_BASEFONT || tag == TAG_BGSOUND || tag == TAG_LINK || tag == TAG_META)) {
            insert_html_element(builder, token);
            pop(builder);
            return;
        }
        if (tag == TAG_TITLE) {
            parse_text_element(builder, token, TOKENIZER_RCDATA);
            return;
        }
        // With scripting, noscript is raw text, like noframes and style; without, its
        // content is parsed as head content (in head noscript).
        if (tag == TAG_NOSCRIPT && !builder->scripting) {
            insert_html_element(builder, token);
            builder->mode = MODE_IN_HEAD_NOSCRIPT;
            return;
        }
        if ((tag == TAG_NOSCRIPT || tag == TAG_NOFRAMES || tag == TAG_STYLE)) {
            parse_text_element(builder, token, TOKENIZER_RAWTEXT);
            return;
        }
        if (tag == TAG_SCRIPT) {
            parse_text_element(builder, token, TOKENIZER_SCRIPT_DATA);
            return;
        }
        if (tag == TAG_TEMPLATE) {
            insert_html_element(builder, token);
            push_marker(builder);
            builder->frameset_ok = 0;
            builder->mode = MODE_IN_TEMPLATE;
            push_template_mode(builder, MODE_IN_TEMPLATE);
            return;
        }
        if (tag == TAG_HEAD)
            return;
    }
    if (token->kind == TOKEN_END_TAG) {
        if (tag == TAG_HEAD) {
            pop(builder);
            builder->mode = MODE_AFTER_HEAD;
            return;
        }
        if (tag == TAG_TEMPLATE) {
            end_template(builder);
            return;
        }
        if (!(tag == TAG_BODY || tag == TAG_HTML || tag == TAG_BR))
            return;
    }
    pop(builder);
    builder->mode = MODE_AFTER_HEAD;
    process(builder, token);
}

// "in head noscript" (scripting off only): head content inside <noscript> in <head>; anything
// else closes the noscript and is processed again in head.
static void in_head_noscript(TreeBuilder *builder, const Token *token)
{
    TagId tag = token->kind == TOKEN_START_TAG || token->kind == TOKEN_END_TAG ? (TagId)token->tag : TAG_COUNT;
    if (token->kind == TOKEN_DOCTYPE)
        return;
    if (token->kind == TOKEN_START_TAG && tag == TAG_HTML) {
        in_body(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG && tag == TAG_NOSCRIPT) {
        pop(builder);
        builder->mode = MODE_IN_HEAD;
        return;
    }
    if (token->kind == TOKEN_COMMENT) {
        in_head(builder, token);
        return;
    }
    if (token->kind == TOKEN_TEXT) {
        size_t skip = leading_whitespace(token);
        if (skip > 0) {
            Token spaces = *token;
            spaces.length = skip;
            in_head(builder, &spaces);
        }
        if (skip == token->length)
            return;
        Token rest = rest_of(token, skip);
        pop(builder);
        builder->mode = MODE_IN_HEAD;
        process(builder, &rest);
        return;
    }
    if (token->kind == TOKEN_START_TAG &&
        (tag == TAG_BASEFONT || tag == TAG_BGSOUND || tag == TAG_LINK || tag == TAG_META || tag == TAG_NOFRAMES || tag == TAG_STYLE)) {
        in_head(builder, token);
        return;
    }
    if ((token->kind == TOKEN_START_TAG && (tag == TAG_HEAD || tag == TAG_NOSCRIPT)) || (token->kind == TOKEN_END_TAG && tag != TAG_BR))
        return;
    pop(builder);
    builder->mode = MODE_IN_HEAD;
    process(builder, token);
}

static void after_head(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_TEXT) {
        size_t skip = leading_whitespace(token);
        insert_text(builder, token->data, skip);
        if (skip == token->length)
            return;
        Token rest = rest_of(token, skip);
        insert_implied(builder, "body");
        builder->mode = MODE_IN_BODY;
        process(builder, &rest);
        return;
    }
    if (token->kind == TOKEN_COMMENT) {
        insert_comment(builder, token);
        return;
    }
    if (token->kind == TOKEN_DOCTYPE)
        return;
    if (token->kind == TOKEN_START_TAG) {
        if (token_is(token, "html")) {
            in_body(builder, token);
            return;
        }
        if (token_is(token, "body")) {
            insert_html_element(builder, token);
            builder->frameset_ok = 0;
            builder->mode = MODE_IN_BODY;
            return;
        }
        if (token_is(token, "frameset")) {
            insert_html_element(builder, token);
            builder->mode = MODE_IN_FRAMESET;
            return;
        }
        if (token_in(token, "base basefont bgsound link meta noframes script style template title")) {
            push(builder, builder->head);
            uint32_t head = builder->head;
            in_head(builder, token);
            remove_from_stack(builder, head);
            return;
        }
        if (token_is(token, "head"))
            return;
    }
    if (token->kind == TOKEN_END_TAG) {
        if (token_is(token, "template")) {
            in_head(builder, token);
            return;
        }
        if (!token_in(token, "body html br"))
            return;
    }
    insert_implied(builder, "body");
    builder->mode = MODE_IN_BODY;
    process(builder, token);
}

static void body_text(TreeBuilder *builder, const char *text, size_t length)
{
    // NUL is dropped in body.
    size_t start = 0;
    int reconstructed = 0;
    for (size_t index = 0; index <= length; index++) {
        if (index < length && text[index] != 0)
            continue;
        if (index > start) {
            if (!reconstructed) {
                reconstruct_formatting(builder);
                reconstructed = 1;
            }
            insert_text(builder, text + start, index - start);
            for (size_t at = start; at < index; at++) {
                if (!is_whitespace(text[at])) {
                    builder->frameset_ok = 0;
                    break;
                }
            }
        }
        start = index + 1;
    }
}

static void in_body_start_tag(TreeBuilder *builder, const Token *token)
{
    TagId tag = token->kind == TOKEN_START_TAG || token->kind == TOKEN_END_TAG ? (TagId)token->tag : TAG_COUNT;
    Document *document = builder->document;
    if (tag == TAG_HTML) {
        if (!has_open(builder, TAG_TEMPLATE) && builder->open_count > 0)
            merge_attributes(builder, builder->open[0], token);
        return;
    }
    if ((tag == TAG_BASE || tag == TAG_BASEFONT || tag == TAG_BGSOUND || tag == TAG_LINK || tag == TAG_META || tag == TAG_NOFRAMES || tag == TAG_SCRIPT || tag == TAG_STYLE || tag == TAG_TEMPLATE || tag == TAG_TITLE)) {
        in_head(builder, token);
        return;
    }
    if (tag == TAG_BODY) {
        if (builder->open_count < 2 || !node_is(builder, builder->open[1], TAG_BODY) || has_open(builder, TAG_TEMPLATE))
            return;
        builder->frameset_ok = 0;
        merge_attributes(builder, builder->open[1], token);
        return;
    }
    if (tag == TAG_FRAMESET) {
        if (builder->open_count < 2 || !node_is(builder, builder->open[1], TAG_BODY) || !builder->frameset_ok)
            return;
        uint32_t body = builder->open[1];
        if (document->nodes[body].parent != NODE_NONE)
            document_remove_child(document, body);
        builder->open_count = 1;
        insert_html_element(builder, token);
        builder->mode = MODE_IN_FRAMESET;
        return;
    }
    if ((tag == TAG_ADDRESS || tag == TAG_ARTICLE || tag == TAG_ASIDE || tag == TAG_BLOCKQUOTE || tag == TAG_CENTER || tag == TAG_DETAILS || tag == TAG_DIALOG || tag == TAG_DIR || tag == TAG_DIV || tag == TAG_DL || tag == TAG_FIELDSET || tag == TAG_FIGCAPTION || tag == TAG_FIGURE || tag == TAG_FOOTER || tag == TAG_HEADER || tag == TAG_HGROUP || tag == TAG_MAIN || tag == TAG_MENU || tag == TAG_NAV || tag == TAG_OL || tag == TAG_P || tag == TAG_SEARCH || tag == TAG_SECTION || tag == TAG_SUMMARY || tag == TAG_UL)) {
        close_paragraph(builder);
        insert_html_element(builder, token);
        return;
    }
    if ((tag == TAG_H1 || tag == TAG_H2 || tag == TAG_H3 || tag == TAG_H4 || tag == TAG_H5 || tag == TAG_H6)) {
        close_paragraph(builder);
        if (is_heading_node(builder, current_node(builder)))
            pop(builder);
        insert_html_element(builder, token);
        return;
    }
    if ((tag == TAG_PRE || tag == TAG_LISTING)) {
        close_paragraph(builder);
        insert_html_element(builder, token);
        builder->skip_next_newline = 2;
        builder->frameset_ok = 0;
        return;
    }
    if (tag == TAG_FORM) {
        int template_open = has_open(builder, TAG_TEMPLATE);
        if (builder->form != NODE_NONE && !template_open)
            return;
        close_paragraph(builder);
        uint32_t form = insert_html_element(builder, token);
        if (!template_open)
            builder->form = form;
        return;
    }
    if ((tag == TAG_LI || tag == TAG_DD || tag == TAG_DT)) {
        builder->frameset_ok = 0;
        int is_li = (tag == TAG_LI);
        for (int64_t index = (int64_t)builder->open_count - 1; index >= 0; index--) {
            uint32_t node = builder->open[index];
            TagId close = TAG_COUNT;
            TagId open = html_tag(builder, node);
            if (is_li ? open == TAG_LI : (open == TAG_DD || open == TAG_DT))
                close = open;
            if (close != TAG_COUNT) {
                generate_implied_end_tags(builder, close);
                pop_until(builder, close);
                break;
            }
            if (is_special(builder, node) && !node_in(builder, node, "address div p"))
                break;
        }
        close_paragraph(builder);
        insert_html_element(builder, token);
        return;
    }
    if (tag == TAG_PLAINTEXT) {
        close_paragraph(builder);
        insert_html_element(builder, token);
        switch_tokenizer(builder, TOKENIZER_PLAINTEXT, token);
        return;
    }
    if (tag == TAG_BUTTON) {
        if (in_scope(builder, TAG_BUTTON, SCOPE_DEFAULT) >= 0) {
            generate_implied_end_tags(builder, TAG_COUNT);
            pop_until(builder, TAG_BUTTON);
        }
        reconstruct_formatting(builder);
        insert_html_element(builder, token);
        builder->frameset_ok = 0;
        return;
    }
    if (tag == TAG_A) {
        for (int64_t index = (int64_t)builder->formatting_count - 1; index >= 0; index--) {
            uint32_t entry = builder->formatting[index];
            if (entry == FORMATTING_MARKER)
                break;
            if (node_is(builder, entry, TAG_A)) {
                Token end = *token;
                end.kind = TOKEN_END_TAG;
                end.attribute_count = 0;
                if (adoption_agency(builder, &end))
                    any_other_end_tag(builder, &end);
                int64_t still = formatting_index(builder, entry);
                if (still >= 0)
                    remove_formatting_at(builder, (uint32_t)still);
                remove_from_stack(builder, entry);
                break;
            }
        }
        reconstruct_formatting(builder);
        push_formatting(builder, insert_html_element(builder, token));
        return;
    }
    if ((tag == TAG_B || tag == TAG_BIG || tag == TAG_CODE || tag == TAG_EM || tag == TAG_FONT || tag == TAG_I || tag == TAG_S || tag == TAG_SMALL || tag == TAG_STRIKE || tag == TAG_STRONG || tag == TAG_TT || tag == TAG_U)) {
        reconstruct_formatting(builder);
        push_formatting(builder, insert_html_element(builder, token));
        return;
    }
    if (tag == TAG_NOBR) {
        reconstruct_formatting(builder);
        if (in_scope(builder, TAG_NOBR, SCOPE_DEFAULT) >= 0) {
            Token end = *token;
            end.kind = TOKEN_END_TAG;
            end.attribute_count = 0;
            if (adoption_agency(builder, &end))
                any_other_end_tag(builder, &end);
            reconstruct_formatting(builder);
        }
        push_formatting(builder, insert_html_element(builder, token));
        return;
    }
    if ((tag == TAG_APPLET || tag == TAG_MARQUEE || tag == TAG_OBJECT)) {
        reconstruct_formatting(builder);
        insert_html_element(builder, token);
        push_marker(builder);
        builder->frameset_ok = 0;
        return;
    }
    if (tag == TAG_TABLE) {
        if (!builder->quirks)
            close_paragraph(builder);
        insert_html_element(builder, token);
        builder->frameset_ok = 0;
        builder->mode = MODE_IN_TABLE;
        return;
    }
    if ((tag == TAG_AREA || tag == TAG_BR || tag == TAG_EMBED || tag == TAG_IMG || tag == TAG_KEYGEN || tag == TAG_WBR)) {
        reconstruct_formatting(builder);
        insert_html_element(builder, token);
        pop(builder);
        builder->frameset_ok = 0;
        return;
    }
    if (tag == TAG_INPUT) {
        // An <input> closes an open select (it cannot be inside one); innerHTML on a select
        // drops it.
        if (node_is(builder, builder->context, TAG_SELECT))
            return;
        if (in_scope(builder, TAG_SELECT, SCOPE_DEFAULT) >= 0)
            pop_until(builder, TAG_SELECT);
        reconstruct_formatting(builder);
        insert_html_element(builder, token);
        pop(builder);
        if (!is_hidden_input(token))
            builder->frameset_ok = 0;
        return;
    }
    if ((tag == TAG_PARAM || tag == TAG_SOURCE || tag == TAG_TRACK)) {
        insert_html_element(builder, token);
        pop(builder);
        return;
    }
    if (tag == TAG_HR) {
        close_paragraph(builder);
        if (in_scope(builder, TAG_SELECT, SCOPE_DEFAULT) >= 0)
            generate_implied_end_tags(builder, TAG_COUNT);
        insert_html_element(builder, token);
        pop(builder);
        builder->frameset_ok = 0;
        return;
    }
    if (token_is(token, "image")) {
        Token image = *token;
        image.data = "img";
        image.length = 3;
        image.tag = TAG_IMG;
        in_body_start_tag(builder, &image);
        return;
    }
    if (tag == TAG_TEXTAREA) {
        insert_html_element(builder, token);
        switch_tokenizer(builder, TOKENIZER_RCDATA, token);
        builder->skip_next_newline = 2;
        builder->original_mode = builder->mode;
        builder->frameset_ok = 0;
        builder->mode = MODE_TEXT;
        return;
    }
    if (tag == TAG_XMP) {
        close_paragraph(builder);
        reconstruct_formatting(builder);
        builder->frameset_ok = 0;
        parse_text_element(builder, token, TOKENIZER_RAWTEXT);
        return;
    }
    if (tag == TAG_IFRAME) {
        builder->frameset_ok = 0;
        parse_text_element(builder, token, TOKENIZER_RAWTEXT);
        return;
    }
    if (tag == TAG_NOEMBED || (tag == TAG_NOSCRIPT && builder->scripting)) {
        parse_text_element(builder, token, TOKENIZER_RAWTEXT);
        return;
    }
    // <select> content is ordinary content since the 2025 "customizable select" change
    // (no in-select insertion modes): a nested <select> closes the open one and is dropped;
    // option/optgroup/hr close what they would close inside a select.
    if (tag == TAG_SELECT) {
        // innerHTML on a select: a select inside it is dropped.
        if (node_is(builder, builder->context, TAG_SELECT))
            return;
        if (in_scope(builder, TAG_SELECT, SCOPE_DEFAULT) >= 0) {
            pop_until(builder, TAG_SELECT);
            return;
        }
        reconstruct_formatting(builder);
        insert_html_element(builder, token);
        builder->frameset_ok = 0;
        return;
    }
    if ((tag == TAG_OPTGROUP || tag == TAG_OPTION)) {
        if (in_scope(builder, TAG_SELECT, SCOPE_DEFAULT) >= 0)
            generate_implied_end_tags(builder, (tag == TAG_OPTION) ? TAG_OPTGROUP : TAG_COUNT);
        else if (node_named(builder, current_node(builder), "option"))
            pop(builder);
        reconstruct_formatting(builder);
        insert_html_element(builder, token);
        return;
    }
    if ((tag == TAG_RB || tag == TAG_RTC)) {
        if (in_scope(builder, TAG_RUBY, SCOPE_DEFAULT) >= 0)
            generate_implied_end_tags(builder, TAG_COUNT);
        insert_html_element(builder, token);
        return;
    }
    if ((tag == TAG_RP || tag == TAG_RT)) {
        if (in_scope(builder, TAG_RUBY, SCOPE_DEFAULT) >= 0)
            generate_implied_end_tags(builder, TAG_RTC);
        insert_html_element(builder, token);
        return;
    }
    if (token_in(token, "math svg")) {
        reconstruct_formatting(builder);
        insert_element_in(builder, token, (tag == TAG_SVG) ? NAMESPACE_SVG : NAMESPACE_MATHML);
        if (token->self_closing)
            pop(builder);
        return;
    }
    if ((tag == TAG_CAPTION || tag == TAG_COL || tag == TAG_COLGROUP || tag == TAG_FRAME || tag == TAG_HEAD || tag == TAG_TBODY || tag == TAG_TD || tag == TAG_TFOOT || tag == TAG_TH || tag == TAG_THEAD || tag == TAG_TR))
        return;
    reconstruct_formatting(builder);
    insert_html_element(builder, token);
}

static void in_body_end_tag(TreeBuilder *builder, const Token *token)
{
    TagId tag = (TagId)token->tag;
    if (tag == TAG_TEMPLATE) {
        in_head(builder, token);
        return;
    }
    if ((tag == TAG_BODY || tag == TAG_HTML)) {
        if (in_scope(builder, TAG_BODY, SCOPE_DEFAULT) < 0)
            return;
        builder->mode = MODE_AFTER_BODY;
        if (tag == TAG_HTML)
            process(builder, token);
        return;
    }
    if ((tag == TAG_ADDRESS || tag == TAG_ARTICLE || tag == TAG_ASIDE || tag == TAG_BLOCKQUOTE || tag == TAG_BUTTON || tag == TAG_CENTER || tag == TAG_DETAILS || tag == TAG_DIALOG || tag == TAG_DIR || tag == TAG_DIV || tag == TAG_DL || tag == TAG_FIELDSET || tag == TAG_FIGCAPTION || tag == TAG_FIGURE || tag == TAG_FOOTER || tag == TAG_HEADER || tag == TAG_HGROUP || tag == TAG_LISTING || tag == TAG_MAIN || tag == TAG_MENU || tag == TAG_NAV || tag == TAG_OL || tag == TAG_PRE || tag == TAG_SEARCH || tag == TAG_SECTION || tag == TAG_SUMMARY || tag == TAG_UL)) {
        if (in_scope(builder, tag, SCOPE_DEFAULT) < 0)
            return;
        generate_implied_end_tags(builder, TAG_COUNT);
        pop_until(builder, tag);
        return;
    }
    if (tag == TAG_SELECT) {
        if (in_scope(builder, TAG_SELECT, SCOPE_DEFAULT) < 0)
            return;
        pop_until(builder, TAG_SELECT);
        return;
    }
    if (tag == TAG_FORM) {
        if (!has_open(builder, TAG_TEMPLATE)) {
            uint32_t form = builder->form;
            builder->form = NODE_NONE;
            if (form == NODE_NONE || !node_in_scope(builder, form, SCOPE_DEFAULT))
                return;
            generate_implied_end_tags(builder, TAG_COUNT);
            remove_from_stack(builder, form);
            return;
        }
        if (in_scope(builder, TAG_FORM, SCOPE_DEFAULT) < 0)
            return;
        generate_implied_end_tags(builder, TAG_COUNT);
        pop_until(builder, TAG_FORM);
        return;
    }
    if (tag == TAG_P) {
        if (in_scope(builder, TAG_P, SCOPE_BUTTON) < 0)
            insert_implied(builder, "p");
        close_paragraph(builder);
        return;
    }
    if (tag == TAG_LI) {
        if (in_scope(builder, TAG_LI, SCOPE_LIST_ITEM) < 0)
            return;
        generate_implied_end_tags(builder, TAG_LI);
        pop_until(builder, TAG_LI);
        return;
    }
    if ((tag == TAG_DD || tag == TAG_DT)) {
        if (in_scope(builder, tag, SCOPE_DEFAULT) < 0)
            return;
        generate_implied_end_tags(builder, tag);
        pop_until(builder, tag);
        return;
    }
    if ((tag == TAG_H1 || tag == TAG_H2 || tag == TAG_H3 || tag == TAG_H4 || tag == TAG_H5 || tag == TAG_H6)) {
        if (!heading_in_scope(builder))
            return;
        generate_implied_end_tags(builder, TAG_COUNT);
        while (builder->open_count > 0) {
            uint32_t node = current_node(builder);
            pop(builder);
            if (is_heading_node(builder, node))
                break;
        }
        return;
    }
    if ((tag == TAG_A || tag == TAG_B || tag == TAG_BIG || tag == TAG_CODE || tag == TAG_EM || tag == TAG_FONT || tag == TAG_I || tag == TAG_NOBR || tag == TAG_S || tag == TAG_SMALL || tag == TAG_STRIKE || tag == TAG_STRONG || tag == TAG_TT || tag == TAG_U)) {
        if (adoption_agency(builder, token))
            any_other_end_tag(builder, token);
        return;
    }
    if ((tag == TAG_APPLET || tag == TAG_MARQUEE || tag == TAG_OBJECT)) {
        if (in_scope(builder, tag, SCOPE_DEFAULT) < 0)
            return;
        generate_implied_end_tags(builder, TAG_COUNT);
        pop_until(builder, tag);
        clear_to_last_marker(builder);
        return;
    }
    if (tag == TAG_BR) {
        Token start = *token;
        start.kind = TOKEN_START_TAG;
        start.attribute_count = 0;
        start.self_closing = 0;
        in_body_start_tag(builder, &start);
        return;
    }
    any_other_end_tag(builder, token);
}

static void in_body(TreeBuilder *builder, const Token *token)
{
    switch (token->kind) {
    case TOKEN_TEXT: {
        const char *text = token->data;
        size_t length = token->length;
        if (builder->skip_next_newline && length > 0 && text[0] == '\n') {
            text++;
            length--;
        }
        body_text(builder, text, length);
        return;
    }
    case TOKEN_COMMENT:
        insert_comment(builder, token);
        return;
    case TOKEN_DOCTYPE:
        return;
    case TOKEN_END_OF_FILE:
        if (builder->template_mode_count > 0) {
            builder->mode = MODE_IN_TEMPLATE;
            process(builder, token);
        }
        return;
    case TOKEN_START_TAG:
        in_body_start_tag(builder, token);
        return;
    case TOKEN_END_TAG:
        in_body_end_tag(builder, token);
        return;
    }
}

static void in_text(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_TEXT) {
        const char *text = token->data;
        size_t length = token->length;
        if (builder->skip_next_newline && length > 0 && text[0] == '\n') {
            text++;
            length--;
        }
        insert_text(builder, text, length);
        return;
    }
    if (token->kind == TOKEN_END_OF_FILE) {
        pop(builder);
        builder->mode = builder->original_mode;
        process(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG) {
        pop(builder);
        builder->mode = builder->original_mode;
    }
}

// Foster parenting: "anything else" in table modes goes through in body with insertions
// redirected before the table.
static void in_body_fostered(TreeBuilder *builder, const Token *token)
{
    builder->foster_parenting = 1;
    in_body(builder, token);
    builder->foster_parenting = 0;
}

static void in_table(TreeBuilder *builder, const Token *token)
{
    TagId tag = token->kind == TOKEN_START_TAG || token->kind == TOKEN_END_TAG ? (TagId)token->tag : TAG_COUNT;
    switch (token->kind) {
    case TOKEN_TEXT:
        if (node_in(builder, current_node(builder), "table tbody template tfoot thead tr")) {
            // In table text: the tokenizer hands out maximal runs, so the run is the
            // pending text. All whitespace stays where it is; anything else is fostered.
            int all_whitespace = 1;
            for (size_t index = 0; index < token->length && all_whitespace; index++) {
                if (token->data[index] != 0 && !is_whitespace(token->data[index]))
                    all_whitespace = 0;
            }
            if (all_whitespace)
                insert_text_without_nul(builder, token->data, token->length);
            else
                in_body_fostered(builder, token);
            return;
        }
        break;
    case TOKEN_COMMENT:
        insert_comment(builder, token);
        return;
    case TOKEN_DOCTYPE:
        return;
    case TOKEN_END_OF_FILE:
        in_body(builder, token);
        return;
    case TOKEN_START_TAG:
        if (tag == TAG_CAPTION) {
            clear_to_table_context(builder, "table template html");
            push_marker(builder);
            insert_html_element(builder, token);
            builder->mode = MODE_IN_CAPTION;
            return;
        }
        if (tag == TAG_COLGROUP) {
            clear_to_table_context(builder, "table template html");
            insert_html_element(builder, token);
            builder->mode = MODE_IN_COLUMN_GROUP;
            return;
        }
        if (tag == TAG_COL) {
            clear_to_table_context(builder, "table template html");
            insert_implied(builder, "colgroup");
            builder->mode = MODE_IN_COLUMN_GROUP;
            process(builder, token);
            return;
        }
        if ((tag == TAG_TBODY || tag == TAG_TFOOT || tag == TAG_THEAD)) {
            clear_to_table_context(builder, "table template html");
            insert_html_element(builder, token);
            builder->mode = MODE_IN_TABLE_BODY;
            return;
        }
        if ((tag == TAG_TD || tag == TAG_TH || tag == TAG_TR)) {
            clear_to_table_context(builder, "table template html");
            insert_implied(builder, "tbody");
            builder->mode = MODE_IN_TABLE_BODY;
            process(builder, token);
            return;
        }
        if (tag == TAG_TABLE) {
            if (in_scope(builder, TAG_TABLE, SCOPE_TABLE) < 0)
                return;
            pop_until(builder, TAG_TABLE);
            reset_insertion_mode(builder);
            process(builder, token);
            return;
        }
        if ((tag == TAG_STYLE || tag == TAG_SCRIPT || tag == TAG_TEMPLATE)) {
            in_head(builder, token);
            return;
        }
        if (tag == TAG_INPUT && is_hidden_input(token)) {
            insert_html_element(builder, token);
            pop(builder);
            return;
        }
        if (tag == TAG_FORM) {
            if (has_open(builder, TAG_TEMPLATE) || builder->form != NODE_NONE)
                return;
            builder->form = insert_html_element(builder, token);
            pop(builder);
            return;
        }
        break;
    case TOKEN_END_TAG:
        if (tag == TAG_TABLE) {
            if (in_scope(builder, TAG_TABLE, SCOPE_TABLE) < 0)
                return;
            pop_until(builder, TAG_TABLE);
            reset_insertion_mode(builder);
            return;
        }
        if ((tag == TAG_BODY || tag == TAG_CAPTION || tag == TAG_COL || tag == TAG_COLGROUP || tag == TAG_HTML || tag == TAG_TBODY || tag == TAG_TD || tag == TAG_TFOOT || tag == TAG_TH || tag == TAG_THEAD || tag == TAG_TR))
            return;
        if (tag == TAG_TEMPLATE) {
            in_head(builder, token);
            return;
        }
        break;
    }
    in_body_fostered(builder, token);
}

static void in_caption(TreeBuilder *builder, const Token *token)
{
    int ends = token->kind == TOKEN_END_TAG && token_is(token, "caption");
    int closes = (token->kind == TOKEN_START_TAG && token_in(token, "caption col colgroup tbody td tfoot th thead tr")) ||
                 (token->kind == TOKEN_END_TAG && token_is(token, "table"));
    if (ends || closes) {
        if (in_scope(builder, TAG_CAPTION, SCOPE_TABLE) < 0)
            return;
        generate_implied_end_tags(builder, TAG_COUNT);
        pop_until(builder, TAG_CAPTION);
        clear_to_last_marker(builder);
        builder->mode = MODE_IN_TABLE;
        if (closes)
            process(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG && token_in(token, "body col colgroup html tbody td tfoot th thead tr"))
        return;
    in_body(builder, token);
}

static void in_column_group(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_TEXT) {
        size_t skip = leading_whitespace(token);
        insert_text(builder, token->data, skip);
        if (skip == token->length)
            return;
        Token rest = rest_of(token, skip);
        if (!node_is(builder, current_node(builder), TAG_COLGROUP))
            return;
        pop(builder);
        builder->mode = MODE_IN_TABLE;
        process(builder, &rest);
        return;
    }
    if (token->kind == TOKEN_COMMENT) {
        insert_comment(builder, token);
        return;
    }
    if (token->kind == TOKEN_DOCTYPE)
        return;
    if (token->kind == TOKEN_START_TAG && token_is(token, "html")) {
        in_body(builder, token);
        return;
    }
    if (token->kind == TOKEN_START_TAG && token_is(token, "col")) {
        insert_html_element(builder, token);
        pop(builder);
        return;
    }
    if (token->kind == TOKEN_END_TAG && token_is(token, "colgroup")) {
        if (node_is(builder, current_node(builder), TAG_COLGROUP)) {
            pop(builder);
            builder->mode = MODE_IN_TABLE;
        }
        return;
    }
    if (token->kind == TOKEN_END_TAG && token_is(token, "col"))
        return;
    if ((token->kind == TOKEN_START_TAG || token->kind == TOKEN_END_TAG) && token_is(token, "template")) {
        in_head(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_OF_FILE) {
        in_body(builder, token);
        return;
    }
    if (!node_is(builder, current_node(builder), TAG_COLGROUP))
        return;
    pop(builder);
    builder->mode = MODE_IN_TABLE;
    process(builder, token);
}

static void in_table_body(TreeBuilder *builder, const Token *token)
{
    TagId tag = (TagId)token->tag;
    if (token->kind == TOKEN_START_TAG && tag == TAG_TR) {
        clear_to_table_context(builder, "tbody tfoot thead template html");
        insert_html_element(builder, token);
        builder->mode = MODE_IN_ROW;
        return;
    }
    if (token->kind == TOKEN_START_TAG && (tag == TAG_TH || tag == TAG_TD)) {
        clear_to_table_context(builder, "tbody tfoot thead template html");
        insert_implied(builder, "tr");
        builder->mode = MODE_IN_ROW;
        process(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG && (tag == TAG_TBODY || tag == TAG_TFOOT || tag == TAG_THEAD)) {
        if (in_scope(builder, tag, SCOPE_TABLE) < 0)
            return;
        clear_to_table_context(builder, "tbody tfoot thead template html");
        pop(builder);
        builder->mode = MODE_IN_TABLE;
        return;
    }
    if ((token->kind == TOKEN_START_TAG && (tag == TAG_CAPTION || tag == TAG_COL || tag == TAG_COLGROUP || tag == TAG_TBODY || tag == TAG_TFOOT || tag == TAG_THEAD)) ||
        (token->kind == TOKEN_END_TAG && tag == TAG_TABLE)) {
        if (in_scope(builder, TAG_TBODY, SCOPE_TABLE) < 0 && in_scope(builder, TAG_THEAD, SCOPE_TABLE) < 0 && in_scope(builder, TAG_TFOOT, SCOPE_TABLE) < 0)
            return;
        clear_to_table_context(builder, "tbody tfoot thead template html");
        pop(builder);
        builder->mode = MODE_IN_TABLE;
        process(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG && (tag == TAG_BODY || tag == TAG_CAPTION || tag == TAG_COL || tag == TAG_COLGROUP || tag == TAG_HTML || tag == TAG_TD || tag == TAG_TH || tag == TAG_TR))
        return;
    in_table(builder, token);
}

static void in_row(TreeBuilder *builder, const Token *token)
{
    TagId tag = (TagId)token->tag;
    if (token->kind == TOKEN_START_TAG && (tag == TAG_TH || tag == TAG_TD)) {
        clear_to_table_context(builder, "tr template html");
        insert_html_element(builder, token);
        builder->mode = MODE_IN_CELL;
        push_marker(builder);
        return;
    }
    if (token->kind == TOKEN_END_TAG && tag == TAG_TR) {
        if (in_scope(builder, TAG_TR, SCOPE_TABLE) < 0)
            return;
        clear_to_table_context(builder, "tr template html");
        pop(builder);
        builder->mode = MODE_IN_TABLE_BODY;
        return;
    }
    if ((token->kind == TOKEN_START_TAG && (tag == TAG_CAPTION || tag == TAG_COL || tag == TAG_COLGROUP || tag == TAG_TBODY || tag == TAG_TFOOT || tag == TAG_THEAD || tag == TAG_TR)) ||
        (token->kind == TOKEN_END_TAG && tag == TAG_TABLE)) {
        if (in_scope(builder, TAG_TR, SCOPE_TABLE) < 0)
            return;
        clear_to_table_context(builder, "tr template html");
        pop(builder);
        builder->mode = MODE_IN_TABLE_BODY;
        process(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG && (tag == TAG_TBODY || tag == TAG_TFOOT || tag == TAG_THEAD)) {
        if (in_scope(builder, tag, SCOPE_TABLE) < 0 || in_scope(builder, TAG_TR, SCOPE_TABLE) < 0)
            return;
        clear_to_table_context(builder, "tr template html");
        pop(builder);
        builder->mode = MODE_IN_TABLE_BODY;
        process(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG && (tag == TAG_BODY || tag == TAG_CAPTION || tag == TAG_COL || tag == TAG_COLGROUP || tag == TAG_HTML || tag == TAG_TD || tag == TAG_TH))
        return;
    in_table(builder, token);
}

static void in_cell(TreeBuilder *builder, const Token *token)
{
    TagId tag = (TagId)token->tag;
    if (token->kind == TOKEN_END_TAG && (tag == TAG_TD || tag == TAG_TH)) {
        if (in_scope(builder, tag, SCOPE_TABLE) < 0)
            return;
        generate_implied_end_tags(builder, TAG_COUNT);
        pop_until(builder, tag);
        clear_to_last_marker(builder);
        builder->mode = MODE_IN_ROW;
        return;
    }
    if (token->kind == TOKEN_START_TAG && (tag == TAG_CAPTION || tag == TAG_COL || tag == TAG_COLGROUP || tag == TAG_TBODY || tag == TAG_TD || tag == TAG_TFOOT || tag == TAG_TH || tag == TAG_THEAD || tag == TAG_TR)) {
        if (in_scope(builder, TAG_TD, SCOPE_TABLE) < 0 && in_scope(builder, TAG_TH, SCOPE_TABLE) < 0)
            return;
        close_cell(builder);
        process(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG && (tag == TAG_BODY || tag == TAG_CAPTION || tag == TAG_COL || tag == TAG_COLGROUP || tag == TAG_HTML))
        return;
    if (token->kind == TOKEN_END_TAG && (tag == TAG_TABLE || tag == TAG_TBODY || tag == TAG_TFOOT || tag == TAG_THEAD || tag == TAG_TR)) {
        if (in_scope(builder, tag, SCOPE_TABLE) < 0)
            return;
        close_cell(builder);
        process(builder, token);
        return;
    }
    in_body(builder, token);
}

static void in_template(TreeBuilder *builder, const Token *token)
{
    switch (token->kind) {
    case TOKEN_TEXT:
    case TOKEN_COMMENT:
    case TOKEN_DOCTYPE:
        in_body(builder, token);
        return;
    case TOKEN_START_TAG: {
        if (token_in(token, "base basefont bgsound link meta noframes script style template title")) {
            in_head(builder, token);
            return;
        }
        InsertionMode next = MODE_IN_BODY;
        if (token_in(token, "caption colgroup tbody tfoot thead"))
            next = MODE_IN_TABLE;
        else if (token_is(token, "col"))
            next = MODE_IN_COLUMN_GROUP;
        else if (token_is(token, "tr"))
            next = MODE_IN_TABLE_BODY;
        else if (token_in(token, "td th"))
            next = MODE_IN_ROW;
        pop_template_mode(builder);
        push_template_mode(builder, next);
        builder->mode = next;
        process(builder, token);
        return;
    }
    case TOKEN_END_TAG:
        if (token_is(token, "template"))
            in_head(builder, token);
        return;
    case TOKEN_END_OF_FILE:
        if (!has_open(builder, TAG_TEMPLATE))
            return;
        pop_until(builder, TAG_TEMPLATE);
        clear_to_last_marker(builder);
        pop_template_mode(builder);
        reset_insertion_mode(builder);
        process(builder, token);
        return;
    }
}

static void after_body(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_TEXT) {
        size_t skip = leading_whitespace(token);
        if (skip > 0) {
            Token spaces = text_token(token->data, skip);
            in_body(builder, &spaces);
        }
        if (skip == token->length)
            return;
        Token rest = rest_of(token, skip);
        builder->mode = MODE_IN_BODY;
        process(builder, &rest);
        return;
    }
    if (token->kind == TOKEN_COMMENT) {
        insert_comment_at(builder, (Place){builder->open_count ? builder->open[0] : builder->root, NODE_NONE}, token);
        return;
    }
    if (token->kind == TOKEN_DOCTYPE || token->kind == TOKEN_END_OF_FILE)
        return;
    if (token->kind == TOKEN_START_TAG && token_is(token, "html")) {
        in_body(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG && token_is(token, "html")) {
        if (builder->context == NODE_NONE)
            builder->mode = MODE_AFTER_AFTER_BODY;
        return;
    }
    builder->mode = MODE_IN_BODY;
    process(builder, token);
}

// Frameset modes keep whitespace only.
static void frameset_whitespace(TreeBuilder *builder, const Token *token)
{
    for (size_t index = 0; index < token->length; index++) {
        if (is_whitespace(token->data[index]))
            insert_text(builder, token->data + index, 1);
    }
}

static void in_frameset(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_TEXT) {
        frameset_whitespace(builder, token);
        return;
    }
    if (token->kind == TOKEN_COMMENT) {
        insert_comment(builder, token);
        return;
    }
    if (token->kind == TOKEN_START_TAG) {
        if (token_is(token, "html"))
            in_body(builder, token);
        else if (token_is(token, "frameset"))
            insert_html_element(builder, token);
        else if (token_is(token, "frame")) {
            insert_html_element(builder, token);
            pop(builder);
        } else if (token_is(token, "noframes"))
            in_head(builder, token);
        return;
    }
    if (token->kind == TOKEN_END_TAG && token_is(token, "frameset")) {
        if (builder->open_count <= 1)
            return;
        pop(builder);
        if (builder->context == NODE_NONE && !node_named(builder, current_node(builder), "frameset"))
            builder->mode = MODE_AFTER_FRAMESET;
    }
}

static void after_frameset(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_TEXT)
        frameset_whitespace(builder, token);
    else if (token->kind == TOKEN_COMMENT)
        insert_comment(builder, token);
    else if (token->kind == TOKEN_START_TAG && token_is(token, "html"))
        in_body(builder, token);
    else if (token->kind == TOKEN_END_TAG && token_is(token, "html"))
        builder->mode = MODE_AFTER_AFTER_FRAMESET;
    else if (token->kind == TOKEN_START_TAG && token_is(token, "noframes"))
        in_head(builder, token);
}

static void after_after_body(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_COMMENT) {
        insert_comment_at(builder, (Place){builder->root, NODE_NONE}, token);
        return;
    }
    if (token->kind == TOKEN_DOCTYPE || (token->kind == TOKEN_START_TAG && token_is(token, "html"))) {
        in_body(builder, token);
        return;
    }
    if (token->kind == TOKEN_TEXT) {
        size_t skip = leading_whitespace(token);
        if (skip > 0) {
            Token spaces = text_token(token->data, skip);
            in_body(builder, &spaces);
        }
        if (skip == token->length)
            return;
        Token rest = rest_of(token, skip);
        builder->mode = MODE_IN_BODY;
        process(builder, &rest);
        return;
    }
    if (token->kind == TOKEN_END_OF_FILE)
        return;
    builder->mode = MODE_IN_BODY;
    process(builder, token);
}

static void after_after_frameset(TreeBuilder *builder, const Token *token)
{
    if (token->kind == TOKEN_COMMENT) {
        insert_comment_at(builder, (Place){builder->root, NODE_NONE}, token);
        return;
    }
    if (token->kind == TOKEN_DOCTYPE || (token->kind == TOKEN_START_TAG && token_is(token, "html"))) {
        in_body(builder, token);
        return;
    }
    if (token->kind == TOKEN_TEXT) {
        for (size_t index = 0; index < token->length; index++) {
            if (is_whitespace(token->data[index])) {
                Token space = text_token(token->data + index, 1);
                in_body(builder, &space);
            }
        }
        return;
    }
    if (token->kind == TOKEN_START_TAG && token_is(token, "noframes"))
        in_head(builder, token);
}

static void process(TreeBuilder *builder, const Token *token)
{
    if (builder->document->out_of_memory)
        return;
    if (use_foreign_rules(builder, token) && !foreign_content(builder, token))
        return;
    switch (builder->mode) {
    case MODE_INITIAL:
        initial(builder, token);
        break;
    case MODE_BEFORE_HTML:
        before_html(builder, token);
        break;
    case MODE_BEFORE_HEAD:
        before_head(builder, token);
        break;
    case MODE_IN_HEAD:
        in_head(builder, token);
        break;
    case MODE_IN_HEAD_NOSCRIPT:
        in_head_noscript(builder, token);
        break;
    case MODE_AFTER_HEAD:
        after_head(builder, token);
        break;
    case MODE_IN_BODY:
        in_body(builder, token);
        break;
    case MODE_TEXT:
        in_text(builder, token);
        break;
    case MODE_IN_TABLE:
        in_table(builder, token);
        break;
    case MODE_IN_CAPTION:
        in_caption(builder, token);
        break;
    case MODE_IN_COLUMN_GROUP:
        in_column_group(builder, token);
        break;
    case MODE_IN_TABLE_BODY:
        in_table_body(builder, token);
        break;
    case MODE_IN_ROW:
        in_row(builder, token);
        break;
    case MODE_IN_CELL:
        in_cell(builder, token);
        break;
    case MODE_IN_TEMPLATE:
        in_template(builder, token);
        break;
    case MODE_AFTER_BODY:
        after_body(builder, token);
        break;
    case MODE_IN_FRAMESET:
        in_frameset(builder, token);
        break;
    case MODE_AFTER_FRAMESET:
        after_frameset(builder, token);
        break;
    case MODE_AFTER_AFTER_BODY:
        after_after_body(builder, token);
        break;
    case MODE_AFTER_AFTER_FRAMESET:
        after_after_frameset(builder, token);
        break;
    }
}

// ---- running it ----------------------------------------------------------------------------

static void run(TreeBuilder *builder, HtmlTokenizer *tokenizer)
{
    Document *document = builder->document;
    for (;;) {
        // The tokenizer needs to know about foreign content for <![CDATA[.
        uint32_t adjusted = adjusted_current_node(builder);
        tokenizer->cdata_allowed = adjusted != NODE_NONE && is_element(builder, adjusted) && !is_html(builder, adjusted);
        const Token *token = html_tokenizer_next(tokenizer);
        if (document->out_of_memory)
            break;
        // One TagId lookup per tag token; the modes switch on it.
        if (token->kind == TOKEN_START_TAG || token->kind == TOKEN_END_TAG)
            ((Token *)token)->tag = (uint16_t)tag_lookup(token->data, token->length);
        if (builder->skip_next_newline > 0)
            builder->skip_next_newline--;
        process(builder, token);
        if (token->kind == TOKEN_END_OF_FILE)
            break;
        // XML has no void-element rule: a self-closed element is empty. Foreign content
        // already honours the flag, and an HTML void element was never pushed.
        if (__builtin_expect(builder->xhtml, 0) && token->kind == TOKEN_START_TAG && token->self_closing && same_name(builder, current_node(builder), token)) {
            Token end = *token;
            end.kind = TOKEN_END_TAG;
            end.self_closing = 0;
            end.attribute_count = 0;
            process(builder, &end);
            // <style/> or <script/> had switched the tokenizer to raw text for the content
            // that, here, is not there.
            tokenizer->state = TOKENIZER_DATA;
        }
    }
}

// The XML parser does not treat <style> and <script> as raw text: a CDATA section is
// text taken literally (its markers go), a comment is dropped and character references
// are decoded. CSS2-era tests wrap every style sheet in <![CDATA[ ]]>; read as HTML text
// the sheet is one bracketed block that matches nothing. Only the predefined entities and
// numeric references are decoded (no DTD is read). Every rewrite is shorter than its
// input, so the text is rewritten where it lies.
__attribute__((cold, noinline)) static void apply_xml_text_rules(Document *document)
{
    for (uint32_t node = DOCUMENT_NODE_INDEX; node != NODE_NONE; node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        Node *element = &document->nodes[node];
        if (element->kind != NODE_ELEMENT || (element->flags & (NODE_FLAG_SVG | NODE_FLAG_MATHML)) != 0)
            continue;
        if (element->tag != TAG_STYLE && element->tag != TAG_SCRIPT)
            continue;
        for (uint32_t child = element->first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            Node *text = &document->nodes[child];
            if (text->kind != NODE_TEXT)
                continue;
            char *data = document->strings + text->data_offset;
            uint32_t length = text->data_length;
            uint32_t read = 0;
            uint32_t write = 0;
            while (read < length) {
                if (read + 9 <= length && memcmp(data + read, "<![CDATA[", 9) == 0) {
                    read += 9;
                    while (read < length && !(read + 3 <= length && memcmp(data + read, "]]>", 3) == 0))
                        data[write++] = data[read++];
                    read = read + 3 <= length ? read + 3 : length;
                    continue;
                }
                if (read + 4 <= length && memcmp(data + read, "<!--", 4) == 0) {
                    read += 4;
                    while (read < length && !(read + 3 <= length && memcmp(data + read, "-->", 3) == 0))
                        read++;
                    read = read + 3 <= length ? read + 3 : length;
                    continue;
                }
                if (data[read] == '&') {
                    uint32_t end = read + 1;
                    while (end < length && end - read < 12 && data[end] != ';')
                        end++;
                    if (end < length && data[end] == ';') {
                        const char *name = data + read + 1;
                        uint32_t name_length = end - read - 1;
                        uint32_t code = 0;
                        if (bytes_equal(name, name_length, "lt"))
                            code = '<';
                        else if (bytes_equal(name, name_length, "gt"))
                            code = '>';
                        else if (bytes_equal(name, name_length, "amp"))
                            code = '&';
                        else if (bytes_equal(name, name_length, "quot"))
                            code = '"';
                        else if (bytes_equal(name, name_length, "apos"))
                            code = '\'';
                        else if (name_length >= 2 && name[0] == '#') {
                            int hex = name[1] == 'x' || name[1] == 'X';
                            for (uint32_t index = hex ? 2 : 1; index < name_length; index++) {
                                char digit = name[index];
                                uint32_t value;
                                if (digit >= '0' && digit <= '9')
                                    value = (uint32_t)(digit - '0');
                                else if (hex && digit >= 'a' && digit <= 'f')
                                    value = (uint32_t)(digit - 'a' + 10);
                                else if (hex && digit >= 'A' && digit <= 'F')
                                    value = (uint32_t)(digit - 'A' + 10);
                                else {
                                    code = 0;
                                    break;
                                }
                                code = code * (hex ? 16u : 10u) + value;
                                if (code > 0x10FFFF) {
                                    code = 0;
                                    break;
                                }
                            }
                        }
                        if (code != 0) {
                            if (code < 0x80) {
                                data[write++] = (char)code;
                            } else if (code < 0x800) {
                                data[write++] = (char)(0xC0 | (code >> 6));
                                data[write++] = (char)(0x80 | (code & 0x3F));
                            } else if (code < 0x10000) {
                                data[write++] = (char)(0xE0 | (code >> 12));
                                data[write++] = (char)(0x80 | ((code >> 6) & 0x3F));
                                data[write++] = (char)(0x80 | (code & 0x3F));
                            } else {
                                data[write++] = (char)(0xF0 | (code >> 18));
                                data[write++] = (char)(0x80 | ((code >> 12) & 0x3F));
                                data[write++] = (char)(0x80 | ((code >> 6) & 0x3F));
                                data[write++] = (char)(0x80 | (code & 0x3F));
                            }
                            read = end + 1;
                            continue;
                        }
                    }
                }
                data[write++] = data[read++];
            }
            text->data_length = write;
        }
    }
}

// <select><button><selectedcontent> shows a copy of the selected option (the last one
// with a selected attribute, else the first). The spec copies whenever an option closes;
// doing it once at the end gives the same tree for a parse.
static void fill_selectedcontent(TreeBuilder *builder)
{
    Document *document = builder->document;
    for (uint32_t select = builder->root; select != NODE_NONE; select = document_next_in_subtree(document, builder->root, select)) {
        if (!node_is(builder, select, TAG_SELECT))
            continue;
        uint32_t target = NODE_NONE;
        uint32_t first = NODE_NONE;
        uint32_t chosen = NODE_NONE;
        for (uint32_t node = document_next_in_subtree(document, select, select); node != NODE_NONE; node = document_next_in_subtree(document, select, node)) {
            if (target == NODE_NONE && node_named(builder, node, "selectedcontent"))
                target = node;
            if (node_is(builder, node, TAG_OPTION)) {
                if (first == NODE_NONE)
                    first = node;
                if (document_has_attribute(document, node, "selected"))
                    chosen = node;
            }
        }
        if (chosen == NODE_NONE)
            chosen = first;
        if (target == NODE_NONE || chosen == NODE_NONE)
            continue;
        while (document->nodes[target].first_child != NODE_NONE)
            document_remove_child(document, document->nodes[target].first_child);
        for (uint32_t child = document->nodes[chosen].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            uint32_t copy = document_clone_node(document, child, 1);
            document_append_child(document, target, copy);
        }
    }
}

static TreeBuilder *builder_create(HtmlTokenizer *tokenizer, Document *document)
{
    TreeBuilder *builder = arena_push(tokenizer->arena, sizeof *builder);
    if (!builder)
        return NULL;
    memset(builder, 0, sizeof *builder);
    builder->document = document;
    builder->tokenizer = tokenizer;
    builder->head = NODE_NONE;
    builder->form = NODE_NONE;
    builder->context = NODE_NONE;
    builder->root = DOCUMENT_NODE_INDEX;
    builder->frameset_ok = 1;
    builder->scripting = 1;
    builder->mode = MODE_INITIAL;
    tokenizer->standalone = 1;  // raw text states are this builder's call
    return builder;
}

static Document *parse(const char *input, size_t length, const char *context_name, size_t context_length, int context_namespace, int xhtml,
                       int scripting);

Document *html_parse(const char *input, size_t length)
{
    return parse(input, length, NULL, 0, 0, 0, 1);
}

Document *xhtml_parse(const char *input, size_t length)
{
    return parse(input, length, NULL, 0, 0, 1, 1);
}

Document *html_parse_without_scripting(const char *input, size_t length, int xhtml)
{
    return parse(input, length, NULL, 0, 0, xhtml, 0);
}

Document *html_parse_fragment(const char *input, size_t length, const char *context_name, size_t context_length, int context_namespace)
{
    return parse(input, length, context_name, context_length, context_namespace, 0, 1);
}

// The fragment parsing algorithm's setup for a context element: the tokenizer state its
// content starts in, the html root, the template mode, the form pointer.
static void start_fragment(TreeBuilder *builder, HtmlTokenizer *tokenizer, const char *context_name, size_t context_length, int context_namespace)
{
    Namespace ns = context_namespace == 1 ? NAMESPACE_SVG : context_namespace == 2 ? NAMESPACE_MATHML : NAMESPACE_HTML;
    Token context = text_token(context_name, context_length);
    context.kind = TOKEN_START_TAG;
    context.tag = (uint16_t)(ns == NAMESPACE_HTML ? tag_lookup(context_name, context_length) : TAG_UNKNOWN);
    // The context element lives in this document but is never inserted.
    builder->context = create_element(builder, &context, ns, context_name, context_length);
    if (ns == NAMESPACE_HTML) {
        if (token_in(&context, "title textarea"))
            tokenizer->state = TOKENIZER_RCDATA;
        else if (token_in(&context, "style xmp iframe noembed noframes noscript"))
            tokenizer->state = TOKENIZER_RAWTEXT;
        else if (token_is(&context, "script"))
            tokenizer->state = TOKENIZER_SCRIPT_DATA;
        else if (token_is(&context, "plaintext"))
            tokenizer->state = TOKENIZER_PLAINTEXT;
        // No start tag has been emitted, so no end tag is appropriate: the whole input
        // is the element's text (raw_end_tag stays empty).
    }
    insert_html_root(builder, NULL);
    if (ns == NAMESPACE_HTML && token_is(&context, "template"))
        push_template_mode(builder, MODE_IN_TEMPLATE);
    reset_insertion_mode(builder);
    if (ns == NAMESPACE_HTML && token_is(&context, "form"))
        builder->form = builder->context;
}

static Document *parse(const char *input, size_t length, const char *context_name, size_t context_length, int context_namespace, int xhtml,
                       int scripting)
{
    Document *document = document_create();
    if (!document)
        return NULL;
    HtmlTokenizer tokenizer;
    if (html_tokenizer_init(&tokenizer, input, length) != 0) {
        document->out_of_memory = 1;
        return document;
    }
    TreeBuilder *builder = builder_create(&tokenizer, document);
    if (!builder) {
        html_tokenizer_free(&tokenizer);
        document->out_of_memory = 1;
        return document;
    }
    builder->scripting = scripting;
    document->scripting_disabled = (uint8_t)!scripting;
    if (context_name)
        start_fragment(builder, &tokenizer, context_name, context_length, context_namespace);
    builder->xhtml = xhtml;
    run(builder, &tokenizer);
    if (builder->saw_selectedcontent)
        fill_selectedcontent(builder);
    if (xhtml)
        apply_xml_text_rules(document);
    html_tokenizer_free(&tokenizer);
    return document;
}

// innerHTML's parse (#62): the fragment is built in the page's own document, under a detached
// holder, instead of in a fresh Document whose nodes were then copied over one by one with
// every string and attribute stored twice (the copy was 12 % of TodoMVC-jQuery's binding
// time, the extra document's arenas more). What the parse makes before a failure stays as
// detached garbage in the page arena, as the copy's half-built nodes did.
uint32_t html_parse_fragment_into(Document *document, const char *input, size_t length, const char *context_name, size_t context_length,
                                  int context_namespace, uint32_t *context)
{
    *context = NODE_NONE;
    if (document->out_of_memory)
        return NODE_NONE;
    HtmlTokenizer tokenizer;
    if (html_tokenizer_init(&tokenizer, input, length) != 0)
        return NODE_NONE;
    // The context name usually points into the page's string pool, which the parse may move.
    char *name = arena_push(tokenizer.arena, context_length ? context_length : 1);
    TreeBuilder *builder = name ? builder_create(&tokenizer, document) : NULL;
    uint32_t holder = builder ? document_add_node(document, NODE_DOCUMENT_FRAGMENT, TAG_UNKNOWN, NULL, 0) : NODE_NONE;
    if (holder == NODE_NONE) {
        html_tokenizer_free(&tokenizer);
        return NODE_NONE;
    }
    memcpy(name, context_name, context_length);
    builder->root = holder;
    start_fragment(builder, &tokenizer, name, context_length, context_namespace);
    run(builder, &tokenizer);
    if (builder->saw_selectedcontent)
        fill_selectedcontent(builder);
    *context = builder->context;
    html_tokenizer_free(&tokenizer);
    uint32_t html = document->nodes[holder].first_child;
    if (document->out_of_memory || html == NODE_NONE)
        return NODE_NONE;
    return html;
}
