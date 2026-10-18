// LD_PRELOAD shim: counts malloc/calloc/realloc/free (and the aligned variants) and tracks
// live and peak bytes through malloc_usable_size. Host measurement only, never shipped.
// The harness reads the counters through alloc_count_read (found with dlsym, so the
// harness also runs without the shim and then reports times only).
//
// dlsym can itself call calloc before the real one is known; those few early calls are
// served from a static buffer and never freed.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <malloc.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct AllocCounts {
    uint64_t malloc_calls;
    uint64_t calloc_calls;
    uint64_t realloc_calls;
    uint64_t free_calls;      // non-NULL frees only
    uint64_t aligned_calls;
    int64_t live_bytes;
    int64_t peak_bytes;
} AllocCounts;

static AllocCounts counts;
static void *(*real_malloc)(size_t);
static void *(*real_calloc)(size_t, size_t);
static void *(*real_realloc)(void *, size_t);
static void (*real_free)(void *);
static int (*real_posix_memalign)(void **, size_t, size_t);
static void *(*real_aligned_alloc)(size_t, size_t);
static size_t (*real_usable_size)(void *);
static char bootstrap[65536];
static size_t bootstrap_used;
static int resolving;

static void resolve(void)
{
    if (real_malloc || resolving)
        return;
    resolving = 1;
    real_malloc = dlsym(RTLD_NEXT, "malloc");
    real_calloc = dlsym(RTLD_NEXT, "calloc");
    real_realloc = dlsym(RTLD_NEXT, "realloc");
    real_free = dlsym(RTLD_NEXT, "free");
    real_posix_memalign = dlsym(RTLD_NEXT, "posix_memalign");
    real_aligned_alloc = dlsym(RTLD_NEXT, "aligned_alloc");
    real_usable_size = dlsym(RTLD_NEXT, "malloc_usable_size");
    resolving = 0;
}

static int from_bootstrap(void *pointer)
{
    return (char *)pointer >= bootstrap && (char *)pointer < bootstrap + sizeof bootstrap;
}

static void note_alloc(void *pointer)
{
    if (!pointer)
        return;
    counts.live_bytes += (int64_t)real_usable_size(pointer);
    if (counts.live_bytes > counts.peak_bytes)
        counts.peak_bytes = counts.live_bytes;
}

static void note_free(void *pointer)
{
    if (pointer)
        counts.live_bytes -= (int64_t)real_usable_size(pointer);
}

void *malloc(size_t size)
{
    resolve();
    if (!real_malloc) {
        void *pointer = bootstrap + bootstrap_used;
        bootstrap_used += (size + 15) & ~(size_t)15;
        return pointer;
    }
    counts.malloc_calls++;
    void *pointer = real_malloc(size);
    note_alloc(pointer);
    return pointer;
}

void *calloc(size_t count, size_t size)
{
    resolve();
    if (!real_calloc) {
        void *pointer = bootstrap + bootstrap_used;
        bootstrap_used += (count * size + 15) & ~(size_t)15;
        memset(pointer, 0, count * size);
        return pointer;
    }
    counts.calloc_calls++;
    void *pointer = real_calloc(count, size);
    note_alloc(pointer);
    return pointer;
}

void *realloc(void *old, size_t size)
{
    resolve();
    counts.realloc_calls++;
    if (old && from_bootstrap(old)) {
        void *pointer = real_malloc(size);
        memcpy(pointer, old, size);
        note_alloc(pointer);
        return pointer;
    }
    note_free(old);
    void *pointer = real_realloc(old, size);
    if (!pointer && size && old)
        note_alloc(old);  // failed realloc keeps the old block
    note_alloc(pointer);
    return pointer;
}

void free(void *pointer)
{
    resolve();
    if (!pointer || from_bootstrap(pointer))
        return;
    counts.free_calls++;
    note_free(pointer);
    real_free(pointer);
}

int posix_memalign(void **out, size_t alignment, size_t size)
{
    resolve();
    counts.aligned_calls++;
    int status = real_posix_memalign(out, alignment, size);
    if (status == 0)
        note_alloc(*out);
    return status;
}

void *aligned_alloc(size_t alignment, size_t size)
{
    resolve();
    counts.aligned_calls++;
    void *pointer = real_aligned_alloc(alignment, size);
    note_alloc(pointer);
    return pointer;
}

void alloc_count_read(AllocCounts *out)
{
    *out = counts;
}

// Starts a new peak window at the current live size.
void alloc_count_reset_peak(void)
{
    counts.peak_bytes = counts.live_bytes;
}
