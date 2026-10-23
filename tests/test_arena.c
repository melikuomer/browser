// The lifetime arena: alignment, bump growth across chunks, oversized requests, size-class
// reuse, resize keeping contents, reset back to one chunk. Run under ASan in the sanitized
// suite, where released blocks are poisoned.
#include <string.h>

#include "arena.h"
#include "check.h"

static void test_push(void)
{
    Arena *arena = arena_create(1024);
    check(arena != NULL && arena->chunk_count == 1, "create_one_chunk", NULL);
    int aligned = 1;
    for (int index = 1; index < 200; index++) {
        unsigned char *bytes = arena_push(arena, (size_t)index);
        aligned &= ((uintptr_t)bytes % 16) == 0;
        memset(bytes, 0xAB, (size_t)index);
    }
    check(aligned, "push_16_aligned", NULL);
    check(arena->chunk_count > 1, "push_grows_chunks", NULL);
    size_t before = arena->chunk_count;
    unsigned char *big = arena_push(arena, 600 * 1024);
    memset(big, 1, 600 * 1024);
    check(big && arena->chunk_count == before + 1, "oversized_gets_own_chunk", NULL);
    unsigned char *after = arena_push(arena, 16);
    check(after != NULL && arena->chunk_count == before + 1, "oversized_keeps_current_chunk", NULL);
    size_t peak = arena->reserved_bytes;
    arena_reset(arena);
    check(arena->chunk_count == 1 && arena->pushed_bytes == 0, "reset_to_first_chunk", NULL);
    check(arena_push(arena, 64) != NULL, "push_after_reset", NULL);
    // about:memory's high-water mark: a reset arena keeps the most it ever reserved.
    check(arena->high_water_bytes == peak && peak > 600 * 1024, "reset_keeps_high_water", NULL);
    arena_reset(arena);
    check(arena->high_water_bytes == peak, "smaller_reset_keeps_high_water", NULL);
    arena_destroy(arena);
}

static void test_blocks(void)
{
    Arena *arena = arena_create(4096);
    void *first = arena_alloc(arena, 100);
    check(first && arena_block_size(first) >= 100, "alloc_block_size_covers_request", NULL);
    arena_release(arena, first);
    void *again = arena_alloc(arena, 105);  // 100 and 105 both land in the 128-byte class
    check(again == first, "release_then_same_class_reuses", NULL);
    void *other = arena_alloc(arena, 5000);
    check(other != first && arena_block_size(other) >= 5000, "other_class_distinct", NULL);
    // QuickJS-ng's 4 KB refills have a class of their own (no 25% round-up).
    void *refill = arena_alloc(arena, 4096);
    check(arena_block_size(refill) == 4096, "quickjs_refill_exact_class", NULL);

    char *text = arena_alloc(arena, 8);
    memcpy(text, "abcdefg", 8);
    char *grown = arena_resize(arena, text, 50000);
    check(grown && memcmp(grown, "abcdefg", 8) == 0 && arena_block_size(grown) >= 50000, "resize_keeps_contents", NULL);
    char *same = arena_resize(arena, grown, 10);
    check(same == grown, "resize_smaller_in_place", NULL);
    void *fresh = arena_resize(arena, NULL, 32);
    check(fresh != NULL, "resize_null_allocates", NULL);
    arena_release(arena, NULL);
    void *huge = arena_alloc(arena, (size_t)1 << 33);
    check(huge == NULL, "past_largest_class_is_null", NULL);
    arena_destroy(arena);
}

// An oversized block while the arena still has only its first chunk: the block's chunk
// is linked behind the first one, so the first chunk (which holds the Arena header) is no
// longer the oldest. reset and destroy must still keep, and then free, the right chunks.
static void test_oversized_first(void)
{
    Arena *arena = arena_create(64 * 1024);
    unsigned char *big = arena_push(arena, 300 * 1024);
    memset(big, 7, 300 * 1024);
    arena_reset(arena);
    check(arena->chunk_count == 1 && arena->pushed_bytes == 0, "reset_after_oversized_first", NULL);
    unsigned char *small = arena_push(arena, 32);
    check(small != NULL, "usable_after_oversized_reset", NULL);
    big = arena_alloc(arena, 400 * 1024);
    arena_reset(arena);
    arena_reset(arena);
    check(arena->chunk_count == 1, "repeated_reset", NULL);
    arena_destroy(arena);
}

int main(void)
{
    test_oversized_first();
    test_push();
    test_blocks();
    return check_summary("arena");
}
