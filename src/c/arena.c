// See arena.h. Chunks come from malloc, nothing else here does.
#include "arena.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#define POISON(address, size) ASAN_POISON_MEMORY_REGION((address), (size))
#define UNPOISON(address, size) ASAN_UNPOISON_MEMORY_REGION((address), (size))
#else
#define POISON(address, size) ((void)(address), (void)(size))
#define UNPOISON(address, size) ((void)(address), (void)(size))
#endif

#define ALIGNMENT 16
#define HEADER_BYTES 16
// A request bigger than a quarter of this gets a chunk of its own.
#define ARENA_MAXIMUM_CHUNK ((size_t)1 << 20)
// Each new chunk is this many times the last, up to ARENA_MAXIMUM_CHUNK. Measured
// (logs/165302-measure-chunk-growth.log): doubling saved 2-3 mallocs per page load but
// left a page arena at 459 KB reserved for 235-309 KB used; equal-size chunks reserve
// 262-328 KB at the same speed. -DARENA_CHUNK_GROWTH=2 to measure it again.
#ifndef ARENA_CHUNK_GROWTH
#define ARENA_CHUNK_GROWTH 1
#endif

struct ArenaChunk {
    ArenaChunk *previous;
    size_t size;  // usable bytes after this header
    size_t used;
    size_t padding;  // keeps data 16-aligned
    unsigned char data[];
};

typedef struct BlockHeader {
    uint32_t class_index;
    uint32_t unused[3];
} BlockHeader;

// Class sizes include the header. 16-byte steps to 64, then four steps per octave (at most
// 25% slack), plus one exact class for QuickJS-ng's 4 KB block refills (4096 + header),
// which are most of what it asks for and would otherwise round up to 5120.
static size_t class_sizes[ARENA_CLASS_COUNT];
static uint32_t class_count;

static void build_classes(void)
{
    if (class_count)
        return;
    uint32_t count = 0;
    for (size_t size = 16; size <= 64; size += 16)
        class_sizes[count++] = size;
    for (size_t octave = 64; count + 5 < ARENA_CLASS_COUNT && octave < ((size_t)1 << 31); octave *= 2) {
        for (size_t step = 1; step <= 4; step++) {
            size_t size = octave + step * (octave / 4);
            if (octave == 4096 && step == 1)
                class_sizes[count++] = 4096 + HEADER_BYTES;
            class_sizes[count++] = size;
        }
    }
    class_count = count;
}

static int class_for(size_t size)
{
    size_t needed = size + HEADER_BYTES;
    uint32_t low = 0;
    uint32_t high = class_count;
    while (low < high) {
        uint32_t middle = (low + high) / 2;
        if (class_sizes[middle] < needed)
            low = middle + 1;
        else
            high = middle;
    }
    return low < class_count ? (int)low : -1;
}

static size_t align_up(size_t size)
{
    return (size + ALIGNMENT - 1) & ~(size_t)(ALIGNMENT - 1);
}

static ArenaChunk *new_chunk(size_t size)
{
    ArenaChunk *chunk = malloc(sizeof(ArenaChunk) + size);
    if (!chunk)
        return NULL;
    chunk->previous = NULL;
    chunk->size = size;
    chunk->used = 0;
    POISON(chunk->data, size);
    return chunk;
}

Arena *arena_create(size_t first_chunk_bytes)
{
    build_classes();
    size_t size = align_up(first_chunk_bytes < 1024 ? 1024 : first_chunk_bytes);
    ArenaChunk *chunk = new_chunk(size);
    if (!chunk)
        return NULL;
    UNPOISON(chunk->data, align_up(sizeof(Arena)));
    Arena *arena = (Arena *)chunk->data;
    memset(arena, 0, sizeof *arena);
    chunk->used = align_up(sizeof(Arena));
    arena->chunk = chunk;
    arena->next_chunk_bytes = size * ARENA_CHUNK_GROWTH < ARENA_MAXIMUM_CHUNK ? size * ARENA_CHUNK_GROWTH : ARENA_MAXIMUM_CHUNK;
    arena->reserved_bytes = size;
    arena->chunk_count = 1;
    return arena;
}

void arena_destroy(Arena *arena)
{
    if (!arena)
        return;
    // The Arena itself lives in the oldest chunk, so walk with a copy of the head.
    ArenaChunk *chunk = arena->chunk;
    while (chunk) {
        ArenaChunk *previous = chunk->previous;
        UNPOISON(chunk->data, chunk->size);
        free(chunk);
        chunk = previous;
    }
}

// The chunk holding the Arena header. Not necessarily the oldest: an oversized block's
// chunk is linked behind the current one, which may be this one.
static ArenaChunk *home_chunk(Arena *arena)
{
    return (ArenaChunk *)((unsigned char *)arena - offsetof(ArenaChunk, data));
}

void arena_reset(Arena *arena)
{
    if (arena->reserved_bytes > arena->high_water_bytes)
        arena->high_water_bytes = arena->reserved_bytes;
    ArenaChunk *home = home_chunk(arena);
    ArenaChunk *chunk = arena->chunk;
    while (chunk) {
        ArenaChunk *previous = chunk->previous;
        if (chunk != home) {
            UNPOISON(chunk->data, chunk->size);
            free(chunk);
        }
        chunk = previous;
    }
    size_t header = align_up(sizeof(Arena));
    POISON(home->data + header, home->size - header);
    home->previous = NULL;
    home->used = header;
    arena->chunk = home;
    arena->reserved_bytes = home->size;
    arena->pushed_bytes = 0;
    arena->chunk_count = 1;
    memset(arena->free_lists, 0, sizeof arena->free_lists);
}

void *arena_push(Arena *arena, size_t size)
{
    size = align_up(size ? size : 1);
    ArenaChunk *chunk = arena->chunk;
    if (chunk->used + size > chunk->size) {
        // Oversized requests get a chunk of their own, slotted behind the current one so
        // the current chunk's free space is not abandoned.
        if (size > ARENA_MAXIMUM_CHUNK / 4) {
            ArenaChunk *own = new_chunk(size);
            if (!own)
                return NULL;
            own->previous = chunk->previous;
            chunk->previous = own;
            own->used = size;
            arena->reserved_bytes += size;
            arena->pushed_bytes += size;
            arena->chunk_count++;
            UNPOISON(own->data, size);
            return own->data;
        }
        size_t chunk_size = arena->next_chunk_bytes;
        while (chunk_size < size)
            chunk_size *= 2;
        ArenaChunk *grown = new_chunk(chunk_size);
        if (!grown)
            return NULL;
        grown->previous = chunk;
        arena->chunk = grown;
        arena->reserved_bytes += chunk_size;
        arena->chunk_count++;
        if (arena->next_chunk_bytes < ARENA_MAXIMUM_CHUNK)
            arena->next_chunk_bytes *= ARENA_CHUNK_GROWTH;
        chunk = grown;
    }
    void *result = chunk->data + chunk->used;
    chunk->used += size;
    arena->pushed_bytes += size;
    UNPOISON(result, size);
    return result;
}

void *arena_alloc(Arena *arena, size_t size)
{
    int class_index = class_for(size);
    if (class_index < 0)
        return NULL;
    BlockHeader *header = arena->free_lists[class_index];
    if (header) {
        UNPOISON(header, class_sizes[class_index]);  // released blocks are poisoned whole
        arena->free_lists[class_index] = *(void **)(header + 1);
    } else {
        header = arena_push(arena, class_sizes[class_index]);
        if (!header)
            return NULL;
    }
    header->class_index = (uint32_t)class_index;
    // The whole class size is addressable, slack included: arena_block_size reports it as
    // usable, and QuickJS grows strings into it (JS_ConcatString2 via usable_size).
    return header + 1;
}

size_t arena_block_size(const void *block)
{
    const BlockHeader *header = (const BlockHeader *)block - 1;
    return class_sizes[header->class_index] - HEADER_BYTES;
}

void arena_release(Arena *arena, void *block)
{
    if (!block)
        return;
    BlockHeader *header = (BlockHeader *)block - 1;
    uint32_t class_index = header->class_index;
    UNPOISON(block, sizeof(void *));
    *(void **)block = arena->free_lists[class_index];
    arena->free_lists[class_index] = header;
    POISON(header, class_sizes[class_index]);
}

void *arena_resize(Arena *arena, void *block, size_t size)
{
    if (!block)
        return arena_alloc(arena, size);
    size_t usable = arena_block_size(block);
    if (size <= usable)
        return block;
    void *grown = arena_alloc(arena, size);
    if (!grown)
        return NULL;
    memcpy(grown, block, usable);
    arena_release(arena, block);
    return grown;
}
