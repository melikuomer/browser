// Form controls without JS: kinds, values and defaults, checked/selected state, ownership,
// the urlencoded entry list (encoding edge cases, Turkish letters, repeated names,
// checkboxes, selects), implicit submission, reset, and the editing mirror including IME
// composition. The google.com fixture is the end-to-end case.
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "dom.h"
#include "form.h"
#include "js_test_util.h"

static const char *fixtures;

static Document *parse(const char *html)
{
    return html_parse(html, strlen(html));
}

static uint32_t by_id(Document *document, const char *id)
{
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t length;
        const char *value = document_attribute(document, node, "id", &length);
        if (document->nodes[node].kind == NODE_ELEMENT && value && length == strlen(id) && memcmp(value, id, length) == 0)
            return node;
    }
    return NODE_NONE;
}

// The submission's encoded string for the form with this id (submitter by id or NULL),
// compared to expected; prints both on a mismatch.
static void expect_encoded(Document *document, const char *form_id, const char *submitter_id, const char *expected, const char *name)
{
    FormSubmission submission;
    uint32_t submitter = submitter_id ? by_id(document, submitter_id) : NODE_NONE;
    int status = form_build_submission(document, by_id(document, form_id), submitter, &submission);
    char detail[2048];
    snprintf(detail, sizeof detail, "status %d, got '%s', wanted '%s'", status, status == 0 ? submission.encoded : "", expected);
    check(status == 0 && strcmp(submission.encoded, expected) == 0, name, detail);
    if (status == 0) {
        document_release(document, submission.encoded);
        document_release(document, submission.action);
    }
}

static int value_is(Document *document, uint32_t node, const char *expected)
{
    size_t length;
    const char *value = form_value(document, node, &length);
    int same = length == strlen(expected) && memcmp(value, expected, length) == 0;
    if (!same)
        printf("  (value '%.*s', wanted '%s')\n", (int)length, value, expected);
    return same;
}

// UTF-8 literal to UTF-16 units (test input for form_edit_sync).
static size_t to_utf16(const char *utf8, uint16_t *output)
{
    size_t units = 0;
    const unsigned char *bytes = (const unsigned char *)utf8;
    size_t length = strlen(utf8);
    size_t position = 0;
    while (position < length) {
        uint32_t code_point;
        unsigned char first = bytes[position];
        if (first < 0x80) {
            code_point = first;
            position += 1;
        } else if ((first & 0xE0) == 0xC0) {
            code_point = ((first & 0x1Fu) << 6) | (bytes[position + 1] & 0x3Fu);
            position += 2;
        } else if ((first & 0xF0) == 0xE0) {
            code_point = ((first & 0x0Fu) << 12) | ((bytes[position + 1] & 0x3Fu) << 6) | (bytes[position + 2] & 0x3Fu);
            position += 3;
        } else {
            code_point = ((first & 0x07u) << 18) | ((bytes[position + 1] & 0x3Fu) << 12) | ((bytes[position + 2] & 0x3Fu) << 6) |
                         (bytes[position + 3] & 0x3Fu);
            position += 4;
        }
        if (code_point >= 0x10000) {
            code_point -= 0x10000;
            output[units++] = (uint16_t)(0xD800 + (code_point >> 10));
            output[units++] = (uint16_t)(0xDC00 + (code_point & 0x3FF));
        } else {
            output[units++] = (uint16_t)code_point;
        }
    }
    return units;
}

// One IME step: the field shows text with the caret and composition at these UTF-16 units.
static int sync(Document *document, uint32_t node, const char *text, uint32_t caret, uint32_t composition_start, uint32_t composition_end)
{
    uint16_t units[512];
    size_t count = to_utf16(text, units);
    return form_edit_sync(document, node, units, count, caret, composition_start, composition_end);
}

static void test_kinds(void)
{
    Document *document = parse("<form id=f><input id=a><input id=b type=SEARCH><input id=c type=password><input id=d type=hidden>"
                               "<input id=e type=checkbox><input id=g type=radio><input id=h type=submit><input id=i type=reset>"
                               "<input id=j type=button><input id=k type=file><input id=l type=bogus><textarea id=m></textarea>"
                               "<select id=n><option id=o>x</select><button id=p>go</button><button id=q type=reset>r</button>"
                               "<button id=r type=button>b</button><div id=s></div></form>");
    struct {
        const char *id;
        FormKind kind;
    } expected[] = {{"a", FORM_KIND_TEXT},     {"b", FORM_KIND_TEXT},     {"c", FORM_KIND_PASSWORD}, {"d", FORM_KIND_HIDDEN},
                    {"e", FORM_KIND_CHECKBOX}, {"g", FORM_KIND_RADIO},    {"h", FORM_KIND_SUBMIT},   {"i", FORM_KIND_RESET},
                    {"j", FORM_KIND_BUTTON},   {"k", FORM_KIND_UNSUPPORTED}, {"l", FORM_KIND_TEXT},  {"m", FORM_KIND_TEXTAREA},
                    {"n", FORM_KIND_SELECT},   {"o", FORM_KIND_OPTION},   {"p", FORM_KIND_SUBMIT},   {"q", FORM_KIND_RESET},
                    {"r", FORM_KIND_BUTTON},   {"s", FORM_KIND_NONE}};
    int all = 1;
    for (size_t index = 0; index < sizeof expected / sizeof expected[0]; index++) {
        FormKind got = form_kind(document, by_id(document, expected[index].id));
        if (got != expected[index].kind) {
            printf("  (#%s kind %d, wanted %d)\n", expected[index].id, got, expected[index].kind);
            all = 0;
        }
    }
    check(all, "kinds_by_tag_and_type", NULL);
    check(document->control_count == 0, "kinds_allocate_nothing", "asking for kinds made controls");
    document_destroy(document);
}

static void test_values(void)
{
    Document *document = parse("<input id=a value='start'><textarea id=t>\nline one\nline two</textarea>"
                               "<input id=n type=number value=3><input id=c type=checkbox><input id=v type=checkbox value=yes>"
                               "<select id=s><option>One</option><option value=2 selected>Two</option><option>  Three \n x </option></select>"
                               "<select id=e></select><select id=d><option disabled>no</option><option>yes</option></select>");
    uint32_t a = by_id(document, "a");
    check(value_is(document, a, "start"), "value_default_from_attribute", NULL);
    form_set_value(document, a, "new\nvalue", 9);
    check(value_is(document, a, "newvalue"), "value_single_line_strips_breaks", NULL);
    size_t length;
    const char *default_value = form_default_value(document, a, &length);
    check(length == 5 && memcmp(default_value, "start", 5) == 0, "value_default_survives_set", NULL);
    check(value_is(document, by_id(document, "t"), "line one\nline two"), "textarea_default_drops_leading_newline", NULL);
    uint32_t n = by_id(document, "n");
    form_set_value(document, n, "1.5e3", 5);
    check(value_is(document, n, "1.5e3"), "number_accepts_valid", NULL);
    form_set_value(document, n, "12abc", 5);
    check(value_is(document, n, ""), "number_rejects_invalid", NULL);
    check(value_is(document, by_id(document, "c"), "on"), "checkbox_value_defaults_on", NULL);
    check(value_is(document, by_id(document, "v"), "yes"), "checkbox_value_attribute", NULL);
    uint32_t s = by_id(document, "s");
    check(form_select_index(document, s) == 1 && value_is(document, s, "2"), "select_default_selected", NULL);
    form_set_select_index(document, s, 2);
    check(value_is(document, s, "Three x"), "select_option_text_collapsed", NULL);
    form_set_value(document, s, "One", 3);
    check(form_select_index(document, s) == 0, "select_set_value_picks_option", NULL);
    form_set_value(document, s, "missing", 7);
    check(form_select_index(document, s) == 0, "select_set_unknown_value_shows_first", "single select falls back to first");
    check(form_select_index(document, by_id(document, "e")) == -1 && value_is(document, by_id(document, "e"), ""),
          "select_empty", NULL);
    check(form_select_index(document, by_id(document, "d")) == 1, "select_skips_disabled_first", NULL);
    document_destroy(document);
}

static void test_checked_and_radio_groups(void)
{
    Document *document = parse("<form id=f><input type=radio name=r id=r1 checked><input type=radio name=r id=r2>"
                               "<input type=checkbox id=c checked></form>"
                               "<form id=g><input type=radio name=r id=r3 checked></form><input type=radio name=r id=r4 form=f>");
    uint32_t r1 = by_id(document, "r1");
    uint32_t r2 = by_id(document, "r2");
    uint32_t r3 = by_id(document, "r3");
    uint32_t r4 = by_id(document, "r4");
    check(form_checked(document, r1) && !form_checked(document, r2), "radio_default_checked", NULL);
    form_set_checked(document, r2, 1);
    check(!form_checked(document, r1) && form_checked(document, r2), "radio_group_exclusive", NULL);
    check(form_checked(document, r3), "radio_other_form_untouched", NULL);
    form_set_checked(document, r4, 1);
    check(!form_checked(document, r2) && form_checked(document, r4), "radio_form_attribute_joins_group", NULL);
    uint32_t c = by_id(document, "c");
    form_set_checked(document, c, 0);
    check(!form_checked(document, c), "checkbox_uncheck", NULL);
    form_reset(document, by_id(document, "f"));
    check(form_checked(document, r1) && !form_checked(document, r4) && form_checked(document, c), "reset_restores_defaults", NULL);
    document_destroy(document);
}

static void test_ownership_and_labels(void)
{
    Document *document = parse("<form id=f><label id=l1>Name <input id=i1></label><label id=l2 for=i2>x</label></form>"
                               "<input id=i2 form=f><input id=i3 form=nothing><label id=l3 for=nothing>y</label>");
    uint32_t form = by_id(document, "f");
    check(form_owner(document, by_id(document, "i1")) == form, "owner_ancestor", NULL);
    check(form_owner(document, by_id(document, "i2")) == form, "owner_form_attribute", NULL);
    check(form_owner(document, by_id(document, "i3")) == NODE_NONE, "owner_form_attribute_unknown_is_none", NULL);
    check(form_label_control(document, by_id(document, "l1")) == by_id(document, "i1"), "label_descendant", NULL);
    check(form_label_control(document, by_id(document, "l2")) == by_id(document, "i2"), "label_for", NULL);
    check(form_label_control(document, by_id(document, "l3")) == NODE_NONE, "label_for_missing", NULL);
    uint32_t elements[8];
    uint32_t count = form_elements(document, form, elements, 8);
    check(count == 2 && elements[0] == by_id(document, "i1") && elements[1] == by_id(document, "i2"), "elements_tree_order", NULL);
    document_destroy(document);
}

static void test_encoding(void)
{
    char *buffer = NULL;
    size_t length = 0;
    size_t capacity = 0;
    Arena *arena = arena_create(4096);
    const char input[] = "a b+c&d=e%f*-._~!'()/?#\xC3\xBC\r\nx\ny\rz";
    form_urlencode_append(&buffer, &length, &capacity, arena, input, sizeof input - 1);
    const char *expected = "a+b%2Bc%26d%3De%25f*-._%7E%21%27%28%29%2F%3F%23%C3%BC%0D%0Ax%0D%0Ay%0D%0Az";
    char detail[512];
    snprintf(detail, sizeof detail, "got %.*s", (int)length, buffer ? buffer : "");
    check(length == strlen(expected) && memcmp(buffer, expected, length) == 0, "urlencode_edge_cases", detail);
    length = 0;
    const char turkish[] = "ığüşöçİĞÜŞÖÇ";
    form_urlencode_append(&buffer, &length, &capacity, arena, turkish, sizeof turkish - 1);
    expected = "%C4%B1%C4%9F%C3%BC%C5%9F%C3%B6%C3%A7%C4%B0%C4%9E%C3%9C%C5%9E%C3%96%C3%87";
    snprintf(detail, sizeof detail, "got %.*s", (int)length, buffer);
    check(length == strlen(expected) && memcmp(buffer, expected, length) == 0, "urlencode_turkish", detail);
    arena_destroy(arena);
}

static void test_submission(void)
{
    Document *document = parse(
        "<form id=f action='/search?old=1' method=GET>"
        "<input name=q value='merhaba dünya'><input name=tag value=a><input name=tag value=b>"
        "<input type=checkbox name=c1 checked><input type=checkbox name=c2><input type=checkbox name=c3 value=x checked>"
        "<input type=radio name=r value=1><input type=radio name=r value=2 checked>"
        "<select name=s><option>One<option selected>İki</select>"
        "<select name=m multiple><option selected>a<option>b<option selected value=c>cc</select>"
        "<textarea name=t>l1\nl2</textarea><input name=dis disabled value=no><input value=nameless>"
        "<input type=hidden name=_charset_><input type=submit name=go value=Ara id=go><input type=submit name=other value=x>"
        "<input type=reset name=rs><input type=button name=bt value=b><button name=b2 value=v id=b2>B</button>"
        "<input type=file name=up><fieldset disabled><input name=infield value=z></fieldset>"
        "<datalist><input name=dl value=1></datalist></form>"
        "<input name=outside form=f value=o>"
        "<form id=p method=post action=/post><input name=a value=1><button id=p2 formmethod=get formaction=/other>x</button></form>");
    expect_encoded(document, "f", NULL,
                   "q=merhaba+d%C3%BCnya&tag=a&tag=b&c1=on&c3=x&r=2&s=%C4%B0ki&m=a&m=c&t=l1%0D%0Al2&_charset_=UTF-8&outside=o",
                   "submission_entries_no_submitter");
    expect_encoded(document, "f", "go",
                   "q=merhaba+d%C3%BCnya&tag=a&tag=b&c1=on&c3=x&r=2&s=%C4%B0ki&m=a&m=c&t=l1%0D%0Al2&_charset_=UTF-8&go=Ara&outside=o",
                   "submission_includes_submitter_only");
    expect_encoded(document, "f", "b2",
                   "q=merhaba+d%C3%BCnya&tag=a&tag=b&c1=on&c3=x&r=2&s=%C4%B0ki&m=a&m=c&t=l1%0D%0Al2&_charset_=UTF-8&b2=v&outside=o",
                   "submission_button_element_submitter");
    FormSubmission submission;
    form_build_submission(document, by_id(document, "f"), NODE_NONE, &submission);
    check(!submission.is_post && strcmp(submission.action, "/search?old=1") == 0, "submission_get_action_raw", submission.action);
    document_release(document, submission.encoded);
    document_release(document, submission.action);
    form_build_submission(document, by_id(document, "p"), NODE_NONE, &submission);
    check(submission.is_post && strcmp(submission.action, "/post") == 0 && strcmp(submission.encoded, "a=1") == 0,
          "submission_post", submission.encoded);
    form_build_submission(document, by_id(document, "p"), by_id(document, "p2"), &submission);
    check(!submission.is_post && strcmp(submission.action, "/other") == 0, "submission_formmethod_formaction", submission.action);
    document_destroy(document);
}

static void test_implicit_submission(void)
{
    Document *document = parse("<form id=a><input><input type=submit id=as></form>"
                               "<form id=b><input></form>"
                               "<form id=c><input><input></form>"
                               "<form id=d><input><button disabled id=ds>x</button></form>"
                               "<form id=e><input><input type=checkbox></form>");
    int allowed;
    uint32_t submitter = form_implicit_submitter(document, by_id(document, "a"), &allowed);
    check(allowed && submitter == by_id(document, "as"), "implicit_default_button", NULL);
    submitter = form_implicit_submitter(document, by_id(document, "b"), &allowed);
    check(allowed && submitter == NODE_NONE, "implicit_single_field", NULL);
    form_implicit_submitter(document, by_id(document, "c"), &allowed);
    check(!allowed, "implicit_two_fields_no_button_blocked", NULL);
    submitter = form_implicit_submitter(document, by_id(document, "d"), &allowed);
    check(!allowed && submitter == by_id(document, "ds"), "implicit_disabled_default_button_blocks", NULL);
    form_implicit_submitter(document, by_id(document, "e"), &allowed);
    check(allowed, "implicit_checkbox_does_not_block", NULL);
    document_destroy(document);
}

static void test_editing(void)
{
    Document *document = parse("<input id=i value=ab><input id=p type=password><textarea id=t></textarea>");
    uint32_t i = by_id(document, "i");
    form_focus(document, i);
    FormControl *control = form_control(document, i);
    check(control && control->caret == 2 && document->focused == i, "focus_caret_at_end", NULL);
    // Gboard, Turkish layout, typing "merhaba dünya" into an empty field: each word is
    // composed, then committed; the space commits. Offsets are UTF-16 units.
    check(sync(document, i, "", 0, 0, 0) == 1 && value_is(document, i, ""), "edit_clear", NULL);
    check(sync(document, i, "m", 1, 0, 1) == 1, "edit_compose_first_letter", NULL);
    control = form_control(document, i);
    check(control->composition_start == 0 && control->composition_end == 1, "edit_composition_span", NULL);
    sync(document, i, "merh", 4, 0, 4);
    sync(document, i, "merhaba", 7, 0, 7);
    check(sync(document, i, "merhaba", 7, 7, 7) == 0, "edit_commit_same_text_not_a_change", NULL);
    control = form_control(document, i);
    check(control->composition_start == control->composition_end, "edit_commit_closes_composition", NULL);
    sync(document, i, "merhaba ", 8, 8, 8);
    sync(document, i, "merhaba dü", 10, 8, 10);
    control = form_control(document, i);
    // "dü" is 2 UTF-16 units and 3 UTF-8 bytes: the span must cover bytes 8..11.
    check(control->composition_start == 8 && control->composition_end == 11 && control->caret == 11, "edit_composition_bytes_turkish",
          NULL);
    sync(document, i, "merhaba dünya", 13, 13, 13);
    check(value_is(document, i, "merhaba dünya") && form_control(document, i)->changed_since_focus, "edit_typed_value", NULL);
    // Backspace over a two-byte letter: the field reports one unit fewer.
    sync(document, i, "merhaba düny", 12, 12, 12);
    sync(document, i, "merhaba dün", 11, 11, 11);
    sync(document, i, "merhaba dü", 10, 10, 10);
    sync(document, i, "merhaba d", 9, 9, 9);
    check(value_is(document, i, "merhaba d") && form_control(document, i)->caret == 9, "edit_backspace_multibyte", NULL);
    // Dotted capital I and dotless i (the Turkish pair) round-trip unchanged.
    sync(document, i, "İı", 1, 1, 1);
    control = form_control(document, i);
    check(value_is(document, i, "İı") && control->caret == 2, "edit_turkish_i_pair_caret_mid", NULL);
    // A caret inside a surrogate pair lands at the pair's start; past the end clamps.
    sync(document, i, "a😀b", 2, 0, 0);
    check(form_control(document, i)->caret == 1, "edit_caret_inside_surrogate_pair", NULL);
    sync(document, i, "a😀b", 99, 3, 1);
    control = form_control(document, i);
    check(control->caret == 6 && control->composition_start == 1 && control->composition_end == 5, "edit_clamp_and_swap", NULL);
    // Script sets the value while focused: caret to the end, composition dropped.
    form_set_value(document, i, "yeni", 4);
    control = form_control(document, i);
    check(control->caret == 4 && control->composition_start == 4 && control->composition_end == 4, "edit_script_set_value", NULL);
    check(sync(document, by_id(document, "t"), "a\nb", 3, 3, 3) == 1 && value_is(document, by_id(document, "t"), "a\nb"),
          "edit_textarea_keeps_newlines", NULL);
    uint32_t previous = form_focus(document, by_id(document, "p"));
    check(previous == i && document->focused == by_id(document, "p"), "focus_moves", NULL);
    check(form_utf16_length("aü😀", strlen("aü😀")) == 4, "utf16_length", NULL);
    // Many edits must not grow the arena per keystroke beyond the value itself.
    size_t before = document->arena->reserved_bytes;
    for (int round = 0; round < 2000; round++)
        sync(document, i, round % 2 ? "merhaba dünya merhaba dünya" : "merhaba dünya merhaba dünyaa", 20, 20, 20);
    check(document->arena->reserved_bytes == before, "edit_no_growth_per_keystroke", "arena grew during 2000 edits");
    document_destroy(document);
}

static void test_google_fixture(void)
{
    Document *document = parse_fixture(fixtures, "google-home-tr.html");
    uint32_t form = by_id(document, "tsf");
    uint32_t field = by_id(document, "mib");
    check(form != NODE_NONE && field != NODE_NONE && form_owner(document, field) == form && form_kind(document, field) == FORM_KIND_TEXT,
          "google_search_field_found", NULL);
    form_focus(document, field);
    sync(document, field, "merhaba dünya", 13, 13, 13);
    int allowed;
    uint32_t submitter = form_implicit_submitter(document, form, &allowed);
    check(allowed && submitter == by_id(document, "tsbb"), "google_enter_presses_search_button", NULL);
    FormSubmission submission;
    int status = form_build_submission(document, form, submitter, &submission);
    // The hidden sca_esv token changes per fetch; read it from the fixture.
    size_t token_length;
    const char *token = NULL;
    for (uint32_t node = 0; node < document->node_count && !token; node++) {
        size_t name_length;
        const char *name = document_attribute(document, node, "name", &name_length);
        if (name && name_length == 7 && memcmp(name, "sca_esv", 7) == 0)
            token = document_attribute(document, node, "value", &token_length);
    }
    char expected[256];
    snprintf(expected, sizeof expected, "q=merhaba+d%%C3%%BCnya&btnG=&source=hp&sca_esv=%.*s", (int)(token ? token_length : 0),
             token ? token : "");
    check(status == 0 && !submission.is_post && strcmp(submission.action, "/search") == 0 && strcmp(submission.encoded, expected) == 0,
          "google_submission", status == 0 ? submission.encoded : "failed");
    document_destroy(document);
}

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    test_kinds();
    test_values();
    test_checked_and_radio_groups();
    test_ownership_and_labels();
    test_encoding();
    test_submission();
    test_implicit_submission();
    test_editing();
    test_google_fixture();
    return check_summary("forms");
}
