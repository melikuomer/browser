// See page_store.h.
#include "page_store.h"

#include "os.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char suffix[] = ".page";

int page_store_init(PageStore *store, const char *directory, uint32_t maximum_pages, uint64_t maximum_bytes)
{
    memset(store, 0, sizeof *store);
    size_t length = strlen(directory);
    if (length + 1 > sizeof store->directory)
        return -1;
    memcpy(store->directory, directory, length + 1);
    store->maximum_pages = maximum_pages;
    store->maximum_bytes = maximum_bytes;
    os_make_directory(directory);
    return 0;
}

void page_store_file_name(const char *url, size_t length, char *name)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t index = 0; index < length; index++) {
        hash ^= (unsigned char)url[index];
        hash *= 0x100000001b3ull;
    }
    snprintf(name, 22, "%016llx%s", (unsigned long long)hash, suffix);
}

static uint32_t encoded_size(const StoredPage *page)
{
    return 20 + 16 + page->url_length + page->final_url_length + page->title_length + page->html_length;
}

static uint8_t *put_text(uint8_t *at, const char *text, uint32_t length)
{
    write_be32(at, length);
    if (length)
        memcpy(at + 4, text, length);
    return at + 4 + length;
}

uint8_t *page_store_encode(const StoredPage *page, size_t *length)
{
    size_t size = encoded_size(page);
    uint8_t *bytes = malloc(size);
    if (!bytes)
        return NULL;
    uint8_t *at = bytes + 20;
    at = put_text(at, page->url, page->url_length);
    at = put_text(at, page->final_url, page->final_url_length);
    at = put_text(at, page->title, page->title_length);
    put_text(at, page->html, page->html_length);
    write_be32(bytes, PAGE_STORE_MAGIC);
    write_be32(bytes + 4, PAGE_STORE_VERSION);
    write_be64(bytes + 8, (uint64_t)page->fetched_at);
    write_be32(bytes + 16, crc32_bytes(bytes + 20, size - 20));
    *length = size;
    return bytes;
}

static int read_text(const uint8_t **at, const uint8_t *end, Arena *arena, const char **text, uint32_t *length)
{
    if (end - *at < 4)
        return -1;
    uint32_t size = read_be32(*at);
    *at += 4;
    if (size > (uint64_t)(end - *at))
        return -1;
    char *copy = arena_push(arena, (size_t)size + 1);
    if (!copy)
        return -1;
    memcpy(copy, *at, size);
    copy[size] = 0;
    *at += size;
    *text = copy;
    *length = size;
    return 0;
}

int page_store_decode(Arena *arena, const uint8_t *bytes, size_t length, StoredPage *page)
{
    memset(page, 0, sizeof *page);
    if (length < 20 || read_be32(bytes) != PAGE_STORE_MAGIC || read_be32(bytes + 4) != PAGE_STORE_VERSION)
        return -1;
    if (crc32_bytes(bytes + 20, length - 20) != read_be32(bytes + 16))
        return -1;
    page->fetched_at = (int64_t)read_be64(bytes + 8);
    const uint8_t *at = bytes + 20;
    const uint8_t *end = bytes + length;
    if (read_text(&at, end, arena, &page->url, &page->url_length) != 0 || read_text(&at, end, arena, &page->final_url, &page->final_url_length) != 0
        || read_text(&at, end, arena, &page->title, &page->title_length) != 0 || read_text(&at, end, arena, &page->html, &page->html_length) != 0)
        return -1;
    return at == end ? 0 : -1;
}

int page_store_load(const PageStore *store, Arena *arena, const char *url, StoredPage *page)
{
    char name[24];
    char path[1200];
    size_t url_length = strlen(url);
    page_store_file_name(url, url_length, name);
    if (file_path(path, sizeof path, store->directory, name) != 0)
        return -1;
    size_t length = 0;
    int too_large = 0;
    uint8_t *bytes = file_read_all(path, store->maximum_bytes + 4096, &length, &too_large);
    if (!bytes) {
        if (too_large)
            unlink(path);
        return -1;
    }
    int status = page_store_decode(arena, bytes, length, page);
    free(bytes);
    if (status != 0) {
        unlink(path);
        return -1;
    }
    if (page->url_length != url_length || memcmp(page->url, url, url_length) != 0)
        return -1;  // another URL with the same hash owns this file
    return 0;
}

typedef struct PageFile {
    char name[24];
    int64_t modified;
    uint64_t bytes;
} PageFile;

static int by_age(const void *left, const void *right)
{
    const PageFile *a = left;
    const PageFile *b = right;
    return a->modified < b->modified ? -1 : (a->modified > b->modified ? 1 : 0);
}

// Every *.page in the directory with its size and mtime: malloc'd array, count in *count.
static PageFile *list_pages(const char *directory, uint32_t *count)
{
    *count = 0;
    DIR *listing = opendir(directory);
    if (!listing)
        return NULL;
    uint32_t capacity = 64;
    PageFile *files = malloc(capacity * sizeof *files);
    struct dirent *item;
    while (files && (item = readdir(listing)) != NULL) {
        size_t name_length = strlen(item->d_name);
        if (name_length != 21 || strcmp(item->d_name + 16, suffix) != 0)
            continue;
        char path[1200];
        struct stat status;
        if (file_path(path, sizeof path, directory, item->d_name) != 0 || stat(path, &status) != 0)
            continue;
        if (*count == capacity) {
            capacity *= 2;
            PageFile *grown = realloc(files, capacity * sizeof *files);
            if (!grown)
                break;
            files = grown;
        }
        PageFile *file = &files[*count];
        memcpy(file->name, item->d_name, name_length + 1);
        // The same field under Darwin's name: the core also builds for the macOS skin.
#ifdef __APPLE__
        file->modified = (int64_t)status.st_mtimespec.tv_sec * 1000 + status.st_mtimespec.tv_nsec / 1000000;
#elif defined(_WIN32)
        file->modified = (int64_t)status.st_mtime * 1000;  // whole seconds: all Windows' stat keeps
#else
        file->modified = (int64_t)status.st_mtim.tv_sec * 1000 + status.st_mtim.tv_nsec / 1000000;
#endif
        file->bytes = (uint64_t)status.st_size;
        (*count)++;
    }
    closedir(listing);
    return files;
}

typedef struct SaveJob {
    PageStore *store;
    int64_t fetched_at;
} SaveJob;

// Writer thread, after the page file was written: its mtime is the age eviction goes by, so
// it is set to the fetch time explicitly; then the oldest go until both caps hold.
static void finish_save(void *opaque, const char *directory, const char *name, int status)
{
    SaveJob *job = opaque;
    if (status == 0) {
        char path[1200];
        if (file_path(path, sizeof path, directory, name) == 0) {
            os_set_modified(path, job->fetched_at);
        }
        uint32_t count = 0;
        PageFile *files = list_pages(directory, &count);
        if (files) {
            qsort(files, count, sizeof *files, by_age);
            uint64_t total = 0;
            for (uint32_t index = 0; index < count; index++)
                total += files[index].bytes;
            uint32_t remaining = count;
            for (uint32_t index = 0; index < count && (remaining > job->store->maximum_pages || total > job->store->maximum_bytes); index++) {
                if (strcmp(files[index].name, name) == 0)
                    continue;
                char path[1200];
                if (file_path(path, sizeof path, directory, files[index].name) == 0 && unlink(path) == 0) {
                    remaining--;
                    total -= files[index].bytes;
                }
            }
            free(files);
        }
    }
    free(job);
}

int page_store_save(PageStore *store, FileWriter *writer, const StoredPage *page)
{
    size_t length = 0;
    uint8_t *bytes = page_store_encode(page, &length);
    if (!bytes)
        return -1;
    if (length > store->maximum_bytes) {
        free(bytes);
        return 0;
    }
    SaveJob *job = malloc(sizeof *job);
    if (!job) {
        free(bytes);
        return -1;
    }
    job->store = store;
    job->fetched_at = page->fetched_at;
    char name[24];
    page_store_file_name(page->url, page->url_length, name);
    if (file_writer_queue(writer, store->directory, name, bytes, length, finish_save, job) != 0) {
        free(job);
        return -1;
    }
    return 0;
}

void page_store_usage(const PageStore *store, uint32_t *pages, uint64_t *bytes)
{
    uint32_t count = 0;
    PageFile *files = list_pages(store->directory, &count);
    *pages = count;
    *bytes = 0;
    for (uint32_t index = 0; index < count && files; index++)
        *bytes += files[index].bytes;
    free(files);
}

uint32_t page_store_clear(PageStore *store)
{
    uint32_t count = 0;
    PageFile *files = list_pages(store->directory, &count);
    uint32_t deleted = 0;
    for (uint32_t index = 0; index < count && files; index++) {
        char path[1200];
        if (file_path(path, sizeof path, store->directory, files[index].name) == 0 && unlink(path) == 0)
            deleted++;
    }
    free(files);
    return deleted;
}
