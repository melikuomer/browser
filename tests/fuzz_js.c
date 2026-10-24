// Random JS DOM call sequences under ASan+UBSan (tests/fuzz.sh). Each iteration:
//   - a page: a fixture, a mutated fixture, or HTML fragment soup, navigated into a tab
//   - a program of 1..40 random statements over a pool of node variables, each statement
//     in its own try/catch so one refusal does not end the sequence: tree mutation,
//     innerHTML with soup, attributes, classList, style.display, selectors (valid and
//     not), listeners that mutate during dispatch, timers that mutate when they fire
//   - then taps hit-tested through layout, direct click dispatch, load events, timer runs
//     on a fake clock, and layout at a random width
//   - the arena's tree is checked for consistency after every step
// Tabs navigate away (ending the page with its listeners and timers) and are closed and
// replaced at random, so page teardown runs with everything attached.
//
// A sanitizer report saves the current page and program to <output>/fuzz-js-crash.txt; a
// step over 20 s saves them to fuzz-js-hang.txt and aborts.
//   fuzz_js <seconds> <seed> <fixtures dir> <output dir>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sanitizer/common_interface_defs.h>

#include "js_page.h"
#include "js_seam.h"

static char crash_path[1024];
static char hang_path[1024];
static const char *current_html;
static size_t current_html_length;
static const char *current_program;
static size_t current_program_length;

static void write_all(int file, const char *bytes, size_t length)
{
    size_t written = 0;
    while (written < length) {
        ssize_t result = write(file, bytes + written, length - written);
        if (result <= 0)
            return;
        written += (size_t)result;
    }
}

static void save_case(const char *path)
{
    int file = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (file < 0)
        return;
    write_all(file, "==== page\n", 10);
    if (current_html)
        write_all(file, current_html, current_html_length);
    write_all(file, "\n==== program\n", 14);
    if (current_program)
        write_all(file, current_program, current_program_length);
    close(file);
}

static void on_sanitizer_death(void)
{
    save_case(crash_path);
}

static void on_alarm(int signal_number)
{
    (void)signal_number;
    save_case(hang_path);
    static const char message[] = "fuzz_js: step over 20 s, case saved\n";
    write_all(2, message, sizeof message - 1);
    abort();
}

static uint64_t random_state;

static uint64_t next_random(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 7;
    random_state ^= random_state << 17;
    return random_state;
}

static size_t random_below(size_t limit)
{
    return limit ? (size_t)(next_random() % limit) : 0;
}

static const char *pick(const char *const *options, size_t count)
{
    return options[random_below(count)];
}

#define PICK(options) pick(options, sizeof(options) / sizeof((options)[0]))

// ---- text building ----------------------------------------------------------------------

typedef struct Text {
    char *bytes;
    size_t length;
    size_t capacity;
} Text;

static void text_append(Text *text, const char *bytes, size_t length)
{
    if (text->length + length + 1 > text->capacity) {
        size_t capacity = text->capacity ? text->capacity : 4096;
        while (capacity < text->length + length + 1)
            capacity *= 2;
        text->bytes = realloc(text->bytes, capacity);
        text->capacity = capacity;
    }
    memcpy(text->bytes + text->length, bytes, length);
    text->length += length;
    text->bytes[text->length] = 0;
}

static void text_add(Text *text, const char *string)
{
    text_append(text, string, strlen(string));
}

static void text_format(Text *text, const char *format, ...) __attribute__((format(printf, 2, 3)));

#include <stdarg.h>
static void text_format(Text *text, const char *format, ...)
{
    char line[2048];
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    if (written > 0)
        text_append(text, line, (size_t)written < sizeof line ? (size_t)written : sizeof line - 1);
}

// A JS single-quoted string literal of arbitrary bytes: printable ASCII as is, the rest
// as \xHH (so bad UTF-8 and NULs reach the bindings as code units, not as syntax errors).
static void text_add_js_string(Text *text, const char *bytes, size_t length)
{
    text_add(text, "'");
    for (size_t index = 0; index < length; index++) {
        unsigned char character = (unsigned char)bytes[index];
        if (character >= 0x20 && character < 0x7F && character != '\'' && character != '\\') {
            char single = (char)character;
            text_append(text, &single, 1);
        } else {
            text_format(text, "\\x%02x", character);
        }
    }
    text_add(text, "'");
}

// ---- pages ----------------------------------------------------------------------------

static const char *const fragments[] = {
    "<div>", "</div>", "<p>", "</p>", "<span class=a>", "</span>", "<ul><li>one<li>two</ul>", "<b>", "</b>", "<i>",
    "<a href=/x>link</a>", "<a href=#frag>", "</a>", "<button id=b>Press</button>", "<table><tr><td>a<td>b</table>",
    "<pre>\n  pre\ttext\n</pre>", "<script>var x = 1;</script>", "<style>p{}</style>", "<!-- c -->", "&amp;&lt;&#x1F600;",
    "<img alt=pic>", "<input value=v>", "<br>", "<hr>", "<h1>Head</h1>", "<title>T</title>", "<template><p>t</p></template>",
    "text ", "\xF0\x9F\x98\x80", "<x-custom data-k=v>", "</x-custom>", "<div id=main class='a b'>", "<li class=item>",
    "<select><option>o</select>", "<textarea>t</textarea>", "<p hidden>h</p>", "\xff\xfe", "<svg><path/></svg>",
    "<form action=/s id=f>", "</form>", "<input name=q value='a b'>", "<input type=checkbox name=c checked>",
    "<input type=radio name=r><input type=radio name=r checked>", "<input type=submit name=go value=Ara>", "<input type=reset>",
    "<button>Go</button>", "<select name=s multiple><option selected>a<option>b</select>", "<label for=q>L</label>",
    "<input form=f name=o>", "<textarea name=t>x\ny</textarea>", "<input type=password name=p>",
};

// Form statements (milestone 5) and web-API statements (milestone 5.1); each %zu is a
// pick() seed.
static const char *const form_statements[] = {
    "location.hash = 'h%zu';", "history.pushState({n: 1}, '', '?p=%zu');", "history.replaceState(null, '', '#r%zu');",
    "localStorage.setItem('k%zu', 'v'); sink += localStorage.length;", "sessionStorage['s%zu'] = 1; delete sessionStorage.x;",
    "var id = requestAnimationFrame(function () { pick(%zu).id = 'f'; }); if (sink & 1) cancelAnimationFrame(id);",
    "new MutationObserver(function (r) { sink += r.length; }).observe(pick(%zu), {childList: true, attributes: true, subtree: true, characterData: true});",
    "new IntersectionObserver(function (e) { sink += e.length; }).observe(pick(%zu));",
    "sink += new URL('../a?b=' + %zu, location.href).searchParams.get('b').length;",
    "sink += atob(btoa('x%zu')).length + String(getComputedStyle(pick(1)).display).length;",
    "queueMicrotask(function () { pick(%zu).remove(); });", "scrollTo(0, %zu);", "sink += performance.now() > 0 ? 1 : 0;",
    "location.href = '/next%zu';",
    "pick(%zu).value = 'x\\u00fc\\n';", "sink += String(pick(%zu).value).length;", "var e = pick(%zu); e.checked = !e.checked;",
    "pick(%zu).focus();", "pick(%zu).blur();", "var f = pick(%zu).form; if (f) f.submit();",
    "var f = pick(%zu); if (f.requestSubmit) f.requestSubmit();", "var f = pick(%zu); if (f.reset) f.reset();",
    "pick(%zu).selectedIndex = 1;", "sink += (pick(%zu).elements || []).length;",
    "pick(%zu).addEventListener('submit', function (e) { e.preventDefault(); });",
    "pick(%zu).addEventListener('input', function (e) { sink++; e.target.value = 'r'; });",
    "pick(%zu).addEventListener('change', function () { var f = document.querySelector('form'); if (f) f.requestSubmit(); });",
    "sink += document.activeElement === pick(%zu) ? 1 : 0;", "pick(%zu).defaultValue = 'd';", "pick(%zu).disabled = true;",
    "var o = pick(%zu).options; if (o && o[0]) o[0].selected = true;",
};

static void generate_soup(Text *text, size_t pieces)
{
    for (size_t index = 0; index < pieces; index++)
        text_add(text, PICK(fragments));
}

static void generate_page(Text *text, char *const *fixtures, const size_t *fixture_lengths, size_t fixture_count)
{
    text->length = 0;
    size_t kind = random_below(3);
    if (kind == 0) {
        generate_soup(text, 1 + random_below(60));
        return;
    }
    size_t which = random_below(fixture_count);
    text_append(text, fixtures[which], fixture_lengths[which]);
    if (kind == 2) {
        size_t edits = 1 + random_below(8);
        for (size_t edit = 0; edit < edits && text->length > 0; edit++) {
            size_t at = random_below(text->length);
            text->bytes[at] = (char)next_random();
        }
    }
}

// ---- programs -------------------------------------------------------------------------

#define POOL 8

static const char *const tags[] = { "div", "p", "span", "li", "ul", "a", "b", "button", "pre", "x-thing", "table", "td", "h2", "img" };
static const char *const attributes[] = { "id", "class", "href", "hidden", "data-x", "title", "style", "src", "alt", "value", "a b", "" };
static const char *const values[] = { "", "main", "a", "a b", "/next", "#frag", "x\"y", "<b>", "javascript:alert(1)", "item done" };
static const char *const tokens[] = { "a", "b", "item", "done", "", "a b", "x\ty", "finished" };
static const char *const selectors[] = {
    "*", "div", "p", "#main", ".a", ".item.done", "[href]", "[id=main]", "[data-x='1']", "div p", "div > p", "ul>li",
    "body *", "h1, p, li", "a:hover", "p + p", "[a~=b]", "", ",", "#", "div >", "li.item > b", "* > * > *",
    "html body div div div p", "x-thing", "[class=\"a b\"]",
};

static void add_selector(Text *text)
{
    const char *selector = PICK(selectors);
    text_add_js_string(text, selector, strlen(selector));
}

static void node_expression(Text *text)
{
    switch (random_below(8)) {
    case 0:
        text_add(text, "document.body");
        break;
    case 1:
        text_add(text, "document.documentElement");
        break;
    case 2:
        text_format(text, "pick(%zu)", random_below(1000));
        break;
    case 3:
        text_format(text, "n[%zu]", random_below(POOL));
        break;
    case 4:
        text_format(text, "(n[%zu] && n[%zu].parentNode)", random_below(POOL), random_below(POOL));
        break;
    case 5:
        text_format(text, "(n[%zu] && n[%zu].firstChild)", random_below(POOL), random_below(POOL));
        break;
    case 6:
        text_add(text, "document");
        break;
    default:
        text_add(text, "document.querySelector(");
        add_selector(text);
        text_add(text, ")");
        break;
    }
}

// One statement that changes or reads the DOM. depth bounds nesting of listener and
// timer bodies, which are themselves statements.
static void statement(Text *text, int depth)
{
    if (random_below(5) == 0) {
        text_format(text, PICK(form_statements), random_below(1000));
        return;
    }
    size_t slot = random_below(POOL);
    switch (random_below(depth > 0 ? 22 : 24)) {
    case 0:
        text_format(text, "n[%zu] = document.createElement('%s');", slot, PICK(tags));
        break;
    case 1: {
        const char *value = PICK(values);
        text_format(text, "n[%zu] = document.createTextNode(", slot);
        text_add_js_string(text, value, strlen(value));
        text_add(text, ");");
        break;
    }
    case 2:
        text_format(text, "n[%zu] = ", slot);
        node_expression(text);
        text_add(text, ";");
        break;
    case 3:
        node_expression(text);
        text_format(text, ".appendChild(n[%zu]);", random_below(POOL));
        break;
    case 4:
        node_expression(text);
        text_format(text, ".insertBefore(n[%zu], n[%zu]);", random_below(POOL), random_below(POOL));
        break;
    case 5:
        node_expression(text);
        text_format(text, ".removeChild(n[%zu]);", random_below(POOL));
        break;
    case 6:
        text_format(text, "n[%zu].remove();", slot);
        break;
    case 7: {
        Text soup = {0};
        generate_soup(&soup, random_below(12));
        node_expression(text);
        text_add(text, ".innerHTML = ");
        text_add_js_string(text, soup.bytes ? soup.bytes : "", soup.length);
        text_add(text, ";");
        free(soup.bytes);
        break;
    }
    case 8: {
        const char *value = PICK(values);
        node_expression(text);
        text_add(text, ".textContent = ");
        text_add_js_string(text, value, strlen(value));
        text_add(text, ";");
        break;
    }
    case 9:
        text_add(text, "sink += String(");
        node_expression(text);
        text_add(text, random_below(2) ? ".textContent).length;" : ".innerHTML).length;");
        break;
    case 10: {
        const char *name = PICK(attributes);
        const char *value = PICK(values);
        node_expression(text);
        text_add(text, ".setAttribute(");
        text_add_js_string(text, name, strlen(name));
        text_add(text, ", ");
        text_add_js_string(text, value, strlen(value));
        text_add(text, ");");
        break;
    }
    case 11: {
        const char *name = PICK(attributes);
        node_expression(text);
        text_add(text, random_below(2) ? ".removeAttribute(" : ".getAttribute(");
        text_add_js_string(text, name, strlen(name));
        text_add(text, ");");
        break;
    }
    case 12: {
        static const char *const methods[] = { "add", "remove", "toggle", "contains" };
        const char *token = PICK(tokens);
        node_expression(text);
        text_format(text, ".classList.%s(", PICK(methods));
        text_add_js_string(text, token, strlen(token));
        text_add(text, ");");
        break;
    }
    case 13:
        node_expression(text);
        text_add(text, random_below(2) ? ".style.display = 'none';" : ".style.display = '';");
        break;
    case 14:
        text_add(text, "sink += document.querySelectorAll(");
        add_selector(text);
        text_add(text, ").length;");
        break;
    case 15:
        node_expression(text);
        text_add(text, ".querySelector(");
        add_selector(text);
        text_add(text, ");");
        break;
    case 16:
        node_expression(text);
        text_format(text, ".id = '%s';", PICK(tokens));
        break;
    case 17: {
        const char *value = PICK(values);
        text_add(text, "document.title = ");
        text_add_js_string(text, value, strlen(value));
        text_add(text, ";");
        break;
    }
    case 18:
        text_format(text, "sink += (n[%zu] ? n[%zu].children.length + n[%zu].childNodes.length : 0);", slot, slot, slot);
        break;
    case 19:
        text_format(text, "if (n[%zu]) n[%zu].className = '%s';", slot, slot, PICK(tokens));
        break;
    case 20:
        text_format(text, "sink += document.getElementById('%s') ? 1 : 0;", PICK(tokens));
        break;
    case 21:
        text_format(text, "clearTimeout(%zu); clearInterval(%zu);", random_below(20), random_below(20));
        break;
    case 22: {
        // A listener whose body mutates while the event is being dispatched.
        node_expression(text);
        text_add(text, random_below(2) ? ".addEventListener('click', function (e) { try { " : ".addEventListener('click', function (e) { try { e.target.remove(); ");
        statement(text, depth + 1);
        if (random_below(3) == 0)
            text_add(text, " e.preventDefault();");
        if (random_below(4) == 0)
            text_add(text, " e.stopPropagation();");
        text_format(text, " } catch (x) {} }, %s);", random_below(2) ? "true" : "{once: true}");
        break;
    }
    default: {
        text_add(text, random_below(3) ? "setTimeout(function () { try { " : "setInterval(function () { try { ");
        statement(text, depth + 1);
        text_format(text, " } catch (x) {} }, %zu);", random_below(50));
        break;
    }
    }
}

static void generate_program(Text *text)
{
    text->length = 0;
    text_add(text, "var n = globalThis.n || (globalThis.n = []); var sink = 0;"
                   "function pick(r) { var all = document.querySelectorAll('*'); return all.length ? all[r % all.length] : document.body; }\n");
    size_t count = 1 + random_below(40);
    for (size_t index = 0; index < count; index++) {
        text_add(text, "try { ");
        statement(text, 0);
        text_add(text, " } catch (e) {}\n");
    }
}

// ---- checks ---------------------------------------------------------------------------

static void check_tree(const Document *document, const char *step)
{
    for (uint32_t node = 0; node < document->node_count; node++) {
        const Node *current = &document->nodes[node];
        uint32_t previous = NODE_NONE;
        uint32_t steps = 0;
        for (uint32_t child = current->first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            if (child >= document->node_count || document->nodes[child].parent != node || document->nodes[child].previous_sibling != previous ||
                ++steps > document->node_count) {
                fprintf(stderr, "fuzz_js: inconsistent tree after %s at node %u child %u\n", step, node, child);
                save_case(crash_path);
                abort();
            }
            previous = child;
        }
        if (current->last_child != previous) {
            fprintf(stderr, "fuzz_js: last_child wrong after %s at node %u\n", step, node);
            save_case(crash_path);
            abort();
        }
        uint32_t depth = 0;
        for (uint32_t ancestor = current->parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
            if (++depth > DOM_MAXIMUM_DEPTH + 2) {
                fprintf(stderr, "fuzz_js: node %u deeper than the cap (or a cycle) after %s\n", node, step);
                save_case(crash_path);
                abort();
            }
        }
    }
}

static int64_t fake_now;

static int64_t fake_clock(void *opaque)
{
    (void)opaque;
    return fake_now;
}

static char *read_file(const char *directory, const char *name, size_t *length)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", directory, name);
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    size_t got = fread(bytes, 1, (size_t)size, file);
    fclose(file);
    bytes[got] = 0;
    *length = got;
    return bytes;
}

int main(int argument_count, char **arguments)
{
    if (argument_count < 5) {
        fprintf(stderr, "usage: fuzz_js <seconds> <seed> <fixtures dir> <output dir>\n");
        return 2;
    }
    double seconds = atof(arguments[1]);
    uint64_t seed = strtoull(arguments[2], NULL, 10);
    random_state = seed ? seed : 1;
    snprintf(crash_path, sizeof crash_path, "%s/fuzz-js-crash.txt", arguments[4]);
    snprintf(hang_path, sizeof hang_path, "%s/fuzz-js-hang.txt", arguments[4]);
    __sanitizer_set_death_callback(on_sanitizer_death);
    signal(SIGALRM, on_alarm);

    static const char *const fixture_names[] = { "dom_page.html", "demo.html", "example.com.html", "hostile.html" };
    char *fixtures[4];
    size_t fixture_lengths[4];
    for (int index = 0; index < 4; index++) {
        fixtures[index] = read_file(arguments[3], fixture_names[index], &fixture_lengths[index]);
        if (!fixtures[index]) {
            fprintf(stderr, "fuzz_js: fixture %s missing\n", fixture_names[index]);
            return 2;
        }
    }
    FontMetrics metrics;
    memset(&metrics, 0, sizeof metrics);
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            metrics.advance[face][code_point] = 0.3f + 0.4f * (float)((code_point * 7 + face) % 5) / 4.0f;
        metrics.fallback_advance[face] = 0.55f;
    }
    metrics.wide_advance = 1.0f;

    JsProcess *process = js_process_create();
    // The web-globals prelude, as the app runs pages (src/js/prelude.js from the fixtures dir).
    char prelude_directory[1024];
    snprintf(prelude_directory, sizeof prelude_directory, "%s/../../src/js", arguments[3]);
    size_t prelude_length;
    char *prelude = read_file(prelude_directory, "prelude.js", &prelude_length);
    if (!prelude || js_process_set_prelude(process, prelude, prelude_length) != 0) {
        fprintf(stderr, "fuzz_js: prelude missing or does not compile\n");
        return 2;
    }
    free(prelude);
    static const char *const module_names[] = {"url", "observers"};
    for (size_t index = 0; index < 2; index++) {
        char file_name[32];
        snprintf(file_name, sizeof file_name, "%s.js", module_names[index]);
        char *module = read_file(prelude_directory, file_name, &prelude_length);
        if (!module || js_process_add_module(process, module_names[index], module, prelude_length) != 0) {
            fprintf(stderr, "fuzz_js: prelude module %s missing\n", file_name);
            return 2;
        }
        free(module);
    }
    js_process_set_clock(process, fake_clock, NULL);
    // Generated programs have no loops, so a budget overrun means something is wrong; the
    // budgets still have to hold for listeners and timers that hit the depth cap.
    js_process_set_time_budget_ms(process, 2000);
    Arena *frame = arena_create(256 * 1024);
    JsTab *tab = js_tab_create(process);
    Text page = {0};
    Text program = {0};
    uint64_t iterations = 0;
    uint64_t statements_bytes = 0;
    uint64_t navigations = 0;
    uint64_t tabs_closed = 0;
    uint64_t taps = 0;
    uint64_t form_actions = 0;
    uint64_t submissions = 0;
    uint64_t timer_runs = 0;
    uint64_t exceptions = 0;
    uint64_t programs = 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double elapsed = (double)(now.tv_sec - start.tv_sec) + (double)(now.tv_nsec - start.tv_nsec) / 1e9;
        if (elapsed >= seconds)
            break;
        alarm(20);
        if (iterations == 0 || random_below(3) == 0) {
            generate_page(&page, fixtures, fixture_lengths, 4);
            current_html = page.bytes;
            current_html_length = page.length;
            js_tab_navigate(tab, html_parse(page.bytes, page.length), "https://fuzz.example/");
            navigations++;
            check_tree(js_tab_document(tab), "navigate");
        }
        generate_program(&program);
        current_program = program.bytes;
        current_program_length = program.length;
        statements_bytes += program.length;
        JsResult result = js_tab_evaluate(tab, program.bytes, program.length, "fuzz");
        exceptions += (uint64_t)result.is_exception;
        js_result_free(&result);
        check_tree(js_tab_document(tab), "program");

        size_t actions = random_below(12);
        for (size_t action = 0; action < actions; action++) {
            switch (random_below(10)) {
            case 5: {
                static const uint16_t pool[] = {'a', ' ', 0x00FC, 0x0131, 0xD83D, 0xDE00, 0xDC00, '\n'};
                uint16_t units[32];
                size_t count = random_below(32);
                for (size_t index = 0; index < count; index++)
                    units[index] = pool[random_below(sizeof pool / sizeof pool[0])];
                js_tab_edit(tab, units, count, (uint32_t)random_below(40), (uint32_t)random_below(40), (uint32_t)random_below(40));
                form_actions++;
                break;
            }
            case 6:
                js_tab_enter(tab);
                form_actions++;
                break;
            case 7: {
                JsFormState state;
                js_tab_form_state(tab, &state);
                const Document *document = js_tab_document(tab);
                js_tab_choose_option(tab, state.open_select != NODE_NONE ? state.open_select : (uint32_t)random_below(document->node_count),
                                     (int32_t)random_below(4) - 1);
                form_actions++;
                break;
            }
            case 8: {
                FormSubmission submission;
                if (js_tab_take_submission(tab, &submission)) {
                    document_release(js_tab_document(tab), submission.action);
                    document_release(js_tab_document(tab), submission.encoded);
                    submissions++;
                }
                break;
            }
            case 9: {
                js_tab_blur(tab);
                JsPageRequests requests;
                if (js_tab_take_requests(tab, &requests))
                    js_page_requests_free(&requests);
                js_tab_set_viewport(tab, 412, 700, 0, (float)random_below(4000));
                js_tab_run_frame(tab, &metrics, frame, 412, (double)fake_now);
                arena_reset(frame);
                form_actions++;
                break;
            }
            case 0: {
                uint32_t hit;
                size_t href_length;
                float width = (float)(50 + random_below(1200));
                char *href = js_tab_click(tab, &metrics, frame, width, (float)random_below((size_t)width), (float)random_below(3000), &hit,
                                          &href_length);
                arena_reset(frame);
                if (href)
                    document_release(js_tab_document(tab), href);
                taps++;
                break;
            }
            case 1: {
                const Document *document = js_tab_document(tab);
                js_tab_dispatch_click(tab, (uint32_t)random_below(document->node_count));
                break;
            }
            case 2:
                fake_now += (int64_t)random_below(60);
                js_tab_run_timers(tab);
                timer_runs++;
                break;
            case 3:
                js_tab_dispatch_loaded(tab);
                break;
            default: {
                size_t list_length;
                char *list = layout_document(js_tab_document(tab), &metrics, (float)(1 + random_below(2000)), frame, &list_length);
                if (!list) {
                    fprintf(stderr, "fuzz_js: layout returned NULL\n");
                    save_case(crash_path);
                    abort();
                }
                arena_reset(frame);
                break;
            }
            }
            check_tree(js_tab_document(tab), "action");
        }
        js_tab_take_dirty(tab);
        size_t console_length;
        js_tab_console(tab, &console_length);
        js_tab_clear_console(tab);
        if (random_below(25) == 0) {
            // Close with everything attached; the next iteration navigates the new tab.
            js_tab_destroy(tab);
            tab = js_tab_create(process);
            tabs_closed++;
            iterations = 0;
        }
        alarm(0);
        iterations++;
        programs++;
    }
    printf("fuzz_js: programs %llu, ", (unsigned long long)programs);
    printf("seed %llu, %.0f s, navigations %llu, tabs closed %llu, program bytes %llu, programs that threw past their "
           "try/catch %llu, taps %llu, timer runs %llu, form actions %llu, submissions taken %llu, crashes 0\n",
           (unsigned long long)seed, seconds, (unsigned long long)navigations, (unsigned long long)tabs_closed,
           (unsigned long long)statements_bytes, (unsigned long long)exceptions, (unsigned long long)taps, (unsigned long long)timer_runs,
           (unsigned long long)form_actions, (unsigned long long)submissions);
    js_tab_destroy(tab);
    js_process_destroy(process);
    arena_destroy(frame);
    // The death callback must not write buffers freed here (LeakSanitizer runs at exit).
    current_html = NULL;
    current_program = NULL;
    free(page.bytes);
    free(program.bytes);
    for (int index = 0; index < 4; index++)
        free(fixtures[index]);
    return 0;
}
