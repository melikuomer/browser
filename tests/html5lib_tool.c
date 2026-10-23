// The C half of the html5lib-tests suites (tests/html5lib.py is the other half: it reads
// the JSON and .dat files, runs this once per file and compares). Kept dumb on purpose:
// no JSON parser in C, just length-prefixed cases in and one result per case out.
//
//   html5lib_tool tokenize   stdin: "CASE <state> <last-start-tag|-> <bytes>\n" <bytes> "\n" ...
//                            stdout per case: one line, a JSON array of tokens in the
//                            html5lib format (adjacent characters merged), then "\n".
//   html5lib_tool tree       stdin: "CASE <context|-> <bytes>\n" <bytes> "\n" ...
//                            stdout per case: the "| " tree dump, then "#end\n".
// Strings are written as raw UTF-8 bytes with only '"', '\\' and control characters
// escaped; the driver decodes them with surrogatepass, so lone surrogates round-trip.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dom.h"
#include "html_tokenizer.h"

static void json_string(const char *text, size_t length)
{
    putchar('"');
    for (size_t index = 0; index < length; index++) {
        unsigned char character = (unsigned char)text[index];
        if (character == '"' || character == '\\')
            printf("\\%c", character);
        else if (character < 0x20 || character == 0x7F)
            printf("\\u%04x", character);
        else
            putchar(character);
    }
    putchar('"');
}

// Characters are merged across tokens, as the tests expect; flushed before anything else.
static char *pending_text;
static size_t pending_length;
static size_t pending_capacity;
static int first_token;

static void separator(void)
{
    if (!first_token)
        putchar(',');
    first_token = 0;
}

static void flush_text(void)
{
    if (pending_length == 0)
        return;
    separator();
    printf("[\"Character\",");
    json_string(pending_text, pending_length);
    putchar(']');
    pending_length = 0;
}

static void add_text(const char *text, size_t length)
{
    if (pending_length + length > pending_capacity) {
        pending_capacity = (pending_length + length) * 2 + 64;
        pending_text = realloc(pending_text, pending_capacity);
        if (!pending_text)
            exit(2);
    }
    memcpy(pending_text + pending_length, text, length);
    pending_length += length;
}

static int read_case(char *kind, size_t kind_size, char *first, size_t first_size, char *second, size_t second_size, char **bytes, size_t *length)
{
    char header[512];
    if (!fgets(header, sizeof header, stdin))
        return 0;
    unsigned long size = 0;
    int fields = second ? sscanf(header, "%15s %63s %63s %lu", kind, first, second, &size) : sscanf(header, "%15s %63s %lu", kind, first, &size);
    if (fields != (second ? 4 : 3) || strcmp(kind, "CASE") != 0)
        return 0;
    (void)kind_size;
    (void)first_size;
    (void)second_size;
    *bytes = malloc(size + 1);
    if (!*bytes || fread(*bytes, 1, size, stdin) != size)
        return 0;
    (*bytes)[size] = 0;
    *length = size;
    getchar();  // the newline after the bytes
    return 1;
}

static int run_tokenize(void)
{
    char kind[16];
    char state[64];
    char last[64];
    char *input;
    size_t length;
    while (read_case(kind, sizeof kind, state, sizeof state, last, sizeof last, &input, &length)) {
        HtmlTokenizer tokenizer;
        if (html_tokenizer_init(&tokenizer, input, length) != 0)
            return 2;
        tokenizer.standalone = 1;
        if (strcmp(state, "RCDATA") == 0)
            tokenizer.state = TOKENIZER_RCDATA;
        else if (strcmp(state, "RAWTEXT") == 0)
            tokenizer.state = TOKENIZER_RAWTEXT;
        else if (strcmp(state, "ScriptData") == 0)
            tokenizer.state = TOKENIZER_SCRIPT_DATA;
        else if (strcmp(state, "PLAINTEXT") == 0)
            tokenizer.state = TOKENIZER_PLAINTEXT;
        if (strcmp(last, "-") != 0 && strlen(last) < sizeof tokenizer.raw_end_tag) {
            memcpy(tokenizer.raw_end_tag, last, strlen(last));
            tokenizer.raw_end_tag_length = strlen(last);
        }
        first_token = 1;
        putchar('[');
        for (;;) {
            const Token *token = html_tokenizer_next(&tokenizer);
            if (token->kind == TOKEN_END_OF_FILE)
                break;
            if (token->kind == TOKEN_TEXT) {
                add_text(token->data, token->length);
                continue;
            }
            flush_text();
            separator();
            if (token->kind == TOKEN_START_TAG) {
                printf("[\"StartTag\",");
                json_string(token->data, token->length);
                printf(",{");
                for (uint32_t index = 0; index < token->attribute_count; index++) {
                    const TokenAttribute *attribute = &token->attributes[index];
                    if (index)
                        putchar(',');
                    json_string(token->buffer + attribute->name_offset, attribute->name_length);
                    putchar(':');
                    json_string(token->buffer + attribute->value_offset, attribute->value_length);
                }
                printf("}%s]", token->self_closing ? ",true" : "");
            } else if (token->kind == TOKEN_END_TAG) {
                printf("[\"EndTag\",");
                json_string(token->data, token->length);
                putchar(']');
            } else if (token->kind == TOKEN_COMMENT) {
                printf("[\"Comment\",");
                json_string(token->data, token->length);
                putchar(']');
            } else if (token->kind == TOKEN_DOCTYPE) {
                printf("[\"DOCTYPE\",");
                if (token->length)
                    json_string(token->data, token->length);
                else
                    printf("null");
                putchar(',');
                if (token->has_public)
                    json_string(token->buffer + token->public_offset, token->public_length);
                else
                    printf("null");
                putchar(',');
                if (token->has_system)
                    json_string(token->buffer + token->system_offset, token->system_length);
                else
                    printf("null");
                printf(",%s]", token->force_quirks ? "false" : "true");
            }
        }
        flush_text();
        printf("]\n");
        html_tokenizer_free(&tokenizer);
        free(input);
    }
    return 0;
}

static void indent(int depth)
{
    printf("| ");
    for (int level = 0; level < depth; level++)
        printf("  ");
}

typedef struct SortedAttribute {
    const char *name;
    size_t name_length;
    const char *value;
    size_t value_length;
} SortedAttribute;

static int attribute_order(const void *left, const void *right)
{
    const SortedAttribute *a = left;
    const SortedAttribute *b = right;
    size_t shorter = a->name_length < b->name_length ? a->name_length : b->name_length;
    int order = memcmp(a->name, b->name, shorter);
    if (order)
        return order;
    return a->name_length < b->name_length ? -1 : a->name_length > b->name_length;
}

static void dump(const Document *document, uint32_t node, int depth)
{
    for (uint32_t child = document->nodes[node].first_child; child != NODE_NONE; child = document->nodes[child].next_sibling) {
        const Node *current = &document->nodes[child];
        const char *data = document->strings + current->data_offset;
        indent(depth);
        if (current->kind == NODE_TEXT) {
            printf("\"%.*s\"\n", (int)current->data_length, data);
            continue;
        }
        if (current->kind == NODE_COMMENT) {
            printf("<!-- %.*s -->\n", (int)current->data_length, data);
            continue;
        }
        if (current->kind == NODE_DOCTYPE) {
            // Identifiers ride as publicId/systemId attributes (html_tree.c insert_doctype).
            size_t public_length;
            size_t system_length;
            const char *public_id = document_attribute(document, child, "publicId", &public_length);
            const char *system_id = document_attribute(document, child, "systemId", &system_length);
            if (public_id || system_id)
                printf("<!DOCTYPE %.*s \"%.*s\" \"%.*s\">\n", (int)current->data_length, data, (int)public_length, public_id ? public_id : "",
                       (int)system_length, system_id ? system_id : "");
            else
                printf("<!DOCTYPE %.*s>\n", (int)current->data_length, data);
            continue;
        }
        if (current->kind != NODE_ELEMENT)
            continue;
        size_t name_length;
        const char *name = document_element_name(document, child, &name_length);
        int foreign = (current->flags & (NODE_FLAG_SVG | NODE_FLAG_MATHML)) != 0;
        printf("<%s%.*s>\n", (current->flags & NODE_FLAG_SVG) ? "svg " : (current->flags & NODE_FLAG_MATHML) ? "math " : "", (int)name_length, name);
        // Foreign elements' namespaced attributes print as "prefix local" (the spec's adjust
        // foreign attributes; the DOM keeps the qualified name), and the sort is on the
        // printed name, as the test files sort.
        SortedAttribute *sorted = calloc(current->attribute_count + 1, sizeof *sorted);
        char (*shown)[32] = calloc(current->attribute_count + 1, sizeof *shown);
        static const char *const namespaced[] = {"xlink:actuate", "xlink:arcrole", "xlink:href", "xlink:role", "xlink:show", "xlink:title",
                                                 "xlink:type",    "xml:lang",      "xml:space",  "xmlns:xlink",   "xmlns"};
        for (uint32_t index = 0; index < current->attribute_count; index++) {
            const Attribute *attribute = &document->attributes[current->first_attribute + index];
            sorted[index].name = document->strings + attribute->name_offset;
            sorted[index].name_length = attribute->name_length;
            sorted[index].value = document->strings + attribute->value_offset;
            sorted[index].value_length = attribute->value_length;
            for (size_t candidate = 0; foreign && candidate < sizeof namespaced / sizeof namespaced[0]; candidate++) {
                if (attribute->name_length == strlen(namespaced[candidate]) && memcmp(sorted[index].name, namespaced[candidate], attribute->name_length) == 0) {
                    if (strcmp(namespaced[candidate], "xmlns") == 0)
                        snprintf(shown[index], sizeof shown[index], "xmlns xmlns");
                    else
                        snprintf(shown[index], sizeof shown[index], "%s", namespaced[candidate]);
                    char *colon = strchr(shown[index], ':');
                    if (colon)
                        *colon = ' ';
                    sorted[index].name = shown[index];
                    sorted[index].name_length = strlen(shown[index]);
                }
            }
        }
        qsort(sorted, current->attribute_count, sizeof *sorted, attribute_order);
        for (uint32_t index = 0; index < current->attribute_count; index++) {
            indent(depth + 1);
            printf("%.*s=\"%.*s\"\n", (int)sorted[index].name_length, sorted[index].name, (int)sorted[index].value_length, sorted[index].value);
        }
        free(shown);
        free(sorted);
        if (current->tag == TAG_TEMPLATE && !(current->flags & NODE_FLAG_SVG)) {
            // Template children are its content (a separate fragment in the DOM spec).
            indent(depth + 1);
            printf("content\n");
            dump(document, child, depth + 2);
        } else {
            dump(document, child, depth + 1);
        }
    }
}

static int run_tree(void)
{
    char kind[16];
    char context[64];
    char *input;
    size_t length;
    while (read_case(kind, sizeof kind, context, sizeof context, NULL, 0, &input, &length)) {
        // "-script-off": a document parsed with the scripting flag off.
        int script_off = strcmp(context, "-script-off") == 0;
        Document *document = script_off ? html_parse_without_scripting(input, length, 0) : html_parse(input, length);
        if (!document)
            return 2;
        if (strcmp(context, "-") == 0 || script_off) {
            dump(document, DOCUMENT_NODE_INDEX, 0);
        } else {
            document_destroy(document);
            // "svg+path" / "math+mi": a foreign context; anything else an HTML element.
            int ns = 0;
            const char *name = context;
            if (strncmp(context, "svg+", 4) == 0) {
                ns = 1;
                name = context + 4;
            } else if (strncmp(context, "math+", 5) == 0) {
                ns = 2;
                name = context + 5;
            }
            document = html_parse_fragment(input, length, name, strlen(name), ns);
            uint32_t root = document_html_element(document);
            if (root != NODE_NONE)
                dump(document, root, 0);
        }
        printf("#end\n");
        document_destroy(document);
        free(input);
    }
    return 0;
}

int main(int argument_count, char **arguments)
{
    if (argument_count < 2)
        return 2;
    if (strcmp(arguments[1], "tokenize") == 0)
        return run_tokenize();
    if (strcmp(arguments[1], "tree") == 0)
        return run_tree();
    return 2;
}
