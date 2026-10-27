// The JS form API and the shell-facing form calls: properties, input/change/submit
// events, preventDefault stopping a submission, form.submit()/requestSubmit()/reset(),
// focus()/blur(), taps on checkboxes, radios, labels, selects and submit buttons, the
// editing mirror firing 'input', Enter as implicit submission, and the google.com
// fixture end to end with its own inline scripts run first.
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "js_page.h"
#include "js_test_util.h"

static const char *fixtures;
static FontMetrics metrics;
static Arena *frame;

static JsTab *open_page(JsProcess *process, const char *html)
{
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse(html, strlen(html)), "test:");
    return tab;
}

static uint32_t node_by_id(JsTab *tab, const char *id)
{
    Document *document = js_tab_document(tab);
    for (uint32_t node = 0; node < document->node_count; node++) {
        size_t length;
        const char *value = document_attribute(document, node, "id", &length);
        if (document->nodes[node].kind == NODE_ELEMENT && value && length == strlen(id) && memcmp(value, id, length) == 0)
            return node;
    }
    return NODE_NONE;
}

// Taps the middle of the element's box at 400 px. Returns the href (freed here) as 1/0.
static int tap(JsTab *tab, const char *id)
{
    float box[4];
    if (!layout_find_box(js_tab_document(tab), &metrics, 400, frame, node_by_id(tab, id), box)) {
        arena_reset(frame);
        printf("  (no box for #%s)\n", id);
        return -1;
    }
    arena_reset(frame);
    uint32_t hit;
    size_t length;
    char *href = js_tab_click(tab, &metrics, frame, 400, box[0] + box[2] / 2, box[1] + box[3] / 2, &hit, &length);
    arena_reset(frame);
    if (href)
        document_release(js_tab_document(tab), href);
    return href != NULL;
}

static void type_text(JsTab *tab, const char *utf8)
{
    uint16_t units[256];
    size_t count = 0;
    const unsigned char *bytes = (const unsigned char *)utf8;
    for (size_t position = 0; bytes[position];) {
        uint32_t code_point = bytes[position];
        size_t step = 1;
        if ((code_point & 0xE0) == 0xC0) {
            code_point = ((code_point & 0x1Fu) << 6) | (bytes[position + 1] & 0x3Fu);
            step = 2;
        } else if ((code_point & 0xF0) == 0xE0) {
            code_point = ((code_point & 0x0Fu) << 12) | ((bytes[position + 1] & 0x3Fu) << 6) | (bytes[position + 2] & 0x3Fu);
            step = 3;
        }
        units[count++] = (uint16_t)code_point;
        position += step;
        // One sync per character, as a keyboard delivers them.
        js_tab_edit(tab, units, count, (uint32_t)count, (uint32_t)count, (uint32_t)count);
    }
}

// The pending submission's encoded string (and method/action) or NULL; the strings are
// copied, the page's buffers given back.
static char *take_submission(JsTab *tab, int *is_post, char *action, size_t action_size)
{
    FormSubmission submission;
    if (!js_tab_take_submission(tab, &submission))
        return NULL;
    *is_post = submission.is_post;
    snprintf(action, action_size, "%s", submission.action);
    char *encoded = strdup(submission.encoded);
    document_release(js_tab_document(tab), submission.action);
    document_release(js_tab_document(tab), submission.encoded);
    return encoded;
}

static void test_properties(JsProcess *process)
{
    JsTab *tab = open_page(process,
                           "<form id=f action=/s><input id=q name=q value=start><input id=c type=checkbox name=c checked>"
                           "<select id=s name=s><option>a<option value=bee>b</select><textarea id=t name=t>x</textarea>"
                           "<input id=n type=NUMBER><button id=b>go</button></form><div id=d></div>");
    check(evaluates_to(tab, "document.getElementById('q').value", "start"), "js_value_get", NULL);
    check(evaluates_to(tab, "var q=document.getElementById('q'); q.value='yeni'; q.value + '|' + q.defaultValue", "yeni|start"),
          "js_value_set_keeps_default", NULL);
    check(evaluates_to(tab, "q.getAttribute('value')", "start"), "js_value_set_does_not_touch_attribute", NULL);
    check(evaluates_to(tab, "[q.type, document.getElementById('c').type, document.getElementById('s').type, "
                            "document.getElementById('t').type, document.getElementById('n').type, document.getElementById('b').type].join()",
                       "text,checkbox,select-one,textarea,number,submit"),
          "js_type_strings", NULL);
    check(evaluates_to(tab, "var c=document.getElementById('c'); var before=c.checked; c.checked=false; before+','+c.checked+','+c.defaultChecked",
                       "true,false,true"),
          "js_checked", NULL);
    check(evaluates_to(tab, "var s=document.getElementById('s'); s.selectedIndex=1; s.value+','+s.options.length+','+s.options[1].selected",
                       "bee,2,true"),
          "js_select_index_value_options", NULL);
    check(evaluates_to(tab, "s.value='a'; s.selectedIndex", "0"), "js_select_value_set", NULL);
    check(evaluates_to(tab, "var f=document.getElementById('f'); f.elements.length+','+f.elements.q.value+','+(f.elements[0]===q)+','+(q.form===f)+','+f.length",
                       "6,yeni,true,true,6"),
          "js_form_elements_named", NULL);
    check(evaluates_to(tab, "document.getElementById('d').value === undefined && document.getElementById('d').form === undefined", "true"),
          "js_form_properties_undefined_on_div", NULL);
    check(evaluates_to(tab, "document.getElementById('t').value", "x"), "js_textarea_value", NULL);
    check(evaluates_to(tab, "document.getElementById('n').value='abc'; document.getElementById('n').value", ""), "js_number_sanitized", NULL);
    check(evaluates_to(tab, "q.disabled=true; var r=q.disabled+','+q.hasAttribute('disabled'); q.disabled=false; r", "true,true"),
          "js_disabled_reflects", NULL);
    check(evaluates_to(tab, "f.reset(); q.value+','+c.checked", "start,true"), "js_form_reset", NULL);
    js_tab_destroy(tab);
}

static void test_focus_and_events(JsProcess *process)
{
    JsTab *tab = open_page(process, "<form id=f><input id=q name=q><input id=r name=r></form>");
    evaluates_to(tab, "var log=[]; var q=document.getElementById('q'); var r=document.getElementById('r');"
                      "['focus','blur','input','change'].forEach(function(t){q.addEventListener(t,function(e){log.push(t+':'+e.target.id)});"
                      "r.addEventListener(t,function(e){log.push(t+':'+e.target.id)})}); 1",
                 "1");
    check(evaluates_to(tab, "q.focus(); (document.activeElement===q)+','+log.join()", "true,focus:q"), "js_focus_event_active_element", NULL);
    JsFormState state;
    js_tab_form_state(tab, &state);
    uint32_t generation = state.focus_generation;
    check(state.focused == node_by_id(tab, "q") && state.focused_kind == FORM_KIND_TEXT, "state_focused_field", NULL);
    type_text(tab, "ab");
    check(evaluates_to(tab, "q.value+'|'+log.join()", "ab|focus:q,input:q,input:q"), "edit_fires_input_per_change", NULL);
    check(evaluates_to(tab, "log=[]; r.focus(); log.join()", "change:q,blur:q,focus:r"), "blur_after_edit_fires_change", NULL);
    check(evaluates_to(tab, "log=[]; q.focus(); r.blur(); q.blur(); log.join()+'|'+(document.activeElement===document.body)",
                       "blur:r,focus:q,blur:q|true"),
          "blur_without_edit_no_change", NULL);
    js_tab_form_state(tab, &state);
    check(state.focus_generation != generation && state.focused == NODE_NONE, "state_generation_moves", NULL);
    evaluates_to(tab, "q.focus(); 1", "1");
    js_tab_form_state(tab, &state);
    generation = state.focus_generation;
    evaluates_to(tab, "q.value='from script'; 1", "1");
    js_tab_form_state(tab, &state);
    check(state.focus_generation != generation, "script_value_on_focused_field_bumps_generation", NULL);
    js_tab_destroy(tab);
}

static void test_submission_events(JsProcess *process)
{
    JsTab *tab = open_page(process, "<form id=f action=/ara method=post><input id=q name=q value='a b'>"
                                    "<input type=submit id=go name=go value=Ara></form>");
    int is_post;
    char action[256];
    evaluates_to(tab, "var f=document.getElementById('f'); var stops=true; var submits=0;"
                      "f.addEventListener('submit', function(e){submits++; if(stops) e.preventDefault();}); 1",
                 "1");
    check(tap(tab, "go") == 0 && evaluates_to(tab, "submits", "1"), "tap_submit_fires_submit_event", NULL);
    char *encoded = take_submission(tab, &is_post, action, sizeof action);
    check(encoded == NULL, "prevent_default_stops_submission", encoded);
    free(encoded);
    evaluates_to(tab, "stops=false; 1", "1");
    tap(tab, "go");
    encoded = take_submission(tab, &is_post, action, sizeof action);
    check(encoded && is_post && strcmp(action, "/ara") == 0 && strcmp(encoded, "q=a+b&go=Ara") == 0, "tap_submit_builds_submission",
          encoded);
    free(encoded);
    evaluates_to(tab, "f.submit(); 1", "1");
    encoded = take_submission(tab, &is_post, action, sizeof action);
    check(encoded && strcmp(encoded, "q=a+b") == 0 && evaluates_to(tab, "submits", "2"), "form_submit_skips_event_and_submitter", encoded);
    free(encoded);
    evaluates_to(tab, "f.requestSubmit(document.getElementById('go')); 1", "1");
    encoded = take_submission(tab, &is_post, action, sizeof action);
    check(encoded && strcmp(encoded, "q=a+b&go=Ara") == 0 && evaluates_to(tab, "submits", "3"), "request_submit_fires_event", encoded);
    free(encoded);
    evaluates_to(tab, "f.addEventListener('submit', function(){ f.requestSubmit(); }); f.requestSubmit(); 1", "1");
    check(evaluates_to(tab, "submits", "4"), "request_submit_inside_submit_ignored", NULL);
    encoded = take_submission(tab, &is_post, action, sizeof action);
    free(encoded);
    check(throws_with(tab, "f.requestSubmit(f)", "NotFoundError"), "request_submit_bad_submitter", NULL);
    js_tab_destroy(tab);
}

static void test_taps(JsProcess *process)
{
    JsTab *tab = open_page(process,
                           "<form id=f><p><input type=checkbox id=c name=c> <label id=lc for=c>Kabul</label></p>"
                           "<p><input type=radio name=r id=r1 value=1 checked> <input type=radio name=r id=r2 value=2></p>"
                           "<p><label id=lq>Ad <input id=q name=q></label></p>"
                           "<p><select id=s name=s><option>bir<option>iki</select></p>"
                           "<p><input type=reset id=reset></p></form><p id=text>metin</p>");
    evaluates_to(tab, "var c=document.getElementById('c'); var seen=[]; var block=false; var changes=0;"
                      "c.addEventListener('click', function(e){seen.push(c.checked); if(block) e.preventDefault();});"
                      "c.addEventListener('change', function(){changes++}); 1",
                 "1");
    tap(tab, "c");
    check(evaluates_to(tab, "seen.join()+'|'+c.checked+'|'+changes", "true|true|1"), "tap_checkbox_toggles_before_click", NULL);
    evaluates_to(tab, "block=true; 1", "1");
    tap(tab, "c");
    check(evaluates_to(tab, "seen.join()+'|'+c.checked+'|'+changes", "true,false|true|1"), "tap_checkbox_prevented_reverts", NULL);
    evaluates_to(tab, "block=false; 1", "1");
    tap(tab, "lc");
    check(evaluates_to(tab, "c.checked+'|'+changes", "false|2"), "tap_label_for_toggles", NULL);
    evaluates_to(tab, "var r2=document.getElementById('r2'); r2.addEventListener('click', function(e){e.preventDefault()}); 1", "1");
    tap(tab, "r2");
    check(evaluates_to(tab, "document.getElementById('r1').checked+','+r2.checked", "true,false"), "tap_radio_prevented_restores_old", NULL);
    tap(tab, "r1");
    check(evaluates_to(tab, "document.getElementById('r1').checked", "true"), "tap_checked_radio_stays", NULL);
    tap(tab, "lq");
    JsFormState state;
    js_tab_form_state(tab, &state);
    check(state.focused == node_by_id(tab, "q"), "tap_label_text_focuses_field", NULL);
    tap(tab, "text");
    js_tab_form_state(tab, &state);
    check(state.focused == NODE_NONE, "tap_text_blurs_field", NULL);
    evaluates_to(tab, "var s=document.getElementById('s'); var selectChanges=0; s.addEventListener('change', function(){selectChanges++}); 1", "1");
    tap(tab, "s");
    js_tab_form_state(tab, &state);
    uint32_t select = node_by_id(tab, "s");
    check(state.open_select == select, "tap_select_asks_for_list", NULL);
    js_tab_form_state(tab, &state);
    check(state.open_select == NODE_NONE, "open_select_is_taken_once", NULL);
    js_tab_choose_option(tab, select, 1);
    js_tab_choose_option(tab, select, 1);
    check(evaluates_to(tab, "s.value+','+selectChanges", "iki,1"), "choose_option_fires_change_once", NULL);
    tap(tab, "reset");
    check(evaluates_to(tab, "s.value+','+c.checked", "bir,false"), "tap_reset_restores", NULL);
    js_tab_destroy(tab);
}

static void test_enter(JsProcess *process)
{
    JsTab *tab = open_page(process, "<form id=f action=/one><input id=q name=q></form>"
                                    "<form id=g action=/two><input id=a name=a><input id=b name=b></form>");
    tap(tab, "q");
    type_text(tab, "merhaba");
    js_tab_enter(tab);
    int is_post;
    char action[64];
    char *encoded = take_submission(tab, &is_post, action, sizeof action);
    check(encoded && !is_post && strcmp(action, "/one") == 0 && strcmp(encoded, "q=merhaba") == 0, "enter_single_field_submits", encoded);
    free(encoded);
    tap(tab, "a");
    type_text(tab, "x");
    js_tab_enter(tab);
    encoded = take_submission(tab, &is_post, action, sizeof action);
    check(encoded == NULL, "enter_two_fields_no_button_does_nothing", encoded);
    free(encoded);
    js_tab_destroy(tab);
}

// #126: libgen.pw's Vue search box submits on keyup.enter (Vue checks event.key) and has no form; React and
// jQuery sites listen for keydown with keyCode 13. Enter in a field now sends keydown, keypress and keyup
// (KeyboardEvent, key "Enter", keyCode 13) around the implicit submission, and a keydown whose default is
// prevented stops the submission, as in other browsers.
static void test_enter_key_events(void)
{
    // KeyboardEvent comes from the prelude, which this suite's own process does not load.
    JsProcess *process = js_test_process_with_prelude(fixtures);
    JsTab *tab = open_page(process, "<input id=q><form id=f action=/one><input id=p name=p></form>");
    evaluates_to(tab, "var seen = []; var record = function (event) { seen.push(event.type + ':' + event.key + ':' + event.keyCode"
                      " + ':' + (event instanceof KeyboardEvent) + ':' + event.isTrusted + ':' + event.target.id); };"
                      "['keydown', 'keypress', 'keyup'].forEach(function (type) { document.addEventListener(type, record); }); 1", "1");
    tap(tab, "q");
    type_text(tab, "orwell");
    js_tab_enter(tab);
    check(evaluates_to(tab, "seen.join(' ')", "keydown:Enter:13:true:true:q keypress:Enter:13:true:true:q keyup:Enter:13:true:true:q"),
          "enter_dispatches_key_events", NULL);
    evaluates_to(tab, "seen = []; document.getElementById('p').addEventListener('keydown', function (event) { event.preventDefault(); }); 1", "1");
    tap(tab, "p");
    type_text(tab, "x");
    js_tab_enter(tab);
    int is_post;
    char action[64];
    char *encoded = take_submission(tab, &is_post, action, sizeof action);
    check(encoded == NULL && evaluates_to(tab, "seen.join(' ')", "keydown:Enter:13:true:true:p keyup:Enter:13:true:true:p"),
          "enter_keydown_prevented_skips_submission", encoded);
    free(encoded);
    js_tab_destroy(tab);    js_process_destroy(process);
}

static void test_google(JsProcess *process)
{
    size_t length;
    char *html = read_file(fixtures, "google-home-tr.html", &length);
    JsTab *tab = js_tab_create(process);
    js_tab_navigate(tab, html_parse(html, length), "https://www.google.com/");
    free(html);
    Document *document = js_tab_document(tab);
    size_t scripts_length;
    char *scripts = document_scripts(document, &scripts_length);
    uint32_t count = 0;
    uint32_t threw = 0;
    if (scripts) {
        memcpy(&count, scripts, 4);
        size_t at = 4;
        for (uint32_t index = 0; index < count; index++) {
            int kind = scripts[at];
            uint32_t script_length;
            memcpy(&script_length, scripts + at + 2, 4);
            at += 6;
            if (kind == 0)
                threw += (uint32_t)js_tab_run_script(tab, scripts + at, script_length, "google-inline");
            at += script_length;
        }
        document_release(document, scripts);
    }
    js_tab_dispatch_loaded(tab);
    js_tab_run_timers(tab);
    char *console = take_console(tab);
    printf("  (google: %u scripts, %u threw; console: %.300s)\n", count, threw, console);
    free(console);
    check(tap(tab, "mib") == 0, "google_tap_search_field", NULL);
    JsFormState state;
    js_tab_form_state(tab, &state);
    check(state.focused == node_by_id(tab, "mib"), "google_field_focused", NULL);
    type_text(tab, "merhaba dünya");
    js_tab_enter(tab);
    int is_post;
    char action[64];
    char *encoded = take_submission(tab, &is_post, action, sizeof action);
    size_t token_length = 0;
    const char *token = NULL;
    document = js_tab_document(tab);
    for (uint32_t node = 0; node < document->node_count && !token; node++) {
        size_t name_length;
        const char *name = document_attribute(document, node, "name", &name_length);
        if (name && name_length == 7 && memcmp(name, "sca_esv", 7) == 0)
            token = document_attribute(document, node, "value", &token_length);
    }
    char expected[256];
    snprintf(expected, sizeof expected, "q=merhaba+d%%C3%%BCnya&btnG=&source=hp&sca_esv=%.*s", (int)token_length, token ? token : "");
    check(encoded && !is_post && strcmp(action, "/search") == 0 && strcmp(encoded, expected) == 0, "google_enter_submits_search",
          encoded ? encoded : "no submission");
    free(encoded);
    js_tab_destroy(tab);
}

int main(int argc, char **argv)
{
    fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    test_font_metrics(&metrics);
    frame = arena_create(64 * 1024);
    JsProcess *process = js_process_create();
    test_properties(process);
    test_focus_and_events(process);
    test_submission_events(process);
    test_taps(process);
    test_enter(process);
    test_enter_key_events();
    test_google(process);
    js_process_destroy(process);
    arena_destroy(frame);
    return check_summary("js_forms");
}
