// Per-URL bytecode cache on disk (#63). QuickJS compiles a whole file eagerly before running
// it (the Speedometer bundles: 29-112 ms each on the host), and reading the bytecode back is
// 15-35x cheaper. So an external script or module, once compiled, is written to the app's
// cache directory, and the next visit reads it back instead of compiling.
//
// Keyed by URL, checked against the source's length and 64-bit hash (a changed script is a
// miss and replaces its entry) and against the engine build id (bytecode from another
// QuickJS build is never read). Every file carries a checksum over everything after it,
// verified before JS_ReadObject sees a byte: QuickJS trusts bytecode it reads.
//
// Files are made by the cache's own writer thread (#65): on a miss the JS thread compiles as
// it would without a cache and queues a copy of the source; the writer compiles it again in a
// runtime of its own, serializes it, checksums, writes, renames and evicts. The queue is
// bounded (SCRIPT_CACHE_QUEUE_JOBS scripts, SCRIPT_CACHE_QUEUE_BYTES of source); when it is
// full the write is dropped, never waited for, and the next visit compiles and tries again.
//
// Process lifetime, one per JsProcess. Not cached: inline scripts (their name is the page's
// URL plus an ordinal, so every search-results page would write new entries), sources under
// SCRIPT_CACHE_MINIMUM_SOURCE bytes (reading a file costs more than compiling them), and
// anything not named by an http(s) URL.
#ifndef BROWSER_SCRIPT_CACHE_H
#define BROWSER_SCRIPT_CACHE_H

#include <stddef.h>
#include <stdint.h>

#include "arena.h"
#include "quickjs.h"
#include "script_cache_stats.h"

#define SCRIPT_CACHE_MINIMUM_SOURCE 2048
// The writer thread's queue. 32 scripts holds every cacheable script of any one fixture page
// measured (the most: facebook, 19) even if the writer had not started on any. 32 MB of source
// is 16 copies of the largest Speedometer script (CodeMirror, 1.9 MB); transient, freed as
// each is written.
#define SCRIPT_CACHE_QUEUE_JOBS 32
#define SCRIPT_CACHE_QUEUE_BYTES ((size_t)32 << 20)

typedef struct ScriptCache ScriptCache;

// Creates directory if needed and starts the writer thread, which first deletes leftover
// temporary files, totals what is there and evicts down to the cap. NULL when the directory
// cannot be used or no thread can be started (scripts then compile as before).
ScriptCache *script_cache_open(const char *directory, const char *engine_id, uint64_t capacity_bytes);
// Finishes the queued writes (at most SCRIPT_CACHE_QUEUE_BYTES), then stops the writer.
void script_cache_close(ScriptCache *cache);
// Waits until the writer thread has nothing queued or in hand. For tests and benches.
void script_cache_flush(ScriptCache *cache);
// Holds (1) or releases (0) the writer thread between files, so tests can see a queue fill.
void script_cache_pause_writer(ScriptCache *cache, int paused);
// JS thread (the cache.clear command): drops the queued writes, waits for the one in hand,
// deletes every file. Returns the files deleted. cache may be NULL.
uint32_t script_cache_clear(ScriptCache *cache);

// What JS_Eval(source, url, eval_type | JS_EVAL_FLAG_COMPILE_ONLY) returns (a function, or
// a module whose imports are resolved), from the cache when it can. source has a NUL at
// [length]. scratch holds the file while it is checked (released before returning). cache
// may be NULL: plain compile.
JSValue script_cache_compile(ScriptCache *cache, Arena *scratch, JSContext *context, const char *source, size_t length, const char *url,
                             int eval_type);

void script_cache_stats(const ScriptCache *cache, ScriptCacheStats *stats);

// ---- about:scriptcache (#84): read on demand, never on a page's path -------------------------

typedef struct ScriptCacheEntry {
    char url[320];           // cut to fit, NUL-terminated
    uint64_t file_bytes;     // the file on disk; for a queued job, its block (source + URL)
    uint64_t source_bytes;
    uint64_t bytecode_bytes; // 0 for a queued job: not compiled yet
    int64_t modified_ms;     // wall clock (a hit refreshes it: the eviction order); 0 for a job
    int module;
} ScriptCacheEntry;
// The .bc files in the directory, headers only (lengths and URL; the bytecode is not read or
// checked), at most capacity of them in directory order. Returns how many files there are.
uint32_t script_cache_entries(ScriptCache *cache, ScriptCacheEntry *entries, uint32_t capacity);
// The writer thread's queue now, oldest first. Returns how many jobs wait.
uint32_t script_cache_queue(ScriptCache *cache, ScriptCacheEntry *jobs, uint32_t capacity);
const char *script_cache_directory(const ScriptCache *cache);

#endif
