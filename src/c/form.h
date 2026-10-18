// Form controls: their live state, form ownership, the submission entry list and its
// urlencoded form, and the text-editing mirror the shell's soft keyboard drives.
//
// Lifetime: page. Every FormControl, every value buffer and the node -> control index sit
// in the page arena (the Document's), made the first time something asks for a control
// and gone with the page in its one arena_destroy. A page that never touches a form
// allocates nothing here.
//
// State versus markup: the HTML attributes (value, checked, selected) are the *defaults*.
// What the user typed or ticked, or what script assigned through .value/.checked, is the
// *dirty* state and lives only here, never written back into the attribute pool. That
// split is what makes form.reset() and defaultValue work, and it is the spec's model.
//
// Values are UTF-8 bytes. The shell's text field (Java, UTF-16) talks in UTF-16 offsets;
// form_edit_sync converts at the seam, so nothing past it ever sees a UTF-16 index.
#ifndef BROWSER_FORM_H
#define BROWSER_FORM_H

#include <stddef.h>
#include <stdint.h>

#include "dom.h"

typedef enum FormKind {
    FORM_KIND_NONE = 0,     // not a form control
    FORM_KIND_TEXT,         // input text/search/email/url/tel/number and unknown types
    FORM_KIND_PASSWORD,
    FORM_KIND_HIDDEN,
    FORM_KIND_CHECKBOX,
    FORM_KIND_RADIO,
    FORM_KIND_SUBMIT,       // input type=submit and <button> (type submit or missing)
    FORM_KIND_RESET,        // input type=reset, <button type=reset>
    FORM_KIND_BUTTON,       // input type=button, <button type=button>
    FORM_KIND_UNSUPPORTED,  // input file/image/color/date...: drawn as a box, never submitted
    FORM_KIND_TEXTAREA,
    FORM_KIND_SELECT,
    FORM_KIND_OPTION,
} FormKind;

typedef struct FormControl {
    uint32_t node;
    // The dirty value, valid when value_dirty. Its own arena block, resized in place by
    // edits, so typing into a field does not pile garbage into the string pool.
    char *value;
    uint32_t value_length;
    uint8_t value_dirty;
    uint8_t checked;          // checkbox / radio, valid when checked_dirty
    uint8_t checked_dirty;
    uint8_t selected;         // option, valid when selected_dirty
    uint8_t selected_dirty;
    uint8_t changed_since_focus;  // the value changed by editing; 'change' fires on blur
    // Editing, in bytes into the current value. composition_start == composition_end
    // means no composition is open.
    uint32_t caret;
    uint32_t composition_start;
    uint32_t composition_end;
} FormControl;

// What a submission sends. action is the raw attribute (or the submitter's formaction),
// unresolved: the shell resolves it against the page URL as it does links. For GET the
// shell replaces the action URL's query with `encoded`; for POST `encoded` is the body.
// action and encoded are page-arena buffers (document_release them).
typedef struct FormSubmission {
    int is_post;
    char *action;
    size_t action_length;
    char *encoded;
    size_t encoded_length;
} FormSubmission;

FormKind form_kind(const Document *document, uint32_t node);
// Text-like: TEXT, PASSWORD, TEXTAREA (the kinds that take the keyboard).
int form_kind_is_text(FormKind kind);

// The control's state, created on first use; NULL for non-controls or out of memory.
FormControl *form_control(Document *document, uint32_t node);

// .value: the dirty value when set, else the default (value attribute; textarea text;
// "on" for a checkbox/radio without one; select: its selected option's value; option:
// value attribute or its collapsed text). Never NULL; *length gets the byte count. The
// pointer is valid until the next call that changes this document.
const char *form_value(Document *document, uint32_t node, size_t *length);
// Script or the user sets the value: sanitized (line breaks stripped for single-line
// inputs, "" for a number input that is not a valid number), caret to the end, any open
// composition dropped. select: selects the first option with that value (none -> no
// selection). Returns 0, or -1 out of memory.
int form_set_value(Document *document, uint32_t node, const char *value, size_t length);
// The default value, as defaultValue reads it (textarea: its text; input: the attribute).
const char *form_default_value(Document *document, uint32_t node, size_t *length);

int form_checked(Document *document, uint32_t node);
// Ticking a radio unticks the others with the same name in the same form (or, outside
// any form, the same document tree).
void form_set_checked(Document *document, uint32_t node, int checked);

// The checked radio in radio's group (itself included), NODE_NONE when none is: what a
// cancelled click restores.
uint32_t form_checked_radio_in_group(Document *document, uint32_t radio);

int form_option_selected(Document *document, uint32_t option);
// The select's selected option index among its options, -1 when none.
int32_t form_select_index(Document *document, uint32_t select);
void form_set_select_index(Document *document, uint32_t select, int32_t index);
// Option n of a select (options inside optgroups count), NODE_NONE past the end.
uint32_t form_select_option(const Document *document, uint32_t select, int32_t index);
uint32_t form_select_option_count(const Document *document, uint32_t select);
// The text an option shows (collapsed whitespace) in a page-arena buffer to release.
char *form_option_label(const Document *document, uint32_t option, size_t *length);

int form_disabled(const Document *document, uint32_t node);

// The form a control belongs to: its form="id" attribute when that names a <form>, else
// the nearest <form> ancestor. NODE_NONE when it has none.
uint32_t form_owner(const Document *document, uint32_t control);
// The control a <label> activates: for="id", else its first labelable descendant.
uint32_t form_label_control(const Document *document, uint32_t label);
// Controls owned by form, in tree order, written to output (up to capacity); returns how
// many there are in all.
uint32_t form_elements(const Document *document, uint32_t form, uint32_t *output, uint32_t capacity);

// The submission for form, with submitter (a submit button, or NODE_NONE for implicit or
// script submission). Returns 0, or -1 out of memory.
int form_build_submission(Document *document, uint32_t form, uint32_t submitter, FormSubmission *submission);
// application/x-www-form-urlencoded per the URL standard: unreserved *-._ and
// alphanumerics stay, space is '+', every other byte is %XX (upper case). Appends to a
// growing buffer; exposed for the tests.
void form_urlencode_append(char **buffer, size_t *length, size_t *capacity, Arena *arena, const char *bytes, size_t byte_count);

// Enter in a text field: the button an implicit submission presses (the form's first
// submit button), NODE_NONE when there is none. *allowed says whether to submit at all:
// with a default button, unless that button is disabled; without one, only when the form
// has exactly one text field.
uint32_t form_implicit_submitter(Document *document, uint32_t form, int *allowed);

// form.reset(): every control owned by form goes back to its defaults.
void form_reset(Document *document, uint32_t form);

// ---- editing ---------------------------------------------------------------------------
//
// The shell keeps one platform text field mirroring the focused control, and the IME
// (composition, autocorrect, Turkish dotted/dotless i) is entirely that field's business.
// After every change the shell reports the field's whole state here: text plus selection
// and composition span in UTF-16 units. This is the one place the two representations
// meet; offsets past the text clamp to its end, a span that splits a surrogate pair moves
// to the pair's start.

// Mirrors the field into node's value. Returns 1 when the value changed (the caller fires
// 'input'), 0 when only the caret/composition moved, -1 out of memory.
int form_edit_sync(Document *document, uint32_t node, const uint16_t *text, size_t text_units, uint32_t caret_units,
                   uint32_t composition_start_units, uint32_t composition_end_units);
// UTF-8 byte offset of the UTF-16 unit offset `units` in utf8 (clamped to its end).
size_t form_utf16_to_utf8_offset(const char *utf8, size_t length, size_t units);
// UTF-16 length of utf8 (invalid bytes count as one unit each, as U+FFFD).
size_t form_utf16_length(const char *utf8, size_t length);

// Focus: one focused element per page (NODE_NONE for none). Focusing a text control puts
// the caret at the end of its value. Returns the node that lost focus, if any.
uint32_t form_focus(Document *document, uint32_t node);

#endif
