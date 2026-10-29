// Downloads (#134, src/c/download.c): the trigger rules, the file name, the collision names.
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "download.h"

static char detail[512];

static int reason(int status, const char *headers)
{
    return download_reason(status, headers, strlen(headers));
}

static void test_trigger(void)
{
    check(reason(200, "Content-Type: text/html; charset=utf-8\n") == DOWNLOAD_NO, "html_is_shown", NULL);
    check(reason(200, "content-type: application/xhtml+xml\n") == DOWNLOAD_NO, "xhtml_is_shown", NULL);
    check(reason(200, "Content-Type: text/plain\n") == DOWNLOAD_NO, "text_is_shown", NULL);
    check(reason(200, "Content-Type: image/png\n") == DOWNLOAD_NO, "image_is_shown", NULL);
    check(reason(200, "Content-Type: application/json\n") == DOWNLOAD_NO, "json_is_shown", NULL);
    check(reason(200, "Server: x\n") == DOWNLOAD_NO, "no_type_is_sniffed_as_html", NULL);
    check(reason(200, "Content-Type: application/zip\n") == DOWNLOAD_TYPE, "zip_downloads", NULL);
    check(reason(200, "Content-Type: application/pdf\n") == DOWNLOAD_TYPE, "pdf_downloads", NULL);
    check(reason(200, "Content-Type: application/epub+zip\r\n") == DOWNLOAD_TYPE, "epub_downloads_crlf", NULL);
    check(reason(200, "Content-Type: application/vnd.android.package-archive\n") == DOWNLOAD_TYPE, "apk_downloads", NULL);
    check(reason(200, "Content-Type: application/octet-stream\n") == DOWNLOAD_TYPE, "octet_stream_downloads", NULL);
    check(reason(200, "Content-Type: text/html\nContent-Disposition: attachment; filename=\"a.html\"\n") == DOWNLOAD_ATTACHMENT,
          "attachment_downloads_even_html", NULL);
    check(reason(200, "Content-Disposition: ATTACHMENT\nContent-Type: text/plain\n") == DOWNLOAD_ATTACHMENT, "attachment_case_insensitive", NULL);
    check(reason(200, "Content-Type: text/html\nContent-Disposition: inline; filename=page.html\n") == DOWNLOAD_NO, "inline_html_is_shown", NULL);
    check(reason(404, "Content-Type: application/zip\nContent-Disposition: attachment\n") == DOWNLOAD_NO, "error_status_is_shown", NULL);
    check(reason(206, "Content-Type: application/zip\n") == DOWNLOAD_TYPE, "partial_content_downloads", NULL);
    // A header whose name only ends in the word is not it.
    check(reason(200, "X-Content-Type: application/zip\nContent-Type: text/html\n") == DOWNLOAD_NO, "header_name_matched_whole", NULL);
}

static int named(const char *url, const char *headers, const char *suggested, const char *expected)
{
    char out[256];
    size_t length = download_file_name(url, headers, strlen(headers), suggested, out, sizeof out);
    snprintf(detail, sizeof detail, "got '%s' (%zu), wanted '%s'", out, length, expected);
    return strcmp(out, expected) == 0 && length == strlen(expected);
}

static void test_file_name(void)
{
    check(named("https://cdn2.booksdl.lc/get.php?md5=8a4c&key=3V", "Content-Disposition: attachment; filename=\"Videodrome - Tim Lucas.epub\"\n", NULL,
                "Videodrome - Tim Lucas.epub"),
          "name_from_quoted_filename", detail);
    check(named("https://x.test/a", "Content-Disposition: attachment; filename=plain.pdf\n", NULL, "plain.pdf"), "name_from_token_filename", detail);
    // The owner's real target (cdn2.booksdl.lc/get.php, headers read 2026-10-28): raw UTF-8 in a
    // quoted name with a leading space, Content-Type application/octet-stream.
    const char *booksdl = "content-type: application/octet-stream\r\ncontent-disposition: attachment; filename=\" Soren Kierkegaard - Korku ve"
                          " Titreme_ Diyalektik Lirik (1990, Ara Yay\xc4\xb1nc\xc4\xb1l\xc4\xb1k) - libgen.li.pdf\"\r\n";
    check(download_reason(200, booksdl, strlen(booksdl)) == DOWNLOAD_ATTACHMENT &&
              named("https://cdn2.booksdl.lc/get.php?md5=8a4c&key=3V", booksdl, NULL,
                    "Soren Kierkegaard - Korku ve Titreme_ Diyalektik Lirik (1990, Ara Yay\xc4\xb1nc\xc4\xb1l\xc4\xb1k) - libgen.li.pdf"),
          "booksdl_real_header", detail);
    check(named("https://x.test/a", "Content-Disposition: attachment; filename=\"fallback.txt\"; filename*=UTF-8''%C3%A7ay%20%C3%B6l%C3%A7%C3%BC.txt\n", NULL,
                "\xc3\xa7" "ay \xc3\xb6l\xc3\xa7\xc3\xbc.txt"),
          "filename_star_utf8_wins", detail);
    check(named("https://x.test/a", "Content-Disposition: attachment; filename*=iso-8859-1'en'caf%E9.txt\n", NULL, "caf\xc3\xa9.txt"),
          "filename_star_latin1_to_utf8", detail);
    check(named("https://x.test/a", "Content-Disposition: attachment; filename=\"a \\\"quoted\\\" name.zip\"\n", NULL, "a _quoted_ name.zip"),
          "quoted_escapes_and_reserved_quote", detail);
    check(named("https://x.test/files/Report%202026.pdf?x=1#top", "Content-Type: application/pdf\n", NULL, "Report 2026.pdf"), "name_from_url_segment",
          detail);
    check(named("https://x.test/files/", "", NULL, "download"), "empty_segment_is_download", detail);
    check(named("https://x.test/get.php?id=4", "", "my book.epub", "my book.epub"), "suggested_name_beats_url", detail);
    check(named("https://x.test/x", "Content-Disposition: attachment; filename=\"server.zip\"\n", "mine.zip", "server.zip"),
          "server_name_beats_suggested", detail);
    // Hostile names: paths, reserved characters, dots, device names, control bytes.
    check(named("https://x.test/a", "Content-Disposition: attachment; filename=\"../../etc/passwd\"\n", NULL, "passwd"), "path_components_dropped",
          detail);
    check(named("https://x.test/a", "Content-Disposition: attachment; filename=\"C:\\\\Windows\\\\evil.exe\"\n", NULL, "evil.exe"),
          "windows_path_dropped", detail);
    check(named("https://x.test/a", "Content-Disposition: attachment; filename=\"a<b>c:d*e?f|g.txt\"\n", NULL, "a_b_c_d_e_f_g.txt"), "reserved_replaced",
          detail);
    check(named("https://x.test/a", "Content-Disposition: attachment; filename=\"  .hidden. \"\n", NULL, "hidden"), "dots_and_spaces_trimmed", detail);
    check(named("https://x.test/a", "Content-Disposition: attachment; filename=\"CON.txt\"\n", NULL, "_CON.txt"), "device_name_prefixed", detail);
    check(named("https://x.test/a", "Content-Disposition: attachment; filename*=UTF-8''a%0Ab%00c.txt\n", NULL, "a_b_c.txt"), "control_bytes_replaced",
          detail);
    char long_name[400] = "Content-Disposition: attachment; filename=\"";
    for (int index = 0; index < 300; index++)
        strcat(long_name, "x");
    strcat(long_name, ".epub\"\n");
    char out[256];
    size_t length = download_file_name("https://x.test/a", long_name, strlen(long_name), NULL, out, sizeof out);
    snprintf(detail, sizeof detail, "length %zu, ends '%s'", length, length > 6 ? out + length - 6 : out);
    check(length == 200 && strcmp(out + length - 5, ".epub") == 0, "long_name_cut_keeping_extension", detail);
    char small[16];
    length = download_file_name("https://x.test/a-very-long-file-name.zip", "", 0, NULL, small, sizeof small);
    check(length == strlen(small) && length < sizeof small, "small_buffer_terminated", small);
}

static int numbered(const char *name, uint32_t number, const char *expected)
{
    char out[256];
    size_t length = download_numbered_name(name, number, out, sizeof out);
    snprintf(detail, sizeof detail, "got '%s', wanted '%s'", out, expected);
    return strcmp(out, expected) == 0 && length == strlen(expected);
}

static void test_collision_names(void)
{
    check(numbered("book.epub", 0, "book.epub"), "first_try_is_the_name", detail);
    check(numbered("book.epub", 1, "book (1).epub"), "first_collision_is_1", detail);
    check(numbered("book.epub", 12, "book (12).epub"), "later_collision_numbers", detail);
    check(numbered("README", 1, "README (1)"), "no_extension", detail);
    check(numbered("data.tar.gz", 2, "data (2).tar.gz"), "tar_gz_kept_together", detail);
    check(numbered("v1.2 notes.txt", 1, "v1.2 notes (1).txt"), "only_last_extension", detail);
}

int main(void)
{
    test_trigger();
    test_file_name();
    test_collision_names();
    return check_summary("download");
}
