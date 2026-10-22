// Host tests for src/c/html_tokenizer.c. Each case tokenizes a string and compares a
// one-line rendering of the token stream:
//   S:name[attr=value]/   start tag (trailing / when self-closing)
//   E:name                end tag
//   T:"text"              text (decoded)
//   C:"data"              comment
//   D:name                doctype
// separated by single spaces.
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "html_tokenizer.h"

static char rendered[1 << 16];

static void append(const char *bytes, size_t length)
{
    size_t used = strlen(rendered);
    if (used + length + 1 >= sizeof rendered)
        return;
    memcpy(rendered + used, bytes, length);
    rendered[used + length] = 0;
}

static void append_string(const char *text)
{
    append(text, strlen(text));
}

static const char *render_tokens(const char *input, size_t length)
{
    rendered[0] = 0;
    HtmlTokenizer tokenizer;
    if (html_tokenizer_init(&tokenizer, input, length) != 0)
        return "init failed";
    int first = 1;
    for (;;) {
        const Token *token = html_tokenizer_next(&tokenizer);
        if (token->kind == TOKEN_END_OF_FILE)
            break;
        if (!first)
            append_string(" ");
        first = 0;
        switch (token->kind) {
        case TOKEN_START_TAG:
            append_string("S:");
            append(token->data, token->length);
            for (uint32_t index = 0; index < token->attribute_count; index++) {
                const TokenAttribute *attribute = &token->attributes[index];
                append_string("[");
                append(token->buffer + attribute->name_offset, attribute->name_length);
                append_string("=");
                append(token->buffer + attribute->value_offset, attribute->value_length);
                append_string("]");
            }
            if (token->self_closing)
                append_string("/");
            break;
        case TOKEN_END_TAG:
            append_string("E:");
            append(token->data, token->length);
            break;
        case TOKEN_TEXT:
            append_string("T:\"");
            append(token->data, token->length);
            append_string("\"");
            break;
        case TOKEN_COMMENT:
            append_string("C:\"");
            append(token->data, token->length);
            append_string("\"");
            break;
        case TOKEN_DOCTYPE:
            append_string("D:");
            append(token->data, token->length);
            break;
        case TOKEN_END_OF_FILE:
            break;
        }
    }
    html_tokenizer_free(&tokenizer);
    return rendered;
}

static void expect(const char *name, const char *input, const char *expected)
{
    const char *got = render_tokens(input, strlen(input));
    char detail[4096];
    snprintf(detail, sizeof detail, "\n    input    %.1000s\n    expected %.1000s\n    got      %.1000s", input, expected, got);
    check(strcmp(got, expected) == 0, name, detail);
}

static void expect_reference(const char *name, const char *input, int in_attribute, const char *expected_output, size_t expected_consumed)
{
    char output[8];
    size_t output_length = 0;
    size_t consumed = html_decode_reference((const unsigned char *)input, strlen(input), in_attribute, output, &output_length);
    int matches = consumed == expected_consumed && output_length == strlen(expected_output) && memcmp(output, expected_output, output_length) == 0;
    char detail[256];
    snprintf(detail, sizeof detail, "consumed %zu (want %zu), output '%.*s' (want '%s')", consumed, expected_consumed, (int)output_length, output,
             expected_output);
    check(matches, name, detail);
}

int main(void)
{
    // Data, tags, case folding.
    expect("plain_text", "hello world", "T:\"hello world\"");
    expect("simple_tags", "<p>hi</p>", "S:p T:\"hi\" E:p");
    expect("tag_names_lowercased", "<DiV CLASS=X></DIV>", "S:div[class=X] E:div");
    expect("bare_less_than_is_text", "a < b <3 <", "T:\"a < b <3 <\"");
    expect("less_than_slash_at_end", "x</", "T:\"x</\"");
    expect("empty_end_tag_dropped", "a</>b", "T:\"a\" T:\"b\"");
    expect("end_tag_bogus_comment", "</ x>y", "C:\" x\" T:\"y\"");

    // Attributes in every value style.
    expect("attribute_double_quoted", "<a href=\"x y\">", "S:a[href=x y]");
    expect("attribute_single_quoted", "<a href='x \"y\"'>", "S:a[href=x \"y\"]");
    expect("attribute_unquoted", "<a href=x/y.html>", "S:a[href=x/y.html]");
    expect("attribute_no_value", "<input disabled>", "S:input[disabled=]");
    expect("attribute_spaces_around_equals", "<a href = \"x\" >", "S:a[href=x]");
    expect("attribute_gt_inside_quotes", "<a title=\"a>b\">c", "S:a[title=a>b] T:\"c\"");
    expect("attribute_missing_space", "<a href=\"x\"title=\"y\">", "S:a[href=x][title=y]");
    expect("attribute_duplicate_first_wins", "<a x=1 X=2 x=3>", "S:a[x=1]");
    expect("attribute_names_lowercased", "<a HREF=X>", "S:a[href=X]");
    // Per spec the "=" starts the name and the name state then takes the x too.
    expect("attribute_equals_name", "<a =x>", "S:a[=x=]");
    expect("attribute_empty_quoted", "<a b=\"\" c=''>", "S:a[b=][c=]");
    expect("attribute_reference_decoded", "<a href=\"?a=1&amp;b=2\">", "S:a[href=?a=1&b=2]");
    expect("attribute_legacy_reference_kept", "<a href=\"?x=1&copy=2&ampy\">", "S:a[href=?x=1&copy=2&ampy]");
    expect("self_closing", "<br/><img src=a />", "S:br/ S:img[src=a]/");
    expect("slash_inside_tag_ignored", "<a / href=x>", "S:a[href=x]");
    expect("end_tag_attributes_dropped", "</p class=x>", "E:p");
    expect("unquoted_value_with_quotes", "<a b=x\"y'z>", "S:a[b=x\"y'z]");

    // Comments and doctype.
    expect("comment", "<!-- hi -->x", "C:\" hi \" T:\"x\"");
    expect("comment_abrupt_empty", "<!-->a<!--->b", "C:\"\" T:\"a\" C:\"\" T:\"b\"");
    expect("comment_bang_close", "<!--x--!>y", "C:\"x\" T:\"y\"");
    expect("comment_with_dashes", "<!-- a -- b --->c", "C:\" a -- b -\" T:\"c\"");
    expect("comment_unterminated", "a<!-- open", "T:\"a\" C:\" open\"");
    expect("doctype", "<!DOCTYPE html>", "D:html");
    expect("doctype_legacy", "<!doctype HTML PUBLIC \"-//W3C//DTD HTML 4.01//EN\">x", "D:html T:\"x\"");
    expect("processing_instruction", "<?xml version=\"1.0\"?>x", "C:\"?xml version=\"1.0\"?\" T:\"x\"");
    expect("cdata_is_bogus_comment", "<![CDATA[x]]>y", "C:\"[CDATA[x]]\" T:\"y\"");

    // Raw text elements.
    expect("script_raw", "<script>if (a<b && c>d) x='</p>'</script>z",
           "S:script T:\"if (a<b && c>d) x='</p>'\" E:script T:\"z\"");
    expect("script_end_tag_case", "<script>a</SCRIPT >b", "S:script T:\"a\" E:script T:\"b\"");
    expect("script_not_end_tag_prefix", "<script>a</scriptx>b</script>", "S:script T:\"a</scriptx>b\" E:script");
    expect("script_unterminated", "<script>never", "S:script T:\"never\"");
    expect("style_raw_no_references", "<style>a:after{content:'&amp;'}</style>", "S:style T:\"a:after{content:'&amp;'}\" E:style");
    expect("title_rcdata_references", "<title>A &amp; B <b></title>", "S:title T:\"A & B <b>\" E:title");
    expect("textarea_rcdata", "<textarea><p>&lt;</textarea>", "S:textarea T:\"<p><\" E:textarea");
    expect("empty_script", "<script></script>", "S:script E:script");
    expect("plaintext_to_end", "<plaintext></plaintext><b>", "S:plaintext T:\"</plaintext><b>\"");

    // Character references.
    expect("named_references", "&amp;&lt;&gt;&quot;&apos;", "T:\"&<>\"'\"");
    expect("named_typographic", "&copy;&reg;&hellip;&mdash;&ndash;&laquo;&raquo;&nbsp;",
           "T:\"\xC2\xA9\xC2\xAE\xE2\x80\xA6\xE2\x80\x94\xE2\x80\x93\xC2\xAB\xC2\xBB\xC2\xA0\"");
    expect("legacy_without_semicolon", "&copy 2024 &amp more", "T:\"\xC2\xA9 2024 & more\"");
    expect("non_legacy_needs_semicolon", "&mdash x &hellip", "T:\"&mdash x &hellip\"");
    expect("unknown_reference_literal", "&bogus; &", "T:\"&bogus; &\"");
    expect("numeric_decimal", "&#65;&#x42;&#X43;&#100", "T:\"ABCd\"");
    expect("numeric_emoji", "&#128512;", "T:\"\xF0\x9F\x98\x80\"");
    expect("numeric_invalid", "&#0;&#xD800;&#x110000;&#99999999999999;",
           "T:\"\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\"");
    expect("numeric_windows_1252", "&#150;&#128;", "T:\"\xE2\x80\x93\xE2\x82\xAC\"");
    expect("numeric_no_digits", "&#; &#x;", "T:\"&#; &#x;\"");
    expect_reference("reference_longest_match", "&laquo;", 0, "\xC2\xAB", 7);
    expect_reference("reference_legacy_in_attribute_before_alnum", "&ampx", 1, "", 0);
    expect_reference("reference_legacy_in_text_before_alnum", "&ampx", 0, "&", 4);
    expect_reference("reference_truncated", "&am", 0, "", 0);
    expect_reference("reference_lone_ampersand", "&", 0, "", 0);

    // Input preprocessing and odd bytes.
    expect("crlf_normalized", "a\r\nb\rc", "T:\"a\nb\nc\"");
    expect("cr_at_ends_and_doubled", "\r\r\nx\r\n\r", "T:\"\n\nx\n\n\"");
    {
        const char input[] = "a\0b";
        // The data state passes NUL through (spec, html5lib test2.test "Null Byte
        // Replacement"); the tree builder drops it in body. m9 changed this from U+FFFD.
        // (render_tokens works on C strings, so the token is checked directly.)
        HtmlTokenizer tokenizer;
        html_tokenizer_init(&tokenizer, input, 3);
        const Token *token = html_tokenizer_next(&tokenizer);
        check(token->kind == TOKEN_TEXT && token->length == 3 && memcmp(token->data, "a\0b", 3) == 0, "nul_kept_in_data_state", NULL);
        html_tokenizer_free(&tokenizer);
    }
    expect("invalid_utf8_passes_through", "\xFF\xC3(", "T:\"\xFF\xC3(\"");
    expect("eof_inside_tag_drops_it", "a<div class=\"x", "T:\"a\"");
    expect("eof_inside_attribute_name", "<div cla", "");
    {
        // A 1 MB attribute value: the buffer grows, nothing is truncated.
        size_t value_length = 1 << 20;
        char *input = malloc(value_length + 32);
        if (!input)
            return 1;
        strcpy(input, "<a title=\"");
        memset(input + 10, 'x', value_length);
        strcpy(input + 10 + value_length, "\">");
        HtmlTokenizer tokenizer;
        html_tokenizer_init(&tokenizer, input, strlen(input));
        const Token *token = html_tokenizer_next(&tokenizer);
        int matches = token->kind == TOKEN_START_TAG && token->attribute_count == 1 && token->attributes[0].value_length == value_length;
        check(matches, "huge_attribute_value", NULL);
        html_tokenizer_free(&tokenizer);
        free(input);
    }
    return check_summary("html_tokenizer");
}
