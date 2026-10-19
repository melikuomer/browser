// Form controls: state, ownership, submission, and the editing mirror. See form.h for the
// model (attributes are defaults, FormControl holds the dirty state).
#include "form.h"

#include "style.h"

#include <string.h>

// ---- small helpers ---------------------------------------------------------------------

static char ascii_lower(char character)
{
    return (character >= 'A' && character <= 'Z') ? (char)(character + 32) : character;
}

static int equals_ignoring_case(const char *bytes, size_t length, const char *literal)
{
    size_t literal_length = strlen(literal);
    if (length != literal_length)
        return 0;
    for (size_t index = 0; index < length; index++) {
        if (ascii_lower(bytes[index]) != literal[index])
            return 0;
    }
    return 1;
}

static int is_ascii_whitespace(char character)
{
    return character == ' ' || character == '\t' || character == '\n' || character == '\f' || character == '\r';
}

static int is_element(const Document *document, uint32_t node, TagId tag)
{
    return node < document->node_count && document->nodes[node].kind == NODE_ELEMENT && document->nodes[node].tag == tag;
}

// The attribute's value compared case-insensitively against literal (missing -> 0).
static int attribute_is(const Document *document, uint32_t node, const char *name, const char *literal)
{
    size_t length;
    const char *value = document_attribute(document, node, name, &length);
    return value && equals_ignoring_case(value, length, literal);
}

// Grows the per-document scratch and copies bytes into it. The pointer lives until the
// next form call that computes a value.
static const char *scratch_store(Document *document, const char *bytes, size_t length)
{
    if (length + 1 > document->form_scratch_capacity) {
        size_t capacity = document->form_scratch_capacity ? document->form_scratch_capacity : 256;
        while (capacity < length + 1)
            capacity *= 2;
        char *grown = arena_resize(document->arena, document->form_scratch, capacity);
        if (!grown)
            return "";
        document->form_scratch = grown;
        document->form_scratch_capacity = capacity;
    }
    if (length)
        memcpy(document->form_scratch, bytes, length);
    document->form_scratch[length] = 0;
    return document->form_scratch;
}

// First element in tree order whose id is exactly id.
static uint32_t element_by_id(const Document *document, const char *id, size_t id_length)
{
    if (id_length == 0)
        return NODE_NONE;
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT)
            continue;
        size_t length;
        const char *value = document_attribute(document, node, "id", &length);
        if (value && length == id_length && memcmp(value, id, length) == 0)
            return node;
    }
    return NODE_NONE;
}

// Growing byte buffer in an arena (the submission's encoded string).
static int buffer_reserve(char **buffer, size_t *length, size_t *capacity, Arena *arena, size_t extra)
{
    if (*buffer && *length + extra <= *capacity)
        return 1;
    size_t grown_capacity = *capacity ? *capacity : 128;
    while (grown_capacity < *length + extra)
        grown_capacity *= 2;
    char *grown = arena_resize(arena, *buffer, grown_capacity);
    if (!grown)
        return 0;
    *buffer = grown;
    *capacity = grown_capacity;
    return 1;
}

static void buffer_append(char **buffer, size_t *length, size_t *capacity, Arena *arena, const char *bytes, size_t byte_count)
{
    if (!buffer_reserve(buffer, length, capacity, arena, byte_count))
        return;
    memcpy(*buffer + *length, bytes, byte_count);
    *length += byte_count;
}

// ---- kinds -------------------------------------------------------------------------------

FormKind form_kind(const Document *document, uint32_t node)
{
    if (node >= document->node_count || document->nodes[node].kind != NODE_ELEMENT)
        return FORM_KIND_NONE;
    switch (document->nodes[node].tag) {
    case TAG_TEXTAREA:
        return FORM_KIND_TEXTAREA;
    case TAG_SELECT:
        return FORM_KIND_SELECT;
    case TAG_OPTION:
        return FORM_KIND_OPTION;
    case TAG_BUTTON:
        if (attribute_is(document, node, "type", "reset"))
            return FORM_KIND_RESET;
        if (attribute_is(document, node, "type", "button"))
            return FORM_KIND_BUTTON;
        return FORM_KIND_SUBMIT;
    case TAG_INPUT:
        break;
    default:
        return FORM_KIND_NONE;
    }
    size_t length;
    const char *type = document_attribute(document, node, "type", &length);
    if (!type)
        return FORM_KIND_TEXT;
    static const struct {
        const char *name;
        FormKind kind;
    } types[] = {
        {"password", FORM_KIND_PASSWORD}, {"hidden", FORM_KIND_HIDDEN}, {"checkbox", FORM_KIND_CHECKBOX},
        {"radio", FORM_KIND_RADIO},       {"submit", FORM_KIND_SUBMIT}, {"reset", FORM_KIND_RESET},
        {"button", FORM_KIND_BUTTON},     {"file", FORM_KIND_UNSUPPORTED}, {"image", FORM_KIND_UNSUPPORTED},
        {"color", FORM_KIND_UNSUPPORTED}, {"date", FORM_KIND_UNSUPPORTED}, {"datetime-local", FORM_KIND_UNSUPPORTED},
        {"month", FORM_KIND_UNSUPPORTED}, {"week", FORM_KIND_UNSUPPORTED}, {"time", FORM_KIND_UNSUPPORTED},
        {"range", FORM_KIND_UNSUPPORTED},
    };
    for (size_t index = 0; index < sizeof types / sizeof types[0]; index++) {
        if (equals_ignoring_case(type, length, types[index].name))
            return types[index].kind;
    }
    // text, search, email, url, tel, number, and every type nobody knows: a text field,
    // which is what the spec says an unknown type falls back to.
    return FORM_KIND_TEXT;
}

int form_kind_is_text(FormKind kind)
{
    return kind == FORM_KIND_TEXT || kind == FORM_KIND_PASSWORD || kind == FORM_KIND_TEXTAREA;
}

FormControl *form_control(Document *document, uint32_t node)
{
    if (form_kind(document, node) == FORM_KIND_NONE)
        return NULL;
    if (node >= document->node_controls_capacity) {
        uint32_t capacity = document->node_capacity > node ? document->node_capacity : node + 1;
        uint32_t *grown = arena_resize(document->arena, document->node_controls, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        memset(grown + document->node_controls_capacity, 0,
               (size_t)(capacity - document->node_controls_capacity) * sizeof *grown);
        document->node_controls = grown;
        document->node_controls_capacity = capacity;
    }
    uint32_t slot = document->node_controls[node];
    if (slot)
        return &document->controls[slot - 1];
    if (document->control_count == document->control_capacity) {
        uint32_t capacity = document->control_capacity ? document->control_capacity * 2 : 16;
        FormControl *grown = arena_resize(document->arena, document->controls, (size_t)capacity * sizeof *grown);
        if (!grown)
            return NULL;
        document->controls = grown;
        document->control_capacity = capacity;
    }
    FormControl *control = &document->controls[document->control_count];
    memset(control, 0, sizeof *control);
    control->node = node;
    document->control_count++;
    document->node_controls[node] = document->control_count;
    return control;
}

// The control if it exists already; never creates one (reads of untouched controls
// should not allocate).
static FormControl *existing_control(const Document *document, uint32_t node)
{
    if (node >= document->node_controls_capacity || !document->node_controls[node])
        return NULL;
    return &document->controls[document->node_controls[node] - 1];
}

// ---- options -----------------------------------------------------------------------------

uint32_t form_select_option(const Document *document, uint32_t select, int32_t index)
{
    if (index < 0)
        return NODE_NONE;
    int32_t seen = 0;
    for (uint32_t node = document_next_in_subtree(document, select, select); node != NODE_NONE;
         node = document_next_in_subtree(document, select, node)) {
        if (is_element(document, node, TAG_OPTION)) {
            if (seen == index)
                return node;
            seen++;
        }
    }
    return NODE_NONE;
}

uint32_t form_select_option_count(const Document *document, uint32_t select)
{
    uint32_t count = 0;
    for (uint32_t node = document_next_in_subtree(document, select, select); node != NODE_NONE;
         node = document_next_in_subtree(document, select, node)) {
        if (is_element(document, node, TAG_OPTION))
            count++;
    }
    return count;
}

char *form_option_label(const Document *document, uint32_t option, size_t *length)
{
    size_t raw_length;
    char *raw = document_text_content(document, option, &raw_length);
    *length = 0;
    if (!raw)
        return NULL;
    // Strip and collapse ASCII whitespace, in place.
    size_t written = 0;
    int pending_space = 0;
    for (size_t index = 0; index < raw_length; index++) {
        if (is_ascii_whitespace(raw[index])) {
            pending_space = written > 0;
            continue;
        }
        if (pending_space)
            raw[written++] = ' ';
        pending_space = 0;
        raw[written++] = raw[index];
    }
    *length = written;
    return raw;
}

int form_option_selected(Document *document, uint32_t option)
{
    const FormControl *control = existing_control(document, option);
    if (control && control->selected_dirty)
        return control->selected;
    return document_has_attribute(document, option, "selected");
}

int32_t form_select_index(Document *document, uint32_t select)
{
    int multiple = document_has_attribute(document, select, "multiple");
    int32_t selected = -1;
    int32_t first_enabled = -1;
    int32_t index = 0;
    for (uint32_t node = document_next_in_subtree(document, select, select); node != NODE_NONE;
         node = document_next_in_subtree(document, select, node)) {
        if (!is_element(document, node, TAG_OPTION))
            continue;
        if (form_option_selected(document, node)) {
            if (multiple)
                return index;
            // Several options marked selected in a single select: the last one wins, the
            // way inserting each one in turn would leave it.
            selected = index;
        }
        if (first_enabled < 0 && !form_disabled(document, node))
            first_enabled = index;
        index++;
    }
    if (selected >= 0 || multiple)
        return selected;
    // A drop-down always shows something: the first option that is not disabled.
    return first_enabled;
}

void form_set_select_index(Document *document, uint32_t select, int32_t index)
{
    style_invalidate_node(document, select);  // :checked on its options
    int32_t position = 0;
    for (uint32_t node = document_next_in_subtree(document, select, select); node != NODE_NONE;
         node = document_next_in_subtree(document, select, node)) {
        if (!is_element(document, node, TAG_OPTION))
            continue;
        FormControl *control = form_control(document, node);
        if (control) {
            control->selected = position == index;
            control->selected_dirty = 1;
        }
        position++;
    }
}

// ---- values ------------------------------------------------------------------------------

const char *form_default_value(Document *document, uint32_t node, size_t *length)
{
    FormKind kind = form_kind(document, node);
    if (kind == FORM_KIND_TEXTAREA) {
        size_t text_length;
        char *text = document_text_content(document, node, &text_length);
        if (!text) {
            *length = 0;
            return "";
        }
        const char *stored = scratch_store(document, text, text_length);
        document_release(document, text);
        *length = stored == document->form_scratch ? text_length : 0;
        return stored;
    }
    const char *value = document_attribute(document, node, "value", length);
    if (value)
        return value;
    *length = 0;
    return "";
}

const char *form_value(Document *document, uint32_t node, size_t *length)
{
    FormKind kind = form_kind(document, node);
    *length = 0;
    switch (kind) {
    case FORM_KIND_NONE:
        return "";
    case FORM_KIND_TEXT:
    case FORM_KIND_PASSWORD:
    case FORM_KIND_TEXTAREA:
    case FORM_KIND_UNSUPPORTED: {
        const FormControl *control = existing_control(document, node);
        if (control && control->value_dirty) {
            *length = control->value_length;
            return control->value ? control->value : "";
        }
        return form_default_value(document, node, length);
    }
    case FORM_KIND_CHECKBOX:
    case FORM_KIND_RADIO: {
        const char *value = document_attribute(document, node, "value", length);
        if (value)
            return value;
        *length = 2;
        return "on";
    }
    case FORM_KIND_SELECT: {
        uint32_t option = form_select_option(document, node, form_select_index(document, node));
        if (option == NODE_NONE)
            return "";
        return form_value(document, option, length);
    }
    case FORM_KIND_OPTION: {
        const char *value = document_attribute(document, node, "value", length);
        if (value)
            return value;
        size_t label_length;
        char *label = form_option_label(document, node, &label_length);
        if (!label)
            return "";
        const char *stored = scratch_store(document, label, label_length);
        document_release(document, label);
        *length = stored == document->form_scratch ? label_length : 0;
        return stored;
    }
    default: {
        const char *value = document_attribute(document, node, "value", length);
        if (value)
            return value;
        return "";
    }
    }
}

// The HTML "valid floating-point number": -?(digits(.digits)?|.digits)([eE][+-]?digits)?
static int is_valid_number(const char *text, size_t length)
{
    size_t index = 0;
    if (index < length && text[index] == '-')
        index++;
    size_t digits = 0;
    while (index < length && text[index] >= '0' && text[index] <= '9') {
        index++;
        digits++;
    }
    if (index < length && text[index] == '.') {
        index++;
        size_t fraction = 0;
        while (index < length && text[index] >= '0' && text[index] <= '9') {
            index++;
            fraction++;
        }
        if (fraction == 0)
            return 0;
        digits += fraction;
    }
    if (digits == 0)
        return 0;
    if (index < length && (text[index] == 'e' || text[index] == 'E')) {
        index++;
        if (index < length && (text[index] == '+' || text[index] == '-'))
            index++;
        size_t exponent = 0;
        while (index < length && text[index] >= '0' && text[index] <= '9') {
            index++;
            exponent++;
        }
        if (exponent == 0)
            return 0;
    }
    return index == length;
}

static int store_dirty_value(Document *document, uint32_t node, const char *value, size_t length)
{
    if (length > UINT32_MAX - 1)
        return -1;
    FormControl *control = form_control(document, node);
    if (!control)
        return -1;
    // value may point into the control's own block (form_value's result fed back): copy
    // through the resize only when the block moves.
    if (!control->value || length > arena_block_size(control->value)) {
        char *grown = arena_alloc(document->arena, length ? length : 1);
        if (!grown)
            return -1;
        if (length)
            memcpy(grown, value, length);
        if (control->value)
            arena_release(document->arena, control->value);
        control->value = grown;
    } else if (length) {
        memmove(control->value, value, length);
    }
    control->value_length = (uint32_t)length;
    control->value_dirty = 1;
    return 0;
}

int form_set_value(Document *document, uint32_t node, const char *value, size_t length)
{
    FormKind kind = form_kind(document, node);
    switch (kind) {
    case FORM_KIND_NONE:
        return 0;
    case FORM_KIND_TEXT:
    case FORM_KIND_PASSWORD:
    case FORM_KIND_UNSUPPORTED:
    case FORM_KIND_TEXTAREA: {
        // Single-line fields drop line breaks; the arena scratch holds the cleaned copy.
        if (kind != FORM_KIND_TEXTAREA) {
            size_t kept = 0;
            for (size_t index = 0; index < length; index++)
                kept += value[index] != '\n' && value[index] != '\r';
            if (kept != length) {
                char *cleaned = arena_alloc(document->arena, kept ? kept : 1);
                if (!cleaned)
                    return -1;
                size_t written = 0;
                for (size_t index = 0; index < length; index++) {
                    if (value[index] != '\n' && value[index] != '\r')
                        cleaned[written++] = value[index];
                }
                int status = form_set_value(document, node, cleaned, kept);
                arena_release(document->arena, cleaned);
                return status;
            }
            if (attribute_is(document, node, "type", "number") && !is_valid_number(value, length))
                length = 0;
        }
        if (store_dirty_value(document, node, value, length) != 0)
            return -1;
        FormControl *control = form_control(document, node);
        control->caret = (uint32_t)length;
        control->composition_start = control->caret;
        control->composition_end = control->caret;
        return 0;
    }
    case FORM_KIND_SELECT: {
        int32_t found = -1;
        uint32_t count = form_select_option_count(document, node);
        for (uint32_t index = 0; index < count && found < 0; index++) {
            uint32_t option = form_select_option(document, node, (int32_t)index);
            size_t option_length;
            const char *option_value = form_value(document, option, &option_length);
            if (option_length == length && memcmp(option_value, value, length) == 0)
                found = (int32_t)index;
        }
        form_set_select_index(document, node, found);
        return 0;
    }
    default:
        // checkbox, radio, hidden, buttons, option: .value is the attribute itself.
        return document_set_attribute(document, node, "value", 5, value, length) == DOM_OK ? 0 : -1;
    }
}

int form_checked(Document *document, uint32_t node)
{
    const FormControl *control = existing_control(document, node);
    if (control && control->checked_dirty)
        return control->checked;
    return document_has_attribute(document, node, "checked");
}

void form_set_checked(Document *document, uint32_t node, int checked)
{
    style_invalidate_node(document, node);  // :checked
    FormKind kind = form_kind(document, node);
    if (kind == FORM_KIND_NONE)
        return;
    FormControl *control = form_control(document, node);
    if (!control)
        return;
    control->checked = checked != 0;
    control->checked_dirty = 1;
    if (kind != FORM_KIND_RADIO || !checked)
        return;
    size_t name_length;
    const char *name = document_attribute(document, node, "name", &name_length);
    if (!name || name_length == 0)
        return;
    uint32_t owner = form_owner(document, node);
    for (uint32_t other = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); other != NODE_NONE;
         other = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, other)) {
        if (other == node || form_kind(document, other) != FORM_KIND_RADIO)
            continue;
        size_t other_length;
        const char *other_name = document_attribute(document, other, "name", &other_length);
        if (!other_name || other_length != name_length || memcmp(other_name, name, name_length) != 0)
            continue;
        if (form_owner(document, other) != owner)
            continue;
        FormControl *other_control = form_control(document, other);
        if (other_control) {
            other_control->checked = 0;
            other_control->checked_dirty = 1;
            style_invalidate_node(document, other);
        }
    }
}

uint32_t form_checked_radio_in_group(Document *document, uint32_t radio)
{
    size_t name_length;
    const char *name = document_attribute(document, radio, "name", &name_length);
    if (!name || name_length == 0)
        return form_checked(document, radio) ? radio : NODE_NONE;
    uint32_t owner = form_owner(document, radio);
    for (uint32_t other = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); other != NODE_NONE;
         other = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, other)) {
        if (form_kind(document, other) != FORM_KIND_RADIO || !form_checked(document, other))
            continue;
        size_t other_length;
        const char *other_name = document_attribute(document, other, "name", &other_length);
        if (other_name && other_length == name_length && memcmp(other_name, name, name_length) == 0 &&
            form_owner(document, other) == owner)
            return other;
    }
    return NODE_NONE;
}

int form_disabled(const Document *document, uint32_t node)
{
    if (document_has_attribute(document, node, "disabled"))
        return 1;
    // Simplification: any disabled <fieldset> or <optgroup> above disables, including
    // controls in the fieldset's first <legend> (which the spec exempts).
    for (uint32_t ancestor = document->nodes[node].parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
        if ((is_element(document, ancestor, TAG_FIELDSET) || is_element(document, ancestor, TAG_OPTGROUP)) &&
            document_has_attribute(document, ancestor, "disabled"))
            return 1;
    }
    return 0;
}

// ---- ownership ---------------------------------------------------------------------------

uint32_t form_owner(const Document *document, uint32_t control)
{
    if (control >= document->node_count)
        return NODE_NONE;
    size_t id_length;
    const char *id = document_attribute(document, control, "form", &id_length);
    if (id && document->nodes[control].tag != TAG_OPTION) {
        uint32_t target = element_by_id(document, id, id_length);
        return is_element(document, target, TAG_FORM) ? target : NODE_NONE;
    }
    for (uint32_t ancestor = document->nodes[control].parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
        if (is_element(document, ancestor, TAG_FORM))
            return ancestor;
    }
    return NODE_NONE;
}

static int is_labelable(const Document *document, uint32_t node)
{
    FormKind kind = form_kind(document, node);
    return kind != FORM_KIND_NONE && kind != FORM_KIND_HIDDEN && kind != FORM_KIND_OPTION;
}

uint32_t form_label_control(const Document *document, uint32_t label)
{
    size_t for_length;
    const char *for_id = document_attribute(document, label, "for", &for_length);
    if (for_id) {
        uint32_t target = element_by_id(document, for_id, for_length);
        return is_labelable(document, target) ? target : NODE_NONE;
    }
    for (uint32_t node = document_next_in_subtree(document, label, label); node != NODE_NONE;
         node = document_next_in_subtree(document, label, node)) {
        if (is_labelable(document, node))
            return node;
    }
    return NODE_NONE;
}

// Listed elements in form.elements: the controls, minus <input type=image> (which the
// spec leaves out) and options.
static int is_listed(const Document *document, uint32_t node)
{
    FormKind kind = form_kind(document, node);
    if (kind == FORM_KIND_OPTION)
        return 0;
    if (kind == FORM_KIND_NONE)
        return is_element(document, node, TAG_FIELDSET);
    if (kind == FORM_KIND_UNSUPPORTED && attribute_is(document, node, "type", "image"))
        return 0;
    return 1;
}

uint32_t form_elements(const Document *document, uint32_t form, uint32_t *output, uint32_t capacity)
{
    uint32_t count = 0;
    // Owners can be anywhere (form="id"), so the walk covers the whole tree.
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT || !is_listed(document, node))
            continue;
        if (form_owner(document, node) != form)
            continue;
        if (count < capacity)
            output[count] = node;
        count++;
    }
    return count;
}

// ---- submission --------------------------------------------------------------------------

void form_urlencode_append(char **buffer, size_t *length, size_t *capacity, Arena *arena, const char *bytes, size_t byte_count)
{
    static const char hex[] = "0123456789ABCDEF";
    for (size_t index = 0; index < byte_count; index++) {
        unsigned char byte = (unsigned char)bytes[index];
        // Line breaks become CRLF first (the entry list's normalization), so a textarea's
        // "a\nb" and "a\r\nb" submit the same bytes.
        if (byte == '\r' || byte == '\n') {
            buffer_append(buffer, length, capacity, arena, "%0D%0A", 6);
            if (byte == '\r' && index + 1 < byte_count && bytes[index + 1] == '\n')
                index++;
            continue;
        }
        int unreserved = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
                         byte == '*' || byte == '-' || byte == '.' || byte == '_';
        if (unreserved) {
            char single = (char)byte;
            buffer_append(buffer, length, capacity, arena, &single, 1);
        } else if (byte == ' ') {
            buffer_append(buffer, length, capacity, arena, "+", 1);
        } else {
            char escaped[3] = {'%', hex[byte >> 4], hex[byte & 15]};
            buffer_append(buffer, length, capacity, arena, escaped, 3);
        }
    }
}

typedef struct Encoder {
    char *bytes;
    size_t length;
    size_t capacity;
    Arena *arena;
} Encoder;

static void encode_entry(Encoder *encoder, const char *name, size_t name_length, const char *value, size_t value_length)
{
    if (encoder->length > 0)
        buffer_append(&encoder->bytes, &encoder->length, &encoder->capacity, encoder->arena, "&", 1);
    form_urlencode_append(&encoder->bytes, &encoder->length, &encoder->capacity, encoder->arena, name, name_length);
    buffer_append(&encoder->bytes, &encoder->length, &encoder->capacity, encoder->arena, "=", 1);
    form_urlencode_append(&encoder->bytes, &encoder->length, &encoder->capacity, encoder->arena, value, value_length);
}

static int in_datalist(const Document *document, uint32_t node)
{
    for (uint32_t ancestor = document->nodes[node].parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
        size_t length;
        const char *name = document_element_name(document, ancestor, &length);
        if (length == 8 && memcmp(name, "datalist", 8) == 0)
            return 1;
    }
    return 0;
}

int form_build_submission(Document *document, uint32_t form, uint32_t submitter, FormSubmission *submission)
{
    memset(submission, 0, sizeof *submission);
    Arena *arena = document->arena;
    // formaction / formmethod on the button that submitted win over the form's own.
    size_t action_length;
    const char *action = NULL;
    if (submitter != NODE_NONE)
        action = document_attribute(document, submitter, "formaction", &action_length);
    if (!action)
        action = document_attribute(document, form, "action", &action_length);
    if (!action) {
        action = "";
        action_length = 0;
    }
    if (submitter != NODE_NONE && document_has_attribute(document, submitter, "formmethod"))
        submission->is_post = attribute_is(document, submitter, "formmethod", "post");
    else
        submission->is_post = attribute_is(document, form, "method", "post");
    submission->action = arena_alloc(arena, action_length + 1);
    if (!submission->action)
        return -1;
    memcpy(submission->action, action, action_length);
    submission->action[action_length] = 0;
    submission->action_length = action_length;

    Encoder encoder = {NULL, 0, 0, arena};
    if (!buffer_reserve(&encoder.bytes, &encoder.length, &encoder.capacity, arena, 1)) {
        arena_release(arena, submission->action);
        return -1;
    }
    // One walk in tree order; owners can be anywhere (form="id"), so it covers the tree.
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        if (document->nodes[node].kind != NODE_ELEMENT || !is_listed(document, node) || form_owner(document, node) != form)
            continue;
        FormKind kind = form_kind(document, node);
        if (kind == FORM_KIND_NONE || kind == FORM_KIND_UNSUPPORTED || kind == FORM_KIND_RESET || kind == FORM_KIND_BUTTON)
            continue;
        if (in_datalist(document, node) || form_disabled(document, node))
            continue;
        if (kind == FORM_KIND_SUBMIT && node != submitter)
            continue;
        if ((kind == FORM_KIND_CHECKBOX || kind == FORM_KIND_RADIO) && !form_checked(document, node))
            continue;
        size_t name_length;
        const char *name = document_attribute(document, node, "name", &name_length);
        if (!name || name_length == 0)
            continue;
        if (kind == FORM_KIND_SELECT) {
            uint32_t option_count = form_select_option_count(document, node);
            int multiple = document_has_attribute(document, node, "multiple");
            int32_t single = multiple ? -1 : form_select_index(document, node);
            for (uint32_t index = 0; index < option_count; index++) {
                uint32_t option = form_select_option(document, node, (int32_t)index);
                int selected = multiple ? form_option_selected(document, option) : (int32_t)index == single;
                if (!selected || form_disabled(document, option))
                    continue;
                size_t value_length;
                const char *value = form_value(document, option, &value_length);
                // form_value may return the scratch buffer: used before the next call.
                encode_entry(&encoder, name, name_length, value, value_length);
            }
            continue;
        }
        if (kind == FORM_KIND_HIDDEN && equals_ignoring_case(name, name_length, "_charset_")) {
            encode_entry(&encoder, name, name_length, "UTF-8", 5);
            continue;
        }
        size_t value_length;
        const char *value = form_value(document, node, &value_length);
        encode_entry(&encoder, name, name_length, value, value_length);
    }
    encoder.bytes[encoder.length] = 0;
    submission->encoded = encoder.bytes;
    submission->encoded_length = encoder.length;
    return 0;
}

uint32_t form_implicit_submitter(Document *document, uint32_t form, int *allowed)
{
    *allowed = 0;
    uint32_t text_fields = 0;
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        FormKind kind = form_kind(document, node);
        if (kind == FORM_KIND_NONE || form_owner(document, node) != form)
            continue;
        if (kind == FORM_KIND_SUBMIT) {
            *allowed = !form_disabled(document, node);
            return node;
        }
        if (kind == FORM_KIND_TEXT || kind == FORM_KIND_PASSWORD)
            text_fields++;
    }
    *allowed = text_fields == 1;
    return NODE_NONE;
}

void form_reset(Document *document, uint32_t form)
{
    for (uint32_t node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, DOCUMENT_NODE_INDEX); node != NODE_NONE;
         node = document_next_in_subtree(document, DOCUMENT_NODE_INDEX, node)) {
        FormKind kind = form_kind(document, node);
        if (kind == FORM_KIND_NONE)
            continue;
        uint32_t owner = kind == FORM_KIND_OPTION ? NODE_NONE : form_owner(document, node);
        if (kind == FORM_KIND_OPTION) {
            for (uint32_t ancestor = document->nodes[node].parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
                if (is_element(document, ancestor, TAG_SELECT)) {
                    owner = form_owner(document, ancestor);
                    break;
                }
            }
        }
        if (owner != form)
            continue;
        FormControl *control = existing_control(document, node);
        if (!control)
            continue;
        control->value_dirty = 0;
        control->value_length = 0;
        control->checked_dirty = 0;
        control->selected_dirty = 0;
        control->changed_since_focus = 0;
        control->caret = 0;
        control->composition_start = 0;
        control->composition_end = 0;
    }
}

// ---- editing -----------------------------------------------------------------------------

// One code point's byte length and UTF-16 length; invalid bytes are one byte, one unit.
static size_t utf8_step(const unsigned char *bytes, size_t length, size_t *units)
{
    unsigned char first = bytes[0];
    size_t needed = first < 0x80 ? 1 : (first & 0xE0) == 0xC0 ? 2 : (first & 0xF0) == 0xE0 ? 3 : (first & 0xF8) == 0xF0 ? 4 : 0;
    *units = 1;
    if (needed <= 1 || needed > length)
        return 1;
    for (size_t index = 1; index < needed; index++) {
        if ((bytes[index] & 0xC0) != 0x80)
            return 1;
    }
    if (needed == 4)
        *units = 2;
    return needed;
}

size_t form_utf16_length(const char *utf8, size_t length)
{
    size_t total = 0;
    size_t position = 0;
    while (position < length) {
        size_t units;
        position += utf8_step((const unsigned char *)utf8 + position, length - position, &units);
        total += units;
    }
    return total;
}

size_t form_utf16_to_utf8_offset(const char *utf8, size_t length, size_t units)
{
    size_t position = 0;
    size_t seen = 0;
    while (position < length) {
        size_t step_units;
        size_t step = utf8_step((const unsigned char *)utf8 + position, length - position, &step_units);
        // An offset inside a surrogate pair lands on the pair's start.
        if (seen + step_units > units)
            break;
        seen += step_units;
        position += step;
    }
    return position;
}

int form_edit_sync(Document *document, uint32_t node, const uint16_t *text, size_t text_units, uint32_t caret_units,
                   uint32_t composition_start_units, uint32_t composition_end_units)
{
    if (!form_kind_is_text(form_kind(document, node)))
        return 0;
    // UTF-16 to UTF-8: at most 3 bytes per unit (a pair is 4 bytes for 2 units).
    if (text_units > (SIZE_MAX - 1) / 3)
        return -1;
    char *utf8 = arena_alloc(document->arena, text_units * 3 + 1);
    if (!utf8)
        return -1;
    size_t written = 0;
    for (size_t index = 0; index < text_units; index++) {
        uint32_t code_point = text[index];
        if (code_point >= 0xD800 && code_point <= 0xDBFF && index + 1 < text_units && text[index + 1] >= 0xDC00 &&
            text[index + 1] <= 0xDFFF) {
            code_point = 0x10000 + ((code_point - 0xD800) << 10) + (text[index + 1] - 0xDC00);
            index++;
        } else if (code_point >= 0xD800 && code_point <= 0xDFFF) {
            code_point = 0xFFFD;  // an unpaired half cannot be UTF-8
        }
        if (code_point < 0x80) {
            utf8[written++] = (char)code_point;
        } else if (code_point < 0x800) {
            utf8[written++] = (char)(0xC0 | (code_point >> 6));
            utf8[written++] = (char)(0x80 | (code_point & 0x3F));
        } else if (code_point < 0x10000) {
            utf8[written++] = (char)(0xE0 | (code_point >> 12));
            utf8[written++] = (char)(0x80 | ((code_point >> 6) & 0x3F));
            utf8[written++] = (char)(0x80 | (code_point & 0x3F));
        } else {
            utf8[written++] = (char)(0xF0 | (code_point >> 18));
            utf8[written++] = (char)(0x80 | ((code_point >> 12) & 0x3F));
            utf8[written++] = (char)(0x80 | ((code_point >> 6) & 0x3F));
            utf8[written++] = (char)(0x80 | (code_point & 0x3F));
        }
    }
    size_t old_length;
    const char *old_value = form_value(document, node, &old_length);
    int changed = old_length != written || memcmp(old_value, utf8, written) != 0;
    if (changed && store_dirty_value(document, node, utf8, written) != 0) {
        arena_release(document->arena, utf8);
        return -1;
    }
    FormControl *control = form_control(document, node);
    if (!control) {
        arena_release(document->arena, utf8);
        return -1;
    }
    uint32_t start = composition_start_units;
    uint32_t end = composition_end_units;
    if (start > end) {
        uint32_t swap = start;
        start = end;
        end = swap;
    }
    control->caret = (uint32_t)form_utf16_to_utf8_offset(utf8, written, caret_units);
    control->composition_start = (uint32_t)form_utf16_to_utf8_offset(utf8, written, start);
    control->composition_end = (uint32_t)form_utf16_to_utf8_offset(utf8, written, end);
    if (changed)
        control->changed_since_focus = 1;
    arena_release(document->arena, utf8);
    return changed;
}

uint32_t form_focus(Document *document, uint32_t node)
{
    uint32_t previous = document->focused;
    document->focused = node;
    if (node != NODE_NONE && form_kind_is_text(form_kind(document, node))) {
        size_t length;
        form_value(document, node, &length);
        FormControl *control = form_control(document, node);
        if (control) {
            control->caret = (uint32_t)length;
            control->composition_start = control->caret;
            control->composition_end = control->caret;
            control->changed_since_focus = 0;
        }
    }
    return previous;
}
