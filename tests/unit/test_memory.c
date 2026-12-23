/* Unit tests: the four memory policies (expected values worked out by hand). */
#include "test_util.h"
#include "memory.h"

static MemBlock b(int start, int end)
{
    MemBlock m = {start, end};
    return m;
}

static int alloc(int size, int *start, int *end)
{
    MemBlock m;
    if (mem_allocate(size, &m) != 0)
        return -1;
    *start = m.start;
    *end = m.end;
    return 0;
}

static const char *holes(void)
{
    static char buf[512];
    mem_describe(buf, sizeof buf);
    return buf;
}

/*
 * Common layout for the contiguous policies:
 *   A=100 [0-99], B=50 [100-149], C=200 [150-349], D=30 [350-379],
 *   E=300 [380-679]; free [680-1023] (344 bytes).
 * Free B and D -> holes [100-149] (50), [350-379] (30), [680-1023] (344).
 */
static void make_holes(void)
{
    int s, e;
    alloc(100, &s, &e);
    alloc(50, &s, &e);
    alloc(200, &s, &e);
    alloc(30, &s, &e);
    alloc(300, &s, &e);
    MemBlock B = b(100, 149), D = b(350, 379);
    mem_release(&B);
    mem_release(&D);
}

static void test_best_fit(void)
{
    int s, e;
    CHECK(mem_init(MEM_BEST_FIT) == 0);
    make_holes();
    CHECK_STR(holes(), "[100-149] [350-379] [680-1023]");
    CHECK(alloc(25, &s, &e) == 0 && s == 350 && e == 374);   /* smallest hole that fits: 30 */
    CHECK(alloc(40, &s, &e) == 0 && s == 100 && e == 139);   /* 50 beats 344 */
    CHECK(alloc(345, &s, &e) == -1);                          /* no hole is large enough */
    CHECK(mem_external_fragmentation() == 5 + 10 + 344 - 344);
    mem_destroy();

    /* Equal sizes: the lowest address wins. */
    CHECK(mem_init(MEM_BEST_FIT) == 0);
    alloc(10, &s, &e); alloc(20, &s, &e); alloc(10, &s, &e); alloc(984, &s, &e);
    { MemBlock x = b(0, 9), y = b(30, 39); mem_release(&y); mem_release(&x); }
    CHECK_STR(holes(), "[0-9] [30-39]");
    CHECK(alloc(10, &s, &e) == 0 && s == 0);
    mem_destroy();
}

static void test_worst_fit(void)
{
    int s, e;
    CHECK(mem_init(MEM_WORST_FIT) == 0);
    make_holes();
    CHECK(alloc(25, &s, &e) == 0 && s == 680 && e == 704);   /* largest hole */
    CHECK(alloc(320, &s, &e) == -1);                          /* largest is 319 now */
    CHECK(alloc(319, &s, &e) == 0 && s == 705 && e == 1023);
    CHECK(alloc(40, &s, &e) == 0 && s == 100);                /* 50 > 30 */
    mem_destroy();

    /* Equal sizes: lowest address. */
    CHECK(mem_init(MEM_WORST_FIT) == 0);
    alloc(512, &s, &e);
    { MemBlock x = b(0, 511); alloc(512, &s, &e); mem_release(&x); }
    CHECK(mem_largest_free() == 512);
    { MemBlock y = b(512, 1023); mem_release(&y); }
    CHECK(mem_is_all_free());
    mem_destroy();
}

static void test_next_fit(void)
{
    int s, e;
    CHECK(mem_init(MEM_NEXT_FIT) == 0);
    make_holes();               /* last allocation ended at 679: search starts at 680 */
    CHECK(alloc(20, &s, &e) == 0 && s == 680 && e == 699);
    /*
     * Search from 700: only [700-1023] starts at or after it; 400 does not fit,
     * wrap: [100-149] and [350-379] too small.
     */
    CHECK(alloc(400, &s, &e) == -1);
    /* A failed attempt does not move the start (still 700). */
    CHECK(alloc(324, &s, &e) == 0 && s == 700 && e == 1023);
    /* End was 1023: next search starts at 0, first hole is [100-149]. */
    CHECK(alloc(30, &s, &e) == 0 && s == 100 && e == 129);
    /* From 130: [130-149] (20) too small, [350-379] fits 30. */
    CHECK(alloc(25, &s, &e) == 0 && s == 350 && e == 374);
    /* From 375: [375-379] too small, wrap: [130-149] fits. */
    CHECK(alloc(20, &s, &e) == 0 && s == 130 && e == 149);
    /* Freeing does not move the start (now 150). */
    { MemBlock x = b(0, 99); mem_release(&x); }
    CHECK(alloc(5, &s, &e) == 0 && s == 375);
    mem_destroy();

    /*
     * A hole that starts before the search start is examined only after the
     * wrap, from its own start, with its full size.
     */
    CHECK(mem_init(MEM_NEXT_FIT) == 0);
    alloc(100, &s, &e);                      /* [0-99], next start 100 */
    alloc(100, &s, &e);                      /* [100-199], next start 200 */
    alloc(824, &s, &e);                      /* [200-1023], next start 0 */
    { MemBlock x = b(100, 199), y = b(200, 1023); mem_release(&x); mem_release(&y); }
    CHECK_STR(holes(), "[100-1023]");        /* merged */
    alloc(50, &s, &e);                       /* start 0: hole [100-1023] -> [100-149] */
    CHECK(s == 100);
    { MemBlock x = b(100, 149); mem_release(&x); }   /* hole [100-1023], start 150 */
    CHECK(alloc(10, &s, &e) == 0 && s == 100);       /* wraps, uses the hole from 100 */
    mem_destroy();
}

static void test_buddy(void)
{
    int s, e;
    CHECK(mem_init(MEM_BUDDY) == 0);
    /* The assignment's example. */
    CHECK(alloc(200, &s, &e) == 0 && s == 0 && e == 255);
    CHECK(alloc(170, &s, &e) == 0 && s == 256 && e == 511);
    CHECK_STR(holes(), "[512-1023]");
    CHECK(mem_block_size(200) == 256);
    { MemBlock x = b(0, 255); mem_release(&x); }
    CHECK_STR(holes(), "[0-255] [512-1023]");
    CHECK(mem_external_fragmentation() == 256);
    { MemBlock x = b(256, 511); mem_release(&x); }
    CHECK(mem_is_all_free());
    mem_destroy();

    CHECK(mem_init(MEM_BUDDY) == 0);
    CHECK(alloc(1, &s, &e) == 0 && s == 0 && e == 0);        /* 1-byte block */
    CHECK(alloc(3, &s, &e) == 0 && s == 4 && e == 7);         /* [1] [2-3] free */
    CHECK(alloc(2, &s, &e) == 0 && s == 2 && e == 3);         /* smallest fitting block */
    CHECK(alloc(1, &s, &e) == 0 && s == 1 && e == 1);
    CHECK(alloc(256, &s, &e) == 0 && s == 256 && e == 511);   /* [256-511] is already a free block */
    mem_destroy();

    /* Adjacent free blocks that are not buddies must stay apart. */
    CHECK(mem_init(MEM_BUDDY) == 0);
    alloc(256, &s, &e);   /* [0-255] */
    alloc(256, &s, &e);   /* [256-511] */
    alloc(256, &s, &e);   /* [512-767] */
    alloc(256, &s, &e);   /* [768-1023] */
    { MemBlock x = b(256, 511), y = b(512, 767); mem_release(&x); mem_release(&y); }
    CHECK_STR(holes(), "[256-511] [512-767]");
    CHECK(mem_largest_free() == 256);
    CHECK(alloc(257, &s, &e) == -1);
    { MemBlock x = b(0, 255), y = b(768, 1023); mem_release(&x); mem_release(&y); }
    CHECK(mem_is_all_free());
    mem_destroy();
}

/* Compaction: free memory rebuilt as the complement of the blocks in use. */
static void test_rebuild(void)
{
    MemBlock used[2] = {{200, 455}, {556, 811}};
    MemBlock overlap[2] = {{0, 99}, {50, 149}};
    MemBlock buddy_used[2] = {{0, 127}, {384, 511}};
    int s, e;

    CHECK(mem_init(MEM_BEST_FIT) == 0);
    CHECK(mem_largest_free_for(used, 2) == 212);
    CHECK(mem_rebuild(used, 2) == 0);
    CHECK_STR(holes(), "[0-199] [456-555] [812-1023]");
    CHECK(alloc(200, &s, &e) == 0 && s == 0);
    CHECK(mem_rebuild(overlap, 2) == -1);            /* overlapping blocks refused */
    mem_destroy();

    /* Buddy: gaps become the largest aligned blocks. */
    CHECK(mem_init(MEM_BUDDY) == 0);
    CHECK(mem_rebuild(buddy_used, 2) == 0);
    CHECK_STR(holes(), "[128-255] [256-383] [512-1023]");
    CHECK(mem_largest_free_for(buddy_used, 2) == 512);
    { MemBlock a = {0, 127}, b2 = {384, 511}; mem_release(&a); mem_release(&b2); }
    CHECK(mem_is_all_free());
    mem_destroy();

    /* Next Fit pointer can be set after a compaction. */
    CHECK(mem_init(MEM_NEXT_FIT) == 0);
    CHECK(mem_rebuild(used, 2) == 0);
    mem_set_next_fit(456);
    CHECK(alloc(50, &s, &e) == 0 && s == 456);
    mem_destroy();
}

int main(void)
{
    int s, e;
    test_best_fit();
    test_worst_fit();
    test_next_fit();
    test_buddy();
    test_rebuild();
    CHECK(mem_init(7) == -1);
    CHECK(mem_init(MEM_BEST_FIT) == 0 && alloc(0, &s, &e) == -1);
    mem_destroy();
    return TEST_SUMMARY("memory");
}
