// content_encoding_undo (#187): a WinHTTP that refuses WINHTTP_OPTION_DECOMPRESSION (wine, Windows 7)
// hands gzip bytes to the core with the Content-Encoding line still on them; s-cdn.anthropic.com
// sends gzip even when nobody asked, and claude.ai/login ran those bytes as script.
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "check.h"
#include "content_encoding.h"

static const char text[] = "var answer = 42; // hello hello hello hello hello\n";
static const uint8_t gzip_named[] = {0x1f, 0x8b, 0x08, 0x08, 0x01, 0x00, 0x00, 0x00, 0x02, 0xff, 0x73, 0x2e, 0x6a, 0x73, 0x00, 0x2b, 0x4b, 0x2c, 0x52,
                                     0x48, 0xcc, 0x2b, 0x2e, 0x4f, 0x2d, 0x52, 0xb0, 0x55, 0x30, 0x31, 0xb2, 0x56, 0xd0, 0xd7, 0x57, 0xc8, 0x48, 0xcd,
                                     0xc9, 0xc9, 0xc7, 0x45, 0x72, 0x01, 0x00, 0xdc, 0x10, 0x70, 0xb2, 0x32, 0x00, 0x00, 0x00};
static const uint8_t zlib_wrapped[] = {0x78, 0x9c, 0x2b, 0x4b, 0x2c, 0x52, 0x48, 0xcc, 0x2b, 0x2e, 0x4f, 0x2d, 0x52, 0xb0, 0x55, 0x30, 0x31, 0xb2,
                                       0x56, 0xd0, 0xd7, 0x57, 0xc8, 0x48, 0xcd, 0xc9, 0xc9, 0xc7, 0x45, 0x72, 0x01, 0x00, 0xa0, 0x0f, 0x10, 0xa4};
static const uint8_t raw_deflate[] = {0x2b, 0x4b, 0x2c, 0x52, 0x48, 0xcc, 0x2b, 0x2e, 0x4f, 0x2d, 0x52, 0xb0, 0x55, 0x30, 0x31,
                                      0xb2, 0x56, 0xd0, 0xd7, 0x57, 0xc8, 0x48, 0xcd, 0xc9, 0xc9, 0xc7, 0x45, 0x72, 0x01, 0x00};

// Runs the undo on copies; returns 1 when it decoded to `text` with both lines gone.
static int decodes_to_text(const char *header_lines, const uint8_t *bytes, size_t length)
{
    char headers[256];
    snprintf(headers, sizeof headers, "%s", header_lines);
    size_t headers_length = strlen(headers);
    uint8_t *body = malloc(length);
    memcpy(body, bytes, length);
    size_t body_length = length;
    int changed = content_encoding_undo(headers, &headers_length, &body, &body_length);
    int good = changed && body_length == strlen(text) && memcmp(body, text, body_length) == 0 && headers_length == strlen(headers) &&
               strstr(headers, "\nContent-") == NULL ? 1 : 0;
    // Both lines are gone, the first line of the block too (hence the leading newline check below),
    // and a lookalike (x-goog-stored-content-encoding) stays.
    good = good && strncasecmp(headers, "Content-Encoding", 16) != 0 && strncasecmp(headers, "Content-Length", 14) != 0;
    good = good && (strstr(header_lines, "x-goog") == NULL || strstr(headers, "x-goog-stored-content-encoding: gzip") != NULL);
    free(body);
    return good;
}

int main(void)
{
    const char *lines = "Content-Type: text/javascript\nContent-Encoding: gzip\nx-goog-stored-content-encoding: gzip\nContent-Length: 53\nServer: UploadServer\n";
    check(decodes_to_text(lines, gzip_named, sizeof gzip_named), "gzip_with_file_name", NULL);
    check(decodes_to_text("content-encoding:  GZip \ncontent-length: 53\n", gzip_named, sizeof gzip_named), "gzip_header_name_case_and_value_spaces", NULL);
    check(decodes_to_text("Content-Encoding: x-gzip\n", gzip_named, sizeof gzip_named), "x_gzip", NULL);
    check(decodes_to_text("Content-Encoding: deflate\nContent-Length: 36\n", zlib_wrapped, sizeof zlib_wrapped), "deflate_zlib_wrapped", NULL);
    check(decodes_to_text("Content-Encoding: deflate\nContent-Length: 30\n", raw_deflate, sizeof raw_deflate), "deflate_raw", NULL);

    // Things that must be left exactly as they came.
    char headers[256];
    size_t headers_length;
    uint8_t *body;
    size_t body_length;
    snprintf(headers, sizeof headers, "Content-Type: text/plain\nContent-Length: 53\n");
    headers_length = strlen(headers);
    body = malloc(sizeof gzip_named);
    memcpy(body, gzip_named, sizeof gzip_named);
    body_length = sizeof gzip_named;
    check(content_encoding_undo(headers, &headers_length, &body, &body_length) == 0 && body_length == sizeof gzip_named && memcmp(body, gzip_named, body_length) == 0,
          "no_encoding_line_untouched", NULL);
    snprintf(headers, sizeof headers, "Content-Encoding: br\nContent-Length: 53\n");
    headers_length = strlen(headers);
    check(content_encoding_undo(headers, &headers_length, &body, &body_length) == 0 && strstr(headers, "Content-Encoding: br") != NULL, "brotli_untouched", NULL);
    snprintf(headers, sizeof headers, "Content-Encoding: gzip, br\n");
    headers_length = strlen(headers);
    check(content_encoding_undo(headers, &headers_length, &body, &body_length) == 0, "stacked_encodings_untouched", NULL);
    snprintf(headers, sizeof headers, "Content-Encoding: gzip\nContent-Length: 53\n");
    headers_length = strlen(headers);
    body_length = sizeof gzip_named - 20;
    check(content_encoding_undo(headers, &headers_length, &body, &body_length) == 0 && strstr(headers, "Content-Encoding: gzip") != NULL, "truncated_gzip_untouched", NULL);
    body_length = 0;
    check(content_encoding_undo(headers, &headers_length, &body, &body_length) == 0, "empty_body_untouched", NULL);
    uint8_t plain[] = "not gzip at all, just text, longer than eighteen bytes";
    memcpy(body, plain, 20);
    body_length = 20;
    check(content_encoding_undo(headers, &headers_length, &body, &body_length) == 0 && memcmp(body, plain, 20) == 0, "gzip_header_lie_untouched", NULL);
    free(body);
    return check_summary("content_encoding");
}
