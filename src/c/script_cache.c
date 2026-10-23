// Per-URL bytecode cache on disk: see script_cache.h for what and why.
//
// File layout, little-endian as the device writes it (a cache never leaves the device):
//   0  "BRSC"                  8  checksum of bytes [16, end)
//   4  u32 format version     16  u32 engine id length, u32 URL length
//                             24  u64 source length, u64 source hash, u64 bytecode length
//                             48  u32 eval type (global script or module), u32 zero
//   56 engine id, URL, bytecode (JS_WriteObjectWithSourceOffsets, debug info kept: error line
//      numbers must not change between a first and a second visit, nor must
//      Function.prototype.toString, so every function's source is kept too, but as an offset
//      into the script, whose text the reader has anyway: it hashed it to get here. With the
//      text itself the files were 1.3-4.6x bigger and reading them 15-35 % slower, measured
//      in reports/js-engine/bytecode-cache.md.)
// Compiled again and written by the writer thread (write_job says why) to <name>.bc.<pid>.<cache>.tmp and renamed over <name>.bc, so a
// reader sees an old file or a whole new one, and two caches on one directory (tests, a second
// process) never write into the same temporary file.
//
// No fsync, still, though it would now cost the JS thread nothing: after a power cut a renamed
// file may hold garbage, and the checksum turns that into a miss, so fsync would buy nothing a
// recompile does not, while forcing a flash write-back during page loads (their reads queue
// behind it on the phone's one storage device).
//
// Locking: cache->lock guards the queue and the stats, and is never held across a file
// operation, a hash or JS_ReadObject, so the JS thread waits on it for a few instructions at
// most. Files are not locked at all: rename is atomic, and unlinking a file someone has open
// is harmless on POSIX. A JS-thread unlink of a corrupt file can race the writer renaming a
// fresh one into place and delete the fresh one; that costs one recompile.
#include "script_cache.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>  // SYS_gettid for the writer's nice value; macOS has neither
#endif
#include <unistd.h>

#include "os.h"
#include "timing.h"

#define FILE_MAGIC "BRSC"
#define FORMAT_VERSION 2u  // 2 (#65): function sources as offsets into the script
#define HEADER_BYTES 56
#define CHECKSUM_SEED 0x5C0FFEE5ull
#define SOURCE_SEED 0x50A6CE5ull
#define NAME_SEED 0x4A3Eull
// A file bigger than this is not ours (the largest Speedometer bundle, CodeMirror, writes
// ~9 MB with its source text).
#define LARGEST_FILE ((uint64_t)256 << 20)

// A script the writer thread has yet to compile and write: its source, NUL, its URL, NUL, in
// one malloc'd block (not page-arena memory: the page may be gone before the writer gets to
// it). size is the block's, which is what the queue's byte bound counts.
typedef struct WriteJob {
    uint64_t name_hash;
    char *source;
    size_t length;
    size_t size;
    int eval_type;
} WriteJob;

struct ScriptCache {
    char directory[512];
    char engine_id[128];
    uint32_t engine_id_length;
    uint64_t capacity;
    pthread_t writer;
    pthread_mutex_t lock;
    pthread_cond_t wake;  // the writer: a job arrived, or pause/close changed
    pthread_cond_t idle;  // script_cache_flush: nothing queued, nothing in hand
    // Everything below is guarded by lock.
    WriteJob jobs[SCRIPT_CACHE_QUEUE_JOBS];  // a ring: first, then count after it
    uint32_t job_first;
    uint32_t job_count;
    size_t queued_bytes;
    int busy;     // the writer is working outside the lock: startup scan, a write, eviction
    int paused;
    int closing;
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

static void path_for(const ScriptCache *cache, uint64_t name_hash, char *path, size_t capacity)
{
    snprintf(path, capacity, "%s/%016llx.bc", cache->directory, (unsigned long long)name_hash);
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
// directory on every write. keep (a path or NULL) is never deleted. Writer thread, lock not
// held: it only takes it to publish the new total.
static void evict(ScriptCache *cache, const char *keep)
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
#if defined(__APPLE__)
        files[count].modified = info.st_mtimespec;  // the same timespec under Darwin's name
#elif defined(_WIN32)
        files[count].modified.tv_sec = info.st_mtime;  // whole seconds: all Windows' stat keeps
        files[count].modified.tv_nsec = 0;
#else
        files[count].modified = info.st_mtim;
#endif
        total += (uint64_t)info.st_size;
        count++;
    }
    closedir(listing);
    uint64_t evicted = 0;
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
                evicted++;
            }
        }
    }
    free(files);
    pthread_mutex_lock(&cache->lock);
    cache->stats.bytes = total;
    cache->stats.evictions += evicted;
    pthread_mutex_unlock(&cache->lock);
}

// The writer's module loader: every import is an empty module. Compiling a module resolves
// its imports (QuickJS loads them as part of JS_Eval), but the bytes JS_WriteObject writes
// for it name its imports by specifier and do not depend on what they are; the page's own
// loader links the real ones after a read (JS_ResolveModuleKeepFailed).
static JSModuleDef *empty_module(JSContext *context, const char *name, void *opaque)
{
    (void)opaque;
    JSValue module = JS_Eval(context, "", 0, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(module))
        return NULL;
    JSModuleDef *definition = JS_VALUE_GET_PTR(module);
    JS_FreeValue(context, module);
    return definition;
}

// Compiles one queued script in a runtime of its own and writes its file. Failures leave the
// cache as it was. Writer thread, lock not held.
//
// Why compile again rather than serialize the page's compile: JS_WriteObject has to run on the
// thread that owns the page's runtime, and it measured 3-8 % of a compile (bigger files, more:
// facebook's 1.1 MB script compiles in 136 ms and serializes in 10). Compiling a second time
// here costs the JS thread one copy of the source instead. Bytecode belongs to no runtime (the
// prelude ships the same way), and the same engine compiling the same bytes under the same
// name and flags writes the same program. A runtime per script: nothing accumulates between
// jobs (the modules a compile registers, atoms), and it is freed whole when the file is written.
static void write_job(ScriptCache *cache, WriteJob *job)
{
    JSRuntime *runtime = JS_NewRuntime();
    if (!runtime)
        return;
    JSContext *context = JS_NewContext(runtime);
    if (!context) {
        JS_FreeRuntime(runtime);
        return;
    }
    JS_SetModuleLoaderFunc(runtime, NULL, empty_module, NULL);
    const char *url = job->source + job->length + 1;
    JSValue compiled = JS_Eval(context, job->source, job->length, url, job->eval_type | JS_EVAL_FLAG_COMPILE_ONLY);
    size_t bytecode_length = 0;
    uint8_t *bytecode = NULL;
    if (JS_IsException(compiled))
        JS_FreeValue(context, JS_GetException(context));
    else
        bytecode = JS_WriteObjectWithSourceOffsets(context, &bytecode_length, compiled, JS_WRITE_OBJ_BYTECODE, job->source, job->length);
    JS_FreeValue(context, compiled);
    size_t url_length = strlen(url);
    size_t size = HEADER_BYTES + cache->engine_id_length + url_length + bytecode_length;
    unsigned char *bytes = bytecode && size <= LARGEST_FILE ? malloc(size) : NULL;
    if (bytes) {
        memcpy(bytes, FILE_MAGIC, 4);
        put_u32(bytes + 4, FORMAT_VERSION);
        put_u32(bytes + 16, cache->engine_id_length);
        put_u32(bytes + 20, (uint32_t)url_length);
        put_u64(bytes + 24, job->length);
        put_u64(bytes + 32, hash_bytes(job->source, job->length, SOURCE_SEED));
        put_u64(bytes + 40, bytecode_length);
        put_u32(bytes + 48, (uint32_t)job->eval_type);
        put_u32(bytes + 52, 0);
        memcpy(bytes + HEADER_BYTES, cache->engine_id, cache->engine_id_length);
        memcpy(bytes + HEADER_BYTES + cache->engine_id_length, url, url_length);
        memcpy(bytes + HEADER_BYTES + cache->engine_id_length + url_length, bytecode, bytecode_length);
        put_u64(bytes + 8, hash_bytes(bytes + 16, size - 16, CHECKSUM_SEED));
    }
    if (bytecode)
        js_free(context, bytecode);
    JS_FreeContext(context);
    JS_FreeRuntime(runtime);
    if (!bytes)
        return;
    char path[1024];
    path_for(cache, job->name_hash, path, sizeof path);
    char temporary[1100];
    snprintf(temporary, sizeof temporary, "%s.%ld.%llx.tmp", path, (long)getpid(), (unsigned long long)(uintptr_t)cache);
    int descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | OS_OPEN_FLAGS, 0600);
    if (descriptor < 0 && errno == ENOENT && os_make_directory(cache->directory) == 0) {
        // The directory went while the process ran (Android trimming the app's cache, "Clear
        // cache"): made once at open, so every later write failed here and each script compiled
        // on every visit until a restart (bug hunt m17 F21).
        descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | OS_OPEN_FLAGS, 0600);
    }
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
    free(bytes);
    struct stat old;
    uint64_t old_size = stat(path, &old) == 0 ? (uint64_t)old.st_size : 0;
    if (!written || os_replace_file(temporary, path) != 0) {
        unlink(temporary);
        return;
    }
    pthread_mutex_lock(&cache->lock);
    cache->stats.writes++;
    cache->stats.bytes = cache->stats.bytes - (old_size <= cache->stats.bytes ? old_size : cache->stats.bytes) + size;
    int over = cache->stats.bytes > cache->capacity;
    pthread_mutex_unlock(&cache->lock);
    if (over)
        evict(cache, path);
}

static void *writer_main(void *argument)
{
    ScriptCache *cache = argument;
    // Below the JS and UI threads: a cache write is never what the user waits for. Linux
    // nice values are per thread (Android sets its own threads' priorities the same way).
#ifdef __linux__
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
#endif
    // A write a killed process did not finish. Another live cache on this directory (tests,
    // a second process) may lose a write in flight to this: its rename fails, nothing worse.
    DIR *listing = opendir(cache->directory);
    for (struct dirent *entry; listing && (entry = readdir(listing));) {
        if (ends_with(entry->d_name, ".tmp")) {
            char path[1024];
            snprintf(path, sizeof path, "%s/%s", cache->directory, entry->d_name);
            unlink(path);
        }
    }
    if (listing)
        closedir(listing);
    evict(cache, NULL);
    pthread_mutex_lock(&cache->lock);
    for (;;) {
        // Every time the job in hand is done, not only when the queue is empty: a flush waits
        // for "nothing queued that may run, nothing in hand", and a pause during the job makes
        // that true with jobs still queued (bug hunt m17 F12: flush slept until an unpause).
        cache->busy = 0;
        pthread_cond_broadcast(&cache->idle);
        while ((cache->job_count == 0 || cache->paused) && !cache->closing)
            pthread_cond_wait(&cache->wake, &cache->lock);
        if (cache->job_count == 0)
            break;  // closing, and everything queued is written
        WriteJob job = cache->jobs[cache->job_first];
        cache->job_first = (cache->job_first + 1) % SCRIPT_CACHE_QUEUE_JOBS;
        cache->job_count--;
        cache->queued_bytes -= job.size;
        cache->busy = 1;
        pthread_mutex_unlock(&cache->lock);
        write_job(cache, &job);
        free(job.source);
        pthread_mutex_lock(&cache->lock);
    }
    pthread_cond_broadcast(&cache->idle);
    pthread_mutex_unlock(&cache->lock);
    return NULL;
}

ScriptCache *script_cache_open(const char *directory, const char *engine_id, uint64_t capacity_bytes)
{
    size_t directory_length = strlen(directory);
    size_t engine_id_length = strlen(engine_id);
    ScriptCache *cache = calloc(1, sizeof *cache);
    if (!cache || directory_length + 64 >= sizeof cache->directory || engine_id_length >= sizeof cache->engine_id) {
        free(cache);
        return NULL;
    }
    memcpy(cache->directory, directory, directory_length + 1);
    memcpy(cache->engine_id, engine_id, engine_id_length + 1);
    cache->engine_id_length = (uint32_t)engine_id_length;
    cache->capacity = capacity_bytes;
    if (os_make_directory(directory) != 0 && errno != EEXIST) {
        free(cache);
        return NULL;
    }
    pthread_mutex_init(&cache->lock, NULL);
    pthread_cond_init(&cache->wake, NULL);
    pthread_cond_init(&cache->idle, NULL);
    // Busy until the startup scan is done, so a flush right after opening waits for it.
    cache->busy = 1;
    // Compiling recurses as deep as the script nests. QuickJS stops at JS_DEFAULT_STACK_SIZE
    // (1 MB) of stack; Android's default thread stack is about that, so give the writer room
    // above QuickJS's own limit: a too-deep script fails the compile, not the process.
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, (size_t)4 << 20);
    int started = pthread_create(&cache->writer, &attributes, writer_main, cache);
    pthread_attr_destroy(&attributes);
    if (started != 0) {
        pthread_cond_destroy(&cache->idle);
        pthread_cond_destroy(&cache->wake);
        pthread_mutex_destroy(&cache->lock);
        free(cache);
        return NULL;
    }
    return cache;
}

void script_cache_close(ScriptCache *cache)
{
    if (!cache)
        return;
    pthread_mutex_lock(&cache->lock);
    cache->closing = 1;
    cache->paused = 0;
    pthread_cond_broadcast(&cache->wake);
    pthread_mutex_unlock(&cache->lock);
    pthread_join(cache->writer, NULL);
    pthread_cond_destroy(&cache->idle);
    pthread_cond_destroy(&cache->wake);
    pthread_mutex_destroy(&cache->lock);
    free(cache);
}

void script_cache_flush(ScriptCache *cache)
{
    if (!cache)
        return;
    pthread_mutex_lock(&cache->lock);
    while ((cache->job_count > 0 && !cache->paused) || cache->busy)
        pthread_cond_wait(&cache->idle, &cache->lock);
    pthread_mutex_unlock(&cache->lock);
}

uint32_t script_cache_clear(ScriptCache *cache)
{
    if (!cache)
        return 0;
    pthread_mutex_lock(&cache->lock);
    while (cache->job_count > 0) {
        WriteJob *job = &cache->jobs[cache->job_first];
        free(job->source);
        cache->job_first = (cache->job_first + 1) % SCRIPT_CACHE_QUEUE_JOBS;
        cache->job_count--;
    }
    cache->queued_bytes = 0;
    while (cache->busy)
        pthread_cond_wait(&cache->idle, &cache->lock);
    pthread_mutex_unlock(&cache->lock);
    // Not under the lock (it is never held across a file operation): nothing is queued, and
    // only the caller's thread, the JS thread, queues, so the writer stays idle meanwhile.
    uint32_t deleted = 0;
    DIR *listing = opendir(cache->directory);
    for (struct dirent *entry; listing && (entry = readdir(listing));) {
        if (!ends_with(entry->d_name, ".bc") && !ends_with(entry->d_name, ".tmp"))
            continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", cache->directory, entry->d_name);
        if (unlink(path) == 0)
            deleted++;
    }
    if (listing)
        closedir(listing);
    pthread_mutex_lock(&cache->lock);
    cache->stats.bytes = 0;
    pthread_mutex_unlock(&cache->lock);
    return deleted;
}

void script_cache_pause_writer(ScriptCache *cache, int paused)
{
    if (!cache)
        return;
    pthread_mutex_lock(&cache->lock);
    cache->paused = paused;
    pthread_cond_broadcast(&cache->wake);
    pthread_cond_broadcast(&cache->idle);  // a flush's condition may hold now
    pthread_mutex_unlock(&cache->lock);
}

void script_cache_stats(const ScriptCache *cache, ScriptCacheStats *stats)
{
    memset(stats, 0, sizeof *stats);
    if (!cache)
        return;
    pthread_mutex_lock((pthread_mutex_t *)&cache->lock);
    *stats = cache->stats;
    stats->queued = cache->job_count;
    pthread_mutex_unlock((pthread_mutex_t *)&cache->lock);
}

static int read_whole(int descriptor, unsigned char *buffer, size_t size);

const char *script_cache_directory(const ScriptCache *cache)
{
    return cache->directory;
}

uint32_t script_cache_entries(ScriptCache *cache, ScriptCacheEntry *entries, uint32_t capacity)
{
    DIR *listing = opendir(cache->directory);
    if (!listing)
        return 0;
    uint32_t count = 0;
    for (struct dirent *entry; (entry = readdir(listing));) {
        if (!ends_with(entry->d_name, ".bc"))
            continue;
        count++;
        if (count > capacity)
            continue;
        ScriptCacheEntry *out = &entries[count - 1];
        memset(out, 0, sizeof *out);
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", cache->directory, entry->d_name);
        int descriptor = open(path, O_RDONLY | OS_OPEN_FLAGS);
        if (descriptor < 0) {
            snprintf(out->url, sizeof out->url, "(unreadable: %s)", entry->d_name);
            continue;
        }
        struct stat info;
        if (fstat(descriptor, &info) == 0) {
            out->file_bytes = (uint64_t)info.st_size;
            out->modified_ms = (int64_t)info.st_mtime * 1000;
        }
        unsigned char header[HEADER_BYTES];
        if (read_whole(descriptor, header, HEADER_BYTES) != 0 || memcmp(header, FILE_MAGIC, 4) != 0) {
            snprintf(out->url, sizeof out->url, "(not a cache file: %s)", entry->d_name);
            close(descriptor);
            continue;
        }
        uint32_t engine_length = get_u32(header + 16);
        uint32_t url_length = get_u32(header + 20);
        out->source_bytes = get_u64(header + 24);
        out->bytecode_bytes = get_u64(header + 40);
        out->module = get_u32(header + 48) == JS_EVAL_TYPE_MODULE;
        size_t take = url_length < sizeof out->url - 1 ? url_length : sizeof out->url - 1;
        if (lseek(descriptor, (off_t)(HEADER_BYTES + engine_length), SEEK_SET) < 0 || read_whole(descriptor, (unsigned char *)out->url, take) != 0)
            snprintf(out->url, sizeof out->url, "(unreadable: %s)", entry->d_name);
        close(descriptor);
    }
    closedir(listing);
    return count;
}

uint32_t script_cache_queue(ScriptCache *cache, ScriptCacheEntry *jobs, uint32_t capacity)
{
    pthread_mutex_lock(&cache->lock);
    uint32_t count = cache->job_count;
    for (uint32_t index = 0; index < count && index < capacity; index++) {
        const WriteJob *job = &cache->jobs[(cache->job_first + index) % SCRIPT_CACHE_QUEUE_JOBS];
        ScriptCacheEntry *out = &jobs[index];
        memset(out, 0, sizeof *out);
        snprintf(out->url, sizeof out->url, "%s", job->source + job->length + 1);
        out->file_bytes = job->size;
        out->source_bytes = job->length;
        out->module = job->eval_type == JS_EVAL_TYPE_MODULE;
    }
    pthread_mutex_unlock(&cache->lock);
    return count;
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

// The cached value for url, or JS_UNDEFINED with *state saying why not. Lock not held: the
// file is either an old whole one or a new whole one (see the top of the file).
static JSValue read_entry(ScriptCache *cache, Arena *scratch, JSContext *context, const char *path, const char *url, const char *source,
                          size_t length, int eval_type, EntryState *state, uint64_t *file_size)
{
    *state = ENTRY_MISSING;
    *file_size = 0;
    int descriptor = open(path, O_RDONLY | OS_OPEN_FLAGS);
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
    value = JS_ReadObjectWithSource(context, bytecode, (size_t)bytecode_length, JS_READ_OBJ_BYTECODE, source, length);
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

// Queues a copy of a missed script for the writer thread, which compiles and writes it; the JS
// thread's cost is the copy. Dropped, not waited for, when the queue is full; not queued when
// the same file is queued already (the same script on two pages before it landed).
static void queue_write(ScriptCache *cache, uint64_t name_hash, const char *url, const char *source, size_t length, int eval_type)
{
    size_t url_length = strlen(url);
    size_t size = length + 1 + url_length + 1;
    pthread_mutex_lock(&cache->lock);
    int full = cache->job_count == SCRIPT_CACHE_QUEUE_JOBS || cache->queued_bytes + size > SCRIPT_CACHE_QUEUE_BYTES || cache->closing;
    int pending = 0;
    for (uint32_t index = 0; index < cache->job_count; index++)
        pending |= cache->jobs[(cache->job_first + index) % SCRIPT_CACHE_QUEUE_JOBS].name_hash == name_hash;
    if (full && !pending)
        cache->stats.dropped++;
    pthread_mutex_unlock(&cache->lock);
    if (full || pending)
        return;
    char *copy = malloc(size);
    if (!copy)
        return;
    memcpy(copy, source, length);
    copy[length] = 0;
    memcpy(copy + length + 1, url, url_length + 1);
    pthread_mutex_lock(&cache->lock);
    // Scripts run on one JS thread today, so the room checked above is still there; checked
    // again so nothing depends on that.
    if (cache->job_count == SCRIPT_CACHE_QUEUE_JOBS || cache->queued_bytes + size > SCRIPT_CACHE_QUEUE_BYTES || cache->closing) {
        cache->stats.dropped++;
        pthread_mutex_unlock(&cache->lock);
        free(copy);
        return;
    }
    WriteJob *job = &cache->jobs[(cache->job_first + cache->job_count) % SCRIPT_CACHE_QUEUE_JOBS];
    job->name_hash = name_hash;
    job->source = copy;
    job->length = length;
    job->size = size;
    job->eval_type = eval_type;
    cache->job_count++;
    cache->queued_bytes += size;
    pthread_cond_signal(&cache->wake);
    pthread_mutex_unlock(&cache->lock);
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
    uint64_t name_hash = hash_bytes(url, strlen(url), NAME_SEED);
    char path[1024];
    path_for(cache, name_hash, path, sizeof path);
    TIMING_START(read_started);
    EntryState state;
    uint64_t file_size;
    JSValue cached = read_entry(cache, scratch, context, path, url, source, length, eval_type, &state, &file_size);
    if (state == ENTRY_HIT) {
        // Least recently used goes first when the directory is over its cap.
        os_touch(path);
        pthread_mutex_lock(&cache->lock);
        cache->stats.hits++;
        pthread_mutex_unlock(&cache->lock);
        TIMING_ADD(read_started, script_cache_read_ms, script_cache_hits);
        if (eval_type == JS_EVAL_TYPE_MODULE && JS_ResolveModuleKeepFailed(context, cached) < 0) {
            JS_FreeValue(context, cached);
            return JS_EXCEPTION;
        }
        return cached;
    }
    int removed = (state == ENTRY_CORRUPT || state == ENTRY_STALE) && unlink(path) == 0;
    pthread_mutex_lock(&cache->lock);
    if (removed)
        cache->stats.bytes -= file_size <= cache->stats.bytes ? file_size : cache->stats.bytes;
    if (state == ENTRY_CORRUPT)
        cache->stats.rejected_corrupt++;
    if (state == ENTRY_STALE)
        cache->stats.rejected_engine++;
    cache->stats.misses++;
    pthread_mutex_unlock(&cache->lock);
    TIMING_START(compile_started);
    JSValue compiled = JS_Eval(context, source, length, url, eval_type | JS_EVAL_FLAG_COMPILE_ONLY);
    TIMING_ADD(compile_started, script_compile_ms, script_compiles);
    if (JS_IsException(compiled))
        return compiled;
    TIMING_START(write_started);
    queue_write(cache, name_hash, url, source, length, eval_type);
    TIMING_ADD(write_started, script_cache_write_ms, script_cache_writes);
    return compiled;
}
