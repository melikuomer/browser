// Per-URL bytecode cache on disk: see script_cache.h for what and why.
//
// File layout, little-endian as the device writes it (a cache never leaves the device):
//   0  "BRSC"                  8  checksum of bytes [16, end)
//   4  u32 format version     16  u32 engine id length, u32 URL length
//                             24  u64 source length, u64 source hash, u64 bytecode length
//                             48  u32 eval type (global script or module), u32 zero
//   56 engine id, URL, bytecode (JS_WriteObject with source text and debug info kept:
//      Function.prototype.toString and error line numbers must not change between a
//      first and a second visit; the source text makes files 1.3-4.6x bigger)
// Written to <name>.tmp and renamed over <name>.bc, so a reader sees an old file or a whole
// new one. No fsync: after a power cut a renamed file may hold garbage, which the checksum
// turns into a miss.
#include "script_cache.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "timing.h"

#define FILE_MAGIC "BRSC"
#define FORMAT_VERSION 1u
#define HEADER_BYTES 56
#define CHECKSUM_SEED 0x5C0FFEE5ull
#define SOURCE_SEED 0x50A6CE5ull
#define NAME_SEED 0x4A3Eull
// A file bigger than this is not ours (the largest Speedometer bundle, CodeMirror, writes
// ~9 MB with its source text).
#define LARGEST_FILE ((uint64_t)256 << 20)

struct ScriptCache {
    char directory[512];
    char engine_id[128];
    uint32_t engine_id_length;
    uint64_t capacity;
    // Stats, the byte total and every file operation: scripts run on one JS thread today,
    // but nothing here should depend on that.
    pthread_mutex_t lock;
    ScriptCacheStats stats;
};

// 64-bit hash, four independent lanes of 8 bytes so the multiplies overlap (a single lane
// was latency-bound at ~1 cycle per byte, more than the bytecode read it guards for large
// files). Not cryptographic: it catches corruption and changed sources, and the cache
// directory is the app's own. Any single changed 8-byte word changes the result (every
// step is invertible in the state); two changed words collide with odds ~2^-64.
static uint64_t mix(uint64_t lane, uint64_t word)
{
    lane ^= word * 0xFF51AFD7ED558CCDull;
    lane = (lane << 31) | (lane >> 33);
    return lane * 0xC4CEB9FE1A85EC53ull;
}

static uint64_t hash_bytes(const void *data, size_t length, uint64_t seed)
{
    const unsigned char *bytes = data;
    uint64_t lanes[4] = {seed, seed ^ 0x9E3779B97F4A7C15ull, seed ^ 0xBF58476D1CE4E5B9ull, seed ^ 0x94D049BB133111EBull};
    size_t position = 0;
    while (position + 32 <= length) {
        uint64_t words[4];
        memcpy(words, bytes + position, 32);
        lanes[0] = mix(lanes[0], words[0]);
        lanes[1] = mix(lanes[1], words[1]);
        lanes[2] = mix(lanes[2], words[2]);
        lanes[3] = mix(lanes[3], words[3]);
        position += 32;
    }
    uint64_t hash = lanes[0] ^ (lanes[1] * 3) ^ (lanes[2] * 5) ^ (lanes[3] * 7) ^ (uint64_t)length;
    while (position < length) {
        uint64_t word = 0;
        size_t take = length - position < 8 ? length - position : 8;
        memcpy(&word, bytes + position, take);
        hash = mix(hash, word);
        position += take;
    }
    hash ^= hash >> 33;
    hash *= 0xFF51AFD7ED558CCDull;
    hash ^= hash >> 33;
    return hash;
}

static uint32_t get_u32(const unsigned char *bytes)
{
    uint32_t value;
    memcpy(&value, bytes, 4);
    return value;
}

static uint64_t get_u64(const unsigned char *bytes)
{
    uint64_t value;
    memcpy(&value, bytes, 8);
    return value;
}

static void put_u32(unsigned char *bytes, uint32_t value)
{
    memcpy(bytes, &value, 4);
}

static void put_u64(unsigned char *bytes, uint64_t value)
{
    memcpy(bytes, &value, 8);
}

static int ends_with(const char *name, const char *suffix)
{
    size_t length = strlen(name);
    size_t suffix_length = strlen(suffix);
    return length > suffix_length && strcmp(name + length - suffix_length, suffix) == 0;
}

// External scripts and modules, by URL. Inline scripts are named "<page> inline script N" or
// "<page>#inline-module-N" by the shell (PageScripts.java).
static int cacheable(const char *url, size_t length)
{
    if (length < SCRIPT_CACHE_MINIMUM_SOURCE)
        return 0;
    if (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0)
        return 0;
    return strchr(url, ' ') == NULL && strstr(url, "#inline-module-") == NULL;
}

static void path_for(const ScriptCache *cache, const char *url, char *path, size_t capacity)
{
    snprintf(path, capacity, "%s/%016llx.bc", cache->directory, (unsigned long long)hash_bytes(url, strlen(url), NAME_SEED));
}

typedef struct CacheFile {
    char name[256];
    uint64_t size;
    struct timespec modified;
} CacheFile;

static int older_first(const void *left, const void *right)
{
    const CacheFile *a = left;
    const CacheFile *b = right;
    if (a->modified.tv_sec != b->modified.tv_sec)
        return a->modified.tv_sec < b->modified.tv_sec ? -1 : 1;
    if (a->modified.tv_nsec != b->modified.tv_nsec)
        return a->modified.tv_nsec < b->modified.tv_nsec ? -1 : 1;
    return 0;
}

// Recounts the directory and, over the cap, deletes the least recently used files (a hit
// refreshes a file's mtime) down to three quarters of it, so a full cache does not scan the
// directory on every write. keep (a path or NULL) is never deleted. Caller holds the lock.
static void evict_locked(ScriptCache *cache, const char *keep)
{
    DIR *listing = opendir(cache->directory);
    if (!listing)
        return;
    CacheFile *files = NULL;
    size_t count = 0;
    size_t capacity = 0;
    uint64_t total = 0;
    for (struct dirent *entry; (entry = readdir(listing));) {
        if (!ends_with(entry->d_name, ".bc") || strlen(entry->d_name) >= sizeof files->name)
            continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", cache->directory, entry->d_name);
        struct stat info;
        if (stat(path, &info) != 0)
            continue;
        if (count == capacity) {
            capacity = capacity ? capacity * 2 : 64;
            CacheFile *grown = realloc(files, capacity * sizeof *files);
            if (!grown)
                break;
            files = grown;
        }
        snprintf(files[count].name, sizeof files[count].name, "%s", entry->d_name);
        files[count].size = (uint64_t)info.st_size;
        files[count].modified = info.st_mtim;
        total += (uint64_t)info.st_size;
        count++;
    }
    closedir(listing);
    if (total > cache->capacity) {
        qsort(files, count, sizeof *files, older_first);
        uint64_t target = cache->capacity / 4 * 3;
        for (size_t index = 0; index < count && total > target; index++) {
            char path[1024];
            snprintf(path, sizeof path, "%s/%s", cache->directory, files[index].name);
            if (keep && strcmp(path, keep) == 0)
                continue;
            if (unlink(path) == 0) {
                total -= files[index].size;
                cache->stats.evictions++;
            }
        }
    }
    cache->stats.bytes = total;
    free(files);
}

ScriptCache *script_cache_open(const char *directory, const char *engine_id, uint64_t capacity_bytes)
{
    size_t directory_length = strlen(directory);
    size_t engine_id_length = strlen(engine_id);
    ScriptCache *cache = calloc(1, sizeof *cache);
    if (!cache || directory_length + 32 >= sizeof cache->directory || engine_id_length >= sizeof cache->engine_id) {
        free(cache);
        return NULL;
    }
    memcpy(cache->directory, directory, directory_length + 1);
    memcpy(cache->engine_id, engine_id, engine_id_length + 1);
    cache->engine_id_length = (uint32_t)engine_id_length;
    cache->capacity = capacity_bytes;
    if (mkdir(directory, 0700) != 0 && errno != EEXIST) {
        free(cache);
        return NULL;
    }
    DIR *listing = opendir(directory);
    if (!listing) {
        free(cache);
        return NULL;
    }
    // A write the process did not finish (killed between write and rename).
    for (struct dirent *entry; (entry = readdir(listing));) {
        if (ends_with(entry->d_name, ".tmp")) {
            char path[1024];
            snprintf(path, sizeof path, "%s/%s", directory, entry->d_name);
            unlink(path);
        }
    }
    closedir(listing);
    pthread_mutex_init(&cache->lock, NULL);
    pthread_mutex_lock(&cache->lock);
    evict_locked(cache, NULL);
    pthread_mutex_unlock(&cache->lock);
    return cache;
}

void script_cache_close(ScriptCache *cache)
{
    if (!cache)
        return;
    pthread_mutex_destroy(&cache->lock);
    free(cache);
}

void script_cache_stats(const ScriptCache *cache, ScriptCacheStats *stats)
{
    memset(stats, 0, sizeof *stats);
    if (!cache)
        return;
    pthread_mutex_lock((pthread_mutex_t *)&cache->lock);
    *stats = cache->stats;
    pthread_mutex_unlock((pthread_mutex_t *)&cache->lock);
}

typedef enum { ENTRY_MISSING, ENTRY_HIT, ENTRY_DIFFERENT, ENTRY_CORRUPT, ENTRY_STALE } EntryState;

static int read_whole(int descriptor, unsigned char *buffer, size_t size)
{
    size_t done = 0;
    while (done < size) {
        ssize_t got = read(descriptor, buffer + done, size - done);
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0)
            return -1;
        done += (size_t)got;
    }
    return 0;
}

// The cached value for url, or JS_UNDEFINED with *state saying why not. Caller holds the lock.
static JSValue read_entry(ScriptCache *cache, Arena *scratch, JSContext *context, const char *path, const char *url, const char *source,
                          size_t length, int eval_type, EntryState *state, uint64_t *file_size)
{
    *state = ENTRY_MISSING;
    *file_size = 0;
    int descriptor = open(path, O_RDONLY | O_CLOEXEC);
    if (descriptor < 0)
        return JS_UNDEFINED;
    struct stat info;
    if (fstat(descriptor, &info) != 0) {
        close(descriptor);
        return JS_UNDEFINED;
    }
    uint64_t size = (uint64_t)info.st_size;
    *file_size = size;
    *state = ENTRY_CORRUPT;
    if (size < HEADER_BYTES || size > LARGEST_FILE) {
        close(descriptor);
        return JS_UNDEFINED;
    }
    unsigned char *bytes = arena_alloc(scratch, (size_t)size);
    if (!bytes) {
        close(descriptor);
        *state = ENTRY_MISSING;  // no memory is not the file's fault
        return JS_UNDEFINED;
    }
    int failed = read_whole(descriptor, bytes, (size_t)size);
    close(descriptor);
    JSValue value = JS_UNDEFINED;
    if (failed || memcmp(bytes, FILE_MAGIC, 4) != 0 || get_u32(bytes + 4) != FORMAT_VERSION ||
        get_u64(bytes + 8) != hash_bytes(bytes + 16, (size_t)size - 16, CHECKSUM_SEED))
        goto done;
    uint32_t engine_length = get_u32(bytes + 16);
    uint32_t url_length = get_u32(bytes + 20);
    uint64_t source_length = get_u64(bytes + 24);
    uint64_t source_hash = get_u64(bytes + 32);
    uint64_t bytecode_length = get_u64(bytes + 40);
    uint32_t kind = get_u32(bytes + 48);
    if ((uint64_t)HEADER_BYTES + engine_length + url_length + bytecode_length != size)
        goto done;
    const unsigned char *engine = bytes + HEADER_BYTES;
    const unsigned char *stored_url = engine + engine_length;
    const unsigned char *bytecode = stored_url + url_length;
    if (engine_length != cache->engine_id_length || memcmp(engine, cache->engine_id, engine_length) != 0) {
        *state = ENTRY_STALE;
        goto done;
    }
    *state = ENTRY_DIFFERENT;
    size_t url_string_length = strlen(url);
    if (url_length != url_string_length || memcmp(stored_url, url, url_length) != 0 || kind != (uint32_t)eval_type ||
        source_length != length || source_hash != hash_bytes(source, length, SOURCE_SEED))
        goto done;
    value = JS_ReadObject(context, bytecode, (size_t)bytecode_length, JS_READ_OBJ_BYTECODE);
    int expected_tag = eval_type == JS_EVAL_TYPE_MODULE ? JS_TAG_MODULE : JS_TAG_FUNCTION_BYTECODE;
    if (JS_IsException(value)) {
        JS_FreeValue(context, JS_GetException(context));
        value = JS_UNDEFINED;
        *state = ENTRY_CORRUPT;
    } else if (JS_VALUE_GET_TAG(value) != expected_tag) {
        // A module read back has joined the realm's module list already; with the kind
        // checked above this does not happen short of a bad file that passed the checksum.
        JS_FreeValue(context, value);
        value = JS_UNDEFINED;
        *state = ENTRY_CORRUPT;
    } else {
        *state = ENTRY_HIT;
    }
done:
    arena_release(scratch, bytes);
    return value;
}

// Writes compiled for url (a miss). Failures leave the cache as it was. Caller holds the lock.
static void write_entry(ScriptCache *cache, Arena *scratch, JSContext *context, const char *path, const char *url, const char *source,
                        size_t length, int eval_type, JSValueConst compiled)
{
    size_t bytecode_length = 0;
    uint8_t *bytecode = JS_WriteObject(context, &bytecode_length, compiled, JS_WRITE_OBJ_BYTECODE);
    if (!bytecode) {
        JS_FreeValue(context, JS_GetException(context));
        return;
    }
    size_t url_length = strlen(url);
    size_t size = HEADER_BYTES + cache->engine_id_length + url_length + bytecode_length;
    unsigned char *bytes = size <= LARGEST_FILE ? arena_alloc(scratch, size) : NULL;
    if (!bytes) {
        js_free(context, bytecode);
        return;
    }
    memcpy(bytes, FILE_MAGIC, 4);
    put_u32(bytes + 4, FORMAT_VERSION);
    put_u32(bytes + 16, cache->engine_id_length);
    put_u32(bytes + 20, (uint32_t)url_length);
    put_u64(bytes + 24, length);
    put_u64(bytes + 32, hash_bytes(source, length, SOURCE_SEED));
    put_u64(bytes + 40, bytecode_length);
    put_u32(bytes + 48, (uint32_t)eval_type);
    put_u32(bytes + 52, 0);
    memcpy(bytes + HEADER_BYTES, cache->engine_id, cache->engine_id_length);
    memcpy(bytes + HEADER_BYTES + cache->engine_id_length, url, url_length);
    memcpy(bytes + HEADER_BYTES + cache->engine_id_length + url_length, bytecode, bytecode_length);
    js_free(context, bytecode);
    put_u64(bytes + 8, hash_bytes(bytes + 16, size - 16, CHECKSUM_SEED));
    char temporary[1100];
    snprintf(temporary, sizeof temporary, "%s.tmp", path);
    int descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    int written = descriptor >= 0;
    size_t done = 0;
    while (written && done < size) {
        ssize_t wrote = write(descriptor, bytes + done, size - done);
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            written = 0;
        else
            done += (size_t)wrote;
    }
    if (descriptor >= 0 && close(descriptor) != 0)
        written = 0;
    arena_release(scratch, bytes);
    struct stat old;
    uint64_t old_size = stat(path, &old) == 0 ? (uint64_t)old.st_size : 0;
    if (!written || rename(temporary, path) != 0) {
        unlink(temporary);
        return;
    }
    cache->stats.writes++;
    cache->stats.bytes = cache->stats.bytes - (old_size <= cache->stats.bytes ? old_size : cache->stats.bytes) + size;
    if (cache->stats.bytes > cache->capacity)
        evict_locked(cache, path);
}

JSValue script_cache_compile(ScriptCache *cache, Arena *scratch, JSContext *context, const char *source, size_t length, const char *url,
                             int eval_type)
{
    if (!cache || !cacheable(url, length)) {
        TIMING_START(compile_started);
        JSValue compiled = JS_Eval(context, source, length, url, eval_type | JS_EVAL_FLAG_COMPILE_ONLY);
        TIMING_ADD(compile_started, script_compile_ms, script_compiles);
        return compiled;
    }
    char path[1024];
    path_for(cache, url, path, sizeof path);
    pthread_mutex_lock(&cache->lock);
    TIMING_START(read_started);
    EntryState state;
    uint64_t file_size;
    JSValue cached = read_entry(cache, scratch, context, path, url, source, length, eval_type, &state, &file_size);
    if (state == ENTRY_HIT) {
        cache->stats.hits++;
        // Least recently used goes first when the directory is over its cap.
        utimensat(AT_FDCWD, path, NULL, 0);
        pthread_mutex_unlock(&cache->lock);
        TIMING_ADD(read_started, script_cache_read_ms, script_cache_hits);
        if (eval_type == JS_EVAL_TYPE_MODULE && JS_ResolveModuleKeepFailed(context, cached) < 0) {
            JS_FreeValue(context, cached);
            return JS_EXCEPTION;
        }
        return cached;
    }
    if (state == ENTRY_CORRUPT || state == ENTRY_STALE) {
        if (unlink(path) == 0)
            cache->stats.bytes -= file_size <= cache->stats.bytes ? file_size : cache->stats.bytes;
        if (state == ENTRY_CORRUPT)
            cache->stats.rejected_corrupt++;
        else
            cache->stats.rejected_engine++;
    }
    cache->stats.misses++;
    pthread_mutex_unlock(&cache->lock);
    TIMING_START(compile_started);
    JSValue compiled = JS_Eval(context, source, length, url, eval_type | JS_EVAL_FLAG_COMPILE_ONLY);
    TIMING_ADD(compile_started, script_compile_ms, script_compiles);
    if (JS_IsException(compiled))
        return compiled;
    TIMING_START(write_started);
    pthread_mutex_lock(&cache->lock);
    write_entry(cache, scratch, context, path, url, source, length, eval_type, compiled);
    pthread_mutex_unlock(&cache->lock);
    TIMING_ADD(write_started, script_cache_write_ms, script_cache_writes);
    return compiled;
}
