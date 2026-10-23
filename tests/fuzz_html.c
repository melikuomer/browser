// Random-input fuzzer for the tokenizer, tree builder and layout, meant to run under
// ASan+UBSan (tests/fuzz.sh builds it with gcc). No libFuzzer: gcc does not ship it, so
// this is a plain loop with three input generators:
//   bytes     uniformly random bytes, 0..4 KB
//   soup      random concatenations of HTML fragments that reach the deep states (raw
//             text, comments, references, table and list implied ends, deep nesting)
//   mutation  a fixture (tests/fixtures/*.html) with random byte flips, inserts, cuts
// Every input is parsed, checked for tree consistency, and laid out at a random width.
//
// A crash leaves the input in out/fuzz-crash.bin (the sanitizer death callback writes it);
// a single input taking over 10 s leaves it in out/fuzz-hang.bin and aborts.
//   fuzz_html <seconds> <seed> <fixtures dir> <output dir>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sanitizer/common_interface_defs.h>

#include "dom.h"
#include "form.h"
#include "image.h"
#include "layout.h"

static const char *current_input;
static size_t current_length;
static char crash_path[1024];
static char hang_path[1024];

static void save_input(const char *path)
{
    int file = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (file < 0)
        return;
    size_t written = 0;
    while (written < current_length) {
        ssize_t result = write(file, current_input + written, current_length - written);
        if (result <= 0)
            break;
        written += (size_t)result;
    }
    close(file);
}

static void on_sanitizer_death(void)
{
    save_input(crash_path);
}

static void on_alarm(int signal_number)
{
    (void)signal_number;
    save_input(hang_path);
    static const char message[] = "fuzz: input took over 10 s, saved, aborting\n";
    ssize_t ignored = write(2, message, sizeof message - 1);
    (void)ignored;
    abort();
}

// xorshift64*: reproducible from the seed, no libc state.
static uint64_t random_state;

static uint64_t next_random(void)
{
    random_state ^= random_state >> 12;
    random_state ^= random_state << 25;
    random_state ^= random_state >> 27;
    return random_state * 2685821657736338717ull;
}

static size_t random_below(size_t limit)
{
    return limit ? (size_t)(next_random() % limit) : 0;
}

static const char *const fragments[] = {
    "<", ">", "</", "/>", "<!--", "-->", "--!>", "<!-->", "<!DOCTYPE html>", "<?x?>", "<![CDATA[", "]]>",
    "<p>", "</p>", "<div>", "</div>", "<span>", "</span>", "<b>", "</b>", "<i>", "</i>", "<a href=x>", "</a>",
    "<a href='", "<ul>", "<ol start=-2147483648>", "<li>", "</li>", "</ul>", "<dl><dt>", "<dd>", "<table>", "<tr>",
    "<td>", "<th>", "</table>", "<tbody>", "<select><option>", "<optgroup>", "<pre>\n", "</pre>", "<code>", "<br>",
    "</br>", "<hr>", "<img alt=", "<img src=x>", "<input type=hidden>", "<input value=", "<textarea>", "</textarea>",
    "<title>", "</title>", "<script>", "</script>", "<style>", "</style>", "<plaintext>", "<template>", "</template>",
    "<svg>", "<path/>", "</svg>", "<h1>", "<h2>", "</h3>", "<blockquote>", "<base href=", "<html>", "<head>", "<body>",
    "</body>", "</html>", "<noscript>", "&amp;", "&lt", "&#", "&#x", "&#0;", "&#x10FFFF;", "&#xD800;", "&#150;",
    "&copy", "&mdash;", "&nbsp;", "&", ";", "\"", "'", "=", " ", "\t", "\n", "\r", "\r\n", "\0", "\xff", "\xc3",
    "\xe2\x80", "\xf0\x9f\x98\x80", "\xe4\xbd\xa0", "text", "longwordlongwordlongwordlongwordlongword", "<custom-el x>",
    "</custom-el>", "<image>", "<p hidden>", "<a name=n>",
    // Forms (milestone 5): every control kind, ownership by form=, labels, odd sizes.
    "<form action=/s method=post id=f>", "<form>", "</form>", "<input name=q value='a b'>", "<input type=checkbox name=c checked>",
    "<input type=radio name=r>", "<input type=radio name=r checked>", "<input type=submit name=go value=Ara>", "<input type=reset>",
    "<input type=password value=\xc5\x9f>", "<input type=number value=1e5>", "<input type=file>", "<input form=f name=o>",
    "<input size=0>", "<input size=99999999>", "<textarea rows=0 cols=-3>", "<textarea rows=999>", "<select multiple>",
    "<select name=s>", "</select>", "<option selected>", "<option disabled value=v>", "<optgroup disabled>", "<button>",
    "</button>", "<button type=reset>", "<label for=q>", "<label>", "</label>", "<fieldset disabled>", "</fieldset>",
    "<datalist>", "<input placeholder=\xe4\xbd\xa0>", "<input maxlength=3>", "<input type=hidden name=_charset_>",
    // Images (milestone 6): sizes, srcset edge cases, data URLs.
    "<img src=a.png width=100 height=50>", "<img srcset='a.png 1x, b.png 2x' src=c.png>", "<img srcset='s 480w, l 1200w'>",
    "<img srcset=',,, ,'>", "<img src='data:image/png;base64,iVBOR,w0= 2x'>", "<img width=99999999 height=0>", "<img height=7>",
    "<img srcset='a.png 0x, b.png -1x, c.png NaNx, d.png 1e308x'>", "<img src>", "<img width=50%>",
};

static uint64_t form_controls_touched;
static uint64_t images_seen;
static uint64_t form_submissions;

// Random operations on every control and form of a parsed document, then layout again
// with something focused. A submission must only ever contain urlencoded bytes.
static void exercise_forms(Document *document, float width, const FontMetrics *metrics, Arena *frame)
{
    static const uint16_t unit_pool[] = {'a', ' ', '\n', '\r', 0x00FC, 0x0131, 0x0130, 0x4F60, 0xD83D, 0xDE00, 0xDC00, 0xD800, 0, 0xFFFF};
    uint32_t node_count = document->node_count;
    for (uint32_t node = 0; node < node_count; node++) {
        FormKind kind = form_kind(document, node);
        if (kind == FORM_KIND_NONE)
            continue;
        form_controls_touched++;
        switch (random_below(6)) {
        case 0: {
            char value[64];
            size_t length = random_below(sizeof value);
            for (size_t index = 0; index < length; index++)
                value[index] = (char)random_below(256);
            form_set_value(document, node, value, length);
            break;
        }
        case 1: {
            uint16_t units[48];
            size_t count = random_below(48);
            for (size_t index = 0; index < count; index++)
                units[index] = unit_pool[random_below(sizeof unit_pool / sizeof unit_pool[0])];
            form_focus(document, node);
            form_edit_sync(document, node, units, count, (uint32_t)random_below(64), (uint32_t)random_below(64), (uint32_t)random_below(64));
            break;
        }
        case 2:
            form_set_checked(document, node, (int)random_below(2));
            break;
        case 3:
            form_set_select_index(document, node, (int32_t)random_below(8) - 2);
            break;
        case 4:
            form_focus(document, node);
            break;
        default: {
            size_t length;
            form_value(document, node, &length);
            break;
        }
        }
    }
    for (uint32_t node = 0; node < node_count; node++) {
        if (document->nodes[node].kind != NODE_ELEMENT || document->nodes[node].tag != TAG_FORM)
            continue;
        int allowed;
        uint32_t submitter = form_implicit_submitter(document, node, &allowed);
        FormSubmission submission;
        if (form_build_submission(document, node, random_below(2) ? submitter : NODE_NONE, &submission) == 0) {
            form_submissions++;
            for (size_t index = 0; index < submission.encoded_length; index++) {
                char byte = submission.encoded[index];
                int allowed_byte = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
                                   byte == '*' || byte == '-' || byte == '.' || byte == '_' || byte == '+' || byte == '%' ||
                                   byte == '&' || byte == '=';
                if (!allowed_byte) {
                    fprintf(stderr, "fuzz: submission byte 0x%02x is not urlencoded\n", (unsigned char)byte);
                    abort();
                }
            }
            document_release(document, submission.action);
            document_release(document, submission.encoded);
        }
        if (random_below(4) == 0)
            form_reset(document, node);
    }
    // Images: collect, find the boxes, request at a random viewport, then answer each
    // request with pixels, a break, or nothing, and lay out again.
    image_set_decoded_cap(document, random_below(4) * 4096);
    image_collect(document, width);
    if (document->image_count) {
        float *tops = malloc(document->image_count * 2 * sizeof *tops);
        layout_image_boxes(document, metrics, width, frame, tops, tops + document->image_count);
        arena_reset(frame);
        image_update_boxes(document, tops, tops + document->image_count, document->image_count);
        free(tops);
        float viewport_top = (float)random_below(5000);
        image_set_viewport(document, viewport_top, viewport_top + 1 + (float)random_below(2000));
        ImageRequest requests[16];
        uint32_t count = image_requests(document, width, requests, 16);
        for (uint32_t index = 0; index < count; index++) {
            if (requests[index].source_offset + requests[index].source_length > document->string_length) {
                fprintf(stderr, "fuzz: image request source outside the string pool\n");
                abort();
            }
            size_t answer = random_below(3);
            if (answer == 0) {
                DecodedImage decoded;
                decoded.width = 1 + (uint32_t)random_below(64);
                decoded.height = 1 + (uint32_t)random_below(64);
                decoded.natural_width = decoded.width * (1 + (uint32_t)random_below(3));
                decoded.natural_height = decoded.height;
                decoded.pixels = calloc((size_t)decoded.width * decoded.height, 4);
                image_install(document, requests[index].index, &decoded);
            } else if (answer == 1) {
                image_mark_broken(document, requests[index].index);
            }
        }
        uint32_t evicted[8];
        while (image_take_evicted(document, evicted, 8) == 8) {
        }
        images_seen += document->image_count;
    }
    size_t list_length;
    if (!layout_document(document, metrics, width, frame, &list_length)) {
        fprintf(stderr, "fuzz: layout after form edits returned NULL\n");
        abort();
    }
    arena_reset(frame);
    if (document->focused != NODE_NONE) {
        float box[4];
        layout_find_box(document, metrics, width, frame, document->focused, box);
        arena_reset(frame);
    }
}

static size_t generate_soup(char *output, size_t capacity)
{
    size_t length = 0;
    size_t pieces = 1 + random_below(400);
    for (size_t piece = 0; piece < pieces; piece++) {
        if (random_below(50) == 0) {
            // A burst of nesting, sometimes past the depth cap.
            size_t levels = random_below(2000);
            const char *open = random_below(2) ? "<div>" : "<b>";
            size_t open_length = strlen(open);
            for (size_t level = 0; level < levels && length + open_length < capacity; level++) {
                memcpy(output + length, open, open_length);
                length += open_length;
            }
            continue;
        }
        if (random_below(10) == 0) {
            if (length + 1 < capacity) {
                output[length] = (char)random_below(256);
                length++;
            }
            continue;
        }
        const char *fragment = fragments[random_below(sizeof fragments / sizeof fragments[0])];
        // "\0" as a C string is empty; give it its byte.
        size_t fragment_length = fragment[0] ? strlen(fragment) : 1;
        if (length + fragment_length >= capacity)
            break;
        memcpy(output + length, fragment, fragment_length);
        length += fragment_length;
    }
    return length;
}

static size_t generate_bytes(char *output, size_t capacity)
{
    size_t length = random_below(4096);
    if (length > capacity)
        length = capacity;
    for (size_t index = 0; index < length; index++)
        output[index] = (char)random_below(256);
    return length;
}

static size_t generate_mutation(char *output, size_t capacity, const char *seed_input, size_t seed_length)
{
    size_t start = random_below(seed_length);
    size_t length = random_below(seed_length - start + 1);
    if (length > capacity / 2)
        length = capacity / 2;
    memcpy(output, seed_input + start, length);
    size_t mutations = 1 + random_below(32);
    for (size_t mutation = 0; mutation < mutations && length > 0; mutation++) {
        size_t position = random_below(length);
        switch (random_below(3)) {
        case 0:
            output[position] = (char)random_below(256);
            break;
        case 1:
            if (length + 1 < capacity) {
                memmove(output + position + 1, output + position, length - position);
                output[position] = "<>&\"'/=!-;#\n"[random_below(12)];
                length++;
            }
            break;
        default:
            memmove(output + position, output + position + 1, length - position - 1);
            length--;
            break;
        }
    }
    return length;
}

static char *read_file(const char *path, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    char *bytes = malloc((size_t)size + 1);
    if (bytes && fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    *length = (size_t)size;
    return bytes;
}

// Parent, child and sibling links agree, and depth stays within the cap. Aborts (and so
// saves the input) on the first violation.
static void check_tree(const Document *document)
{
    for (uint32_t index = 0; index < document->node_count; index++) {
        const Node *node = &document->nodes[index];
        uint32_t previous = NODE_NONE;
        uint32_t children = 0;
        for (uint32_t child = node->first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
            if (child >= document->node_count || document->nodes[child].parent != index ||
                document->nodes[child].previous_sibling != previous || children > document->node_count) {
                fprintf(stderr, "fuzz: inconsistent tree at node %u child %u\n", index, child);
                abort();
            }
            previous = child;
            children++;
        }
        if (node->last_child != previous) {
            fprintf(stderr, "fuzz: last_child mismatch at node %u\n", index);
            abort();
        }
        uint32_t depth = 0;
        for (uint32_t ancestor = node->parent; ancestor != NODE_NONE; ancestor = document->nodes[ancestor].parent) {
            depth++;
            if (depth > DOM_MAXIMUM_DEPTH + 2) {
                fprintf(stderr, "fuzz: depth past the cap at node %u\n", index);
                abort();
            }
        }
    }
}

int main(int argument_count, char **arguments)
{
    if (argument_count < 5) {
        fprintf(stderr, "usage: fuzz_html <seconds> <seed> <fixtures dir> <output dir>\n");
        return 2;
    }
    double seconds = atof(arguments[1]);
    uint64_t seed = strtoull(arguments[2], NULL, 10);
    random_state = seed ? seed : 1;
    snprintf(crash_path, sizeof crash_path, "%s/fuzz-crash.bin", arguments[4]);
    snprintf(hang_path, sizeof hang_path, "%s/fuzz-hang.bin", arguments[4]);
    __sanitizer_set_death_callback(on_sanitizer_death);
    signal(SIGALRM, on_alarm);

    char path[1024];
    size_t example_length = 0;
    size_t hostile_length = 0;
    snprintf(path, sizeof path, "%s/example.com.html", arguments[3]);
    char *example = read_file(path, &example_length);
    snprintf(path, sizeof path, "%s/hostile.html", arguments[3]);
    char *hostile = read_file(path, &hostile_length);
    if (!example || !hostile) {
        fprintf(stderr, "fuzz: fixtures missing in %s\n", arguments[3]);
        return 2;
    }

    FontMetrics metrics;

    memset(&metrics, 0, sizeof metrics);
    Arena *frame = arena_create(64 * 1024);
    for (int face = 0; face < FONT_FACE_COUNT; face++) {
        for (int code_point = 0; code_point < FONT_TABLE_SIZE; code_point++)
            metrics.advance[face][code_point] = 0.3f + 0.4f * (float)((code_point * 7 + face) % 5) / 4.0f;
        metrics.fallback_advance[face] = 0.55f;
    }
    metrics.wide_advance = 1.0f;

    size_t capacity = 1 << 20;
    char *input = malloc(capacity);
    uint64_t iterations[3] = {0, 0, 0};
    uint64_t total_bytes = 0;
    uint64_t total_nodes = 0;
    uint64_t total_list_bytes = 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double elapsed = (double)(now.tv_sec - start.tv_sec) + (double)(now.tv_nsec - start.tv_nsec) / 1e9;
        if (elapsed >= seconds)
            break;
        int generator = (int)random_below(3);
        size_t length;
        if (generator == 0) {
            length = generate_bytes(input, capacity);
        } else if (generator == 1) {
            length = generate_soup(input, capacity);
        } else {
            int use_hostile = random_below(4) == 0;
            length = generate_mutation(input, capacity, use_hostile ? hostile : example, use_hostile ? hostile_length : example_length);
        }
        current_input = input;
        current_length = length;
        alarm(10);
        Document *document = html_parse(input, length);
        if (!document) {
            fprintf(stderr, "fuzz: html_parse returned NULL\n");
            abort();
        }
        check_tree(document);
        float width = (float)(1 + random_below(2000));
        size_t list_length = 0;
        char *list = layout_document(document, &metrics, width, frame, &list_length);
        if (!list) {
            fprintf(stderr, "fuzz: layout returned NULL\n");
            abort();
        }
        arena_reset(frame);
        exercise_forms(document, width, &metrics, frame);
        alarm(0);
        total_list_bytes += list_length;
        total_nodes += document->node_count;
        arena_reset(frame);
        document_destroy(document);
        iterations[generator]++;
        total_bytes += length;
    }
    printf("fuzz: seed %llu, %.0f s, iterations bytes %llu soup %llu mutation %llu (total %llu), input bytes %llu, nodes %llu, "
           "display list bytes %llu, form controls touched %llu, submissions %llu, images %llu, crashes 0\n",
           (unsigned long long)seed, seconds, (unsigned long long)iterations[0], (unsigned long long)iterations[1],
           (unsigned long long)iterations[2], (unsigned long long)(iterations[0] + iterations[1] + iterations[2]),
           (unsigned long long)total_bytes, (unsigned long long)total_nodes, (unsigned long long)total_list_bytes,
           (unsigned long long)form_controls_touched, (unsigned long long)form_submissions, (unsigned long long)images_seen);
    // The death callback must not write a buffer freed here (LeakSanitizer runs at exit).
    current_input = NULL;
    current_length = 0;
    arena_destroy(frame);
    free(input);
    free(example);
    free(hostile);
    return 0;
}
