// CSS parsing under ASan+UBSan: fragment soup and mutated real sheets through
// css_parse_sheet / css_parse_inline, then every rule's indexes, every selector part and
// every declaration value checked to lie inside what was parsed. A crash or a broken
// invariant leaves the input in <out>/fuzz-css-crash.css.
//   fuzz_css <seconds> <seed> <out dir>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sanitizer/common_interface_defs.h>

#include "css.h"

static uint64_t state;
static const char *current_input;
static size_t current_length;
static char crash_path[1024];

static uint64_t next_random(void)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

static size_t random_below(size_t limit)
{
    return limit ? (size_t)(next_random() % limit) : 0;
}

static void save_input(void)
{
    if (!current_input)
        return;
    FILE *file = fopen(crash_path, "wb");
    if (file) {
        fwrite(current_input, 1, current_length, file);
        fclose(file);
    }
}

static void on_alarm(int signal_number)
{
    (void)signal_number;
    save_input();
    fprintf(stderr, "fuzz_css: hang, input saved\n");
    _exit(3);
}

static const char *const fragments[] = {
    "a", "div", "*", ".x", "#y", "[href]", "[a^=\"b\"]", ":first-child", ":nth-child(2n+1)", ":not(.z)", "::before", ":hover",
    " ", ">", "+", "~", ",", "{", "}", ";", ":", "!important", "! important", "color", "margin", "--v", "var(--v, 3px)", "calc(1px + 2em)",
    "red", "#fff", "rgb(1,2,3)", "0 auto", "url(x.png)", "url(", "\"", "'", "\\", "/*", "*/", "@media", "(max-width: 600px)",
    "@media screen and (min-width:1px){", "@supports", "not", "@import url(a.css);", "@font-face{src:url(a)}", "@keyframes k{from{}to{}}",
    "@layer x{", "<!--", "-->", "\n", "\t", "\0", "\xff", "\xc3\xa9", "((((", "))))", "[[[[", "]]]]", "{{{{", "}}}}", "@", "@x{y}",
};

static const char *const sheets[] = {
    "html,body{margin:0;padding:0}a:link,a:visited{color:#1a0dab}@media (max-width:600px){.nav>li+li{display:none!important}}",
    ":root{--gap:8px}.card{display:flex;gap:var(--gap,4px);width:calc(100% - 2*var(--gap))}.card::after{content:\"\\201C\"}",
    "/* reset */*,*::before,*::after{box-sizing:border-box}ul[class]{list-style:none}input:checked+label{font-weight:bold}",
};

int main(int argc, char **argv)
{
    double seconds = argc > 1 ? atof(argv[1]) : 10;
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 10) : (uint64_t)time(NULL);
    snprintf(crash_path, sizeof crash_path, "%s/fuzz-css-crash.css", argc > 3 ? argv[3] : ".");
    state = seed ? seed : 1;
    __sanitizer_set_death_callback(save_input);
    signal(SIGALRM, on_alarm);
    size_t capacity = 1 << 16;
    char *input = malloc(capacity);
    uint64_t inputs = 0;
    uint64_t rules = 0;
    uint64_t declarations = 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((double)(now.tv_sec - start.tv_sec) + (now.tv_nsec - start.tv_nsec) / 1e9 >= seconds)
            break;
        size_t length = 0;
        if (random_below(2)) {
            size_t pieces = 1 + random_below(300);
            for (size_t piece = 0; piece < pieces; piece++) {
                const char *fragment = fragments[random_below(sizeof fragments / sizeof fragments[0])];
                size_t fragment_length = fragment[0] ? strlen(fragment) : 1;  // "\0" is one NUL byte
                if (length + fragment_length >= capacity)
                    break;
                memcpy(input + length, fragment, fragment_length);
                length += fragment_length;
            }
        } else {
            const char *sheet = sheets[random_below(sizeof sheets / sizeof sheets[0])];
            length = strlen(sheet);
            memcpy(input, sheet, length);
            size_t edits = 1 + random_below(10);
            for (size_t edit = 0; edit < edits && length > 0; edit++) {
                size_t at = random_below(length);
                if (random_below(3) == 0)
                    length = at + 1;
                else
                    input[at] = (char)next_random();
            }
        }
        current_input = input;
        current_length = length;
        alarm(10);
        Arena *arena = arena_create(16 * 1024);
        CssStyle style;
        css_style_init(&style, arena);
        css_parse_sheet(&style, input, length, CSS_ORIGIN_AUTHOR);
        uint32_t first;
        uint32_t count;
        css_parse_inline(&style, input, length, &first, &count);
        alarm(0);
        for (uint32_t index = 0; index < style.rule_count; index++) {
            const CssRule *rule = &style.rules[index];
            const SelectorComplex *complex = rule->complex < style.complex_count ? &style.complexes[rule->complex] : NULL;
            int bad = !complex || rule->first_declaration + rule->declaration_count > style.declaration_count ||
                      complex->first_compound + complex->compound_count > style.compound_count || rule->media >= style.media_count;
            for (uint32_t compound = 0; !bad && compound < complex->compound_count; compound++) {
                const SelectorCompound *entry = &style.compounds[complex->first_compound + compound];
                bad = entry->first_part + entry->part_count > style.part_count;
            }
            if (bad) {
                fprintf(stderr, "fuzz_css: rule %u has indexes out of range\n", index);
                save_input();
                abort();
            }
        }
        for (uint32_t index = 0; index < style.declaration_count; index++) {
            const CssDeclaration *declaration = &style.declarations[index];
            // Touch every byte of every value: ASan reports if a value runs past its sheet copy.
            volatile char sum = 0;
            for (uint32_t byte = 0; byte < declaration->value_length; byte++)
                sum ^= declaration->value[byte];
            for (uint32_t byte = 0; byte < declaration->name_length; byte++)
                sum ^= declaration->name[byte];
            (void)sum;
        }
        rules += style.rule_count;
        declarations += style.declaration_count;
        arena_destroy(arena);
        inputs++;
    }
    printf("fuzz_css: seed %llu, %.0f s, inputs %llu, rules %llu, declarations %llu, crashes 0\n", (unsigned long long)seed, seconds,
           (unsigned long long)inputs, (unsigned long long)rules, (unsigned long long)declarations);
    current_input = NULL;
    free(input);
    return 0;
}
