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

typedef struct ScriptCache ScriptCache;

// Creates directory if needed, deletes leftover temporary files, totals what is there and
// evicts down to the cap. NULL when the directory cannot be used (scripts then compile as
// before).
ScriptCache *script_cache_open(const char *directory, const char *engine_id, uint64_t capacity_bytes);
void script_cache_close(ScriptCache *cache);

// What JS_Eval(source, url, eval_type | JS_EVAL_FLAG_COMPILE_ONLY) returns (a function, or
// a module whose imports are resolved), from the cache when it can. source has a NUL at
// [length]. scratch holds the file while it is checked (released before returning). cache
// may be NULL: plain compile.
JSValue script_cache_compile(ScriptCache *cache, Arena *scratch, JSContext *context, const char *source, size_t length, const char *url,
                             int eval_type);

void script_cache_stats(const ScriptCache *cache, ScriptCacheStats *stats);

#endif
