// Lifetime arenas. Each lifetime (process, tab, page, page load, frame) owns one Arena and
// frees it in one step; nothing inside is freed on its own at teardown. Two ways in:
//
//   arena_push       bump allocation. Gone only when the arena dies (or is reset).
//   arena_alloc / arena_resize / arena_release
//                    size-classed blocks with per-class free lists, for things that grow
//                    or churn within the lifetime: the DOM's arrays, QuickJS's heap (its
//                    GC frees during the page's life, and that memory should come back to
//                    the page rather than pile up until navigation).
//
// Not thread-safe: an arena belongs to one thread at a time (a page arena is built on the
// network thread while parsing, then handed to the JS thread with its document).
//
// Under ASan, released blocks and unused chunk tails are poisoned, so a use-after-release
// inside an arena is still a report instead of silently reading recycled memory.
#ifndef BROWSER_ARENA_H
#define BROWSER_ARENA_H

#include <stddef.h>
#include <stdint.h>

#define ARENA_CLASS_COUNT 112

typedef struct ArenaChunk ArenaChunk;

typedef struct Arena {
    ArenaChunk *chunk;        // newest chunk; older ones hang off chunk->previous
    size_t next_chunk_bytes;  // grows x2 per chunk up to ARENA_MAXIMUM_CHUNK
    size_t reserved_bytes;    // sum of chunk sizes: the arena's real footprint
    size_t pushed_bytes;      // handed out by arena_push (class blocks included): reserved - pushed is chunk tail
    // The most reserved_bytes reached before an arena_reset (about:memory). Arenas that never
    // reset peak at reserved_bytes itself; the frame, scratch and fetch-slot arenas reset all
    // the time and would show only their idle size without it.
    size_t high_water_bytes;
    uint32_t chunk_count;
    void *free_lists[ARENA_CLASS_COUNT];
} Arena;

// The Arena header lives in its own first chunk: creating an arena is one malloc.
Arena *arena_create(size_t first_chunk_bytes);
void arena_destroy(Arena *arena);
// Back to empty, keeping the first chunk (frame arenas: zero mallocs per frame once warm).
void arena_reset(Arena *arena);

// 16-byte aligned; NULL when the system is out of memory.
void *arena_push(Arena *arena, size_t size);

// Blocks with a 16-byte header naming their size class; 16-byte aligned. resize keeps the
// block when the new size still fits its class. release puts it on its class's free list.
void *arena_alloc(Arena *arena, size_t size);
void *arena_resize(Arena *arena, void *block, size_t size);
void arena_release(Arena *arena, void *block);
// Usable bytes of a block from arena_alloc (its class size minus the header).
size_t arena_block_size(const void *block);

#endif
