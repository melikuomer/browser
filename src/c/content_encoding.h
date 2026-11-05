// Undoing Content-Encoding for a platform whose HTTP stack did not (#187).
#ifndef BROWSER_CONTENT_ENCODING_H
#define BROWSER_CONTENT_ENCODING_H

#include <stddef.h>
#include <stdint.h>

// If `headers` ("Name: value\n" lines, as the platform hands them to the core) say the buffered
// `*body` is gzip or deflate, replaces `*body` with a malloc'd inflated copy (the old one is
// freed), takes the Content-Encoding and Content-Length lines out of `headers` in place and
// returns 1. Returns 0 and touches nothing when there is no such encoding, the encoding is one
// we do not undo (br, zstd) or the bytes do not inflate: the caller then passes on what it has,
// which is what it did before this existed.
int content_encoding_undo(char *headers, size_t *headers_length, uint8_t **body, size_t *body_length);

#endif
