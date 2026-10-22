// The bytecode cache's counters (script_cache.h), apart from it so js_seam.h's users need not
// see QuickJS's headers.
#ifndef BROWSER_SCRIPT_CACHE_STATS_H
#define BROWSER_SCRIPT_CACHE_STATS_H

#include <stdint.h>

typedef struct ScriptCacheStats {
    uint64_t hits;
    uint64_t misses;            // compiled, cacheable (and written, unless the write failed)
    uint64_t rejected_corrupt;  // bad checksum, short file, unreadable bytecode: deleted
    uint64_t rejected_engine;   // written by another engine build: deleted
    uint64_t writes;
    uint64_t evictions;
    uint64_t bytes;             // cache files on disk now
    uint64_t dropped;           // writes not queued: the writer thread's queue was full (#65)
    uint64_t queued;            // files waiting for the writer thread now
} ScriptCacheStats;

#endif
