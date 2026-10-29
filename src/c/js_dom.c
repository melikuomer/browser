// The DOM as script sees it: document, elements, text nodes, events and timers, all as
// thin C functions over the page's Document arena (js_page.h has the lifetimes).
//
// Node wrappers carry no pointer, only the node's index (stored as index + 1 in the
// opaque slot, so node 0, the document, is not a NULL opaque). Every call finds its page
// through the context opaque, which page_destroy clears before anything is freed. So a
// wrapper or function that outlives its page (kept by a queued job, or by a test holding
// a reference) throws InvalidStateError when used, instead of reading a freed arena.
//
// Collections (children, childNodes, querySelectorAll) are plain arrays, snapshots
// rather than live lists. There is no Event constructor, dispatchEvent, click(),
// document.write, onclick-style attributes or CSS beyond style.display = 'none'.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "js_page.h"
#include "media_player.h"
#include "selector.h"
#include "image.h"
#include "style.h"
#include "timing.h"

// More pending timers than this is a page that schedules faster than it fires; refuse
// further ones rather than let the array grow until the app dies.
#define TIMER_MAXIMUM_COUNT 10000
// Browsers clamp setInterval(fn, 0) too; without a floor an interval spins the JS thread.
#define INTERVAL_MINIMUM_MS 4

static JSClassID node_class_id;
static JSClassID token_list_class_id;
static JSClassID style_class_id;
static const JSClassExoticMethods style_exotic;  // element.style, defined with the style code below
static JSClassID event_class_id;

// Event state lives in the page's JS heap, owned by the Event object (freed by its
// finalizer), because a listener may keep the event after dispatch returns.
typedef struct EventState {
    JSAtom type;
    uint32_t target;
    uint32_t current_target;
    uint8_t bubbles;
    uint8_t cancelable;
    uint8_t default_prevented;
    uint8_t stop_propagation;
    uint8_t stop_immediate;
    uint8_t phase;
    uint8_t trusted;      // made by the browser (taps, load), not by script
    uint8_t dispatching;  // in a dispatch now: dispatchEvent of it again is an error
    uint8_t composed;     // crosses shadow roots to their hosts (browser events always do)
    double time_stamp;
    // The realm of the document it was last dispatched in (target and currentTarget are
    // node indices there), 0 before any dispatch. An event made in one realm can be
    // dispatched in another: the runner builds Events in its page and dispatches them at
    // nodes of the workload's frame.
    uint32_t realm;
    // While dispatching: the path dispatch_event computed (its stack arrays), for
    // composedPath(). NULL outside a dispatch.
    const uint32_t *path;
    uint32_t path_length;
} EventState;

static void event_finalizer(JSRuntime *runtime, JSValueConst value)
{
    EventState *state = JS_GetOpaque(value, event_class_id);
    if (!state)
        return;
    JS_FreeAtomRT(runtime, state->type);
    js_free_rt(runtime, state);
}

void js_dom_register_classes(JSRuntime *runtime)
{
    JS_NewClassID(runtime, &node_class_id);
    JS_NewClassID(runtime, &token_list_class_id);
    JS_NewClassID(runtime, &style_class_id);
    JS_NewClassID(runtime, &event_class_id);
    JSClassDef node_class = { .class_name = "Node" };
    JSClassDef token_list_class = { .class_name = "DOMTokenList" };
    JSClassDef style_class = { .class_name = "CSSStyleDeclaration", .exotic = (JSClassExoticMethods *)&style_exotic };
    JSClassDef event_class = { .class_name = "Event", .finalizer = event_finalizer };
    JS_NewClass(runtime, node_class_id, &node_class);
    JS_NewClass(runtime, token_list_class_id, &token_list_class);
    JS_NewClass(runtime, style_class_id, &style_class);
    JS_NewClass(runtime, event_class_id, &event_class);
}

// ---- errors and unwrapping ----------------------------------------------------------

// A real DOMException (QuickJS-ng's intrinsic): name, message and the legacy code, which
// is what pages and testharness's assert_throws_dom check. A realm whose frame was torn
// down has lost its DOMException prototype (the instance would have none, and print as
// nothing): there it is an Error with the name set, as before m10.
static JSValue throw_dom_error(JSContext *context, const char *name, const char *message)
{
    JS_ThrowDOMException(context, name, "%s", message);
    JSValue exception = JS_GetException(context);
    JSValue prototype = JS_GetPrototype(context, exception);
    int orphan = JS_IsNull(prototype);
    JS_FreeValue(context, prototype);
    if (!orphan)
        return JS_Throw(context, exception);
    JS_FreeValue(context, exception);
    JSValue error = JS_NewError(context);
    if (JS_IsException(error))
        return error;
    JS_SetPropertyStr(context, error, "name", JS_NewString(context, name));
    JS_SetPropertyStr(context, error, "message", JS_NewString(context, message));
    return JS_Throw(context, error);
}

static JSValue throw_page_gone(JSContext *context)
{
    return throw_dom_error(context, "InvalidStateError", "this node's page is gone (the tab navigated away)");
}

static JSValue throw_status(JSContext *context, int status)
{
    switch (status) {
    case DOM_HIERARCHY_ERROR:
        return throw_dom_error(context, "HierarchyRequestError", "the node cannot be inserted there");
    case DOM_NOT_FOUND:
        return throw_dom_error(context, "NotFoundError", "the reference node is not a child of this node");
    case DOM_TOO_DEEP:
        return throw_dom_error(context, "HierarchyRequestError", "the tree would nest deeper than 512 levels");
    default:
        return throw_dom_error(context, "QuotaExceededError", "the page's DOM is out of memory");
    }
}

// Wrapper opaque: the page's realm id in the high half, node + 1 in the low half (never
// NULL, which QuickJS reads as "no opaque"). 64-bit ABIs only, which is all the APK ships.
_Static_assert(sizeof(uintptr_t) == 8, "node wrappers pack a realm id and a node index into a pointer");
static void *node_opaque(const JsPage *page, uint32_t node)
{
    return (void *)(((uintptr_t)page->realm_id << 32) | (uintptr_t)(node + 1u));
}

static uint32_t opaque_realm(const void *opaque)
{
    return (uint32_t)((uintptr_t)opaque >> 32);
}

static uint32_t opaque_node(const void *opaque)
{
    return (uint32_t)(uintptr_t)opaque - 1u;
}

// The node behind a wrapper of class_id, on a live page. Returns -1 with an exception
// pending when there is none.
static int unwrap_as(JSContext *context, JSValueConst value, JSClassID class_id, JsPage **page, uint32_t *node)
{
    *page = JS_GetContextOpaque(context);
    if (!*page) {
        throw_page_gone(context);
        return -1;
    }
    void *opaque = JS_GetOpaque(value, class_id);
    if (!opaque) {
        JS_ThrowTypeError(context, "not a DOM node");
        return -1;
    }
    if (opaque_realm(opaque) != (*page)->realm_id) {
        // A node of another document: a frame's, its parent's, or a script-made document
        // (m10). Its own page answers for it; callers that insert it adopt it first.
        JsPage *other = js_page_by_realm((*page)->tab, opaque_realm(opaque));
        if (!other) {
            throw_page_gone(context);
            return -1;
        }
        *page = other;
    }
    *node = opaque_node(opaque);
    if (*node >= (*page)->document->node_count) {
        throw_page_gone(context);
        return -1;
    }
    return 0;
}

static int unwrap(JSContext *context, JSValueConst value, JsPage **page, uint32_t *node)
{
    return unwrap_as(context, value, node_class_id, page, node);
}

static int unwrap_element(JSContext *context, JSValueConst value, JsPage **page, uint32_t *node)
{
    if (unwrap(context, value, page, node) != 0)
        return -1;
    if ((*page)->document->nodes[*node].kind != NODE_ELEMENT) {
        JS_ThrowTypeError(context, "not an element");
        return -1;
    }
    return 0;
}

static JSValue prototype_for(JsPage *node_page, uint32_t node)
{
    // Script-made documents use their realm page's prototypes.
    JsPage *page = node_page->realm_page ? node_page->realm_page : node_page;
    switch (node_page->document->nodes[node].kind) {
    case NODE_ELEMENT: {
        uint16_t tag = node_page->document->nodes[node].tag;
        if ((node_page->document->nodes[node].flags & NODE_FLAG_SVG) && tag != TAG_SVG && JS_IsObject(page->svg_prototype))
            return page->svg_prototype;
        if (tag < TAG_COUNT && JS_IsObject(page->tag_prototypes[tag]))
            return page->tag_prototypes[tag];
        return page->element_prototype;
    }
    case NODE_TEXT:
        return page->text_prototype;
    case NODE_COMMENT:
        return page->comment_prototype;
    case NODE_PROCESSING_INSTRUCTION:
        return page->processing_instruction_prototype;
    case NODE_CDATA_SECTION:
        return page->cdata_prototype;
    case NODE_DOCUMENT:
        return page->document_prototype;
    case NODE_DOCUMENT_FRAGMENT:
        if ((node_page->document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT) && JS_IsObject(page->shadow_root_prototype))
            return page->shadow_root_prototype;
        return page->fragment_prototype;
    default:
        return page->node_prototype;
    }
}

JSValue js_dom_wrap(JsPage *page, uint32_t node)
{
    JSContext *context = page->context;
    if (node == NODE_NONE || node >= page->document->node_count)
        return JS_NULL;
    if (node >= page->wrapper_capacity) {
        uint32_t capacity = page->document->node_capacity;
        JSValue *grown = arena_resize(page->document->arena, page->wrappers, (size_t)capacity * sizeof *grown);
        if (!grown)
            return JS_ThrowOutOfMemory(context);
        for (uint32_t index = page->wrapper_capacity; index < capacity; index++)
            grown[index] = JS_UNDEFINED;
        page->wrappers = grown;
        page->wrapper_capacity = capacity;
    }
    if (JS_IsUndefined(page->wrappers[node])) {
        JSValue wrapper = JS_NewObjectProtoClass(context, prototype_for(page, node), node_class_id);
        if (JS_IsException(wrapper))
            return wrapper;
        JS_SetOpaque(wrapper, node_opaque(page, node));
        page->wrappers[node] = wrapper;
    }
    return JS_DupValue(context, page->wrappers[node]);
}

// The page of a document wrapper (any document of this tab), NULL for anything else.
JsPage *js_dom_page_of_node(JsPage *page, JSValueConst value)
{
    void *opaque = JS_GetOpaque(value, node_class_id);
    if (!opaque || opaque_node(opaque) != DOCUMENT_NODE_INDEX)
        return NULL;
    return opaque_realm(opaque) == page->realm_id ? page : js_page_by_realm(page->tab, opaque_realm(opaque));
}

uint32_t js_dom_node_of(JsPage *page, JSValueConst value)
{
    void *opaque = JS_GetOpaque(value, node_class_id);
    if (!opaque || opaque_realm(opaque) != page->realm_id)
        return NODE_NONE;
    uint32_t node = opaque_node(opaque);
    return node < page->document->node_count ? node : NODE_NONE;
}

// A small object of class_id pointing at node (classList, style). Made per access: they
// hold nothing but the index, so identity does not matter.
static JSValue wrap_view(JsPage *page, uint32_t node, JSClassID class_id, JSValueConst prototype)
{
    JSValue view = JS_NewObjectProtoClass(page->context, prototype, class_id);
    if (JS_IsException(view))
        return view;
    JS_SetOpaque(view, node_opaque(page, node));
    return view;
}

// A JS string from a buffer in the page arena, which goes back to the arena right after.
static JSValue string_value(JsPage *page, char *text, size_t length)
{
    if (!text)
        return JS_ThrowOutOfMemory(page->context);
    JSValue value = JS_NewStringLen(page->context, text, length);
    arena_release(page->document->arena, text);
    return value;
}

static char ascii_lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character + 32) : character;
}

static char ascii_upper(char character)
{
    return character >= 'a' && character <= 'z' ? (char)(character - 32) : character;
}

static int is_ascii_whitespace(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\r' || character == '\f';
}

// Names script passes in, by the DOM standard's current (2025) rules, which follow what the
// HTML parser can produce rather than XML's Name production. Bytes are UTF-8, so "code
// point >= 0x80" is "byte >= 0x80".
// An element local name: starting with an ASCII letter, anything but whitespace, NUL, '/'
// and '>' after it; otherwise ':', '_' or non-ASCII first, then only ASCII letters and
// digits, '-', '.', ':', '_' and non-ASCII.
static int is_valid_element_name(const char *name, size_t length)
{
    if (length == 0)
        return 0;
    unsigned char first = (unsigned char)name[0];
    int alpha = (first | 0x20) >= 'a' && (first | 0x20) <= 'z';
    if (!alpha && first != ':' && first != '_' && first < 0x80)
        return 0;
    for (size_t index = 1; index < length; index++) {
        unsigned char character = (unsigned char)name[index];
        if (alpha) {
            if (is_ascii_whitespace((char)character) || character == 0 || character == '/' || character == '>')
                return 0;
            continue;
        }
        int letter = (character | 0x20) >= 'a' && (character | 0x20) <= 'z';
        int digit = character >= '0' && character <= '9';
        if (!letter && !digit && character != '-' && character != '.' && character != ':' && character != '_' && character < 0x80)
            return 0;
    }
    return 1;
}

// An attribute local name: non-empty, no whitespace, NUL, '/', '=' or '>'. Also used for a
// namespace prefix, whose rule is the same without '=' (a prefix with '=' is refused here).
static int is_valid_attribute_name(const char *name, size_t length)
{
    if (length == 0)
        return 0;
    for (size_t index = 0; index < length; index++) {
        char character = name[index];
        if (is_ascii_whitespace(character) || character == 0 || character == '/' || character == '=' || character == '>')
            return 0;
    }
    return 1;
}

// A qualified element name for createElementNS: prefix:local, each part checked.
static int is_valid_qualified_element_name(const char *name, size_t length)
{
    const char *colon = memchr(name, ':', length);
    if (!colon)
        return is_valid_element_name(name, length);
    size_t prefix_length = (size_t)(colon - name);
    return is_valid_attribute_name(name, prefix_length) && is_valid_element_name(colon + 1, length - prefix_length - 1);
}

// HTML attribute and tag names are ASCII case-insensitive: stored lowercase, looked up
// lowercase. Returns a NUL-terminated copy in the page arena (document_attribute wants
// one); arena_release it.
static char *lowercase_copy(Arena *arena, const char *text, size_t length)
{
    char *copy = arena_alloc(arena, length + 1);
    if (!copy)
        return NULL;
    for (size_t index = 0; index < length; index++)
        copy[index] = ascii_lower(text[index]);
    copy[length] = 0;
    return copy;
}

// ---- node properties ----------------------------------------------------------------

enum {
    PROPERTY_NODE_TYPE,
    PROPERTY_NODE_NAME,
    PROPERTY_PARENT_NODE,
    PROPERTY_PARENT_ELEMENT,
    PROPERTY_FIRST_CHILD,
    PROPERTY_LAST_CHILD,
    PROPERTY_NEXT_SIBLING,
    PROPERTY_PREVIOUS_SIBLING,
    PROPERTY_CHILD_NODES,
    PROPERTY_OWNER_DOCUMENT,
    PROPERTY_IS_CONNECTED,
    PROPERTY_TEXT_CONTENT,
    PROPERTY_TAG_NAME,
    PROPERTY_ID,
    PROPERTY_CLASS_NAME,
    PROPERTY_INNER_HTML,
    PROPERTY_OUTER_HTML,
    PROPERTY_CHILDREN,
    PROPERTY_FIRST_ELEMENT_CHILD,
    PROPERTY_LAST_ELEMENT_CHILD,
    PROPERTY_NEXT_ELEMENT_SIBLING,
    PROPERTY_PREVIOUS_ELEMENT_SIBLING,
    PROPERTY_CLASS_LIST,
    PROPERTY_STYLE,
    PROPERTY_DATA,
    PROPERTY_DOCUMENT_ELEMENT,
    PROPERTY_BODY,
    PROPERTY_HEAD,
    PROPERTY_TITLE,
    PROPERTY_LOCAL_NAME,
    PROPERTY_NAMESPACE_URI,
    PROPERTY_SHADOW_ROOT,
    PROPERTY_HOST,
    PROPERTY_MODE,
};

static uint32_t first_element_from(const Document *document, uint32_t node, int forward)
{
    while (node != NODE_NONE && document->nodes[node].kind != NODE_ELEMENT)
        node = forward ? document->nodes[node].next_sibling : document->nodes[node].previous_sibling;
    return node;
}

// A node collection: a plain array (a snapshot, not live) whose prototype adds item(),
// as NodeList and HTMLCollection have (dotnet's inline script calls .item(0)). Not on
// Array.prototype: "item" there broke real sites, which is why TC39 named it "at".
static JSValue node_list_new(JsPage *page)
{
    JSValue array = JS_NewArray(page->context);
    if (!JS_IsException(array) && JS_IsObject(page->node_list_prototype))
        JS_SetPrototype(page->context, array, page->node_list_prototype);
    return array;
}

static JSValue node_list_item(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    uint32_t index = 0;
    if (argument_count > 0 && JS_ToUint32(context, &index, arguments[0]) != 0)
        return JS_EXCEPTION;
    JSValue value = JS_GetPropertyUint32(context, this_value, index);
    if (JS_IsUndefined(value))
        return JS_NULL;
    return value;
}

static JSValue children_array(JsPage *page, uint32_t node, int elements_only)
{
    JSContext *context = page->context;
    const Document *document = page->document;
    JSValue array = node_list_new(page);
    if (JS_IsException(array))
        return array;
    uint32_t count = 0;
    for (uint32_t child = document->nodes[node].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
        if (elements_only && document->nodes[child].kind != NODE_ELEMENT)
            continue;
        JSValue wrapper = js_dom_wrap(page, child);
        if (JS_IsException(wrapper) || JS_SetPropertyUint32(context, array, count, wrapper) < 0) {
            JS_FreeValue(context, array);
            return JS_EXCEPTION;
        }
        count++;
    }
    return array;
}

// Upper-case tag name for elements ("DIV"), the DOM's fixed names for the rest.
static JSValue node_name(JsPage *page, uint32_t node)
{
    JSContext *context = page->context;
    const Node *current = &page->document->nodes[node];
    switch (current->kind) {
    case NODE_ELEMENT: {
        size_t length;
        const char *name = document_element_name(page->document, node, &length);
        // Foreign elements (svg, math) keep their names as written.
        if (current->flags & (NODE_FLAG_SVG | NODE_FLAG_MATHML))
            return JS_NewStringLen(context, name, length);
        char *upper = arena_alloc(page->document->arena, length + 1);
        if (!upper)
            return JS_ThrowOutOfMemory(context);
        for (size_t index = 0; index < length; index++)
            upper[index] = ascii_upper(name[index]);
        return string_value(page, upper, length);
    }
    case NODE_TEXT:
        return JS_NewString(context, "#text");
    case NODE_COMMENT:
        return JS_NewString(context, "#comment");
    case NODE_CDATA_SECTION:
        return JS_NewString(context, "#cdata-section");
    case NODE_PROCESSING_INSTRUCTION: {
        size_t target_length;
        const char *target = document_attribute(page->document, node, "target", &target_length);
        return JS_NewStringLen(context, target ? target : "", target_length);
    }
    case NODE_DOCUMENT:
        return JS_NewString(context, "#document");
    case NODE_DOCUMENT_FRAGMENT:
        return JS_NewString(context, "#document-fragment");
    default:
        return JS_NewStringLen(context, page->document->strings + current->data_offset, current->data_length);
    }
}

static JSValue attribute_string(JsPage *page, uint32_t node, const char *name)
{
    size_t length;
    const char *value = document_attribute(page->document, node, name, &length);
    return JS_NewStringLen(page->context, value ? value : "", value ? length : 0);
}

// ---- MutationObserver bookkeeping ---------------------------------------------------
//
// Only while an observer is connected (page->observer_count): the common page pays one
// integer compare per mutation. Old values are copied before the change because the string
// pool may move under it.

typedef struct OldAttribute {
    char *value;  // page arena copy, NULL when the attribute was absent
    size_t length;
    int had;
} OldAttribute;

static OldAttribute capture_attribute(JsPage *page, uint32_t node, const char *name)
{
    OldAttribute old = {NULL, 0, 0};
    if (page->observer_count <= 0)
        return old;
    size_t length;
    const char *value = document_attribute(page->document, node, name, &length);
    if (!value)
        return old;
    old.had = 1;
    old.value = arena_alloc(page->document->arena, length ? length : 1);
    if (old.value && length)
        memcpy(old.value, value, length);
    old.length = old.value ? length : 0;
    return old;
}

static void report_attribute(JsPage *page, uint32_t node, const char *name, OldAttribute *old)
{
    if (page->observer_count > 0)
        js_web_attribute(page, node, name, strlen(name), old->value ? old->value : "", old->length, old->had);
    if (old->value)
        arena_release(page->document->arena, old->value);
    old->value = NULL;
}

// Where child sits now, for the removal half of a move.
typedef struct OldPlace {
    uint32_t parent;
    uint32_t previous;
    uint32_t next;
} OldPlace;

static OldPlace capture_place(JsPage *page, uint32_t child)
{
    const Node *node = &page->document->nodes[child];
    OldPlace place = {node->parent, node->previous_sibling, node->next_sibling};
    return place;
}

static void report_removal(JsPage *page, uint32_t child, OldPlace place)
{
    if (page->observer_count > 0 && place.parent != NODE_NONE)
        js_web_child_list(page, place.parent, NULL, 0, &child, 1, place.previous, place.next);
    if (place.parent != NODE_NONE)
        media_subtree_removed(page, child);
}

static void report_insertion(JsPage *page, uint32_t child)
{
    if (page->observer_count <= 0)
        return;
    const Node *node = &page->document->nodes[child];
    js_web_child_list(page, node->parent, &child, 1, NULL, 0, node->previous_sibling, node->next_sibling);
}

// The children of node as an arena array (NULL when there are none or nobody observes).
static uint32_t *capture_children(JsPage *page, uint32_t node, uint32_t *count)
{
    *count = 0;
    if (page->observer_count <= 0)
        return NULL;
    const Document *document = page->document;
    uint32_t total = 0;
    for (uint32_t child = document->nodes[node].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling)
        total++;
    if (total == 0)
        return NULL;
    uint32_t *children = arena_alloc(page->document->arena, (size_t)total * sizeof *children);
    if (!children)
        return NULL;
    for (uint32_t child = document->nodes[node].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling)
        children[(*count)++] = child;
    return children;
}

// textContent/innerHTML replaced every child: one record with both lists.
static void report_replaced_children(JsPage *page, uint32_t node, uint32_t *removed, uint32_t removed_count)
{
    if (page->observer_count > 0) {
        uint32_t added_count;
        uint32_t *added = capture_children(page, node, &added_count);
        js_web_child_list(page, node, added, added_count, removed, removed_count, NODE_NONE, NODE_NONE);
        if (added)
            arena_release(page->document->arena, added);
    }
    if (removed)
        arena_release(page->document->arena, removed);
}

static JSValue node_get(JSContext *context, JSValueConst this_value, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    const Document *document = page->document;
    const Node *current = &document->nodes[node];
    int is_element = current->kind == NODE_ELEMENT;
    switch (magic) {
    case PROPERTY_NODE_TYPE: {
        static const int node_types[] = { 9, 1, 3, 8, 10, 11, 7, 4 };
        return JS_NewInt32(context, current->kind < sizeof node_types / sizeof node_types[0] ? node_types[current->kind] : 0);
    }
    case PROPERTY_NODE_NAME:
    case PROPERTY_TAG_NAME:
        return node_name(page, node);
    case PROPERTY_LOCAL_NAME: {
        if (!is_element)
            return JS_NULL;
        size_t length;
        const char *name = document_element_name(document, node, &length);
        return JS_NewStringLen(context, name, length);
    }
    case PROPERTY_NAMESPACE_URI:
        if (!is_element)
            return JS_NULL;
        return JS_NewString(context, (current->flags & NODE_FLAG_SVG)      ? "http://www.w3.org/2000/svg"
                                     : (current->flags & NODE_FLAG_MATHML) ? "http://www.w3.org/1998/Math/MathML"
                                                                            : "http://www.w3.org/1999/xhtml");
    case PROPERTY_PARENT_NODE:
        return js_dom_wrap(page, current->parent);
    case PROPERTY_PARENT_ELEMENT:
        if (current->parent == NODE_NONE || document->nodes[current->parent].kind != NODE_ELEMENT)
            return JS_NULL;
        return js_dom_wrap(page, current->parent);
    case PROPERTY_FIRST_CHILD:
        return js_dom_wrap(page, current->first_child);
    case PROPERTY_LAST_CHILD:
        return js_dom_wrap(page, current->last_child);
    case PROPERTY_NEXT_SIBLING:
        return js_dom_wrap(page, current->next_sibling);
    case PROPERTY_PREVIOUS_SIBLING:
        return js_dom_wrap(page, current->previous_sibling);
    case PROPERTY_CHILD_NODES:
        return children_array(page, node, 0);
    case PROPERTY_CHILDREN:
        return children_array(page, node, 1);
    case PROPERTY_OWNER_DOCUMENT:
        return node == DOCUMENT_NODE_INDEX ? JS_NULL : js_dom_wrap(page, DOCUMENT_NODE_INDEX);
    case PROPERTY_IS_CONNECTED:
        return JS_NewBool(context, document_is_connected(document, node));
    case PROPERTY_SHADOW_ROOT: {
        uint32_t root = document_shadow_root(document, node);
        if (root == NODE_NONE || (document->nodes[root].flags & NODE_FLAG_SHADOW_CLOSED))
            return JS_NULL;
        return js_dom_wrap(page, root);
    }
    case PROPERTY_HOST:
        return js_dom_wrap(page, document_shadow_host(document, node));
    case PROPERTY_MODE:
        return JS_NewString(context, (current->flags & NODE_FLAG_SHADOW_CLOSED) ? "closed" : "open");
    case PROPERTY_TEXT_CONTENT:
    case PROPERTY_DATA: {
        if (current->kind == NODE_DOCUMENT || current->kind == NODE_DOCTYPE)
            return JS_NULL;
        size_t length;
        char *text = document_text_content(document, node, &length);
        return string_value(page, text, length);
    }
    case PROPERTY_FIRST_ELEMENT_CHILD:
        return js_dom_wrap(page, first_element_from(document, current->first_child, 1));
    case PROPERTY_LAST_ELEMENT_CHILD:
        return js_dom_wrap(page, first_element_from(document, current->last_child, 0));
    case PROPERTY_NEXT_ELEMENT_SIBLING:
        return js_dom_wrap(page, first_element_from(document, current->next_sibling, 1));
    case PROPERTY_PREVIOUS_ELEMENT_SIBLING:
        return js_dom_wrap(page, first_element_from(document, current->previous_sibling, 0));
    case PROPERTY_DOCUMENT_ELEMENT:
        return js_dom_wrap(page, document_html_element(document));
    case PROPERTY_BODY:
        return js_dom_wrap(page, document_body_element(document));
    case PROPERTY_HEAD:
        return js_dom_wrap(page, document_find_first(document, TAG_HEAD));
    case PROPERTY_TITLE: {
        size_t length;
        char *title = document_title(document, &length);
        if (!title)
            return JS_NewString(context, "");
        return string_value(page, title, length);
    }
    default:
        break;
    }
    if (magic == PROPERTY_INNER_HTML && (current->flags & NODE_FLAG_SHADOW_ROOT)) {
        size_t length;
        char *html = document_serialize_children(document, node, &length);
        return string_value(page, html, length);
    }
    if (!is_element)
        return JS_UNDEFINED;
    switch (magic) {
    case PROPERTY_ID:
        return attribute_string(page, node, "id");
    case PROPERTY_CLASS_NAME:
        return attribute_string(page, node, "class");
    case PROPERTY_INNER_HTML: {
        size_t length;
        char *html = document_serialize_children(document, node, &length);
        return string_value(page, html, length);
    }
    case PROPERTY_OUTER_HTML: {
        size_t length;
        char *html = document_serialize_node(document, node, &length);
        return string_value(page, html, length);
    }
    case PROPERTY_CLASS_LIST:
        return wrap_view(page, node, token_list_class_id, page->token_list_prototype);
    case PROPERTY_STYLE:
        return wrap_view(page, node, style_class_id, page->style_prototype);
    default:
        return JS_UNDEFINED;
    }
}

// outerHTML = markup: parsed in the parent's context and put where the element was (#126: z-lib's
// components). Done through the page's own insertAdjacentHTML('beforebegin') and remove(), so the
// parse context, custom-element reactions and mutation records are the ones those already make.
// Kept native rather than a prelude accessor: redefining the property from script cost every
// navigation ~250 us (prelude A/B, logs/*-126-prelude-ab-2.log).
static JSValue element_outer_html_set(JSContext *context, JSValueConst this_value, JSValueConst value, int magic)
{
    (void)magic;
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    uint32_t parent = page->document->nodes[node].parent;
    if (parent == NODE_NONE || parent == DOCUMENT_NODE_INDEX)
        return throw_dom_error(context, "NoModificationAllowedError", "Failed to set the 'outerHTML' property on 'Element': This element has no parent node.");
    JSValue markup = JS_IsNull(value) ? JS_NewString(context, "") : JS_ToString(context, value);
    if (JS_IsException(markup))
        return markup;
    JSValue insert = JS_GetPropertyStr(context, this_value, "insertAdjacentHTML");
    JSValue arguments[2] = {JS_NewString(context, "beforebegin"), markup};
    JSValue result = JS_Call(context, insert, this_value, 2, arguments);
    JS_FreeValue(context, insert);
    JS_FreeValue(context, arguments[0]);
    JS_FreeValue(context, arguments[1]);
    if (JS_IsException(result))
        return result;
    JS_FreeValue(context, result);
    JSValue remove = JS_GetPropertyStr(context, this_value, "remove");
    result = JS_Call(context, remove, this_value, 0, NULL);
    JS_FreeValue(context, remove);
    if (JS_IsException(result))
        return result;
    JS_FreeValue(context, result);
    return JS_UNDEFINED;
}

// style is [PutForwards=cssText]: el.style = "color: red" replaces the declarations, as in
// every browser. YouTube's yt-icon observes its style attribute and assigns it back to the
// property from strict code, which threw without a setter (#93).
static JSValue element_style_set(JSContext *context, JSValueConst this_value, JSValueConst value, int magic)
{
    JSValue style = node_get(context, this_value, magic);
    if (JS_IsException(style))
        return style;
    int status = JS_SetPropertyStr(context, style, "cssText", JS_DupValue(context, value));
    JS_FreeValue(context, style);
    return status < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

static JSValue node_set(JSContext *context, JSValueConst this_value, JSValueConst value, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    Document *document = page->document;
    int is_element = document->nodes[node].kind == NODE_ELEMENT;
    // null becomes "" for every string property here, as for textContent in the spec.
    size_t length = 0;
    const char *text = JS_IsNull(value) ? NULL : JS_ToCStringLen(context, &length, value);
    if (!JS_IsNull(value) && !text)
        return JS_EXCEPTION;
    const char *bytes = text ? text : "";
    int status = DOM_OK;
    // MutationObserver: what is about to change, captured only while someone observes.
    int text_node = node_kind_has_data(document->nodes[node].kind);
    uint32_t removed_count = 0;
    uint32_t *removed = NULL;
    char *old_data = NULL;
    size_t old_data_length = 0;
    OldAttribute old_attribute = {NULL, 0, 0};
    if (page->observer_count > 0) {
        if ((magic == PROPERTY_TEXT_CONTENT || magic == PROPERTY_DATA) && text_node) {
            old_data_length = document->nodes[node].data_length;
            old_data = arena_alloc(document->arena, old_data_length ? old_data_length : 1);
            if (old_data && old_data_length)
                memcpy(old_data, document->strings + document->nodes[node].data_offset, old_data_length);
        } else if (magic == PROPERTY_TEXT_CONTENT || magic == PROPERTY_INNER_HTML) {
            removed = capture_children(page, node, &removed_count);
        } else if (is_element && (magic == PROPERTY_ID || magic == PROPERTY_CLASS_NAME)) {
            old_attribute = capture_attribute(page, node, magic == PROPERTY_ID ? "id" : "class");
        }
    }
    switch (magic) {
    case PROPERTY_TEXT_CONTENT:
    case PROPERTY_DATA:
        status = document_set_text_content(document, node, bytes, length);
        if (status == DOM_OK)
            style_note_subtree(document, node);
        break;
    case PROPERTY_TITLE:
        status = document_set_title(document, bytes, length);
        break;
    case PROPERTY_ID:
        if (is_element)
            status = document_set_attribute(document, node, "id", 2, bytes, length);
        break;
    case PROPERTY_CLASS_NAME:
        if (is_element)
            status = document_set_attribute(document, node, "class", 5, bytes, length);
        break;
    case PROPERTY_INNER_HTML:
        if (is_element || (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT)) {
            TIMING_COUNT(inner_html_sets, 1);
            TIMING_COUNT(inner_html_bytes, length);
            status = document_set_inner_html(document, node, bytes, length);
            if (status == DOM_OK) {
                js_dom_attribute_handlers(page, node);
                style_note_subtree(document, node);
            }
        }
        break;
    default:
        break;
    }
    if (text)
        JS_FreeCString(context, text);
    if (status == DOM_OK && page->observer_count > 0) {
        if (old_data)
            js_web_character_data(page, node, old_data, old_data_length);
        else if (magic == PROPERTY_TEXT_CONTENT || magic == PROPERTY_INNER_HTML) {
            report_replaced_children(page, node, removed, removed_count);
            removed = NULL;  // given back by report_replaced_children
        }
        else if (is_element && (magic == PROPERTY_ID || magic == PROPERTY_CLASS_NAME))
            report_attribute(page, node, magic == PROPERTY_ID ? "id" : "class", &old_attribute);
    }
    if (old_data)
        arena_release(document->arena, old_data);
    if (removed)
        arena_release(document->arena, removed);
    if (old_attribute.value)
        arena_release(document->arena, old_attribute.value);
    if (status != DOM_OK)
        return throw_status(context, status);
    page->dirty = 1;
    return JS_UNDEFINED;
}

// ---- tree mutation ------------------------------------------------------------------

// The node a method argument names, on this page. null/undefined give NODE_NONE when
// allow_null, a TypeError otherwise.
// A node argument for an operation on page's document. A node of another document is
// adopted into it when adopt is set (insertions), else it reads as NODE_NONE (it cannot be
// page's child, ancestor or reference).
static int argument_node(JSContext *context, JSValueConst value, int allow_null, JsPage *page, int adopt, uint32_t *node)
{
    if (allow_null && (JS_IsNull(value) || JS_IsUndefined(value))) {
        *node = NODE_NONE;
        return 0;
    }
    JsPage *owner;
    if (unwrap(context, value, &owner, node) != 0)
        return -1;
    if (owner == page)
        return 0;
    if (!adopt) {
        *node = NODE_NONE;
        return 0;
    }
    if (*node == DOCUMENT_NODE_INDEX) {
        JS_ThrowTypeError(context, "a document cannot be inserted");
        return -1;
    }
    *node = js_dom_adopt(page, owner, *node);
    if (*node == NODE_NONE) {
        JS_ThrowOutOfMemory(context);
        return -1;
    }
    return 0;
}

// ---- adoption across documents (m10) ---------------------------------------------------
//
// A node moving to another document is copied into that document's arena (indexes are per
// document) and everything script holds on to moves with it: the wrapper object (its
// opaque now names the new index; identity, expandos and custom-element state survive),
// listeners and on* handlers. The old nodes stay behind as detached garbage in the old
// arena, like any removed node. Form control state (typed values) is not carried.
uint32_t js_dom_adopt(JsPage *target, JsPage *source, uint32_t node)
{
    Document *from = source->document;
    if (from->nodes[node].parent != NODE_NONE) {
        OldPlace place = capture_place(source, node);
        document_remove_child(from, node);
        report_removal(source, node, place);
        source->dirty = 1;
    }
    uint32_t size = document_subtree_size(from, node);
    uint32_t *pairs = arena_alloc(target->document->arena, (size_t)size * 2 * sizeof *pairs);
    if (!pairs)
        return NODE_NONE;
    uint32_t count;
    uint32_t copy = document_import_subtree(target->document, from, node, pairs, size, &count);
    if (copy == NODE_NONE) {
        arena_release(target->document->arena, pairs);
        return NODE_NONE;
    }
    JSContext *context = target->context;
    for (uint32_t index = 0; index < count; index++) {
        uint32_t old_node = pairs[index * 2];
        uint32_t new_node = pairs[index * 2 + 1];
        if (old_node < source->wrapper_capacity && !JS_IsUndefined(source->wrappers[old_node])) {
            JSValue wrapper = source->wrappers[old_node];
            source->wrappers[old_node] = JS_UNDEFINED;
            JSValue placeholder = js_dom_wrap(target, new_node);  // grows target->wrappers
            JS_FreeValue(context, placeholder);
            JS_FreeValue(context, target->wrappers[new_node]);
            JS_SetOpaque(wrapper, node_opaque(target, new_node));
            target->wrappers[new_node] = wrapper;
        }
        for (uint32_t listener = 0; listener < source->listener_count; listener++) {
            Listener *entry = &source->listeners[listener];
            if (entry->target != old_node || entry->removed)
                continue;
            if (target->listener_count == target->listener_capacity) {
                uint32_t capacity = target->listener_capacity ? target->listener_capacity * 2 : 16;
                Listener *grown = arena_resize(target->document->arena, target->listeners, (size_t)capacity * sizeof *grown);
                if (!grown)
                    break;
                target->listeners = grown;
                target->listener_capacity = capacity;
            }
            Listener moved = *entry;
            moved.target = new_node;
            target->listeners[target->listener_count++] = moved;
            entry->callback = JS_UNDEFINED;
            entry->type = JS_DupAtom(context, moved.type);
            entry->removed = 1;
        }
        // on* handler slots stay in source's table: their listener (moved above) finds
        // them there by realm and index. element.onclick reads null after the move.
    }
    arena_release(target->document->arena, pairs);
    target->dirty = 1;
    return copy;
}

// What an insertion connected (HTML's insertion steps, per shadow-including inclusive descendant),
// in one walk of the inserted subtree:
//   - script-inserted scripts and links (m10): the createElement'd <script>s and <link>s start
//     now, in tree order (hooks.scriptInserted). Collected first: a script may move the rest.
//     Light tree only, and only for a page with a window (script-made documents run no scripts).
//   - every <iframe> gets its frame (#87): one inside the inserted subtree too, and one in a shadow
//     tree, the subtree's own or a host's (Cloudflare Turnstile puts its iframe in a closed shadow
//     root; before, only an iframe inserted by itself into the light tree got one).
// Parsed iframes are attached by page_create.
static void connect_subtree(JsPage *page, uint32_t root)
{
    Document *document = page->document;
    if (document->nodes[root].kind != NODE_ELEMENT || !document_is_connected(document, root))
        return;
    int scripts_run = !JS_IsUndefined(page->hooks) && document_is_inclusive_ancestor(document, DOCUMENT_NODE_INDEX, root);
    uint32_t found[64];
    uint32_t count = 0;
    // Subtrees still to walk: the inserted one, then the shadow roots met on the way.
    uint32_t pending[32];
    uint32_t pending_count = 0;
    pending[pending_count++] = root;
    while (pending_count > 0) {
        uint32_t top = pending[--pending_count];
        for (uint32_t node = top; node != NODE_NONE; node = document_next_in_subtree(document, top, node)) {
            Node *current = &document->nodes[node];
            if (current->kind != NODE_ELEMENT)
                continue;
            if (scripts_run && top == root && count < 64 && (current->tag == TAG_SCRIPT || current->tag == TAG_LINK) &&
                (current->flags & NODE_FLAG_SCRIPT_PENDING))
                found[count++] = node;
            // Attaching makes the frame's own document (another arena): this tree is untouched.
            if (current->tag == TAG_IFRAME && !(current->flags & (NODE_FLAG_SVG | NODE_FLAG_MATHML)))
                js_dom_frame_attach(page, node);
            if ((current->flags & NODE_FLAG_SHADOW_HOST) && pending_count < 32) {
                uint32_t shadow = document_shadow_root(document, node);
                if (shadow != NODE_NONE)
                    pending[pending_count++] = shadow;
            }
        }
    }
    for (uint32_t index = 0; index < count; index++) {
        // An earlier script may have removed a later one: only connected ones run.
        if (document_is_inclusive_ancestor(document, DOCUMENT_NODE_INDEX, found[index]))
            js_web_script_inserted(page, found[index]);
    }
}

// Inserts child (or, for a fragment, each of its children in order) before reference.
// One node goes in: the insertion steps run now (a <source> into a media element, #89); the
// post-insertion steps (scripts, frames: connect_subtree) run now unless the caller inserts
// more nodes first, as a fragment's insertion does.
static int insert_one(JsPage *page, uint32_t parent, uint32_t child, uint32_t reference, int connect)
{
    Document *document = page->document;
    OldPlace place = capture_place(page, child);
    int status = document_insert_before(document, parent, child, reference);
    if (status != DOM_OK)
        return status;
    report_removal(page, child, place);
    report_insertion(page, child);
    page->dirty = 1;
    style_note_subtree(document, child);
    if (document->nodes[child].kind == NODE_ELEMENT && document->nodes[child].tag == TAG_SOURCE)
        media_node_inserted(page, parent, child);
    if (connect)
        connect_subtree(page, child);
    return DOM_OK;
}

static int insert_node(JsPage *page, uint32_t parent, uint32_t child, uint32_t reference)
{
    Document *document = page->document;
    if (document->nodes[child].kind != NODE_DOCUMENT_FRAGMENT)
        return insert_one(page, parent, child, reference, 1);
    if (document_is_inclusive_ancestor(document, child, parent))
        return DOM_HIERARCHY_ERROR;
    // DOM "insert": every child goes in, then their post-insertion steps run in order, so a
    // script in the fragment sees what the nodes after it did on insertion.
    uint32_t count = 0;
    for (uint32_t node = document->nodes[child].first_child; node != NODE_NONE; node = document->nodes[node].next_sibling)
        count++;
    uint32_t *inserted = count ? arena_alloc(document->arena, (size_t)count * sizeof *inserted) : NULL;
    uint32_t made = 0;
    while (document->nodes[child].first_child != NODE_NONE) {
        uint32_t moved = document->nodes[child].first_child;
        int status = insert_one(page, parent, moved, reference, inserted == NULL);
        if (status != DOM_OK) {
            for (uint32_t index = 0; index < made; index++)
                connect_subtree(page, inserted[index]);
            if (inserted)
                arena_release(document->arena, inserted);
            return status;
        }
        if (inserted && made < count)
            inserted[made++] = moved;
    }
    for (uint32_t index = 0; index < made; index++)
        connect_subtree(page, inserted[index]);
    if (inserted)
        arena_release(document->arena, inserted);
    return DOM_OK;
}

static JSValue node_append_child(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t parent;
    uint32_t child;
    if (unwrap(context, this_value, &page, &parent) != 0)
        return JS_EXCEPTION;
    if (argument_count < 1 || argument_node(context, arguments[0], 0, page, 1, &child) != 0)
        return argument_count < 1 ? JS_ThrowTypeError(context, "appendChild needs a node") : JS_EXCEPTION;
    int status = insert_node(page, parent, child, NODE_NONE);
    if (status != DOM_OK)
        return throw_status(context, status);
    return JS_DupValue(context, arguments[0]);
}

static JSValue node_insert_before(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t parent;
    uint32_t child;
    uint32_t reference = NODE_NONE;
    if (unwrap(context, this_value, &page, &parent) != 0)
        return JS_EXCEPTION;
    if (argument_count < 1)
        return JS_ThrowTypeError(context, "insertBefore needs a node");
    if (argument_count > 1 && argument_node(context, arguments[1], 1, page, 0, &reference) != 0)
        return JS_EXCEPTION;
    if (argument_count > 1 && !JS_IsNull(arguments[1]) && !JS_IsUndefined(arguments[1]) && reference == NODE_NONE)
        return throw_status(context, DOM_NOT_FOUND);
    if (reference != NODE_NONE && page->document->nodes[reference].parent != parent)
        return throw_status(context, DOM_NOT_FOUND);
    if (argument_node(context, arguments[0], 0, page, 1, &child) != 0)
        return JS_EXCEPTION;
    int status = insert_node(page, parent, child, reference);
    if (status != DOM_OK)
        return throw_status(context, status);
    return JS_DupValue(context, arguments[0]);
}

static JSValue node_remove_child(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t parent;
    uint32_t child;
    if (unwrap(context, this_value, &page, &parent) != 0)
        return JS_EXCEPTION;
    if (argument_count < 1)
        return JS_ThrowTypeError(context, "removeChild needs a node");
    if (argument_node(context, arguments[0], 0, page, 0, &child) != 0)
        return JS_EXCEPTION;
    if (child == NODE_NONE || page->document->nodes[child].parent != parent)
        return throw_status(context, DOM_NOT_FOUND);
    OldPlace place = capture_place(page, child);
    document_remove_child(page->document, child);
    report_removal(page, child, place);
    style_note_subtree(page->document, child);
    style_note_element(page->document, parent);
    page->dirty = 1;
    return JS_DupValue(context, arguments[0]);
}

static JSValue node_remove(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)argument_count;
    (void)arguments;
    JsPage *page;
    uint32_t node;
    if (unwrap(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    uint32_t parent = page->document->nodes[node].parent;
    if (parent != NODE_NONE) {
        OldPlace place = capture_place(page, node);
        document_remove_child(page->document, node);
        report_removal(page, node, place);
        style_note_subtree(page->document, node);
        style_note_element(page->document, parent);
        page->dirty = 1;
    }
    return JS_UNDEFINED;
}

static JSValue node_contains(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t node;
    uint32_t other;
    if (unwrap(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    if (argument_count < 1 || argument_node(context, arguments[0], 1, page, 0, &other) != 0)
        return argument_count < 1 ? JS_FALSE : JS_EXCEPTION;
    if (other == NODE_NONE)
        return JS_FALSE;
    return JS_NewBool(context, document_is_inclusive_ancestor(page->document, node, other));
}

static JSValue node_has_child_nodes(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)argument_count;
    (void)arguments;
    JsPage *page;
    uint32_t node;
    if (unwrap(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    return JS_NewBool(context, page->document->nodes[node].first_child != NODE_NONE);
}

// ---- attributes ---------------------------------------------------------------------

// Lowercased attribute name from arguments[0]; validated only for setAttribute (a name
// that can never be set simply reads as absent). Returns NULL with an exception pending.
static char *attribute_name_argument(JSContext *context, int argument_count, JSValueConst *arguments, size_t *length, int validate,
                                     int keep_case)
{
    if (argument_count < 1) {
        JS_ThrowTypeError(context, "an attribute name is required");
        return NULL;
    }
    const char *raw = JS_ToCStringLen(context, length, arguments[0]);
    if (!raw)
        return NULL;
    if (validate && !is_valid_attribute_name(raw, *length)) {
        JS_FreeCString(context, raw);
        throw_dom_error(context, "InvalidCharacterError", "not a valid attribute name");
        return NULL;
    }
    JsPage *page = JS_GetContextOpaque(context);
    // HTML attribute names are case-insensitive (stored lowercase); SVG's are not (viewBox).
    char *name = NULL;
    if (page && keep_case) {
        name = arena_alloc(page->document->arena, *length + 1);
        if (name) {
            memcpy(name, raw, *length);
            name[*length] = 0;
        }
    } else if (page) {
        name = lowercase_copy(page->document->arena, raw, *length);
    }
    JS_FreeCString(context, raw);
    if (!name)
        JS_ThrowOutOfMemory(context);
    return name;
}

static JSValue element_get_attribute(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    size_t name_length;
    char *name = attribute_name_argument(context, argument_count, arguments, &name_length, 0, (page->document->nodes[node].flags & NODE_FLAG_SVG) != 0);
    if (!name)
        return JS_EXCEPTION;
    size_t length;
    const char *value = document_attribute(page->document, node, name, &length);
    arena_release(page->document->arena, name);
    return value ? JS_NewStringLen(context, value, length) : JS_NULL;
}

static JSValue element_has_attributes(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)argument_count;
    (void)arguments;
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    return JS_NewBool(context, page->document->nodes[node].attribute_count > 0);
}

// element.getAttributeNames(): the names in attribute order (dataset enumerates with it).
static JSValue element_get_attribute_names(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)argument_count;
    (void)arguments;
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    const Document *document = page->document;
    JSValue names = JS_NewArray(context);
    const Node *element = &document->nodes[node];
    for (uint32_t index = 0; index < element->attribute_count && !JS_IsException(names); index++) {
        const Attribute *attribute = &document->attributes[element->first_attribute + index];
        JS_SetPropertyUint32(context, names, index, JS_NewStringLen(context, document->strings + attribute->name_offset, attribute->name_length));
    }
    return names;
}

// ---- reflected attributes (HTML IDL attributes) ----------------------------------------
//
// Properties that mirror a content attribute (a.href, script.src, img.alt, el.hidden...).
// A table read by one getter/setter pair through the magic index: defined in JS they cost
// ~0.5 ms per page load (measured, logs/181831-measure-prelude-m73.log and the split after
// it), here they are C functions. Each lives where the HTML standard puts it: `tags` NULL is
// every element (HTMLElement and Element are one prototype here), otherwise the tags whose
// interface prototypes get it when the prelude hands them over (native.tagPrototype). Not on
// every element: a class whose prototype inherits HTMLElement.prototype must be able to assign
// S.prototype.async = function... (YouTube's ES5 build does, #93), and an inherited accessor
// turns that assignment into a setter call on a non-node. Media elements' attributes are
// media.js's (on HTMLMediaElement.prototype, which a per-tag one would shadow).

// REFLECT_NULLABLE: a DOMString? (ARIA reflection): null when absent, null removes it.
enum { REFLECT_STRING, REFLECT_URL, REFLECT_BOOLEAN, REFLECT_NUMBER, REFLECT_NULLABLE };

static const struct {
    const char *attribute;
    uint8_t kind;
    const char *tags;
} reflected[] = {
    {"title", REFLECT_STRING, NULL},
    {"lang", REFLECT_STRING, NULL},
    {"dir", REFLECT_STRING, NULL},
    {"accesskey", REFLECT_STRING, NULL},
    {"slot", REFLECT_STRING, NULL},
    {"role", REFLECT_STRING, NULL},
    {"hidden", REFLECT_BOOLEAN, NULL},
    {"tabindex", REFLECT_NUMBER, NULL},
    {"href", REFLECT_URL, "a area link base"},
    {"target", REFLECT_STRING, "a area base form"},
    {"rel", REFLECT_STRING, "a area link form"},
    {"download", REFLECT_STRING, "a area"},
    {"hreflang", REFLECT_STRING, "a link"},
    {"referrerpolicy", REFLECT_STRING, "a area iframe img link script"},
    {"alt", REFLECT_STRING, "img area input"},
    {"media", REFLECT_STRING, "link source style meta"},
    {"as", REFLECT_STRING, "link"},
    {"crossorigin", REFLECT_STRING, "img link script"},
    {"integrity", REFLECT_STRING, "link script"},
    {"src", REFLECT_URL, "img script iframe embed input source track frame"},
    {"async", REFLECT_BOOLEAN, "script"},
    {"defer", REFLECT_BOOLEAN, "script"},
    {"nomodule", REFLECT_BOOLEAN, "script"},
    {"charset", REFLECT_STRING, "script a link"},
    {"srcset", REFLECT_STRING, "img source"},
    {"sizes", REFLECT_STRING, "img link source"},
    {"loading", REFLECT_STRING, "img iframe"},
    {"decoding", REFLECT_STRING, "img"},
    {"usemap", REFLECT_STRING, "img input object"},
    {"width", REFLECT_NUMBER, "img iframe embed object canvas source input"},
    {"height", REFLECT_NUMBER, "img iframe embed object canvas source input"},
    {"allow", REFLECT_STRING, "iframe"},
    {"kind", REFLECT_STRING, "track"},
    {"label", REFLECT_STRING, "track option optgroup"},
    {"srclang", REFLECT_STRING, "track"},
    {"data", REFLECT_URL, "object"},
    {"action", REFLECT_URL, "form"},
    {"method", REFLECT_STRING, "form"},
    {"enctype", REFLECT_STRING, "form"},
    {"novalidate", REFLECT_BOOLEAN, "form"},
    {"autocomplete", REFLECT_STRING, "form input select textarea"},
    {"content", REFLECT_STRING, "meta"},
    {"http-equiv", REFLECT_STRING, "meta"},
    {"for", REFLECT_STRING, "label output"},
    {"open", REFLECT_BOOLEAN, "details dialog"},
    {"start", REFLECT_NUMBER, "ol"},
    {"reversed", REFLECT_BOOLEAN, "ol"},
    {"accept", REFLECT_STRING, "input"},
    {"required", REFLECT_BOOLEAN, "input select textarea"},
    {"readonly", REFLECT_BOOLEAN, "input textarea"},
    {"multiple", REFLECT_BOOLEAN, "input select"},
    {"min", REFLECT_STRING, "input"},
    {"max", REFLECT_STRING, "input"},
    {"step", REFLECT_STRING, "input"},
    {"pattern", REFLECT_STRING, "input"},
    {"maxlength", REFLECT_NUMBER, "input textarea"},
    {"size", REFLECT_NUMBER, "input select"},
    {"inputmode", REFLECT_STRING, NULL},
    {"rows", REFLECT_NUMBER, "textarea"},
    {"cols", REFLECT_NUMBER, "textarea"},
    {"wrap", REFLECT_STRING, "textarea"},
    {"formaction", REFLECT_URL, "input button"},
    {"colspan", REFLECT_NUMBER, "td th"},
    {"rowspan", REFLECT_NUMBER, "td th"},
    // ARIAMixin (#54): every element, aria-* attributes as nullable strings.
    {"aria-atomic", REFLECT_NULLABLE, NULL}, {"aria-autocomplete", REFLECT_NULLABLE, NULL}, {"aria-braillelabel", REFLECT_NULLABLE, NULL}, {"aria-brailleroledescription", REFLECT_NULLABLE, NULL}, {"aria-busy", REFLECT_NULLABLE, NULL}, {"aria-checked", REFLECT_NULLABLE, NULL}, {"aria-colcount", REFLECT_NULLABLE, NULL}, {"aria-colindex", REFLECT_NULLABLE, NULL}, {"aria-colindextext", REFLECT_NULLABLE, NULL}, {"aria-colspan", REFLECT_NULLABLE, NULL}, {"aria-current", REFLECT_NULLABLE, NULL}, {"aria-description", REFLECT_NULLABLE, NULL}, {"aria-disabled", REFLECT_NULLABLE, NULL}, {"aria-expanded", REFLECT_NULLABLE, NULL}, {"aria-haspopup", REFLECT_NULLABLE, NULL}, {"aria-hidden", REFLECT_NULLABLE, NULL}, {"aria-invalid", REFLECT_NULLABLE, NULL}, {"aria-keyshortcuts", REFLECT_NULLABLE, NULL}, {"aria-label", REFLECT_NULLABLE, NULL}, {"aria-level", REFLECT_NULLABLE, NULL}, {"aria-live", REFLECT_NULLABLE, NULL}, {"aria-modal", REFLECT_NULLABLE, NULL}, {"aria-multiline", REFLECT_NULLABLE, NULL}, {"aria-multiselectable", REFLECT_NULLABLE, NULL}, {"aria-orientation", REFLECT_NULLABLE, NULL}, {"aria-placeholder", REFLECT_NULLABLE, NULL}, {"aria-posinset", REFLECT_NULLABLE, NULL}, {"aria-pressed", REFLECT_NULLABLE, NULL}, {"aria-readonly", REFLECT_NULLABLE, NULL}, {"aria-required", REFLECT_NULLABLE, NULL}, {"aria-roledescription", REFLECT_NULLABLE, NULL}, {"aria-rowcount", REFLECT_NULLABLE, NULL}, {"aria-rowindex", REFLECT_NULLABLE, NULL}, {"aria-rowindextext", REFLECT_NULLABLE, NULL}, {"aria-rowspan", REFLECT_NULLABLE, NULL}, {"aria-selected", REFLECT_NULLABLE, NULL}, {"aria-setsize", REFLECT_NULLABLE, NULL}, {"aria-sort", REFLECT_NULLABLE, NULL}, {"aria-valuemax", REFLECT_NULLABLE, NULL}, {"aria-valuemin", REFLECT_NULLABLE, NULL}, {"aria-valuenow", REFLECT_NULLABLE, NULL}, {"aria-valuetext", REFLECT_NULLABLE, NULL},
};

static JSValue reflected_get(JSContext *context, JSValueConst this_value, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    const char *attribute = reflected[magic].attribute;
    size_t length;
    const char *value = document_attribute(page->document, node, attribute, &length);
    switch (reflected[magic].kind) {
    case REFLECT_BOOLEAN:
        return JS_NewBool(context, value != NULL);
    case REFLECT_NULLABLE:
        return value ? JS_NewStringLen(context, value, length) : JS_NULL;
    case REFLECT_NUMBER: {
        char digits[24];
        size_t used = value && length < sizeof digits ? length : 0;
        memcpy(digits, value ? value : "", used);
        digits[used] = 0;
        char *end;
        long number = strtol(digits, &end, 10);
        if (end == digits)
            return JS_NewInt32(context, strcmp(attribute, "tabindex") == 0 ? -1 : 0);
        return JS_NewInt32(context, (int32_t)number);
    }
    case REFLECT_URL: {
        if (!value)
            return JS_NewString(context, "");
        JSValue raw = JS_NewStringLen(context, value, length);
        if (JS_IsUndefined(page->hooks))
            return raw;
        // Resolved against the page by the prelude's URL parser (url.js).
        JSValue resolve = JS_GetPropertyStr(context, page->hooks, "resolveUrl");
        JSValue resolved = JS_IsFunction(context, resolve) ? JS_Call(context, resolve, JS_UNDEFINED, 1, (JSValueConst *)&raw) : JS_DupValue(context, raw);
        JS_FreeValue(context, resolve);
        JS_FreeValue(context, raw);
        return resolved;
    }
    default:
        return JS_NewStringLen(context, value ? value : "", value ? length : 0);
    }
}

// An <img>'s src or srcset changed: its image is chosen and fetched again (image.c
// image_source_changed), as a browser restarts "update the image data".
static void image_source_attribute(JsPage *page, uint32_t node, const char *name, size_t name_length)
{
    int tag = page->document->nodes[node].tag;
    if (page->document->nodes[node].kind == NODE_ELEMENT && (tag == TAG_VIDEO || tag == TAG_AUDIO)) {
        // The media element's src starts its load algorithm (#89); poster is an image.
        media_attribute_changed(page, node, name, name_length);
        return;
    }
    if (page->document->nodes[node].kind != NODE_ELEMENT || page->document->nodes[node].tag != TAG_IMG)
        return;
    if (!((name_length == 3 && memcmp(name, "src", 3) == 0) || (name_length == 6 && memcmp(name, "srcset", 6) == 0)))
        return;
    float width = page->tab && page->tab->layout_width > 0 ? page->tab->layout_width : (page->tab ? page->tab->viewport[0] : 0);
    image_source_changed(page->document, node, width);
}

static JSValue element_set_attribute(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);
static JSValue element_remove_attribute(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments);

static JSValue reflected_set(JSContext *context, JSValueConst this_value, JSValueConst value, int magic)
{
    JSValue arguments[2];
    arguments[0] = JS_NewString(context, reflected[magic].attribute);
    JSValue result;
    if ((reflected[magic].kind == REFLECT_BOOLEAN && !JS_ToBool(context, value)) ||
        (reflected[magic].kind == REFLECT_NULLABLE && JS_IsNull(value))) {
        result = element_remove_attribute(context, this_value, 1, arguments);
    } else {
        arguments[1] = reflected[magic].kind == REFLECT_BOOLEAN ? JS_NewString(context, "") : JS_ToString(context, value);
        result = JS_IsException(arguments[1]) ? JS_EXCEPTION : element_set_attribute(context, this_value, 2, arguments);
        JS_FreeValue(context, arguments[1]);
    }
    JS_FreeValue(context, arguments[0]);
    if (JS_IsException(result))
        return result;
    JS_FreeValue(context, result);
    return JS_UNDEFINED;
}

// The property name for a reflected attribute: lowercase attribute names become camelCase
// IDL names (http-equiv -> httpEquiv, tabindex -> tabIndex, for -> htmlFor).
static const char *const reflected_names[] = {
    "title", "lang", "dir", "accessKey", "slot", "role", "hidden", "tabIndex", "href", "target", "rel", "download", "hreflang",
    "referrerPolicy", "alt", "media", "as", "crossOrigin", "integrity", "src", "async", "defer", "noModule", "charset", "srcset",
    "sizes", "loading", "decoding", "useMap", "width", "height", "allow", "kind",
    "label", "srclang", "data", "action", "method", "enctype", "noValidate", "autocomplete", "content", "httpEquiv", "htmlFor",
    "open", "start", "reversed", "accept", "required", "readOnly", "multiple", "min", "max", "step", "pattern", "maxLength", "size",
    "inputMode", "rows", "cols", "wrap", "formAction", "colSpan", "rowSpan",
    "ariaAtomic", "ariaAutoComplete", "ariaBrailleLabel", "ariaBrailleRoleDescription", "ariaBusy", "ariaChecked", "ariaColCount", "ariaColIndex", "ariaColIndexText", "ariaColSpan", "ariaCurrent", "ariaDescription", "ariaDisabled", "ariaExpanded", "ariaHasPopup", "ariaHidden", "ariaInvalid", "ariaKeyShortcuts", "ariaLabel", "ariaLevel", "ariaLive", "ariaModal", "ariaMultiLine", "ariaMultiSelectable", "ariaOrientation", "ariaPlaceholder", "ariaPosInSet", "ariaPressed", "ariaReadOnly", "ariaRequired", "ariaRoleDescription", "ariaRowCount", "ariaRowIndex", "ariaRowIndexText", "ariaRowSpan", "ariaSelected", "ariaSetSize", "ariaSort", "ariaValueMax", "ariaValueMin", "ariaValueNow", "ariaValueText",
};

// Defines the reflected properties that belong on prototype and that it does not already have
// (id, className, value, name... stay the C bindings'). tag NULL: the element prototype's own
// (tags NULL in the table); otherwise the entries listing that tag. Tags sharing an interface
// (td th, h1-h6) hand over one prototype more than once; the second finds its properties there.
void js_dom_install_reflected(JSContext *context, JSValueConst prototype, const char *tag, size_t tag_length)
{
    _Static_assert(sizeof reflected / sizeof reflected[0] == sizeof reflected_names / sizeof reflected_names[0], "one name per attribute");
    for (int index = 0; index < (int)(sizeof reflected / sizeof reflected[0]); index++) {
        const char *tags = reflected[index].tags;
        if (!tag != !tags)
            continue;
        if (tag) {
            int listed = 0;
            for (const char *word = tags; *word && !listed;) {
                size_t word_length = strcspn(word, " ");
                listed = word_length == tag_length && memcmp(word, tag, tag_length) == 0;
                word += word_length;
                word += *word == ' ';
            }
            if (!listed)
                continue;
        }
        JSAtom atom = JS_NewAtom(context, reflected_names[index]);
        int exists = JS_GetOwnProperty(context, NULL, prototype, atom);
        if (!exists) {
            TIMING_REGISTER_FUNCTION(reflected_get);
            TIMING_REGISTER_FUNCTION(reflected_set);
            JSValue getter = JS_NewCFunctionMagic(context, (JSCFunctionMagic *)(void *)reflected_get, reflected_names[index], 0, JS_CFUNC_getter_magic, index);
            JSValue setter = JS_NewCFunctionMagic(context, (JSCFunctionMagic *)(void *)reflected_set, reflected_names[index], 1, JS_CFUNC_setter_magic, index);
            JS_DefinePropertyGetSet(context, prototype, atom, getter, setter, JS_PROP_CONFIGURABLE);
        }
        JS_FreeAtom(context, atom);
    }
}

static JSValue element_has_attribute(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    size_t name_length;
    char *name = attribute_name_argument(context, argument_count, arguments, &name_length, 0, (page->document->nodes[node].flags & NODE_FLAG_SVG) != 0);
    if (!name)
        return JS_EXCEPTION;
    int present = document_has_attribute(page->document, node, name);
    arena_release(page->document->arena, name);
    return JS_NewBool(context, present);
}

static JSValue element_set_attribute(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    size_t name_length;
    char *name = attribute_name_argument(context, argument_count, arguments, &name_length, 1, (page->document->nodes[node].flags & NODE_FLAG_SVG) != 0);
    if (!name)
        return JS_EXCEPTION;
    size_t value_length = 0;
    const char *value = JS_ToCStringLen(context, &value_length, argument_count > 1 ? arguments[1] : JS_UNDEFINED);
    if (!value) {
        arena_release(page->document->arena, name);
        return JS_EXCEPTION;
    }
    OldAttribute old = capture_attribute(page, node, name);
    int status = document_set_attribute(page->document, node, name, name_length, value, value_length);
    if (status == DOM_OK && name_length > 2 && name[0] == 'o' && name[1] == 'n')
        js_dom_attribute_handler(page, node, name, name_length, value, value_length);
    JS_FreeCString(context, value);
    if (status == DOM_OK)
        report_attribute(page, node, name, &old);
    else if (old.value)
        arena_release(page->document->arena, old.value);
    int frame_source = status == DOM_OK && page->document->nodes[node].tag == TAG_IFRAME && name_length == 3 && memcmp(name, "src", 3) == 0;
    if (status == DOM_OK)
        image_source_attribute(page, node, name, name_length);
    arena_release(page->document->arena, name);
    if (status != DOM_OK)
        return throw_status(context, status);
    page->dirty = 1;
    if (frame_source)
        js_dom_frame_src_changed(page, node);
    return JS_UNDEFINED;
}

// A tap's <summary> activation behaviour: the first <summary> child of a <details> toggles
// its open attribute (observers and styles told, as for setAttribute) and the details gets
// a 'toggle' event. Returns 1 when the tap was a summary's. A link inside the summary wins
// (the walk stops there). The spec queues 'toggle' as a task; it is fired right away here.
int js_dom_summary_activate(JsPage *page, uint32_t node)
{
    Document *document = page->document;
    for (uint32_t current = node; current != NODE_NONE; current = document->nodes[current].parent) {
        const Node *element = &document->nodes[current];
        if (element->kind != NODE_ELEMENT)
            continue;
        if (element->tag == TAG_A && document_has_attribute(document, current, "href"))
            return 0;
        if (element->tag != TAG_SUMMARY)
            continue;
        uint32_t details = element->parent;
        if (details == NODE_NONE || document->nodes[details].kind != NODE_ELEMENT || document->nodes[details].tag != TAG_DETAILS)
            return 0;
        uint32_t first = document->nodes[details].first_child;
        while (first != NODE_NONE && !(document->nodes[first].kind == NODE_ELEMENT && document->nodes[first].tag == TAG_SUMMARY))
            first = document->nodes[first].next_sibling;
        if (first != current)
            return 0;  // only the first summary is the details' own
        // capture_attribute only records when observers listen: the state comes from the DOM.
        OldAttribute old = capture_attribute(page, details, "open");
        if (document_has_attribute(document, details, "open"))
            document_remove_attribute(document, details, "open", 4);
        else if (document_set_attribute(document, details, "open", 4, "", 0) != DOM_OK) {
            if (old.value)
                arena_release(document->arena, old.value);
            return 1;
        }
        report_attribute(page, details, "open", &old);
        page->dirty = 1;
        js_dom_dispatch(page, details, "toggle", 0, 0);
        return 1;
    }
    return 0;
}

static JSValue element_remove_attribute(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    size_t name_length;
    char *name = attribute_name_argument(context, argument_count, arguments, &name_length, 0, (page->document->nodes[node].flags & NODE_FLAG_SVG) != 0);
    if (!name)
        return JS_EXCEPTION;
    OldAttribute old = capture_attribute(page, node, name);
    int handler_attribute = name_length > 2 && name[0] == 'o' && name[1] == 'n' && document_has_attribute(page->document, node, name);
    document_remove_attribute(page->document, node, name, name_length);
    image_source_attribute(page, node, name, name_length);
    if (handler_attribute)
        js_dom_attribute_handler(page, node, name, name_length, NULL, 0);
    // A removal of an attribute that was not there changes nothing and records nothing.
    if (old.had)
        report_attribute(page, node, name, &old);
    arena_release(page->document->arena, name);
    page->dirty = 1;
    return JS_UNDEFINED;
}

// ---- queries ------------------------------------------------------------------------

// A selector list as script hands it. One SelectorList holds 16 complex selectors; GitLab
// passes querySelectorAll an array of 26 class names (WebIDL joins it with commas, #126) and
// resets in scripts are as long. A list past the limits is split at its top-level commas and
// each piece parsed alone, the way css.c splits a rule's prelude; any bad piece still makes
// the whole list a SyntaxError.
typedef struct QuerySelectors {
    SelectorList single;
    SelectorList *lists;  // js_malloc'd pieces when split; NULL otherwise
    uint32_t count;       // pieces in lists; 0 means single holds the whole list
} QuerySelectors;

// The next comma at depth zero (outside (), [] and quotes; a backslash escapes) at or after
// position, or length when there is none.
static size_t selector_text_comma(const char *text, size_t position, size_t length)
{
    int depth = 0;
    char quote = 0;
    for (size_t index = position; index < length; index++) {
        char character = text[index];
        if (character == '\\') {
            index++;
            continue;
        }
        if (quote) {
            if (character == quote)
                quote = 0;
            continue;
        }
        if (character == '"' || character == '\'')
            quote = character;
        else if (character == '(' || character == '[')
            depth++;
        else if ((character == ')' || character == ']') && depth > 0)
            depth--;
        else if (character == ',' && depth == 0)
            return index;
    }
    return length;
}

static int query_selectors_parse(JSContext *context, const char *text, size_t length, QuerySelectors *query)
{
    query->lists = NULL;
    query->count = 0;
    if (selector_parse(text, length, &query->single) == 0)
        return 0;
    uint32_t pieces = 1;
    for (size_t comma = selector_text_comma(text, 0, length); comma < length; comma = selector_text_comma(text, comma + 1, length))
        pieces++;
    if (pieces < 2)
        return -1;
    query->lists = js_malloc(context, (size_t)pieces * sizeof *query->lists);
    if (!query->lists)
        return -1;
    size_t position = 0;
    while (query->count < pieces) {
        size_t comma = selector_text_comma(text, position, length);
        size_t start = position;
        size_t end = comma;
        while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\n' || text[start] == '\r' || text[start] == '\f'))
            start++;
        while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\n' || text[end - 1] == '\r' || text[end - 1] == '\f'))
            end--;
        if (end == start || selector_parse(text + start, end - start, &query->lists[query->count]) != 0) {
            js_free(context, query->lists);
            query->lists = NULL;
            query->count = 0;
            return -1;
        }
        query->count++;
        position = comma + 1;
    }
    return 0;
}

static int query_selectors_match(const Document *document, const QuerySelectors *query, uint32_t element, uint32_t scope)
{
    if (query->count == 0)
        return selector_matches_scoped(document, &query->single, element, scope);
    for (uint32_t index = 0; index < query->count; index++) {
        if (selector_matches_scoped(document, &query->lists[index], element, scope))
            return 1;
    }
    return 0;
}

static void query_selectors_free(JSContext *context, QuerySelectors *query)
{
    if (query->lists)
        js_free(context, query->lists);
    query->lists = NULL;
    query->count = 0;
}

// magic 0: querySelector, 1: querySelectorAll. On elements and the document.
static JSValue node_query_selector(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    JsPage *page;
    uint32_t root;
    if (unwrap(context, this_value, &page, &root) != 0)
        return JS_EXCEPTION;
    if (argument_count < 1)
        return JS_ThrowTypeError(context, "a selector is required");
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, arguments[0]);
    if (!text)
        return JS_EXCEPTION;
    QuerySelectors query;
    if (query_selectors_parse(context, text, length, &query) != 0) {
        JS_FreeCString(context, text);
        return throw_dom_error(context, "SyntaxError",
                               "unsupported selector");
    }
    const Document *document = page->document;
    // On the document :scope is the root element, as on a stylesheet.
    uint32_t scope = root == DOCUMENT_NODE_INDEX ? NODE_NONE : root;
    JSValue result;
    if (magic == 0 && query.count == 0) {
        result = js_dom_wrap(page, selector_query_first(document, &query.single, root));
    } else if (magic == 0) {
        uint32_t found = NODE_NONE;
        for (uint32_t node = document->nodes[root].first_child; node != NODE_NONE; node = document_next_queryable(document, root, node)) {
            if (query_selectors_match(document, &query, node, scope)) {
                found = node;
                break;
            }
        }
        result = js_dom_wrap(page, found);
    } else {
        result = node_list_new(page);
        uint32_t count = 0;
        for (uint32_t node = document->nodes[root].first_child; node != NODE_NONE && !JS_IsException(result);
             node = document_next_queryable(document, root, node)) {
            if (!query_selectors_match(document, &query, node, scope))
                continue;
            JSValue wrapper = js_dom_wrap(page, node);
            if (JS_IsException(wrapper) || JS_SetPropertyUint32(context, result, count, wrapper) < 0) {
                JS_FreeValue(context, result);
                result = JS_EXCEPTION;
                break;
            }
            count++;
        }
    }
    query_selectors_free(context, &query);
    JS_FreeCString(context, text);
    return result;
}

static JSValue node_clone(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t node;
    if (unwrap(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    if (node == DOCUMENT_NODE_INDEX)
        return throw_dom_error(context, "NotSupportedError", "cloning the document is not supported");
    int deep = argument_count > 0 && JS_ToBool(context, arguments[0]);
    uint32_t copy = document_clone_node(page->document, node, deep);
    if (copy == NODE_NONE)
        return throw_status(context, DOM_OUT_OF_MEMORY);
    js_dom_attribute_handlers(page, copy);
    return js_dom_wrap(page, copy);
}

// magic 0: matches(selector), 1: closest(selector) - the element itself or its nearest
// ancestor element that matches, null when none. Same engine as querySelector.
static JSValue element_matches(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    if (argument_count < 1)
        return JS_ThrowTypeError(context, "a selector is required");
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, arguments[0]);
    if (!text)
        return JS_EXCEPTION;
    // The parsed names point into text: it is freed after the match, not before (QuickJS
    // copies a non-ASCII or concatenated string here, and freeing that copy early left the
    // match reading freed memory).
    QuerySelectors query;
    if (query_selectors_parse(context, text, length, &query) != 0) {
        JS_FreeCString(context, text);
        return throw_dom_error(context, "SyntaxError", "unsupported selector");
    }
    const Document *document = page->document;
    JSValue result = JS_NULL;
    if (magic == 0) {
        result = JS_NewBool(context, query_selectors_match(document, &query, node, node));
    } else {
        for (uint32_t candidate = node; candidate != NODE_NONE && document->nodes[candidate].kind == NODE_ELEMENT;
             candidate = document->nodes[candidate].parent) {
            if (query_selectors_match(document, &query, candidate, node)) {
                result = js_dom_wrap(page, candidate);
                break;
            }
        }
    }
    query_selectors_free(context, &query);
    JS_FreeCString(context, text);
    return result;
}

static JSValue document_create_fragment(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    (void)argument_count;
    (void)arguments;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page)
        return throw_page_gone(context);
    uint32_t fragment = document_add_node(page->document, NODE_DOCUMENT_FRAGMENT, TAG_UNKNOWN, NULL, 0);
    if (fragment == NODE_NONE)
        return throw_status(context, DOM_OUT_OF_MEMORY);
    return js_dom_wrap(page, fragment);
}

static JSValue document_get_element_by_id(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t root;
    if (unwrap(context, this_value, &page, &root) != 0)
        return JS_EXCEPTION;
    if (argument_count < 1)
        return JS_NULL;
    size_t length;
    const char *id = JS_ToCStringLen(context, &length, arguments[0]);
    if (!id)
        return JS_EXCEPTION;
    const Document *document = page->document;
    uint32_t found = NODE_NONE;
    for (uint32_t node = document->nodes[root].first_child; node != NODE_NONE; node = document_next_queryable(document, root, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT)
            continue;
        size_t value_length;
        const char *value = document_attribute(document, node, "id", &value_length);
        if (value && value_length == length && length > 0 && memcmp(value, id, length) == 0) {
            found = node;
            break;
        }
    }
    JS_FreeCString(context, id);
    return js_dom_wrap(page, found);
}

// ---- creation -----------------------------------------------------------------------

static JSValue document_create_element(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t root;
    if (unwrap(context, this_value, &page, &root) != 0)
        return JS_EXCEPTION;
    if (argument_count < 1)
        return JS_ThrowTypeError(context, "createElement needs a tag name");
    size_t length;
    const char *raw = JS_ToCStringLen(context, &length, arguments[0]);
    if (!raw)
        return JS_EXCEPTION;
    if (!is_valid_element_name(raw, length)) {
        JS_FreeCString(context, raw);
        return throw_dom_error(context, "InvalidCharacterError", "not a valid tag name");
    }
    char *name = lowercase_copy(page->document->arena, raw, length);
    JS_FreeCString(context, raw);
    if (!name)
        return JS_ThrowOutOfMemory(context);
    TagId tag = tag_lookup(name, length);
    // Known tags are named by the tag table; only unknown ones keep their name bytes.
    uint32_t node = document_add_node(page->document, NODE_ELEMENT, tag, tag == TAG_UNKNOWN ? name : NULL, tag == TAG_UNKNOWN ? length : 0);
    arena_release(page->document->arena, name);
    if (node == NODE_NONE)
        return throw_status(context, DOM_OUT_OF_MEMORY);
    if (tag == TAG_SCRIPT || tag == TAG_LINK)
        page->document->nodes[node].flags |= NODE_FLAG_SCRIPT_PENDING;
    return js_dom_wrap(page, node);
}

// createElementNS(namespace, qualifiedName). XHTML is createElement. SVG elements keep the
// name as written and get NODE_FLAG_SVG; other namespaces (MathML, null) become plain
// elements with the name as written, reported as XHTML -- nothing here tells them apart yet.
static JSValue document_create_element_ns(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t root;
    if (unwrap(context, this_value, &page, &root) != 0)
        return JS_EXCEPTION;
    if (argument_count < 2)
        return JS_ThrowTypeError(context, "createElementNS needs a namespace and a name");
    const char *space = JS_IsNull(arguments[0]) || JS_IsUndefined(arguments[0]) ? NULL : JS_ToCString(context, arguments[0]);
    if (!space && !JS_IsNull(arguments[0]) && !JS_IsUndefined(arguments[0]))
        return JS_EXCEPTION;
    int html = space && strcmp(space, "http://www.w3.org/1999/xhtml") == 0;
    int svg = space && strcmp(space, "http://www.w3.org/2000/svg") == 0;
    JS_FreeCString(context, space);
    if (html)
        return document_create_element(context, this_value, 1, arguments + 1);
    size_t length;
    const char *name = JS_ToCStringLen(context, &length, arguments[1]);
    if (!name)
        return JS_EXCEPTION;
    if (!is_valid_qualified_element_name(name, length)) {
        JS_FreeCString(context, name);
        return throw_dom_error(context, "InvalidCharacterError", "not a valid tag name");
    }
    int root_svg = svg && length == 3 && memcmp(name, "svg", 3) == 0;
    TagId tag = root_svg ? TAG_SVG : TAG_UNKNOWN;
    uint32_t node = document_add_node(page->document, NODE_ELEMENT, tag, root_svg ? NULL : name, root_svg ? 0 : length);
    JS_FreeCString(context, name);
    if (node == NODE_NONE)
        return throw_status(context, DOM_OUT_OF_MEMORY);
    if (svg)
        page->document->nodes[node].flags |= NODE_FLAG_SVG;
    return js_dom_wrap(page, node);
}

static JSValue document_create_text_node(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t root;
    if (unwrap(context, this_value, &page, &root) != 0)
        return JS_EXCEPTION;
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, argument_count > 0 ? arguments[0] : JS_UNDEFINED);
    if (!text)
        return JS_EXCEPTION;
    uint32_t node = document_add_node(page->document, NODE_TEXT, TAG_UNKNOWN, text, length);
    JS_FreeCString(context, text);
    if (node == NODE_NONE)
        return throw_status(context, DOM_OUT_OF_MEMORY);
    return js_dom_wrap(page, node);
}

// element.attachShadow({ mode }): mode is required; a second call on the same element is a
// NotSupportedError, as in browsers. Any element may host one here (the spec allows a
// fixed list of tags plus custom elements; nothing depends on refusing the rest).
static JSValue element_attach_shadow(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t node;
    if (unwrap(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    if (page->document->nodes[node].kind != NODE_ELEMENT)
        return JS_ThrowTypeError(context, "attachShadow: not an element");
    if (argument_count < 1 || !JS_IsObject(arguments[0]))
        return JS_ThrowTypeError(context, "attachShadow: an init dictionary with a mode is required");
    JSValue mode_value = JS_GetPropertyStr(context, arguments[0], "mode");
    const char *mode = JS_ToCString(context, mode_value);
    JS_FreeValue(context, mode_value);
    if (!mode)
        return JS_EXCEPTION;
    int open = strcmp(mode, "open") == 0;
    int closed = strcmp(mode, "closed") == 0;
    JS_FreeCString(context, mode);
    if (!open && !closed)
        return JS_ThrowTypeError(context, "attachShadow: mode must be 'open' or 'closed'");
    if (page->document->nodes[node].flags & NODE_FLAG_SHADOW_HOST)
        return throw_dom_error(context, "NotSupportedError", "this element already hosts a shadow root");
    uint32_t root = document_attach_shadow(page->document, node, closed);
    if (root == NODE_NONE)
        return throw_status(context, DOM_OUT_OF_MEMORY);
    return js_dom_wrap(page, root);
}

// node.getRootNode({ composed }): the top of node's tree; composed goes on through hosts.
static JSValue node_get_root_node(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t node;
    if (unwrap(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    int composed = 0;
    if (argument_count > 0 && JS_IsObject(arguments[0])) {
        JSValue value = JS_GetPropertyStr(context, arguments[0], "composed");
        composed = JS_ToBool(context, value);
        JS_FreeValue(context, value);
    }
    const Document *document = page->document;
    while (1) {
        uint32_t parent = document->nodes[node].parent;
        if (parent == NODE_NONE && composed && (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT))
            parent = document->nodes[node].data_offset;
        if (parent == NODE_NONE)
            break;
        node = parent;
    }
    return js_dom_wrap(page, node);
}

// Comments are in the tree (parsed ones always were) but never laid out, and textContent
// skips them; frameworks use empty ones as insertion anchors.
static JSValue document_create_comment(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t root;
    if (unwrap(context, this_value, &page, &root) != 0)
        return JS_EXCEPTION;
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, argument_count > 0 ? arguments[0] : JS_UNDEFINED);
    if (!text)
        return JS_EXCEPTION;
    uint32_t node = document_add_node(page->document, NODE_COMMENT, TAG_UNKNOWN, text, length);
    JS_FreeCString(context, text);
    if (node == NODE_NONE)
        return throw_status(context, DOM_OUT_OF_MEMORY);
    return js_dom_wrap(page, node);
}

// createProcessingInstruction(target, data): target must be an XML Name and data must not
// hold "?>", which would end it early when serialized.
static JSValue document_create_processing_instruction(JSContext *context, JSValueConst this_value, int argument_count,
                                                      JSValueConst *arguments)
{
    JsPage *page;
    uint32_t root;
    if (unwrap(context, this_value, &page, &root) != 0)
        return JS_EXCEPTION;
    if (argument_count < 2)
        return JS_ThrowTypeError(context, "createProcessingInstruction needs a target and data");
    size_t target_length;
    const char *target = JS_ToCStringLen(context, &target_length, arguments[0]);
    if (!target)
        return JS_EXCEPTION;
    size_t data_length;
    const char *data = JS_ToCStringLen(context, &data_length, arguments[1]);
    if (!data) {
        JS_FreeCString(context, target);
        return JS_EXCEPTION;
    }
    // XML's Name, with every non-ASCII code point allowed: a letter, '_' or ':' first, then
    // letters, digits, '-', '.', ':', '_'.
    int valid_target = target_length > 0;
    for (size_t index = 0; index < target_length && valid_target; index++) {
        unsigned char character = (unsigned char)target[index];
        int letter = (character | 0x20) >= 'a' && (character | 0x20) <= 'z';
        int name_start = letter || character == '_' || character == ':' || character >= 0x80;
        int digit = character >= '0' && character <= '9';
        valid_target = index == 0 ? name_start : name_start || digit || character == '-' || character == '.';
    }
    int closes = 0;
    for (size_t index = 0; index + 1 < data_length && !closes; index++)
        closes = data[index] == '?' && data[index + 1] == '>';
    JSValue result;
    if (!valid_target || closes) {
        result = throw_dom_error(context, "InvalidCharacterError", !valid_target ? "not a valid processing instruction target" : "the data contains \"?>\"");
    } else {
        uint32_t node = document_add_node(page->document, NODE_PROCESSING_INSTRUCTION, TAG_UNKNOWN, data, data_length);
        if (node == NODE_NONE || document_set_attribute(page->document, node, "target", 6, target, target_length) != DOM_OK)
            result = throw_status(context, DOM_OUT_OF_MEMORY);
        else
            result = js_dom_wrap(page, node);
    }
    JS_FreeCString(context, target);
    JS_FreeCString(context, data);
    return result;
}

// createCDATASection(data). The standard refuses it in HTML documents; which documents are
// HTML is known to the prelude (it wraps this), not here. "]]>" would end it early.
static JSValue document_create_cdata_section(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t root;
    if (unwrap(context, this_value, &page, &root) != 0)
        return JS_EXCEPTION;
    size_t length;
    const char *data = JS_ToCStringLen(context, &length, argument_count > 0 ? arguments[0] : JS_UNDEFINED);
    if (!data)
        return JS_EXCEPTION;
    int closes = 0;
    for (size_t index = 0; index + 2 < length && !closes; index++)
        closes = data[index] == ']' && data[index + 1] == ']' && data[index + 2] == '>';
    uint32_t node = closes ? NODE_NONE : document_add_node(page->document, NODE_CDATA_SECTION, TAG_UNKNOWN, data, length);
    JS_FreeCString(context, data);
    if (closes)
        return throw_dom_error(context, "InvalidCharacterError", "the data contains \"]]>\"");
    if (node == NODE_NONE)
        return throw_status(context, DOM_OUT_OF_MEMORY);
    return js_dom_wrap(page, node);
}

// ---- classList ----------------------------------------------------------------------

// The class attribute after adding (add = 1) or removing (add = 0) the tokens in
// arguments, deduplicated and single-space joined the way DOMTokenList serializes.
static JSValue class_list_change(JSContext *context, JsPage *page, uint32_t node, int argument_count, JSValueConst *arguments, int add)
{
    const char *tokens[64];
    size_t token_lengths[64];
    int token_count = argument_count < 64 ? argument_count : 64;
    int status = 0;
    for (int index = 0; index < token_count; index++) {
        tokens[index] = JS_ToCStringLen(context, &token_lengths[index], arguments[index]);
        if (!tokens[index]) {
            token_count = index;
            status = -1;
            break;
        }
        if (token_lengths[index] == 0) {
            throw_dom_error(context, "SyntaxError", "a class token cannot be empty");
            token_count = index + 1;
            status = -1;
            break;
        }
        for (size_t at = 0; at < token_lengths[index]; at++) {
            if (is_ascii_whitespace(tokens[index][at])) {
                throw_dom_error(context, "InvalidCharacterError", "a class token cannot contain whitespace");
                status = -1;
                break;
            }
        }
        if (status != 0) {
            token_count = index + 1;
            break;
        }
    }
    char *result = NULL;
    size_t result_length = 0;
    if (status == 0) {
        size_t current_length;
        document_attribute(page->document, node, "class", &current_length);
        size_t capacity = current_length + 1;
        for (int index = 0; index < token_count; index++)
            capacity += token_lengths[index] + 1;
        result = arena_alloc(page->document->arena, capacity);
        if (!result) {
            JS_ThrowOutOfMemory(context);
            status = -1;
        }
    }
    if (status == 0) {
        size_t current_length;
        const char *current = document_attribute(page->document, node, "class", &current_length);
        // Existing tokens first, in order, skipping duplicates and (when removing) the
        // tokens being removed; then the added tokens that were not there yet.
        size_t position = 0;
        while (current && position < current_length) {
            while (position < current_length && is_ascii_whitespace(current[position]))
                position++;
            size_t start = position;
            while (position < current_length && !is_ascii_whitespace(current[position]))
                position++;
            size_t length = position - start;
            if (length == 0)
                continue;
            int skip = 0;
            for (int index = 0; index < token_count && !add && !skip; index++)
                skip = token_lengths[index] == length && memcmp(tokens[index], current + start, length) == 0;
            for (size_t at = 0; at + length <= result_length && !skip; at++) {
                int boundary = (at == 0 || result[at - 1] == ' ') && (at + length == result_length || result[at + length] == ' ');
                skip = boundary && memcmp(result + at, current + start, length) == 0;
            }
            if (skip)
                continue;
            if (result_length > 0)
                result[result_length++] = ' ';
            memcpy(result + result_length, current + start, length);
            result_length += length;
        }
        for (int index = 0; index < token_count && add; index++) {
            size_t length = token_lengths[index];
            int present = 0;
            for (size_t at = 0; at + length <= result_length && !present; at++) {
                int boundary = (at == 0 || result[at - 1] == ' ') && (at + length == result_length || result[at + length] == ' ');
                present = boundary && memcmp(result + at, tokens[index], length) == 0;
            }
            if (present)
                continue;
            if (result_length > 0)
                result[result_length++] = ' ';
            memcpy(result + result_length, tokens[index], length);
            result_length += length;
        }
        OldAttribute old = capture_attribute(page, node, "class");
        int set_status = document_set_attribute(page->document, node, "class", 5, result, result_length);
        if (set_status != DOM_OK) {
            if (old.value)
                arena_release(page->document->arena, old.value);
            throw_status(context, set_status);
            status = -1;
        } else {
            report_attribute(page, node, "class", &old);
            page->dirty = 1;
        }
    }
    arena_release(page->document->arena, result);
    for (int index = 0; index < token_count; index++) {
        if (tokens[index])
            JS_FreeCString(context, tokens[index]);
    }
    return status == 0 ? JS_UNDEFINED : JS_EXCEPTION;
}

static int class_list_has(const Document *document, uint32_t node, const char *token, size_t token_length)
{
    size_t length;
    const char *classes = document_attribute(document, node, "class", &length);
    size_t position = 0;
    while (classes && position < length) {
        while (position < length && is_ascii_whitespace(classes[position]))
            position++;
        size_t start = position;
        while (position < length && !is_ascii_whitespace(classes[position]))
            position++;
        if (position - start == token_length && token_length > 0 && memcmp(classes + start, token, token_length) == 0)
            return 1;
    }
    return 0;
}

enum { CLASS_LIST_ADD, CLASS_LIST_REMOVE, CLASS_LIST_TOGGLE, CLASS_LIST_CONTAINS };

static JSValue class_list_method(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_as(context, this_value, token_list_class_id, &page, &node) != 0)
        return JS_EXCEPTION;
    if (magic == CLASS_LIST_ADD || magic == CLASS_LIST_REMOVE)
        return class_list_change(context, page, node, argument_count, arguments, magic == CLASS_LIST_ADD);
    if (argument_count < 1)
        return JS_ThrowTypeError(context, "a class token is required");
    size_t length;
    const char *token = JS_ToCStringLen(context, &length, arguments[0]);
    if (!token)
        return JS_EXCEPTION;
    int present = class_list_has(page->document, node, token, length);
    JS_FreeCString(context, token);
    if (magic == CLASS_LIST_CONTAINS)
        return JS_NewBool(context, present);
    // toggle(token, force): force true only adds, force false only removes.
    int want = !present;
    if (argument_count > 1 && !JS_IsUndefined(arguments[1])) {
        int force = JS_ToBool(context, arguments[1]);
        if (force < 0)
            return JS_EXCEPTION;
        want = force;
    }
    if (want != present) {
        JSValue changed = class_list_change(context, page, node, 1, arguments, want);
        if (JS_IsException(changed))
            return changed;
    }
    return JS_NewBool(context, want);
}

static JSValue class_list_value(JSContext *context, JSValueConst this_value, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_as(context, this_value, token_list_class_id, &page, &node) != 0)
        return JS_EXCEPTION;
    if (magic == 0)
        return attribute_string(page, node, "class");
    size_t length;
    const char *classes = document_attribute(page->document, node, "class", &length);
    int32_t count = 0;
    size_t position = 0;
    while (classes && position < length) {
        while (position < length && is_ascii_whitespace(classes[position]))
            position++;
        size_t start = position;
        while (position < length && !is_ascii_whitespace(classes[position]))
            position++;
        if (position > start)
            count++;
    }
    return JS_NewInt32(context, count);
}

// classList.value = text: the class attribute, as className sets it.
static JSValue class_list_set_value(JSContext *context, JSValueConst this_value, JSValueConst value, int magic)
{
    (void)magic;
    JsPage *page;
    uint32_t node;
    if (unwrap_as(context, this_value, token_list_class_id, &page, &node) != 0)
        return JS_EXCEPTION;
    size_t length;
    const char *text = JS_ToCStringLen(context, &length, value);
    if (!text)
        return JS_EXCEPTION;
    OldAttribute old = capture_attribute(page, node, "class");
    int status = document_set_attribute(page->document, node, "class", 5, text, length);
    JS_FreeCString(context, text);
    if (status != DOM_OK) {
        if (old.value)
            arena_release(page->document->arena, old.value);
        return throw_status(context, status);
    }
    report_attribute(page, node, "class", &old);
    page->dirty = 1;
    return JS_UNDEFINED;
}

static JSValue class_list_to_string(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)argument_count;
    (void)arguments;
    return class_list_value(context, this_value, 0);
}

// ---- style --------------------------------------------------------------------------

// element.style: a CSSStyleDeclaration over the style attribute. Reading a property finds
// its declaration in the attribute text; writing one edits that text (and so goes through
// the same cascade path as a parsed style attribute). Values are kept as written, not
// normalised ("800px" reads back "800px", but so does " 800px " trimmed, and 800 stays
// "800" where a browser would drop it). display = 'none' also keeps the milestone 3 node
// flag in step, which layout and the style-sharing key read.
//
// The view is an exotic object: every property not on the prototype is looked up by name,
// so `style.width = ...` reaches C instead of becoming a plain property of a throwaway
// view. Exotic hooks run in the caller's context, which can be another realm (the runner
// styles its iframe; a frame's elements are styled from the parent), so the page comes
// from the view's own realm id.

// The page and node of a style view, from its own realm.
static int unwrap_style(JSContext *context, JSValueConst value, JsPage **page, uint32_t *node)
{
    JsPage *caller = JS_GetContextOpaque(context);
    void *opaque = JS_GetOpaque(value, style_class_id);
    if (!caller || !opaque) {
        if (!caller)
            throw_page_gone(context);
        else
            JS_ThrowTypeError(context, "not a CSSStyleDeclaration");
        return -1;
    }
    *page = opaque_realm(opaque) == caller->realm_id ? caller : js_page_by_realm(caller->tab, opaque_realm(opaque));
    *node = opaque_node(opaque);
    if (!*page || *node >= (*page)->document->node_count) {
        throw_page_gone(context);
        return -1;
    }
    return 0;
}

// The CSS name for a JS property name: kebab-case as is (lowercased), camelCase converted
// (backgroundColor -> background-color, cssFloat -> float, webkitTransform ->
// -webkit-transform), custom properties (--x) as is. Returns the length, or 0 when the
// name is not a property this engine knows (those stay ordinary JS properties).
static size_t css_name_of(const char *name, size_t length, char *out, size_t capacity)
{
    if (length >= 2 && name[0] == '-' && name[1] == '-') {
        if (length >= capacity)
            return 0;
        memcpy(out, name, length);
        out[length] = 0;
        return length;
    }
    if (length == 8 && memcmp(name, "cssFloat", 8) == 0) {
        memcpy(out, "float", 6);
        return 5;
    }
    size_t used = 0;
    int vendor = (length > 6 && memcmp(name, "webkit", 6) == 0 && name[6] >= 'A' && name[6] <= 'Z') ||
                 (length > 3 && memcmp(name, "moz", 3) == 0 && name[3] >= 'A' && name[3] <= 'Z');
    if (vendor)
        out[used++] = '-';
    for (size_t index = 0; index < length; index++) {
        char character = name[index];
        if (used + 2 >= capacity)
            return 0;
        if (character >= 'A' && character <= 'Z') {
            out[used++] = '-';
            out[used++] = (char)(character - 'A' + 'a');
        } else if ((character >= 'a' && character <= 'z') || character == '-' || (character >= '0' && character <= '9')) {
            out[used++] = character;
        } else {
            return 0;
        }
    }
    out[used] = 0;
    return css_property_lookup(out, used) > CSS_CUSTOM ? used : 0;
}

typedef struct Declaration {
    size_t start;        // the declaration's first byte (its name)
    size_t end;          // one past its last byte, before the ';' or the end
    size_t value_start;
    size_t value_end;    // trimmed
} Declaration;

// The next declaration in text from *offset (declarations split at ';' outside quotes and
// parentheses). Returns 0 at the end. name/name_length: the trimmed property name.
static int next_declaration(const char *text, size_t length, size_t *offset, Declaration *declaration, const char **name,
                            size_t *name_length)
{
    for (;;) {
        size_t position = *offset;
        while (position < length && (is_ascii_whitespace(text[position]) || text[position] == ';'))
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
            continue;  // no colon: not a declaration, skipped like the CSS parser does
        size_t name_end = colon;
        while (name_end > start && is_ascii_whitespace(text[name_end - 1]))
            name_end--;
        size_t value_start = colon + 1;
        while (value_start < position && is_ascii_whitespace(text[value_start]))
            value_start++;
        size_t value_end = position;
        while (value_end > value_start && is_ascii_whitespace(text[value_end - 1]))
            value_end--;
        *declaration = (Declaration){ start, position, value_start, value_end };
        *name = text + start;
        *name_length = name_end - start;
        return 1;
    }
}

static int name_matches(const char *name, size_t name_length, const char *css_name, size_t css_length)
{
    if (name_length != css_length)
        return 0;
    for (size_t index = 0; index < css_length; index++) {
        if (ascii_lower(name[index]) != css_name[index])
            return 0;
    }
    return 1;
}

static int find_declaration(const char *text, size_t length, const char *css_name, size_t css_length, Declaration *found)
{
    size_t offset = 0;
    Declaration declaration;
    const char *name;
    size_t name_length;
    int any = 0;
    while (next_declaration(text, length, &offset, &declaration, &name, &name_length)) {
        if (name_matches(name, name_length, css_name, css_length)) {
            *found = declaration;
            any = 1;  // the last one wins, as in the cascade
        }
    }
    return any;
}

static JSValue style_value(JSContext *context, JsPage *page, uint32_t node, const char *css_name, size_t css_length)
{
    size_t length = 0;
    const char *text = document_attribute(page->document, node, "style", &length);
    Declaration declaration;
    if (text && find_declaration(text, length, css_name, css_length, &declaration))
        return JS_NewStringLen(context, text + declaration.value_start, declaration.value_end - declaration.value_start);
    if (css_length == 7 && memcmp(css_name, "display", 7) == 0 && (page->document->nodes[node].flags & NODE_FLAG_DISPLAY_NONE))
        return JS_NewString(context, "none");
    return JS_NewString(context, "");
}

// Replaces the style attribute (an empty text removes it), with the observers, the style
// cache and the next layout told.
static int write_style_attribute(JsPage *page, uint32_t node, const char *text, size_t length)
{
    OldAttribute old = capture_attribute(page, node, "style");
    int status = DOM_OK;
    if (length == 0)
        document_remove_attribute(page->document, node, "style", 5);
    else
        status = document_set_attribute(page->document, node, "style", 5, text, length);
    if (status == DOM_OK)
        report_attribute(page, node, "style", &old);
    else if (old.value)
        arena_release(page->document->arena, old.value);
    style_invalidate_node(page->document, node);
    page->dirty = 1;
    return status;
}

// Sets (value non-empty) or removes (empty) one declaration: replaced where it was, else
// appended. Keeps the display flag in step.
static int set_style_value(JsPage *page, uint32_t node, const char *css_name, size_t css_length, const char *value, size_t value_length,
                           int important)
{
    while (value_length > 0 && is_ascii_whitespace(value[value_length - 1]))
        value_length--;
    while (value_length > 0 && is_ascii_whitespace(value[0])) {
        value++;
        value_length--;
    }
    // An invalid value changes nothing (CSSOM "set a CSS declaration" parses it first).
    if (value_length > 0 && !css_value_valid(css_property_lookup(css_name, css_length), value, value_length))
        return DOM_OK;
    size_t old_length = 0;
    const char *old_text = document_attribute(page->document, node, "style", &old_length);
    // Rebuilt declarations gain at most "; " each and every one is at least 2 bytes ("a:"),
    // so twice the old text bounds them.
    size_t capacity = old_length * 2 + css_length + value_length + 16;
    char *built = arena_alloc(page->document->arena, capacity);
    if (!built)
        return DOM_OUT_OF_MEMORY;
    size_t used = 0;
    // Every declaration except this property's, in order, then this one (if set).
    size_t offset = 0;
    Declaration declaration;
    const char *name;
    size_t name_length;
    while (old_text && next_declaration(old_text, old_length, &offset, &declaration, &name, &name_length)) {
        if (name_matches(name, name_length, css_name, css_length))
            continue;
        if (used > 0) {
            built[used++] = ';';
            built[used++] = ' ';
        }
        memcpy(built + used, old_text + declaration.start, declaration.end - declaration.start);
        used += declaration.end - declaration.start;
        while (used > 0 && is_ascii_whitespace(built[used - 1]))
            used--;
    }
    if (value_length > 0) {
        if (used > 0) {
            built[used++] = ';';
            built[used++] = ' ';
        }
        memcpy(built + used, css_name, css_length);
        used += css_length;
        built[used++] = ':';
        built[used++] = ' ';
        memcpy(built + used, value, value_length);
        used += value_length;
        if (important) {
            static const char suffix[] = " !important";
            char *grown = arena_resize(page->document->arena, built, used + sizeof suffix + 1);
            if (grown) {
                built = grown;
                memcpy(built + used, suffix, sizeof suffix - 1);
                used += sizeof suffix - 1;
            }
        }
        built[used++] = ';';
    } else if (used > 0) {
        built[used++] = ';';
    }
    int status = write_style_attribute(page, node, built, used);
    arena_release(page->document->arena, built);
    if (css_length == 7 && memcmp(css_name, "display", 7) == 0) {
        Node *element = &page->document->nodes[node];
        int none = value_length == 4 && ascii_lower(value[0]) == 'n' && ascii_lower(value[1]) == 'o' && ascii_lower(value[2]) == 'n' &&
                   ascii_lower(value[3]) == 'e';
        element->flags = none ? (uint8_t)(element->flags | NODE_FLAG_DISPLAY_NONE) : (uint8_t)(element->flags & ~NODE_FLAG_DISPLAY_NONE);
    }
    return status;
}

static JSValue set_style_from_values(JSContext *context, JsPage *page, uint32_t node, const char *css_name, size_t css_length,
                                     JSValueConst value, int important)
{
    size_t value_length = 0;
    const char *value_text = (JS_IsNull(value) || JS_IsUndefined(value)) ? "" : JS_ToCStringLen(context, &value_length, value);
    if (!value_text)
        return JS_EXCEPTION;
    int status = set_style_value(page, node, css_name, css_length, value_text, value_length, important);
    if (!(JS_IsNull(value) || JS_IsUndefined(value)))
        JS_FreeCString(context, value_text);
    return status == DOM_OK ? JS_UNDEFINED : throw_status(context, status);
}

static JSValue style_exotic_get(JSContext *context, JSValueConst object, JSAtom atom, JSValueConst receiver)
{
    (void)receiver;
    JsPage *page;
    uint32_t node;
    if (unwrap_style(context, object, &page, &node) != 0)
        return JS_EXCEPTION;
    const char *name = JS_AtomToCString(context, atom);
    if (!name)
        return JS_EXCEPTION;
    size_t length = strlen(name);
    char css_name[64];
    size_t css_length = css_name_of(name, length, css_name, sizeof css_name);
    JSValue result;
    if (css_length > 0) {
        result = style_value(context, page, node, css_name, css_length);
    } else if (strcmp(name, "cssText") == 0) {
        size_t text_length = 0;
        const char *text = document_attribute(page->document, node, "style", &text_length);
        result = JS_NewStringLen(context, text ? text : "", text ? text_length : 0);
    } else {
        JSValue prototype = JS_GetPrototype(context, object);
        result = JS_IsObject(prototype) ? JS_GetProperty(context, prototype, atom) : JS_UNDEFINED;
        JS_FreeValue(context, prototype);
    }
    JS_FreeCString(context, name);
    return result;
}

static int style_exotic_set(JSContext *context, JSValueConst object, JSAtom atom, JSValueConst value, JSValueConst receiver, int flags)
{
    (void)receiver;
    (void)flags;
    JsPage *page;
    uint32_t node;
    if (unwrap_style(context, object, &page, &node) != 0)
        return -1;
    const char *name = JS_AtomToCString(context, atom);
    if (!name)
        return -1;
    size_t length = strlen(name);
    char css_name[64];
    size_t css_length = css_name_of(name, length, css_name, sizeof css_name);
    int status = 1;
    if (css_length > 0) {
        JSValue result = set_style_from_values(context, page, node, css_name, css_length, value, 0);
        status = JS_IsException(result) ? -1 : 1;
    } else if (strcmp(name, "cssText") == 0) {
        size_t text_length = 0;
        const char *text = JS_ToCStringLen(context, &text_length, value);
        if (!text) {
            status = -1;
        } else {
            write_style_attribute(page, node, text, text_length);
            JS_FreeCString(context, text);
        }
    } else {
        // Not a style property: an ordinary own property of this view (gone with it).
        status = JS_DefinePropertyValue(context, object, atom, JS_DupValue(context, value), JS_PROP_C_W_E) < 0 ? -1 : 1;
    }
    JS_FreeCString(context, name);
    return status;
}

static int style_exotic_has(JSContext *context, JSValueConst object, JSAtom atom)
{
    const char *name = JS_AtomToCString(context, atom);
    if (!name)
        return -1;
    char css_name[64];
    int found = css_name_of(name, strlen(name), css_name, sizeof css_name) > 0 || strcmp(name, "cssText") == 0;
    JS_FreeCString(context, name);
    if (found)
        return 1;
    JSValue prototype = JS_GetPrototype(context, object);
    int has = JS_IsObject(prototype) ? JS_HasProperty(context, prototype, atom) : 0;
    JS_FreeValue(context, prototype);
    return has;
}

static const JSClassExoticMethods style_exotic = {
    .get_property = style_exotic_get,
    .set_property = style_exotic_set,
    .has_property = style_exotic_has,
};

// magic 0: setProperty(name, value, priority), 1: getPropertyValue(name), 2: removeProperty(name).
// Names here are CSS names (kebab-case), as the spec has them.
static JSValue style_method(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_style(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    size_t length = 0;
    const char *name = JS_ToCStringLen(context, &length, argument_count > 0 ? arguments[0] : JS_UNDEFINED);
    if (!name)
        return JS_EXCEPTION;
    char css_name[64];
    size_t css_length = 0;
    if (length < sizeof css_name) {
        for (size_t index = 0; index < length; index++)
            css_name[index] = (length >= 2 && name[0] == '-' && name[1] == '-') ? name[index] : ascii_lower(name[index]);
        css_name[length] = 0;
        css_length = length;
    }
    JS_FreeCString(context, name);
    if (css_length == 0)
        return magic == 0 ? JS_UNDEFINED : JS_NewString(context, "");
    JSValue result;
    if (magic == 1) {
        result = style_value(context, page, node, css_name, css_length);
    } else if (magic == 2) {
        result = style_value(context, page, node, css_name, css_length);
        JSValue removed = set_style_from_values(context, page, node, css_name, css_length, JS_UNDEFINED, 0);
        if (JS_IsException(removed)) {
            JS_FreeValue(context, result);
            return removed;
        }
    } else {
        int important = 0;
        if (argument_count > 2 && JS_IsString(arguments[2])) {
            const char *priority = JS_ToCString(context, arguments[2]);
            important = priority && strcmp(priority, "important") == 0;
            if (priority)
                JS_FreeCString(context, priority);
        }
        result = set_style_from_values(context, page, node, css_name, css_length, argument_count > 1 ? arguments[1] : JS_UNDEFINED, important);
    }
    return result;
}

// ---- events -------------------------------------------------------------------------

// The listener target `this` names: a node, or the window when it is not a node (the
// global object, or undefined for a bare `addEventListener(...)` call).
static int listener_target(JSContext *context, JSValueConst this_value, JsPage **page, uint32_t *target)
{
    if (JS_GetOpaque(this_value, node_class_id))
        return unwrap(context, this_value, page, target);
    *page = JS_GetContextOpaque(context);
    if (!*page) {
        throw_page_gone(context);
        return -1;
    }
    *target = TARGET_WINDOW;
    return 0;
}

static int listener_capture_option(JSContext *context, int argument_count, JSValueConst *arguments, int *once)
{
    *once = 0;
    if (argument_count < 3)
        return 0;
    JSValueConst options = arguments[2];
    if (!JS_IsObject(options))
        return JS_ToBool(context, options) > 0;
    JSValue capture = JS_GetPropertyStr(context, options, "capture");
    JSValue once_value = JS_GetPropertyStr(context, options, "once");
    int capture_flag = JS_ToBool(context, capture) > 0;
    *once = JS_ToBool(context, once_value) > 0;
    JS_FreeValue(context, capture);
    JS_FreeValue(context, once_value);
    return capture_flag;
}

static void compact_listeners(JsPage *page)
{
    uint32_t kept = 0;
    for (uint32_t index = 0; index < page->listener_count; index++) {
        Listener *listener = &page->listeners[index];
        if (listener->removed) {
            JS_FreeAtom(page->context, listener->type);
            continue;
        }
        page->listeners[kept] = *listener;
        kept++;
    }
    page->listener_count = kept;
}

static void remove_listener_at(JsPage *page, uint32_t index)
{
    Listener *listener = &page->listeners[index];
    if (listener->removed)
        return;
    listener->removed = 1;
    JS_FreeValue(page->context, listener->callback);
    listener->callback = JS_UNDEFINED;
}

static int find_listener(JsPage *page, uint32_t target, JSAtom type, JSValueConst callback, int capture)
{
    for (uint32_t index = 0; index < page->listener_count; index++) {
        Listener *listener = &page->listeners[index];
        if (!listener->removed && listener->target == target && listener->type == type && listener->capture == capture &&
            JS_IsSameValue(page->context, listener->callback, callback))
            return (int)index;
    }
    return -1;
}

// magic 0: addEventListener, 1: removeEventListener. On nodes and the window.
static JSValue event_listener_method(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    JsPage *page;
    uint32_t target;
    if (listener_target(context, this_value, &page, &target) != 0)
        return JS_EXCEPTION;
    if (argument_count < 2 || !JS_IsObject(arguments[1]))
        return JS_UNDEFINED;  // a null callback is allowed and does nothing
    int once;
    int capture = listener_capture_option(context, argument_count, arguments, &once);
    JSAtom type = JS_ValueToAtom(context, arguments[0]);
    if (type == JS_ATOM_NULL)
        return JS_EXCEPTION;
    int existing = find_listener(page, target, type, arguments[1], capture);
    if (magic == 1) {
        if (existing >= 0) {
            remove_listener_at(page, (uint32_t)existing);
            if (page->dispatch_depth == 0)
                compact_listeners(page);
        }
        JS_FreeAtom(context, type);
        return JS_UNDEFINED;
    }
    if (existing >= 0) {
        JS_FreeAtom(context, type);
        return JS_UNDEFINED;
    }
    if (page->listener_count == page->listener_capacity) {
        uint32_t capacity = page->listener_capacity ? page->listener_capacity * 2 : 16;
        Listener *grown = arena_resize(page->document->arena, page->listeners, (size_t)capacity * sizeof *grown);
        if (!grown) {
            JS_FreeAtom(context, type);
            return JS_ThrowOutOfMemory(context);
        }
        page->listeners = grown;
        page->listener_capacity = capacity;
    }
    Listener *listener = &page->listeners[page->listener_count];
    page->listener_count++;
    listener->target = target;
    listener->type = type;
    listener->callback = JS_DupValue(context, arguments[1]);
    listener->capture = (uint8_t)capture;
    listener->once = (uint8_t)once;
    listener->removed = 0;
    return JS_UNDEFINED;
}

static JSValue target_value(JsPage *page, uint32_t target)
{
    if (target == TARGET_WINDOW)
        return JS_GetGlobalObject(page->context);
    return js_dom_wrap(page, target);
}

enum {
    EVENT_TYPE,
    EVENT_TARGET,
    EVENT_CURRENT_TARGET,
    EVENT_PHASE,
    EVENT_BUBBLES,
    EVENT_CANCELABLE,
    EVENT_DEFAULT_PREVENTED,
    EVENT_TIME_STAMP,
    EVENT_IS_TRUSTED,
    EVENT_COMPOSED,
};

// ---- on<event> handler properties ----------------------------------------------------
// Libraries test for these (`'oninput' in document` picks React 16's event path,
// `'onhashchange' in window` keeps director from building a history iframe) as much as
// they set them. Accessors in C by type index: the same thing done as prelude closures
// cost +570 us and +128 KB per page (logs/203927-measure-prelude-m8.log and -split.log).
// Element and document prototypes get the first HANDLER_ELEMENT_TYPES, the window all.
// Attributes (onclick="...") are still not compiled: that needs script source per
// attribute (NOTES, milestone 3).
static const char *const handler_types[] = {
    "abort", "auxclick", "beforeinput", "blur", "cancel", "change", "click", "close", "contextmenu", "copy", "cut", "dblclick",
    "drag", "dragend", "dragenter", "dragleave", "dragover", "dragstart", "drop", "error", "focus", "focusin", "focusout", "input",
    "invalid", "keydown", "keypress", "keyup", "load", "mousedown", "mouseenter", "mouseleave", "mousemove", "mouseout",
    "mouseover", "mouseup", "paste", "pointercancel", "pointerdown", "pointerenter", "pointerleave", "pointermove", "pointerout",
    "pointerover", "pointerup", "reset", "resize", "scroll", "select", "selectionchange", "selectstart", "submit", "toggle",
    "touchcancel", "touchend", "touchmove", "touchstart", "transitionend", "animationend", "animationstart", "wheel",
    // the media element's (#89), GlobalEventHandlers like the rest
    "canplay", "canplaythrough", "durationchange", "emptied", "ended", "loadeddata", "loadedmetadata", "loadstart", "pause", "play",
    "playing", "progress", "ratechange", "seeked", "seeking", "stalled", "suspend", "timeupdate", "volumechange", "waiting",
    // window only
    "hashchange", "popstate", "message", "messageerror", "storage", "beforeunload", "unload", "pagehide", "pageshow",
    "online", "offline", "languagechange", "orientationchange",
};
#define HANDLER_ELEMENT_TYPES 81
#define HANDLER_TYPES ((int)(sizeof handler_types / sizeof handler_types[0]))

static HandlerSlot *find_handler(JsPage *page, uint32_t target, uint32_t type)
{
    for (uint32_t index = 0; index < page->handler_count; index++) {
        if (page->handlers[index].target == target && page->handlers[index].type == type)
            return &page->handlers[index];
    }
    return NULL;
}

static JSValue handler_get(JSContext *context, JSValueConst this_value, int magic)
{
    JsPage *page;
    uint32_t target;
    if (listener_target(context, this_value, &page, &target) != 0)
        return JS_EXCEPTION;
    HandlerSlot *slot = find_handler(page, target, (uint32_t)magic);
    return slot ? JS_DupValue(context, slot->value) : JS_NULL;
}

// The listener behind a slot: data[0] is the slot index (the array may move, the index
// does not). Calls the slot's value with this = the target; false cancels the event.
static JSValue handler_listener(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic,
                                JSValueConst *data)
{
    (void)magic;
    JsPage *page = JS_GetContextOpaque(context);
    int32_t index;
    int32_t realm;
    if (!page || JS_ToInt32(context, &index, data[0]) || JS_ToInt32(context, &realm, data[1]))
        return JS_UNDEFINED;
    // The slot lives in the page of the node it was set on (a script-made document's page
    // shares this context, so the context alone does not say which).
    if ((uint32_t)realm != page->realm_id)
        page = js_page_by_realm(page->tab, (uint32_t)realm);
    if (!page || index < 0 || (uint32_t)index >= page->handler_count)
        return JS_UNDEFINED;
    JSValue handler = JS_DupValue(context, page->handlers[index].value);
    if (!JS_IsFunction(context, handler)) {
        JS_FreeValue(context, handler);
        return JS_UNDEFINED;
    }
    // window.onerror is an OnErrorEventHandler: for an ErrorEvent (one with filename and
    // lineno, as a worker's unhandled error re-fired at the window, #83) it gets (message,
    // source, lineno, colno, error), and returning true cancels.
    if (page->handlers[index].target == TARGET_WINDOW && strcmp(handler_types[page->handlers[index].type], "error") == 0 && argument_count > 0 &&
        JS_IsObject(arguments[0])) {
        JSAtom filename_atom = JS_NewAtom(context, "filename");
        JSAtom lineno_atom = JS_NewAtom(context, "lineno");
        int error_event = JS_HasProperty(context, arguments[0], filename_atom) > 0 && JS_HasProperty(context, arguments[0], lineno_atom) > 0;
        JS_FreeAtom(context, filename_atom);
        JS_FreeAtom(context, lineno_atom);
        if (error_event) {
            static const char *const names[] = {"message", "filename", "lineno", "colno", "error"};
            JSValue values[5];
            for (int field = 0; field < 5; field++)
                values[field] = JS_GetPropertyStr(context, arguments[0], names[field]);
            JSValue answer = JS_Call(context, handler, this_value, 5, (JSValueConst *)values);
            for (int field = 0; field < 5; field++)
                JS_FreeValue(context, values[field]);
            JS_FreeValue(context, handler);
            if (JS_IsException(answer))
                return answer;
            if (JS_IsBool(answer) && JS_ToBool(context, answer)) {
                JSValue prevent = JS_GetPropertyStr(context, arguments[0], "preventDefault");
                JSValue ignored = JS_Call(context, prevent, arguments[0], 0, NULL);
                JS_FreeValue(context, ignored);
                JS_FreeValue(context, prevent);
            }
            JS_FreeValue(context, answer);
            return JS_UNDEFINED;
        }
    }
    JSValue result = JS_Call(context, handler, this_value, argument_count, arguments);
    JS_FreeValue(context, handler);
    if (JS_IsException(result))
        return result;
    if (JS_IsBool(result) && !JS_ToBool(context, result) && argument_count > 0) {
        JSValue prevent = JS_GetPropertyStr(context, arguments[0], "preventDefault");
        JSValue ignored = JS_Call(context, prevent, arguments[0], 0, NULL);
        JS_FreeValue(context, ignored);
        JS_FreeValue(context, prevent);
    }
    JS_FreeValue(context, result);
    return JS_UNDEFINED;
}

static JSValue handler_set(JSContext *context, JSValueConst this_value, JSValueConst value, int magic)
{
    JsPage *page;
    uint32_t target;
    if (listener_target(context, this_value, &page, &target) != 0)
        return JS_EXCEPTION;
    JSValue stored = JS_IsFunction(context, value) ? JS_DupValue(context, value) : JS_NULL;
    HandlerSlot *slot = find_handler(page, target, (uint32_t)magic);
    if (slot) {
        JS_FreeValue(context, slot->value);
        slot->value = stored;
        return JS_UNDEFINED;
    }
    if (page->handler_count == page->handler_capacity) {
        uint32_t capacity = page->handler_capacity ? page->handler_capacity * 2 : 8;
        HandlerSlot *grown = arena_resize(page->document->arena, page->handlers, (size_t)capacity * sizeof *grown);
        if (!grown) {
            JS_FreeValue(context, stored);
            return JS_ThrowOutOfMemory(context);
        }
        page->handlers = grown;
        page->handler_capacity = capacity;
    }
    uint32_t index = page->handler_count++;
    page->handlers[index] = (HandlerSlot){ target, (uint32_t)magic, stored };
    JSValue data[2] = {JS_NewInt32(context, (int32_t)index), JS_NewInt32(context, (int32_t)page->realm_id)};
    JSValue arguments[2];
    arguments[0] = JS_NewString(context, handler_types[magic]);
    TIMING_REGISTER_FUNCTION(handler_listener);
    arguments[1] = JS_NewCFunctionData(context, handler_listener, 1, 0, 2, data);
    JSValue added = event_listener_method(context, this_value, 2, arguments, 0);
    JS_FreeValue(context, arguments[0]);
    JS_FreeValue(context, arguments[1]);
    if (JS_IsException(added))
        return added;
    JS_FreeValue(context, added);
    return JS_UNDEFINED;
}

// Event handler content attributes (onclick="...", <body onload="...">): compiled into a
// function the way the HTML spec does it -- the attribute text as the body of
// function(event), with the document, the element's form and the element in scope -- and
// stored in the same slot `element.onclick = f` uses. <body> and <frameset> forward the
// window's handlers (load, error, resize, hashchange...) to the window. A broken body is
// reported as an uncaught error and leaves the handler null. Pages' scripts never see the
// difference between the two ways in. (m10: WPT relies on onload= everywhere.)
static int handler_type_index(const char *name, size_t length)
{
    for (int index = 0; index < HANDLER_TYPES; index++) {
        if (strlen(handler_types[index]) == length && memcmp(handler_types[index], name, length) == 0)
            return index;
    }
    return -1;
}

static int forwarded_to_window(const char *type)
{
    static const char *const window_types[] = {"blur", "error", "focus", "load", "resize", "scroll", "hashchange", "popstate", "message",
                                               "messageerror", "storage", "beforeunload", "unload", "pagehide", "pageshow", "online",
                                               "offline", "languagechange", "orientationchange"};
    for (size_t index = 0; index < sizeof window_types / sizeof window_types[0]; index++) {
        if (strcmp(type, window_types[index]) == 0)
            return 1;
    }
    return 0;
}

void js_dom_attribute_handler(JsPage *page, uint32_t node, const char *name, size_t name_length, const char *value, size_t value_length)
{
    if (name_length < 3 || name[0] != 'o' || name[1] != 'n')
        return;
    int type = handler_type_index(name + 2, name_length - 2);
    if (type < 0)
        return;
    JSContext *context = page->context;
    const Document *document = page->document;
    TagId tag = (TagId)document->nodes[node].tag;
    int window = (tag == TAG_BODY || tag == TAG_FRAMESET) && forwarded_to_window(handler_types[type]);
    if (!window && type >= HANDLER_ELEMENT_TYPES)
        return;
    JSValue target = window ? JS_GetGlobalObject(context) : js_dom_wrap(page, node);
    JSValue function = JS_NULL;
    if (value) {
        // A factory evaluated once with this = the element: the with-scopes are the
        // spec's (document, form owner, element), sloppy mode as the spec requires. The form
        // owner is approximated by the nearest <form> ancestor when there is no .form.
        static const char prefix[] = "(function () { with (document) { with (this.form || (this.closest ? this.closest('form') : null) || {}) { with (this) { return function on";
        static const char middle[] = "(event) {\n";
        static const char suffix[] = "\n}; } } } })";
        size_t type_length = strlen(handler_types[type]);
        size_t total = sizeof prefix - 1 + type_length + sizeof middle - 1 + value_length + sizeof suffix - 1;
        char *source = arena_alloc(document->arena, total + 1);
        if (!source) {
            JS_FreeValue(context, target);
            return;
        }
        size_t at = 0;
        memcpy(source + at, prefix, sizeof prefix - 1);
        at += sizeof prefix - 1;
        memcpy(source + at, handler_types[type], type_length);
        at += type_length;
        memcpy(source + at, middle, sizeof middle - 1);
        at += sizeof middle - 1;
        memcpy(source + at, value, value_length);
        at += value_length;
        memcpy(source + at, suffix, sizeof suffix - 1);
        at += sizeof suffix - 1;
        source[at] = 0;
        JSValue factory = JS_Eval(context, source, at, "<event handler attribute>", JS_EVAL_TYPE_GLOBAL);
        arena_release(document->arena, source);
        if (JS_IsException(factory)) {
            js_report_exception(page, "Uncaught ");
        } else {
            JSValue element = js_dom_wrap(page, node);
            function = JS_Call(context, factory, element, 0, NULL);
            JS_FreeValue(context, element);
            if (JS_IsException(function)) {
                js_report_exception(page, "Uncaught ");
                function = JS_NULL;
            }
        }
        JS_FreeValue(context, factory);
    }
    JSValue result = handler_set(context, target, function, type);
    if (JS_IsException(result))
        js_report_exception(page, "Uncaught ");
    JS_FreeValue(context, result);
    JS_FreeValue(context, function);
    JS_FreeValue(context, target);
}

void js_dom_attribute_handlers(JsPage *page, uint32_t root)
{
    const Document *document = page->document;
    if (JS_IsUndefined(page->hooks))
        return;  // no prelude (bare test runtimes): nothing to compile against
    for (uint32_t node = root; node != NODE_NONE; node = document_next_in_subtree(document, root, node)) {
        document = page->document;
        if (document->nodes[node].kind != NODE_ELEMENT)
            continue;
        uint32_t count = document->nodes[node].attribute_count;
        for (uint32_t index = 0; index < count; index++) {
            const Attribute attribute = page->document->attributes[page->document->nodes[node].first_attribute + index];
            const char *name = page->document->strings + attribute.name_offset;
            if (attribute.name_length < 3 || name[0] != 'o' || name[1] != 'n')
                continue;
            js_dom_attribute_handler(page, node, name, attribute.name_length, page->document->strings + attribute.value_offset, attribute.value_length);
        }
    }
}

// One getter/setter pair per type, shared by the element prototype, the document
// prototype and the window.
static void install_handlers(JSContext *context, JSValueConst element_prototype, JSValueConst document_prototype, JSValueConst window)
{
    char name[32];
    for (int index = 0; index < HANDLER_TYPES; index++) {
        snprintf(name, sizeof name, "on%s", handler_types[index]);
        JSAtom atom = JS_NewAtom(context, name);
        TIMING_REGISTER_FUNCTION(handler_get);
        TIMING_REGISTER_FUNCTION(handler_set);
        JSValue getter = JS_NewCFunctionMagic(context, (JSCFunctionMagic *)(void *)handler_get, name, 0, JS_CFUNC_getter_magic, index);
        JSValue setter = JS_NewCFunctionMagic(context, (JSCFunctionMagic *)(void *)handler_set, name, 1, JS_CFUNC_setter_magic, index);
        int flags = JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE;
        if (index < HANDLER_ELEMENT_TYPES) {
            JS_DefinePropertyGetSet(context, element_prototype, atom, JS_DupValue(context, getter), JS_DupValue(context, setter), flags);
            JS_DefinePropertyGetSet(context, document_prototype, atom, JS_DupValue(context, getter), JS_DupValue(context, setter), flags);
        }
        JS_DefinePropertyGetSet(context, window, atom, getter, setter, flags);
        JS_FreeAtom(context, atom);
    }
}

static JSValue event_get(JSContext *context, JSValueConst this_value, int magic)
{
    EventState *state = JS_GetOpaque(this_value, event_class_id);
    if (!state)
        return JS_ThrowTypeError(context, "not an Event");
    JsPage *page = JS_GetContextOpaque(context);
    if (page && state->realm != 0 && state->realm != page->realm_id)
        page = js_page_by_realm(page->tab, state->realm);
    switch (magic) {
    case EVENT_TYPE:
        return JS_AtomToString(context, state->type);
    case EVENT_TARGET:
        return page ? target_value(page, state->target) : JS_NULL;
    case EVENT_CURRENT_TARGET:
        return page && state->current_target != NODE_NONE ? target_value(page, state->current_target) : JS_NULL;
    case EVENT_PHASE:
        return JS_NewInt32(context, state->phase);
    case EVENT_BUBBLES:
        return JS_NewBool(context, state->bubbles);
    case EVENT_CANCELABLE:
        return JS_NewBool(context, state->cancelable);
    case EVENT_DEFAULT_PREVENTED:
        return JS_NewBool(context, state->default_prevented);
    case EVENT_TIME_STAMP:
        return JS_NewFloat64(context, state->time_stamp);
    case EVENT_IS_TRUSTED:
        return JS_NewBool(context, state->trusted);
    case EVENT_COMPOSED:
        return JS_NewBool(context, state->composed);
    default:
        return JS_UNDEFINED;
    }
}

// composedPath(): the dispatch path, target first, window last; [] outside a dispatch.
// Nodes of closed shadow trees are not hidden from listeners outside them (a gap).
static JSValue event_composed_path(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)argument_count;
    (void)arguments;
    EventState *state = JS_GetOpaque(this_value, event_class_id);
    if (!state)
        return JS_ThrowTypeError(context, "not an Event");
    JSValue list = JS_NewArray(context);
    JsPage *page = JS_GetContextOpaque(context);
    if (page && state->realm != 0 && state->realm != page->realm_id)
        page = js_page_by_realm(page->tab, state->realm);
    if (!state->path || !page || JS_IsException(list))
        return list;
    for (uint32_t index = 0; index < state->path_length; index++)
        JS_SetPropertyUint32(context, list, index, target_value(page, state->path[index]));
    return list;
}

// cancelBubble (stopPropagation's old name, settable) and returnValue (false is
// preventDefault).
static JSValue event_legacy_get(JSContext *context, JSValueConst this_value, int magic)
{
    EventState *state = JS_GetOpaque(this_value, event_class_id);
    if (!state)
        return JS_ThrowTypeError(context, "not an Event");
    return JS_NewBool(context, magic == 0 ? state->stop_propagation : !state->default_prevented);
}

static JSValue event_legacy_set(JSContext *context, JSValueConst this_value, JSValueConst value, int magic)
{
    EventState *state = JS_GetOpaque(this_value, event_class_id);
    if (!state)
        return JS_ThrowTypeError(context, "not an Event");
    int flag = JS_ToBool(context, value);
    if (flag < 0)
        return JS_EXCEPTION;
    if (magic == 0 && flag)
        state->stop_propagation = 1;
    if (magic == 1 && !flag && state->cancelable)
        state->default_prevented = 1;
    return JS_UNDEFINED;
}

enum { EVENT_PREVENT_DEFAULT, EVENT_STOP_PROPAGATION, EVENT_STOP_IMMEDIATE_PROPAGATION };

static JSValue event_method(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    (void)argument_count;
    (void)arguments;
    EventState *state = JS_GetOpaque(this_value, event_class_id);
    if (!state)
        return JS_ThrowTypeError(context, "not an Event");
    if (magic == EVENT_PREVENT_DEFAULT && state->cancelable)
        state->default_prevented = 1;
    if (magic == EVENT_STOP_PROPAGATION || magic == EVENT_STOP_IMMEDIATE_PROPAGATION)
        state->stop_propagation = 1;
    if (magic == EVENT_STOP_IMMEDIATE_PROPAGATION)
        state->stop_immediate = 1;
    return JS_UNDEFINED;
}

enum { PHASE_CAPTURING = 1, PHASE_AT_TARGET = 2, PHASE_BUBBLING = 3 };

// Calls the listeners registered on one path entry for this phase. Listeners added while
// these run wait for the next dispatch (the count is taken first), removed ones are
// skipped. Returns 0, or -1 when the budget ran out and dispatch must stop.
static int invoke_listeners(JsPage *page, JSValueConst event, EventState *state, uint32_t target, int phase)
{
    JSContext *context = page->context;
    JsProcess *process = page->tab->process;
    uint32_t count = page->listener_count;
    state->current_target = target;
    state->phase = (uint8_t)phase;
    JSValue this_value = JS_UNDEFINED;
    int status = 0;
    page->dispatch_depth++;
    for (uint32_t index = 0; index < count; index++) {
        // Re-read every time: a listener can grow (realloc) the array.
        Listener *listener = &page->listeners[index];
        if (listener->removed || listener->target != target || listener->type != state->type)
            continue;
        if (phase == PHASE_CAPTURING && !listener->capture)
            continue;
        if (phase == PHASE_BUBBLING && listener->capture)
            continue;
        JSValue callback = JS_DupValue(context, listener->callback);
        if (listener->once)
            remove_listener_at(page, index);
        if (JS_IsUndefined(this_value))
            this_value = target_value(page, target);
        JSValue result;
        if (JS_IsFunction(context, callback)) {
            result = JS_Call(context, callback, this_value, 1, &event);
        } else {
            JSValue handler = JS_GetPropertyStr(context, callback, "handleEvent");
            result = JS_IsFunction(context, handler) ? JS_Call(context, handler, callback, 1, &event) : JS_UNDEFINED;
            JS_FreeValue(context, handler);
        }
        JS_FreeValue(context, callback);
        if (JS_IsException(result)) {
            if (process->interrupted) {
                JSValue discarded = JS_GetException(context);
                JS_FreeValue(context, discarded);
                char line[128];
                int written = snprintf(line, sizeof line, "[%s listener ran past the %lld ms budget and was stopped]\n",
                                       "event", (long long)process->time_budget_ms);
                if (written > 0)
                    js_console_append(page->tab, line, (size_t)written < sizeof line ? (size_t)written : sizeof line - 1);
                status = -1;
                break;
            }
            js_report_exception(page, "Uncaught ");
        }
        JS_FreeValue(context, result);
        if (state->stop_immediate)
            break;
    }
    page->dispatch_depth--;
    if (page->dispatch_depth == 0)
        compact_listeners(page);
    JS_FreeValue(context, this_value);
    return status;
}

// An event the prelude made for the browser (a window message, #87) is the browser's: trusted.
// 0, or -1 when value is no Event.
int js_dom_mark_trusted(JSValueConst value)
{
    EventState *state = JS_GetOpaque(value, event_class_id);
    if (!state)
        return -1;
    state->trusted = 1;
    return 0;
}

// A new event object owning a new EventState (the finalizer frees it), or JS_EXCEPTION.
static JSValue event_new(JsPage *page, JSAtom type, int bubbles, int cancelable, int trusted, EventState **made)
{
    JSContext *context = page->context;
    EventState *state = js_mallocz(context, sizeof *state);
    if (!state)
        return JS_EXCEPTION;
    state->type = JS_DupAtom(context, type);
    state->target = NODE_NONE;
    state->current_target = NODE_NONE;
    state->bubbles = (uint8_t)bubbles;
    state->cancelable = (uint8_t)cancelable;
    state->trusted = (uint8_t)trusted;
    state->time_stamp = (double)js_monotonic_ms();
    JSValue event = JS_NewObjectProtoClass(context, page->event_prototype, event_class_id);
    if (JS_IsException(event)) {
        JS_FreeAtom(context, state->type);
        js_free(context, state);
        return event;
    }
    JS_SetOpaque(event, state);
    *made = state;
    return event;
}

// Runs event through target's path: capture down, target, bubble up (when it bubbles).
// Returns 1 when a listener called preventDefault on a cancelable event.
static int dispatch_event(JsPage *page, uint32_t target, JSValueConst event, EventState *state)
{
    const Document *document = page->document;
    // path[0] is the target, then its ancestors, then the window when the target is in
    // the document. Computed once up front: listeners that move nodes do not change it.
    // Shadow roots: a composed event goes on from a root to its host, and from there on
    // listeners see the host as the target (retargeting); any other event stops at the root.
    // targets[n] is what event.target reads while path[n]'s listeners run.
    uint32_t path[DOM_MAXIMUM_DEPTH + 4];
    uint32_t targets[DOM_MAXIMUM_DEPTH + 4];
    uint32_t path_length = 0;
    int in_shadow_tree = 0;
    if (target == TARGET_WINDOW) {
        targets[path_length] = TARGET_WINDOW;
        path[path_length++] = TARGET_WINDOW;
    } else {
        uint32_t node = target;
        uint32_t seen_as = target;
        while (node != NODE_NONE && path_length < DOM_MAXIMUM_DEPTH + 2) {
            targets[path_length] = seen_as;
            path[path_length++] = node;
            uint32_t parent = document->nodes[node].parent;
            if (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT)
                in_shadow_tree = 1;
            if (parent == NODE_NONE && (document->nodes[node].flags & NODE_FLAG_SHADOW_ROOT) && state->composed) {
                parent = document->nodes[node].data_offset;
                seen_as = parent;
            }
            node = parent;
        }
        // The window comes after the document, except for a load event (DOM: a Document's
        // "get the parent" is null then). Otherwise every image's or script's load reached
        // window load listeners, the prelude's capture listener among them, which set
        // document.readyState to "complete" before DOMContentLoaded (#79).
        JSAtom load = JS_NewAtom(page->context, "load");
        int is_load = state->type == load;
        JS_FreeAtom(page->context, load);
        if (path[path_length - 1] == DOCUMENT_NODE_INDEX && !is_load) {
            targets[path_length] = seen_as;
            path[path_length++] = TARGET_WINDOW;
        }
    }
    state->target = target;
    state->realm = page->realm_id;
    state->stop_propagation = 0;
    state->stop_immediate = 0;
    state->dispatching = 1;
    state->path = path;
    state->path_length = path_length;
    int status = 0;
    for (uint32_t index = path_length; index-- > 1 && status == 0 && !state->stop_propagation;) {
        state->target = targets[index];
        status = invoke_listeners(page, event, state, path[index], PHASE_CAPTURING);
    }
    state->target = target;
    if (status == 0 && !state->stop_propagation)
        status = invoke_listeners(page, event, state, path[0], PHASE_AT_TARGET);
    for (uint32_t index = 1; state->bubbles && index < path_length && status == 0 && !state->stop_propagation; index++) {
        state->target = targets[index];
        status = invoke_listeners(page, event, state, path[index], PHASE_BUBBLING);
    }
    // After the dispatch an event aimed inside a shadow tree forgets its target (the spec's
    // "clear targets"), so the shadow node does not leak out through a kept event.
    state->target = in_shadow_tree ? NODE_NONE : target;
    state->current_target = NODE_NONE;
    state->phase = 0;
    state->dispatching = 0;
    state->path = NULL;
    state->path_length = 0;
    return state->default_prevented;
}

int js_dom_dispatch(JsPage *page, uint32_t target, const char *type, int bubbles, int cancelable)
{
    JSContext *context = page->context;
    if (!context)
        return 0;  // no JavaScript on this page (#86): nobody listens, nothing is prevented
    JSAtom atom = JS_NewAtom(context, type);
    EventState *state = NULL;
    JSValue event = event_new(page, atom, bubbles, cancelable, 1, &state);
    JS_FreeAtom(context, atom);
    if (JS_IsException(event)) {
        JSValue discarded = JS_GetException(context);
        JS_FreeValue(context, discarded);
        return 0;
    }
    // Events the browser makes (taps, click(), focus, input) are UI events: composed.
    state->composed = 1;
    int prevented = dispatch_event(page, target, event, state);
    // The state belongs to the event object now; a listener that kept the event keeps it.
    JS_FreeValue(context, event);
    return prevented;
}

// A trusted KeyboardEvent the browser sends for a key the user pressed (#126: Enter in a field;
// Vue's keyup.enter reads event.key, older code keyCode/which). The object is a native Event
// re-parented onto the page's KeyboardEvent.prototype with the dictionary fields as own
// properties, the same shape `new KeyboardEvent(...)` builds in the prelude. Returns 1 when a
// listener prevented the default.
int js_dom_dispatch_key(JsPage *page, uint32_t target, const char *type, const char *key, int key_code, int char_code)
{
    JSContext *context = page->context;
    if (!context)
        return 0;
    JSAtom atom = JS_NewAtom(context, type);
    EventState *state = NULL;
    JSValue event = event_new(page, atom, 1, 1, 1, &state);
    JS_FreeAtom(context, atom);
    if (JS_IsException(event)) {
        JSValue discarded = JS_GetException(context);
        JS_FreeValue(context, discarded);
        return 0;
    }
    state->composed = 1;
    JSValue global = JS_GetGlobalObject(context);
    JSValue constructor = JS_GetPropertyStr(context, global, "KeyboardEvent");
    JSValue prototype = JS_IsObject(constructor) ? JS_GetPropertyStr(context, constructor, "prototype") : JS_UNDEFINED;
    if (JS_IsObject(prototype))
        JS_SetPrototype(context, event, prototype);
    else if (JS_IsException(prototype) || JS_IsException(constructor)) {
        JSValue discarded = JS_GetException(context);
        JS_FreeValue(context, discarded);
    }
    JS_FreeValue(context, prototype);
    JS_FreeValue(context, constructor);
    int flags = JS_PROP_C_W_E;
    JS_DefinePropertyValueStr(context, event, "view", JS_DupValue(context, global), flags);
    JS_FreeValue(context, global);
    JS_DefinePropertyValueStr(context, event, "detail", JS_NewInt32(context, 0), flags);
    JS_DefinePropertyValueStr(context, event, "key", JS_NewString(context, key), flags);
    JS_DefinePropertyValueStr(context, event, "code", JS_NewString(context, key), flags);
    JS_DefinePropertyValueStr(context, event, "location", JS_NewInt32(context, 0), flags);
    JS_DefinePropertyValueStr(context, event, "repeat", JS_FALSE, flags);
    JS_DefinePropertyValueStr(context, event, "isComposing", JS_FALSE, flags);
    JS_DefinePropertyValueStr(context, event, "keyCode", JS_NewInt32(context, key_code), flags);
    JS_DefinePropertyValueStr(context, event, "which", JS_NewInt32(context, key_code), flags);
    JS_DefinePropertyValueStr(context, event, "charCode", JS_NewInt32(context, char_code), flags);
    JS_DefinePropertyValueStr(context, event, "ctrlKey", JS_FALSE, flags);
    JS_DefinePropertyValueStr(context, event, "shiftKey", JS_FALSE, flags);
    JS_DefinePropertyValueStr(context, event, "altKey", JS_FALSE, flags);
    JS_DefinePropertyValueStr(context, event, "metaKey", JS_FALSE, flags);
    int prevented = dispatch_event(page, target, event, state);
    JS_FreeValue(context, event);
    return prevented;
}

// new Event(type, { bubbles, cancelable }): what script dispatches with dispatchEvent.
// CustomEvent (prelude) is one of these with a detail property.
static JSValue event_construct(JSContext *context, JSValueConst new_target, int argument_count, JSValueConst *arguments)
{
    (void)new_target;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page)
        return throw_page_gone(context);
    if (argument_count < 1)
        return JS_ThrowTypeError(context, "Event needs a type");
    JSAtom type = JS_ValueToAtom(context, arguments[0]);
    if (type == JS_ATOM_NULL)
        return JS_EXCEPTION;
    int bubbles = 0;
    int cancelable = 0;
    int composed = 0;
    if (argument_count > 1 && JS_IsObject(arguments[1])) {
        JSValue value = JS_GetPropertyStr(context, arguments[1], "bubbles");
        bubbles = JS_ToBool(context, value);
        JS_FreeValue(context, value);
        value = JS_GetPropertyStr(context, arguments[1], "cancelable");
        cancelable = JS_ToBool(context, value);
        JS_FreeValue(context, value);
        value = JS_GetPropertyStr(context, arguments[1], "composed");
        composed = JS_ToBool(context, value);
        JS_FreeValue(context, value);
    }
    EventState *state = NULL;
    JSValue event = event_new(page, type, bubbles, cancelable, 0, &state);
    JS_FreeAtom(context, type);
    if (state)
        state->composed = (uint8_t)composed;
    return event;
}

// event.initEvent(type, bubbles, cancelable): the old way (document.createEvent('Event')).
static JSValue event_init(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    EventState *state = JS_GetOpaque(this_value, event_class_id);
    if (!state)
        return JS_ThrowTypeError(context, "not an Event");
    if (state->dispatching || argument_count < 1)
        return JS_UNDEFINED;
    JSAtom type = JS_ValueToAtom(context, arguments[0]);
    if (type == JS_ATOM_NULL)
        return JS_EXCEPTION;
    JS_FreeAtom(context, state->type);
    state->type = type;
    state->bubbles = (uint8_t)(argument_count > 1 && JS_ToBool(context, arguments[1]));
    state->cancelable = (uint8_t)(argument_count > 2 && JS_ToBool(context, arguments[2]));
    state->default_prevented = 0;
    return JS_UNDEFINED;
}

// target.dispatchEvent(event) on nodes and the window: returns false when a listener
// prevented a cancelable event's default.
static JSValue dispatch_event_method(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    JsPage *page;
    uint32_t target;
    if (listener_target(context, this_value, &page, &target) != 0)
        return JS_EXCEPTION;
    EventState *state = argument_count > 0 ? JS_GetOpaque(arguments[0], event_class_id) : NULL;
    if (!state)
        return JS_ThrowTypeError(context, "dispatchEvent needs an Event");
    if (state->dispatching)
        return throw_dom_error(context, "InvalidStateError", "the event is already being dispatched");
    int prevented = dispatch_event(page, target, arguments[0], state);
    return JS_NewBool(context, !prevented);
}

// ---- timers -------------------------------------------------------------------------

static void timer_free_values(JsPage *page, Timer *timer)
{
    JSContext *context = page->context;
    JS_FreeValue(context, timer->callback);
    for (int index = 0; index < timer->argument_count; index++)
        JS_FreeValue(context, timer->arguments[index]);
    arena_release(page->document->arena, timer->arguments);
    timer->arguments = NULL;
    timer->argument_count = 0;
    timer->callback = JS_UNDEFINED;
}

static int find_timer(const JsPage *page, int32_t id)
{
    for (uint32_t index = 0; index < page->timer_count; index++) {
        if (page->timers[index].id == id)
            return (int)index;
    }
    return -1;
}

// Swap-remove: timer order does not matter, run_timers picks by due time and id.
static void remove_timer_at(JsPage *page, uint32_t index)
{
    page->timers[index] = page->timers[page->timer_count - 1];
    page->timer_count--;
}

// magic 0: setTimeout, 1: setInterval.
static JSValue window_set_timer(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page)
        return throw_page_gone(context);
    if (argument_count < 1 || !JS_IsFunction(context, arguments[0]))
        return JS_ThrowTypeError(context, "%s needs a function (string callbacks are not supported)", magic ? "setInterval" : "setTimeout");
    double delay = 0;
    if (argument_count > 1 && JS_ToFloat64(context, &delay, arguments[1]) != 0)
        return JS_EXCEPTION;
    if (!(delay >= 0))
        delay = 0;  // NaN and negatives
    if (delay > 2147483647.0)
        delay = 2147483647.0;
    if (magic && delay < INTERVAL_MINIMUM_MS)
        delay = INTERVAL_MINIMUM_MS;
    if (page->timer_count >= TIMER_MAXIMUM_COUNT)
        return JS_ThrowRangeError(context, "too many pending timers (%d)", TIMER_MAXIMUM_COUNT);
    if (page->timer_count == page->timer_capacity) {
        uint32_t capacity = page->timer_capacity ? page->timer_capacity * 2 : 16;
        Timer *grown = arena_resize(page->document->arena, page->timers, (size_t)capacity * sizeof *grown);
        if (!grown)
            return JS_ThrowOutOfMemory(context);
        page->timers = grown;
        page->timer_capacity = capacity;
    }
    int extra = argument_count > 2 ? argument_count - 2 : 0;
    JSValue *extra_arguments = NULL;
    if (extra > 0) {
        extra_arguments = arena_alloc(page->document->arena, (size_t)extra * sizeof *extra_arguments);
        if (!extra_arguments)
            return JS_ThrowOutOfMemory(context);
        for (int index = 0; index < extra; index++)
            extra_arguments[index] = JS_DupValue(context, arguments[index + 2]);
    }
    Timer *timer = &page->timers[page->timer_count];
    page->timer_count++;
    timer->id = page->next_timer_id;
    page->next_timer_id = page->next_timer_id == INT32_MAX ? 1 : page->next_timer_id + 1;
    timer->due_ms = js_process_now(page->tab->process) + (int64_t)delay;
    timer->interval_ms = magic ? (int64_t)delay : -1;
    timer->callback = JS_DupValue(context, arguments[0]);
    timer->arguments = extra_arguments;
    timer->argument_count = extra;
    return JS_NewInt32(context, timer->id);
}

static JSValue window_clear_timer(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page || argument_count < 1)
        return JS_UNDEFINED;
    int32_t id;
    if (JS_ToInt32(context, &id, arguments[0]) != 0)
        return JS_EXCEPTION;
    int index = find_timer(page, id);
    if (index >= 0) {
        timer_free_values(page, &page->timers[index]);
        remove_timer_at(page, (uint32_t)index);
    }
    return JS_UNDEFINED;
}

static void report_timer_overrun(JsPage *page, int32_t id, int interval, int stopped, int64_t elapsed)
{
    char line[200];
    int written;
    if (stopped)
        written = snprintf(line, sizeof line, "[%s %d ran past the %lld ms timer budget and was stopped%s]\n",
                           interval ? "setInterval" : "setTimeout", (int)id, (long long)page->tab->process->timer_budget_ms,
                           interval ? "; interval cleared" : "");
    else
        written = snprintf(line, sizeof line, "[%s %d took %lld ms, over the %lld ms timer budget]\n", interval ? "setInterval" : "setTimeout",
                           (int)id, (long long)elapsed, (long long)page->tab->process->timer_budget_ms);
    if (written > 0)
        js_console_append(page->tab, line, (size_t)written < sizeof line ? (size_t)written : sizeof line - 1);
}

int64_t js_dom_run_timers(JsPage *page)
{
    JSContext *context = page->context;
    JsProcess *process = page->tab->process;
    int64_t now = js_process_now(process);
    // Only timers that exist now may run in this call: a callback that schedules
    // setTimeout(f, 0) gets f on the next call, not an endless loop inside this one.
    uint32_t runnable = page->timer_count;
    int32_t *ids = runnable ? arena_alloc(page->document->arena, (size_t)runnable * sizeof *ids) : NULL;
    if (runnable && !ids)
        return 0;
    for (uint32_t index = 0; index < runnable; index++)
        ids[index] = page->timers[index].id;
    for (;;) {
        int best = -1;
        for (uint32_t index = 0; index < page->timer_count; index++) {
            const Timer *timer = &page->timers[index];
            if (timer->due_ms > now)
                continue;
            int eligible = 0;
            for (uint32_t at = 0; at < runnable && !eligible; at++)
                eligible = ids[at] == timer->id;
            if (!eligible)
                continue;
            if (best < 0 || timer->due_ms < page->timers[best].due_ms ||
                (timer->due_ms == page->timers[best].due_ms && timer->id < page->timers[best].id))
                best = (int)index;
        }
        if (best < 0)
            break;
        // Take what the call needs out of the timer first: the callback may clear it.
        Timer taken = page->timers[best];
        int interval = taken.interval_ms >= 0;
        for (uint32_t at = 0; at < runnable; at++) {
            if (ids[at] == taken.id)
                ids[at] = 0;  // ids start at 1, so 0 never matches
        }
        if (interval) {
            page->timers[best].due_ms = now + taken.interval_ms;
            taken.callback = JS_DupValue(context, taken.callback);
            JSValue *copies = taken.argument_count ? arena_alloc(page->document->arena, (size_t)taken.argument_count * sizeof *copies) : NULL;
            if (taken.argument_count && !copies) {
                JS_FreeValue(context, taken.callback);
                continue;
            }
            for (int index = 0; index < taken.argument_count; index++)
                copies[index] = JS_DupValue(context, taken.arguments[index]);
            taken.arguments = copies;
        } else {
            remove_timer_at(page, (uint32_t)best);
        }
        JSValue global = JS_GetGlobalObject(context);
        int64_t started = js_monotonic_ms();
        js_budget_begin(page, process->timer_budget_ms);
        JSValue result = JS_Call(context, taken.callback, global, taken.argument_count, taken.arguments);
        int stopped = 0;
        if (JS_IsException(result)) {
            if (process->interrupted) {
                JSValue discarded = JS_GetException(context);
                JS_FreeValue(context, discarded);
                stopped = 1;
            } else {
                js_report_exception(page, "Uncaught ");
            }
        }
        if (!stopped)
            js_run_pending_jobs(page);
        js_budget_end(page);
        int64_t elapsed = js_monotonic_ms() - started;
        JS_FreeValue(context, result);
        JS_FreeValue(context, global);
        timer_free_values(page, &taken);
        if (stopped || elapsed > process->timer_budget_ms)
            report_timer_overrun(page, taken.id, interval, stopped, elapsed);
        if (stopped && interval) {
            // An interval that cannot finish inside its budget would stall the JS
            // thread every period from now on.
            int index = find_timer(page, taken.id);
            if (index >= 0) {
                timer_free_values(page, &page->timers[index]);
                remove_timer_at(page, (uint32_t)index);
            }
        }
    }
    arena_release(page->document->arena, ids);
    if (page->timer_count == 0)
        return -1;
    int64_t next = page->timers[0].due_ms;
    for (uint32_t index = 1; index < page->timer_count; index++) {
        if (page->timers[index].due_ms < next)
            next = page->timers[index].due_ms;
    }
    int64_t delay = next - js_process_now(process);
    return delay > 0 ? delay : 0;
}

// ---- window -------------------------------------------------------------------------

static JSValue window_get_self(JSContext *context, JSValueConst this_value)
{
    (void)this_value;
    // A getter rather than a data property: global.window = global would be a cycle the
    // page's teardown leaves to the garbage collector.
    return JS_GetGlobalObject(context);
}

// ---- installation -------------------------------------------------------------------

// ---- forms --------------------------------------------------------------------------
//
// The properties sit on every element (one prototype for all of them, as with id and
// className) and read undefined on elements they do not apply to.

enum {
    FORM_PROPERTY_VALUE,
    FORM_PROPERTY_DEFAULT_VALUE,
    FORM_PROPERTY_CHECKED,
    FORM_PROPERTY_DEFAULT_CHECKED,
    FORM_PROPERTY_TYPE,
    FORM_PROPERTY_NAME,
    FORM_PROPERTY_DISABLED,
    FORM_PROPERTY_FORM,
    FORM_PROPERTY_SELECTED_INDEX,
    FORM_PROPERTY_OPTIONS,
    FORM_PROPERTY_SELECTED,
    FORM_PROPERTY_ELEMENTS,
    FORM_PROPERTY_LENGTH,
    FORM_PROPERTY_PLACEHOLDER,
};

void js_dom_focus(JsPage *page, uint32_t node)
{
    Document *document = page->document;
    if (document->focused == node)
        return;
    uint32_t previous = document->focused;
    int changed = 0;
    if (previous != NODE_NONE && previous < document->node_count && form_kind(document, previous) != FORM_KIND_NONE) {
        FormControl *control = form_control(document, previous);
        changed = control && control->changed_since_focus;
        if (control)
            control->changed_since_focus = 0;
    }
    form_focus(document, node);
    page->focus_generation++;
    page->dirty = 1;
    if (previous != NODE_NONE && previous < document->node_count) {
        if (changed)
            js_dom_dispatch(page, previous, "change", 1, 0);
        js_dom_dispatch(page, previous, "blur", 0, 0);
    }
    // A blur listener may have moved focus again; only announce what still holds.
    if (node != NODE_NONE && document->focused == node)
        js_dom_dispatch(page, node, "focus", 0, 0);
}

int js_dom_submit(JsPage *page, uint32_t form, uint32_t submitter, int fire_event)
{
    Document *document = page->document;
    if (form == NODE_NONE || form >= document->node_count)
        return 0;
    if (fire_event) {
        if (page->firing_submit)
            return 0;
        page->firing_submit = 1;
        int prevented = js_dom_dispatch(page, form, "submit", 1, 1);
        page->firing_submit = 0;
        if (prevented)
            return 0;
    }
    // A listener may have taken the form out of the document; a detached form does not
    // submit (the spec says the same).
    if (!document_is_inclusive_ancestor(document, DOCUMENT_NODE_INDEX, form))
        return 0;
    // A form aimed at a named frame (target="ifr") would load its answer there. This browser
    // has no frames, and loading it into the tab instead replaced DuckDuckGo's results with
    // its bot check's anomaly.js. So it is not submitted, and the console says why.
    size_t target_length = 0;
    const char *target = submitter != NODE_NONE ? document_attribute(document, submitter, "formtarget", &target_length) : NULL;
    if (!target)
        target = document_attribute(document, form, "target", &target_length);
    if (target && target_length > 0 && !(target_length == 5 && memcmp(target, "_self", 5) == 0) &&
        !(target_length == 4 && memcmp(target, "_top", 4) == 0) && !(target_length == 7 && memcmp(target, "_parent", 7) == 0) &&
        !(target_length == 6 && memcmp(target, "_blank", 6) == 0)) {
        char line[160];
        int written = snprintf(line, sizeof line, "[form not submitted: it targets frame '%.*s', and this browser has no frames]\n",
                               (int)(target_length > 64 ? 64 : target_length), target);
        if (written > 0)
            js_console_append(page->tab, line, (size_t)written < sizeof line ? (size_t)written : sizeof line - 1);
        return 0;
    }
    FormSubmission submission;
    if (form_build_submission(document, form, submitter, &submission) != 0)
        return 0;
    if (page->has_submission) {
        document_release(document, page->submission.action);
        document_release(document, page->submission.encoded);
    }
    page->submission = submission;
    page->has_submission = 1;
    return 1;
}

void js_dom_reset(JsPage *page, uint32_t form)
{
    if (js_dom_dispatch(page, form, "reset", 1, 1))
        return;
    form_reset(page->document, form);
    page->focus_generation++;
    page->dirty = 1;
}

// The JS type string: lower case, "text" for unknown input types, select-one/-multiple.
static JSValue control_type(JsPage *page, uint32_t node, FormKind kind)
{
    JSContext *context = page->context;
    const Document *document = page->document;
    switch (kind) {
    case FORM_KIND_TEXTAREA:
        return JS_NewString(context, "textarea");
    case FORM_KIND_SELECT:
        return JS_NewString(context, document_has_attribute(document, node, "multiple") ? "select-multiple" : "select-one");
    case FORM_KIND_PASSWORD:
        return JS_NewString(context, "password");
    case FORM_KIND_HIDDEN:
        return JS_NewString(context, "hidden");
    case FORM_KIND_CHECKBOX:
        return JS_NewString(context, "checkbox");
    case FORM_KIND_RADIO:
        return JS_NewString(context, "radio");
    case FORM_KIND_SUBMIT:
        return JS_NewString(context, "submit");
    case FORM_KIND_RESET:
        return JS_NewString(context, "reset");
    case FORM_KIND_BUTTON:
        return JS_NewString(context, "button");
    default:
        break;
    }
    static const char *const text_types[] = {"text", "search", "email", "url", "tel", "number", "file", "image", "color",
                                             "date", "datetime-local", "month", "week", "time", "range"};
    size_t length;
    const char *type = document_attribute(document, node, "type", &length);
    for (size_t index = 0; type && index < sizeof text_types / sizeof text_types[0]; index++) {
        size_t known_length = strlen(text_types[index]);
        if (length != known_length)
            continue;
        size_t position = 0;
        while (position < length && ascii_lower(type[position]) == text_types[index][position])
            position++;
        if (position == length)
            return JS_NewString(context, text_types[index]);
    }
    return JS_NewString(context, "text");
}

// form.elements: a snapshot array in tree order with each control also reachable by its
// name or id (the first one wins), which is how pages read `form.elements.q`.
static JSValue form_elements_array(JsPage *page, uint32_t form)
{
    JSContext *context = page->context;
    Document *document = page->document;
    uint32_t count = form_elements(document, form, NULL, 0);
    uint32_t *nodes = arena_alloc(document->arena, (size_t)(count ? count : 1) * sizeof *nodes);
    if (!nodes)
        return JS_ThrowOutOfMemory(context);
    form_elements(document, form, nodes, count);
    JSValue array = node_list_new(page);
    if (JS_IsException(array)) {
        arena_release(document->arena, nodes);
        return array;
    }
    for (uint32_t index = 0; index < count; index++) {
        if (JS_SetPropertyUint32(context, array, index, js_dom_wrap(page, nodes[index])) < 0)
            break;
    }
    // Backwards, so the first control with a name ends up owning it.
    for (uint32_t index = count; index-- > 0;) {
        static const char *const keys[] = {"id", "name"};
        for (size_t key = 0; key < sizeof keys / sizeof keys[0]; key++) {
            size_t length;
            const char *name = document_attribute(document, nodes[index], keys[key], &length);
            if (!name || length == 0 || (name[0] >= '0' && name[0] <= '9') || (length == 6 && memcmp(name, "length", 6) == 0))
                continue;
            JSAtom atom = JS_NewAtomLen(context, name, length);
            if (atom == JS_ATOM_NULL)
                continue;
            JS_DefinePropertyValue(context, array, atom, js_dom_wrap(page, nodes[index]), JS_PROP_C_W_E);
            JS_FreeAtom(context, atom);
        }
    }
    arena_release(document->arena, nodes);
    return array;
}

static JSValue form_get(JSContext *context, JSValueConst this_value, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    Document *document = page->document;
    FormKind kind = form_kind(document, node);
    int is_form = document->nodes[node].tag == TAG_FORM;
    if (kind == FORM_KIND_NONE && !is_form)
        return JS_UNDEFINED;
    switch (magic) {
    case FORM_PROPERTY_VALUE: {
        if (kind == FORM_KIND_NONE)
            return JS_UNDEFINED;
        size_t length;
        const char *value = form_value(document, node, &length);
        return JS_NewStringLen(context, value, length);
    }
    case FORM_PROPERTY_DEFAULT_VALUE: {
        if (kind == FORM_KIND_NONE)
            return JS_UNDEFINED;
        size_t length;
        const char *value = form_default_value(document, node, &length);
        return JS_NewStringLen(context, value, length);
    }
    case FORM_PROPERTY_CHECKED:
        return kind == FORM_KIND_NONE ? JS_UNDEFINED : JS_NewBool(context, form_checked(document, node));
    case FORM_PROPERTY_DEFAULT_CHECKED:
        return kind == FORM_KIND_NONE ? JS_UNDEFINED : JS_NewBool(context, document_has_attribute(document, node, "checked"));
    case FORM_PROPERTY_TYPE:
        return kind == FORM_KIND_NONE ? JS_UNDEFINED : control_type(page, node, kind);
    case FORM_PROPERTY_NAME:
        return attribute_string(page, node, "name");
    case FORM_PROPERTY_DISABLED:
        return kind == FORM_KIND_NONE ? JS_UNDEFINED : JS_NewBool(context, document_has_attribute(document, node, "disabled"));
    case FORM_PROPERTY_FORM:
        return kind == FORM_KIND_NONE ? JS_UNDEFINED : js_dom_wrap(page, form_owner(document, node));
    case FORM_PROPERTY_SELECTED_INDEX:
        return kind == FORM_KIND_SELECT ? JS_NewInt32(context, form_select_index(document, node)) : JS_UNDEFINED;
    case FORM_PROPERTY_OPTIONS: {
        if (kind != FORM_KIND_SELECT)
            return JS_UNDEFINED;
        JSValue array = node_list_new(page);
        uint32_t count = form_select_option_count(document, node);
        for (uint32_t index = 0; index < count && !JS_IsException(array); index++)
            JS_SetPropertyUint32(context, array, index, js_dom_wrap(page, form_select_option(document, node, (int32_t)index)));
        return array;
    }
    case FORM_PROPERTY_SELECTED:
        return kind == FORM_KIND_OPTION ? JS_NewBool(context, form_option_selected(document, node)) : JS_UNDEFINED;
    case FORM_PROPERTY_ELEMENTS:
        return is_form ? form_elements_array(page, node) : JS_UNDEFINED;
    case FORM_PROPERTY_LENGTH:
        if (is_form)
            return JS_NewUint32(context, form_elements(document, node, NULL, 0));
        return kind == FORM_KIND_SELECT ? JS_NewUint32(context, form_select_option_count(document, node)) : JS_UNDEFINED;
    case FORM_PROPERTY_PLACEHOLDER:
        return attribute_string(page, node, "placeholder");
    default:
        return JS_UNDEFINED;
    }
}

static JSValue form_set(JSContext *context, JSValueConst this_value, JSValueConst value, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    Document *document = page->document;
    FormKind kind = form_kind(document, node);
    if (kind == FORM_KIND_NONE && magic != FORM_PROPERTY_NAME)
        return JS_UNDEFINED;
    int status = DOM_OK;
    if (magic == FORM_PROPERTY_CHECKED || magic == FORM_PROPERTY_DEFAULT_CHECKED || magic == FORM_PROPERTY_DISABLED ||
        magic == FORM_PROPERTY_SELECTED) {
        int flag = JS_ToBool(context, value);
        if (flag < 0)
            return JS_EXCEPTION;
        if (magic == FORM_PROPERTY_CHECKED) {
            form_set_checked(document, node, flag);
        } else if (magic == FORM_PROPERTY_SELECTED) {
            if (kind != FORM_KIND_OPTION)
                return JS_UNDEFINED;
            uint32_t select = NODE_NONE;
            for (uint32_t ancestor = document->nodes[node].parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
                if (document->nodes[ancestor].kind == NODE_ELEMENT && document->nodes[ancestor].tag == TAG_SELECT) {
                    select = ancestor;
                    break;
                }
            }
            if (flag && select != NODE_NONE && !document_has_attribute(document, select, "multiple")) {
                uint32_t count = form_select_option_count(document, select);
                for (uint32_t index = 0; index < count; index++) {
                    if (form_select_option(document, select, (int32_t)index) == node)
                        form_set_select_index(document, select, (int32_t)index);
                }
            } else {
                FormControl *control = form_control(document, node);
                if (control) {
                    control->selected = (uint8_t)flag;
                    control->selected_dirty = 1;
                }
            }
        } else {
            const char *name = magic == FORM_PROPERTY_DISABLED ? "disabled" : "checked";
            if (flag)
                status = document_set_attribute(document, node, name, strlen(name), "", 0);
            else
                document_remove_attribute(document, node, name, strlen(name));
        }
    } else if (magic == FORM_PROPERTY_SELECTED_INDEX) {
        int32_t index;
        if (JS_ToInt32(context, &index, value) != 0)
            return JS_EXCEPTION;
        if (kind == FORM_KIND_SELECT)
            form_set_select_index(document, node, index);
    } else {
        // null becomes "" here too, as for the other string properties.
        size_t length = 0;
        const char *text = JS_IsNull(value) ? NULL : JS_ToCStringLen(context, &length, value);
        if (!JS_IsNull(value) && !text)
            return JS_EXCEPTION;
        const char *bytes = text ? text : "";
        switch (magic) {
        case FORM_PROPERTY_VALUE:
            if (form_set_value(document, node, bytes, length) != 0)
                status = DOM_OUT_OF_MEMORY;
            if (document->focused == node)
                page->focus_generation++;
            break;
        case FORM_PROPERTY_DEFAULT_VALUE:
            if (kind == FORM_KIND_TEXTAREA)
                status = document_set_text_content(document, node, bytes, length);
            else
                status = document_set_attribute(document, node, "value", 5, bytes, length);
            break;
        case FORM_PROPERTY_NAME:
            status = document_set_attribute(document, node, "name", 4, bytes, length);
            break;
        case FORM_PROPERTY_PLACEHOLDER:
            status = document_set_attribute(document, node, "placeholder", 11, bytes, length);
            break;
        default:
            break;
        }
        if (text)
            JS_FreeCString(context, text);
    }
    if (status != DOM_OK)
        return throw_status(context, status);
    page->dirty = 1;
    return JS_UNDEFINED;
}

enum {
    FORM_METHOD_FOCUS,
    FORM_METHOD_BLUR,
    FORM_METHOD_CLICK,
    FORM_METHOD_SUBMIT,
    FORM_METHOD_REQUEST_SUBMIT,
    FORM_METHOD_RESET,
};

static JSValue form_method(JSContext *context, JSValueConst this_value, int argument_count, JSValueConst *arguments, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    Document *document = page->document;
    int is_form = document->nodes[node].tag == TAG_FORM;
    switch (magic) {
    case FORM_METHOD_FOCUS: {
        FormKind kind = form_kind(document, node);
        // Focusable: controls (not hidden, not disabled), links, anything with tabindex.
        int focusable = (kind != FORM_KIND_NONE && kind != FORM_KIND_HIDDEN && kind != FORM_KIND_OPTION && !form_disabled(document, node)) ||
                        (document->nodes[node].tag == TAG_A && document_has_attribute(document, node, "href")) ||
                        document_has_attribute(document, node, "tabindex");
        if (focusable && document_is_inclusive_ancestor(document, DOCUMENT_NODE_INDEX, node))
            js_dom_focus(page, node);
        return JS_UNDEFINED;
    }
    case FORM_METHOD_CLICK:
        js_dom_element_click(page, node);
        return JS_UNDEFINED;
    case FORM_METHOD_BLUR:
        if (document->focused == node)
            js_dom_focus(page, NODE_NONE);
        return JS_UNDEFINED;
    case FORM_METHOD_SUBMIT:
        if (is_form)
            js_dom_submit(page, node, NODE_NONE, 0);
        return JS_UNDEFINED;
    case FORM_METHOD_REQUEST_SUBMIT: {
        if (!is_form)
            return JS_UNDEFINED;
        uint32_t submitter = NODE_NONE;
        if (argument_count > 0 && !JS_IsUndefined(arguments[0]) && !JS_IsNull(arguments[0])) {
            JsPage *submitter_page;
            if (unwrap_element(context, arguments[0], &submitter_page, &submitter) != 0)
                return JS_EXCEPTION;
            if (form_kind(document, submitter) != FORM_KIND_SUBMIT || form_owner(document, submitter) != node)
                return throw_dom_error(context, "NotFoundError", "the submitter is not a submit button of this form");
        }
        js_dom_submit(page, node, submitter, 1);
        return JS_UNDEFINED;
    }
    case FORM_METHOD_RESET:
        if (is_form)
            js_dom_reset(page, node);
        return JS_UNDEFINED;
    default:
        return JS_UNDEFINED;
    }
}

static JSValue document_get_active_element(JSContext *context, JSValueConst this_value)
{
    (void)this_value;
    JsPage *page = JS_GetContextOpaque(context);
    if (!page)
        return throw_page_gone(context);
    uint32_t focused = page->document->focused;
    return js_dom_wrap(page, focused != NODE_NONE ? focused : document_body_element(page->document));
}

static const JSCFunctionListEntry node_functions[] = {
    JS_CGETSET_MAGIC_DEF("nodeType", node_get, NULL, PROPERTY_NODE_TYPE),
    JS_CGETSET_MAGIC_DEF("nodeName", node_get, NULL, PROPERTY_NODE_NAME),
    JS_CFUNC_DEF("getRootNode", 0, node_get_root_node),
    JS_CGETSET_MAGIC_DEF("localName", node_get, NULL, PROPERTY_LOCAL_NAME),
    JS_CGETSET_MAGIC_DEF("namespaceURI", node_get, NULL, PROPERTY_NAMESPACE_URI),
    JS_CGETSET_MAGIC_DEF("parentNode", node_get, NULL, PROPERTY_PARENT_NODE),
    JS_CGETSET_MAGIC_DEF("parentElement", node_get, NULL, PROPERTY_PARENT_ELEMENT),
    JS_CGETSET_MAGIC_DEF("firstChild", node_get, NULL, PROPERTY_FIRST_CHILD),
    JS_CGETSET_MAGIC_DEF("lastChild", node_get, NULL, PROPERTY_LAST_CHILD),
    JS_CGETSET_MAGIC_DEF("nextSibling", node_get, NULL, PROPERTY_NEXT_SIBLING),
    JS_CGETSET_MAGIC_DEF("previousSibling", node_get, NULL, PROPERTY_PREVIOUS_SIBLING),
    JS_CGETSET_MAGIC_DEF("childNodes", node_get, NULL, PROPERTY_CHILD_NODES),
    JS_CGETSET_MAGIC_DEF("ownerDocument", node_get, NULL, PROPERTY_OWNER_DOCUMENT),
    JS_CGETSET_MAGIC_DEF("isConnected", node_get, NULL, PROPERTY_IS_CONNECTED),
    JS_CGETSET_MAGIC_DEF("textContent", node_get, node_set, PROPERTY_TEXT_CONTENT),
    JS_CFUNC_DEF("appendChild", 1, node_append_child),
    JS_CFUNC_DEF("insertBefore", 2, node_insert_before),
    JS_CFUNC_DEF("removeChild", 1, node_remove_child),
    JS_CFUNC_DEF("remove", 0, node_remove),
    JS_CFUNC_DEF("contains", 1, node_contains),
    JS_CFUNC_DEF("hasChildNodes", 0, node_has_child_nodes),
    JS_CFUNC_DEF("cloneNode", 1, node_clone),
    JS_CFUNC_MAGIC_DEF("addEventListener", 2, event_listener_method, 0),
    JS_CFUNC_MAGIC_DEF("removeEventListener", 2, event_listener_method, 1),
    JS_CFUNC_DEF("dispatchEvent", 1, dispatch_event_method),
};

// iframe.contentDocument / contentWindow: the frame's document and global object (same
// origin assumed: every frame here is the parent's own load), null without a frame.
static JSValue frame_get(JSContext *context, JSValueConst this_value, int magic)
{
    JsPage *page;
    uint32_t node;
    if (unwrap_element(context, this_value, &page, &node) != 0)
        return JS_EXCEPTION;
    if (page->document->nodes[node].tag != TAG_IFRAME)
        return JS_UNDEFINED;
    JsPage *frame = js_dom_frame_of(page, node);
    if (!frame)
        return JS_NULL;
    return magic == 0 ? js_dom_wrap(frame, DOCUMENT_NODE_INDEX) : JS_GetGlobalObject(frame->context);
}

// ShadowRoot.adoptedStyleSheets lives in the prelude (hooks.adoptedStyleSheets), which
// keeps the sheet objects and hands their ids to the style set.
static JSValue shadow_root_adopted_get(JSContext *context, JSValueConst this_value)
{
    JsPage *page = JS_GetContextOpaque(context);
    if (!page || JS_IsUndefined(page->hooks))
        return JS_NewArray(context);
    JSValue hook = JS_GetPropertyStr(context, page->hooks, "adoptedStyleSheets");
    JSValue result = JS_IsFunction(context, hook) ? JS_Call(context, hook, JS_UNDEFINED, 1, &this_value) : JS_NewArray(context);
    JS_FreeValue(context, hook);
    return result;
}

static JSValue shadow_root_adopted_set(JSContext *context, JSValueConst this_value, JSValueConst value)
{
    JsPage *page = JS_GetContextOpaque(context);
    if (!page || JS_IsUndefined(page->hooks))
        return JS_UNDEFINED;
    JSValue hook = JS_GetPropertyStr(context, page->hooks, "adoptedStyleSheets");
    JSValueConst arguments[2] = {this_value, value};
    JSValue result = JS_IsFunction(context, hook) ? JS_Call(context, hook, JS_UNDEFINED, 2, arguments) : JS_UNDEFINED;
    JS_FreeValue(context, hook);
    if (JS_IsException(result))
        return result;
    JS_FreeValue(context, result);
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry shadow_root_functions[] = {
    JS_CGETSET_DEF("adoptedStyleSheets", shadow_root_adopted_get, shadow_root_adopted_set),
    JS_CGETSET_MAGIC_DEF("host", node_get, NULL, PROPERTY_HOST),
    JS_CGETSET_MAGIC_DEF("mode", node_get, NULL, PROPERTY_MODE),
    JS_CGETSET_MAGIC_DEF("innerHTML", node_get, node_set, PROPERTY_INNER_HTML),
};

static const JSCFunctionListEntry element_functions[] = {
    JS_CFUNC_DEF("attachShadow", 1, element_attach_shadow),
    JS_CGETSET_MAGIC_DEF("shadowRoot", node_get, NULL, PROPERTY_SHADOW_ROOT),
    JS_CGETSET_MAGIC_DEF("contentDocument", frame_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("contentWindow", frame_get, NULL, 1),
    JS_CGETSET_MAGIC_DEF("tagName", node_get, NULL, PROPERTY_TAG_NAME),
    JS_CGETSET_MAGIC_DEF("id", node_get, node_set, PROPERTY_ID),
    JS_CGETSET_MAGIC_DEF("className", node_get, node_set, PROPERTY_CLASS_NAME),
    JS_CGETSET_MAGIC_DEF("innerHTML", node_get, node_set, PROPERTY_INNER_HTML),
    JS_CGETSET_MAGIC_DEF("outerHTML", node_get, element_outer_html_set, PROPERTY_OUTER_HTML),
    JS_CGETSET_MAGIC_DEF("children", node_get, NULL, PROPERTY_CHILDREN),
    JS_CGETSET_MAGIC_DEF("firstElementChild", node_get, NULL, PROPERTY_FIRST_ELEMENT_CHILD),
    JS_CGETSET_MAGIC_DEF("lastElementChild", node_get, NULL, PROPERTY_LAST_ELEMENT_CHILD),
    JS_CGETSET_MAGIC_DEF("nextElementSibling", node_get, NULL, PROPERTY_NEXT_ELEMENT_SIBLING),
    JS_CGETSET_MAGIC_DEF("previousElementSibling", node_get, NULL, PROPERTY_PREVIOUS_ELEMENT_SIBLING),
    JS_CGETSET_MAGIC_DEF("classList", node_get, NULL, PROPERTY_CLASS_LIST),
    JS_CGETSET_MAGIC_DEF("style", node_get, element_style_set, PROPERTY_STYLE),
    JS_CFUNC_DEF("getAttribute", 1, element_get_attribute),
    JS_CFUNC_DEF("setAttribute", 2, element_set_attribute),
    JS_CFUNC_DEF("removeAttribute", 1, element_remove_attribute),
    JS_CFUNC_DEF("hasAttribute", 1, element_has_attribute),
    JS_CFUNC_DEF("getAttributeNames", 0, element_get_attribute_names),
    JS_CFUNC_DEF("hasAttributes", 0, element_has_attributes),
    JS_CFUNC_MAGIC_DEF("querySelector", 1, node_query_selector, 0),
    JS_CFUNC_MAGIC_DEF("querySelectorAll", 1, node_query_selector, 1),
    JS_CFUNC_MAGIC_DEF("matches", 1, element_matches, 0),
    JS_CFUNC_MAGIC_DEF("webkitMatchesSelector", 1, element_matches, 0),
    JS_CFUNC_MAGIC_DEF("msMatchesSelector", 1, element_matches, 0),
    JS_CFUNC_MAGIC_DEF("closest", 1, element_matches, 1),
    JS_CGETSET_MAGIC_DEF("value", form_get, form_set, FORM_PROPERTY_VALUE),
    JS_CGETSET_MAGIC_DEF("defaultValue", form_get, form_set, FORM_PROPERTY_DEFAULT_VALUE),
    JS_CGETSET_MAGIC_DEF("checked", form_get, form_set, FORM_PROPERTY_CHECKED),
    JS_CGETSET_MAGIC_DEF("defaultChecked", form_get, form_set, FORM_PROPERTY_DEFAULT_CHECKED),
    JS_CGETSET_MAGIC_DEF("type", form_get, NULL, FORM_PROPERTY_TYPE),
    JS_CGETSET_MAGIC_DEF("name", form_get, form_set, FORM_PROPERTY_NAME),
    JS_CGETSET_MAGIC_DEF("disabled", form_get, form_set, FORM_PROPERTY_DISABLED),
    JS_CGETSET_MAGIC_DEF("form", form_get, NULL, FORM_PROPERTY_FORM),
    JS_CGETSET_MAGIC_DEF("selectedIndex", form_get, form_set, FORM_PROPERTY_SELECTED_INDEX),
    JS_CGETSET_MAGIC_DEF("options", form_get, NULL, FORM_PROPERTY_OPTIONS),
    JS_CGETSET_MAGIC_DEF("selected", form_get, form_set, FORM_PROPERTY_SELECTED),
    JS_CGETSET_MAGIC_DEF("elements", form_get, NULL, FORM_PROPERTY_ELEMENTS),
    JS_CGETSET_MAGIC_DEF("length", form_get, NULL, FORM_PROPERTY_LENGTH),
    JS_CGETSET_MAGIC_DEF("placeholder", form_get, form_set, FORM_PROPERTY_PLACEHOLDER),
    JS_CFUNC_MAGIC_DEF("focus", 0, form_method, FORM_METHOD_FOCUS),
    JS_CFUNC_MAGIC_DEF("blur", 0, form_method, FORM_METHOD_BLUR),
    JS_CFUNC_MAGIC_DEF("click", 0, form_method, FORM_METHOD_CLICK),
    JS_CFUNC_MAGIC_DEF("submit", 0, form_method, FORM_METHOD_SUBMIT),
    JS_CFUNC_MAGIC_DEF("requestSubmit", 0, form_method, FORM_METHOD_REQUEST_SUBMIT),
    JS_CFUNC_MAGIC_DEF("reset", 0, form_method, FORM_METHOD_RESET),
};

static const JSCFunctionListEntry text_functions[] = {
    JS_CGETSET_MAGIC_DEF("data", node_get, node_set, PROPERTY_DATA),
    JS_CGETSET_MAGIC_DEF("nodeValue", node_get, node_set, PROPERTY_DATA),
};

static const JSCFunctionListEntry processing_instruction_functions[] = {
    JS_CGETSET_MAGIC_DEF("data", node_get, node_set, PROPERTY_DATA),
    JS_CGETSET_MAGIC_DEF("nodeValue", node_get, node_set, PROPERTY_DATA),
    JS_CGETSET_MAGIC_DEF("target", node_get, NULL, PROPERTY_NODE_NAME),
};

static const JSCFunctionListEntry document_functions[] = {
    JS_CGETSET_MAGIC_DEF("firstElementChild", node_get, NULL, PROPERTY_FIRST_ELEMENT_CHILD),
    JS_CGETSET_MAGIC_DEF("lastElementChild", node_get, NULL, PROPERTY_LAST_ELEMENT_CHILD),
    JS_CGETSET_MAGIC_DEF("documentElement", node_get, NULL, PROPERTY_DOCUMENT_ELEMENT),
    JS_CGETSET_MAGIC_DEF("body", node_get, NULL, PROPERTY_BODY),
    JS_CGETSET_MAGIC_DEF("head", node_get, NULL, PROPERTY_HEAD),
    JS_CGETSET_MAGIC_DEF("title", node_get, node_set, PROPERTY_TITLE),
    JS_CGETSET_DEF("activeElement", document_get_active_element, NULL),
    JS_CGETSET_MAGIC_DEF("children", node_get, NULL, PROPERTY_CHILDREN),
    JS_CFUNC_DEF("getElementById", 1, document_get_element_by_id),
    JS_CFUNC_MAGIC_DEF("querySelector", 1, node_query_selector, 0),
    JS_CFUNC_MAGIC_DEF("querySelectorAll", 1, node_query_selector, 1),
    JS_CFUNC_DEF("createElement", 1, document_create_element),
    JS_CFUNC_DEF("createTextNode", 1, document_create_text_node),
    JS_CFUNC_DEF("createComment", 1, document_create_comment),
    JS_CFUNC_DEF("createProcessingInstruction", 2, document_create_processing_instruction),
    JS_CFUNC_DEF("createCDATASection", 1, document_create_cdata_section),
    JS_CFUNC_DEF("createElementNS", 2, document_create_element_ns),
    JS_CFUNC_DEF("createDocumentFragment", 0, document_create_fragment),
};

static const JSCFunctionListEntry node_list_functions[] = {
    JS_CFUNC_DEF("item", 1, node_list_item),
};

// DocumentFragment: a parentless holder of nodes (jQuery's support checks, prism's
// createContextualFragment, template-style building).
static const JSCFunctionListEntry fragment_functions[] = {
    JS_CGETSET_MAGIC_DEF("children", node_get, NULL, PROPERTY_CHILDREN),
    JS_CGETSET_MAGIC_DEF("firstElementChild", node_get, NULL, PROPERTY_FIRST_ELEMENT_CHILD),
    JS_CGETSET_MAGIC_DEF("lastElementChild", node_get, NULL, PROPERTY_LAST_ELEMENT_CHILD),
    JS_CFUNC_MAGIC_DEF("querySelector", 1, node_query_selector, 0),
    JS_CFUNC_MAGIC_DEF("querySelectorAll", 1, node_query_selector, 1),
};

static const JSCFunctionListEntry token_list_functions[] = {
    JS_CFUNC_MAGIC_DEF("add", 1, class_list_method, CLASS_LIST_ADD),
    JS_CFUNC_MAGIC_DEF("remove", 1, class_list_method, CLASS_LIST_REMOVE),
    JS_CFUNC_MAGIC_DEF("toggle", 1, class_list_method, CLASS_LIST_TOGGLE),
    JS_CFUNC_MAGIC_DEF("contains", 1, class_list_method, CLASS_LIST_CONTAINS),
    JS_CGETSET_MAGIC_DEF("value", class_list_value, class_list_set_value, 0),
    JS_CGETSET_MAGIC_DEF("length", class_list_value, NULL, 1),
    JS_CFUNC_DEF("toString", 0, class_list_to_string),
};

static const JSCFunctionListEntry style_functions[] = {
    JS_CFUNC_MAGIC_DEF("setProperty", 3, style_method, 0),
    JS_CFUNC_MAGIC_DEF("getPropertyValue", 1, style_method, 1),
    JS_CFUNC_MAGIC_DEF("removeProperty", 1, style_method, 2),
};

static const JSCFunctionListEntry event_functions[] = {
    JS_CGETSET_MAGIC_DEF("type", event_get, NULL, EVENT_TYPE),
    JS_CGETSET_MAGIC_DEF("target", event_get, NULL, EVENT_TARGET),
    JS_CGETSET_MAGIC_DEF("currentTarget", event_get, NULL, EVENT_CURRENT_TARGET),
    JS_CGETSET_MAGIC_DEF("eventPhase", event_get, NULL, EVENT_PHASE),
    JS_CGETSET_MAGIC_DEF("bubbles", event_get, NULL, EVENT_BUBBLES),
    JS_CGETSET_MAGIC_DEF("cancelable", event_get, NULL, EVENT_CANCELABLE),
    JS_CGETSET_MAGIC_DEF("defaultPrevented", event_get, NULL, EVENT_DEFAULT_PREVENTED),
    JS_CGETSET_MAGIC_DEF("timeStamp", event_get, NULL, EVENT_TIME_STAMP),
    JS_CGETSET_MAGIC_DEF("isTrusted", event_get, NULL, EVENT_IS_TRUSTED),
    JS_CGETSET_MAGIC_DEF("composed", event_get, NULL, EVENT_COMPOSED),
    JS_CGETSET_MAGIC_DEF("srcElement", event_get, NULL, EVENT_TARGET),
    JS_CFUNC_DEF("initEvent", 3, event_init),
    JS_CFUNC_DEF("composedPath", 0, event_composed_path),
    JS_CGETSET_MAGIC_DEF("cancelBubble", event_legacy_get, event_legacy_set, 0),
    JS_CGETSET_MAGIC_DEF("returnValue", event_legacy_get, event_legacy_set, 1),
    JS_CFUNC_MAGIC_DEF("preventDefault", 0, event_method, EVENT_PREVENT_DEFAULT),
    JS_CFUNC_MAGIC_DEF("stopPropagation", 0, event_method, EVENT_STOP_PROPAGATION),
    JS_CFUNC_MAGIC_DEF("stopImmediatePropagation", 0, event_method, EVENT_STOP_IMMEDIATE_PROPAGATION),
};

static const JSCFunctionListEntry window_functions[] = {
    JS_CFUNC_MAGIC_DEF("setTimeout", 2, window_set_timer, 0),
    JS_CFUNC_MAGIC_DEF("setInterval", 2, window_set_timer, 1),
    JS_CFUNC_DEF("clearTimeout", 1, window_clear_timer),
    JS_CFUNC_DEF("clearInterval", 1, window_clear_timer),
    JS_CFUNC_MAGIC_DEF("addEventListener", 2, event_listener_method, 0),
    JS_CFUNC_MAGIC_DEF("removeEventListener", 2, event_listener_method, 1),
    JS_CFUNC_DEF("dispatchEvent", 1, dispatch_event_method),
    JS_CGETSET_DEF("window", window_get_self, NULL),
    JS_CGETSET_DEF("self", window_get_self, NULL),
};

#define COUNT_OF(array) ((int)(sizeof(array) / sizeof((array)[0])))

static JSValue new_prototype(JSContext *context, JSValueConst parent, const JSCFunctionListEntry *functions, int count)
{
    JSValue prototype = JS_IsUndefined(parent) ? JS_NewObject(context) : JS_NewObjectProto(context, parent);
    if (JS_IsException(prototype))
        return prototype;
    TIMING_REGISTER_LIST(functions, count);
    if (JS_SetPropertyFunctionList(context, prototype, functions, count) != 0) {
        JS_FreeValue(context, prototype);
        return JS_EXCEPTION;
    }
    return prototype;
}

int js_dom_install(JsPage *page)
{
    JSContext *context = page->context;
    page->node_prototype = new_prototype(context, JS_UNDEFINED, node_functions, COUNT_OF(node_functions));
    if (JS_IsException(page->node_prototype)) {
        page->node_prototype = JS_UNDEFINED;
        return -1;
    }
    page->element_prototype = new_prototype(context, page->node_prototype, element_functions, COUNT_OF(element_functions));
    page->text_prototype = new_prototype(context, page->node_prototype, text_functions, COUNT_OF(text_functions));
    page->comment_prototype = new_prototype(context, page->node_prototype, text_functions, COUNT_OF(text_functions));
    page->processing_instruction_prototype = new_prototype(context, page->node_prototype, processing_instruction_functions,
                                                           COUNT_OF(processing_instruction_functions));
    page->cdata_prototype = JS_IsException(page->text_prototype) ? JS_EXCEPTION : new_prototype(context, page->text_prototype, NULL, 0);
    page->document_prototype = new_prototype(context, page->node_prototype, document_functions, COUNT_OF(document_functions));
    page->fragment_prototype = new_prototype(context, page->node_prototype, fragment_functions, COUNT_OF(fragment_functions));
    page->shadow_root_prototype = JS_IsException(page->fragment_prototype) ? JS_EXCEPTION
                                  : new_prototype(context, page->fragment_prototype, shadow_root_functions, COUNT_OF(shadow_root_functions));
    if (!JS_IsException(page->element_prototype))
        js_dom_install_reflected(context, page->element_prototype, NULL, 0);
    JSValue sample = JS_NewArray(context);
    JSValue array_prototype = JS_IsException(sample) ? JS_EXCEPTION : JS_GetPrototype(context, sample);
    JS_FreeValue(context, sample);
    page->node_list_prototype = JS_IsException(array_prototype) ? JS_EXCEPTION : new_prototype(context, array_prototype, node_list_functions, COUNT_OF(node_list_functions));
    JS_FreeValue(context, array_prototype);
    page->token_list_prototype = new_prototype(context, JS_UNDEFINED, token_list_functions, COUNT_OF(token_list_functions));
    page->style_prototype = new_prototype(context, JS_UNDEFINED, style_functions, COUNT_OF(style_functions));
    page->event_prototype = new_prototype(context, JS_UNDEFINED, event_functions, COUNT_OF(event_functions));
    JSValue *prototypes[] = { &page->element_prototype, &page->text_prototype, &page->comment_prototype,
                              &page->processing_instruction_prototype, &page->cdata_prototype, &page->document_prototype,
                              &page->fragment_prototype, &page->shadow_root_prototype,
                              &page->node_list_prototype,
                              &page->token_list_prototype, &page->style_prototype, &page->event_prototype };
    int failed = 0;
    for (int index = 0; index < COUNT_OF(prototypes); index++) {
        if (JS_IsException(*prototypes[index])) {
            *prototypes[index] = JS_UNDEFINED;
            failed = 1;
        }
    }
    if (failed)
        return -1;
    JSValue global = JS_GetGlobalObject(context);
    TIMING_REGISTER_LIST(window_functions, (int)COUNT_OF(window_functions));
    int status = JS_SetPropertyFunctionList(context, global, window_functions, COUNT_OF(window_functions));
    install_handlers(context, page->element_prototype, page->document_prototype, global);
    TIMING_REGISTER_FUNCTION(event_construct);
    JSValue event_constructor = JS_NewCFunction2(context, event_construct, "Event", 1, JS_CFUNC_constructor, 0);
    if (JS_IsException(event_constructor) || JS_SetConstructor(context, event_constructor, page->event_prototype) < 0 ||
        JS_SetPropertyStr(context, global, "Event", event_constructor) < 0)
        status = -1;
    JSValue document = js_dom_wrap(page, DOCUMENT_NODE_INDEX);
    if (JS_IsException(document) || JS_SetPropertyStr(context, global, "document", document) < 0)
        status = -1;
    JS_FreeValue(context, global);
    return status == 0 ? 0 : -1;
}
