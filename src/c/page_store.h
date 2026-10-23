// The last pages the user saw, on disk (#67, moved from PageStore.java with its format), so a
// restored tab or a back/forward step shows a page before the network answers. One file per
// page named by a 64-bit FNV-1a of the URL; the directory listing is the index, so there is
// no index file to get out of step with the data. Chosen over one append-only file + index by
// measurement in m4 (NOTES.md "Milestone 4 status": restore 2.40 vs 2.13 ms, save at steady
// state 13.8 vs 81.8 ms).
//
// Page file, big-endian: u32 magic 'BPAG', u32 version 1, u64 fetched-at ms, u32 CRC-32 of the
// rest, then strings (u32 byte length + UTF-8): url, final url, title, html. A file that fails
// any check is deleted and reads as missing.
//
// Threads: loads on the core thread (one file, a few ms: NOTES.md m4), saves and eviction on
// the FileWriter thread. A load racing an eviction reads the file or finds it gone; rename is
// atomic, so never half of one.
#ifndef BROWSER_PAGE_STORE_H
#define BROWSER_PAGE_STORE_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"
#include "file_io.h"

#define PAGE_STORE_MAGIC 0x42504147u  // "BPAG"
#define PAGE_STORE_VERSION 1
#define PAGE_STORE_DEFAULT_MAXIMUM_PAGES 30
#define PAGE_STORE_DEFAULT_MAXIMUM_BYTES (25ull << 20)

typedef struct PageStore {
    char directory[1024];
    uint32_t maximum_pages;
    uint64_t maximum_bytes;
} PageStore;

typedef struct StoredPage {
    const char *url;
    uint32_t url_length;
    const char *final_url;
    uint32_t final_url_length;
    const char *title;
    uint32_t title_length;
    const char *html;
    uint32_t html_length;
    int64_t fetched_at;
} StoredPage;

// Makes the directory if needed. -1 when the path does not fit.
int page_store_init(PageStore *store, const char *directory, uint32_t maximum_pages, uint64_t maximum_bytes);

// "<16 hex digits>.page" for url, into name (at least 22 bytes).
void page_store_file_name(const char *url, size_t length, char *name);

// 0 and the page (strings NUL-terminated in arena) when url's file exists, passes every
// check and holds url itself (a file under the same hash holding another URL is not served).
int page_store_load(const PageStore *store, Arena *arena, const char *url, StoredPage *page);

uint8_t *page_store_encode(const StoredPage *page, size_t *length);
int page_store_decode(Arena *arena, const uint8_t *bytes, size_t length, StoredPage *page);

// Queues the page on writer (atomic write, then the file's mtime set to fetched_at, then
// eviction of the oldest pages past either cap, never the one just written). A page larger
// than the whole byte cap is not kept. -1 when it was not queued.
int page_store_save(PageStore *store, FileWriter *writer, const StoredPage *page);

// Pages and bytes on disk now (tests, measurement).
void page_store_usage(const PageStore *store, uint32_t *pages, uint64_t *bytes);

// Deletes every page (the cache.clear command). Flush the writer first: a save still queued
// would write its page back after this. Returns the pages deleted.
uint32_t page_store_clear(PageStore *store);

#endif
