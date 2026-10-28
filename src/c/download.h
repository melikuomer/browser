// Downloads (#134): which answers are saved instead of shown, and under what file name. Pure
// functions over the answer's headers and URL; the core's download list and the platform's file
// writing are in browser_download.c and the skins.
#ifndef BROWSER_DOWNLOAD_H
#define BROWSER_DOWNLOAD_H

#include <stddef.h>
#include <stdint.h>

enum {
    DOWNLOAD_NO = 0,          // render it
    DOWNLOAD_ATTACHMENT = 1,  // Content-Disposition: attachment
    DOWNLOAD_TYPE = 2,        // a type this browser cannot show (zip, pdf, apk, epub, octet-stream...)
};

// Why a navigation's answer is a download, or DOWNLOAD_NO. headers: "Name: value" lines, '\n'
// separated (CR tolerated). Only 2xx answers are saved: an error page is shown, whatever its type.
// Shown: text/*, HTML/XHTML/XML, JSON, JavaScript, images, and an answer with no Content-Type
// (sniffed as HTML, as before).
int download_reason(int status, const char *headers, size_t headers_length);

// The file name for an answer: Content-Disposition's filename* (RFC 5987, UTF-8 or ISO-8859-1),
// else its filename, else suggested (an <a download> value; NULL or "" for none), else the URL's
// last path segment (percent-decoded), else "download". Made safe for any file system: no path
// separators, reserved characters or control characters, no leading or trailing dots and spaces,
// no Windows device names, at most 200 bytes with the extension kept. Writes a terminated name
// into out (capacity at least 16) and returns its length.
size_t download_file_name(const char *url, const char *headers, size_t headers_length, const char *suggested, char *out, size_t capacity);

// The number-th name to try when name is taken: 0 is name itself, n is "stem (n).ext"
// ("book (1).epub", "data (2).tar.gz", "README (1)"). Returns the length; out terminated.
size_t download_numbered_name(const char *name, uint32_t number, char *out, size_t capacity);

#endif
