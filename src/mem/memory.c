/*
 * Memory allocator: Best Fit, Worst Fit, Next Fit and the Buddy System.
 * See memory.h for a summary.
 *
 * Memory has a fixed size M = 1024, so every structure is a plain array
 * indexed by address or by size. Nothing is allocated with malloc.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "memory.h"

#define M          MEM_TOTAL_SIZE                       /* memory size in bytes */
#define WORDS      (M / 64)                             /* 16 words of 64 bits hold one bit per address */
#define SIZE_WORDS ((M + 1 + 63) / 64)                  /* 17 words hold one bit per hole size 0..1024 */

typedef unsigned long long Word;                        /* 64 bits, tested 64 at a time */

static int policy = 0;                                  /* policy in use, 0 before mem_init */
static int free_total = 0;                              /* free bytes right now, kept up to date */

/* ---------- Bitmap helpers ---------- */

static void bit_set(Word *b, int i)   { b[i >> 6] |= 1ULL << (i & 63); }     /* mark i */
static void bit_clear(Word *b, int i) { b[i >> 6] &= ~(1ULL << (i & 63)); }  /* unmark i */
static int bit_test(const Word *b, int i) { return (int)((b[i >> 6] >> (i & 63)) & 1); }

/* Lowest marked index from `from` up to limit - 1, or -1. Looks at 64 bits per step. */
static int bit_next(const Word *b, int from, int limit)
{
    int w, last = (limit - 1) >> 6;                     /* last word that can hold an answer */
    Word x;

    if (from >= limit)
        return -1;
    w = from >> 6;
    x = b[w] & (~0ULL << (from & 63));                  /* ignore the bits before `from` */
    for (;;) {
        if (x) {
            int i = (w << 6) + __builtin_ctzll(x);      /* position of the lowest marked bit */
            return i < limit ? i : -1;
        }
        if (++w > last)
            return -1;
        x = b[w];
    }
}

/* ---------- Contiguous policies: three views of the same holes ---------- */

/* 1. By address: O(1) lookups, used to merge a freed block with its neighbours. */
static int hole_size[M];                                /* size of the hole that starts here, 0 if none */
static int hole_start_by_end[M];                        /* start of the hole whose last byte is here, -1 if none */

/* 2. By size (Best Fit): bucket s holds the start addresses of all holes of size s. */
static Word starts_of_size[M + 1][WORDS];               /* bit a set: a hole of this size starts at a */
static int holes_of_size[M + 1];                        /* how many holes have this size */
static Word sizes_present[SIZE_WORDS];                  /* bit s set: at least one hole has size s */

/* 3. Segment tree (Worst and Next Fit): tree[1] covers all addresses, each node
 *    covers half of its parent, leaf M + a is the hole starting at a. */
static int tree[2 * M];                                 /* largest hole that starts inside the node's range */

/* Next Fit: address where the next search starts. */
static int next_fit_start = 0;                          /* the first search starts at address 0 */

static void tree_set(int a, int size)                   /* O(log M): update one leaf and its ancestors */
{
    int i = M + a;

    tree[i] = size;
    for (i /= 2; i >= 1; i /= 2)
        tree[i] = tree[2 * i] > tree[2 * i + 1] ? tree[2 * i] : tree[2 * i + 1];  /* parent = bigger child */
}

/*
 * Lowest address >= from where a hole of at least `need` bytes starts, or -1.
 * Skips every node whose largest hole is too small, so it is O(log M).
 */
static int tree_first_fit(int node, int lo, int hi, int from, int need)
{
    int mid, found;

    if (hi < from || tree[node] < need)                 /* range is before `from`, or nothing here fits */
        return -1;
    if (lo == hi)
        return lo;                                      /* a single address: its hole fits */
    mid = (lo + hi) / 2;
    found = tree_first_fit(2 * node, lo, mid, from, need);  /* the left half has the lower addresses */
    if (found >= 0)
        return found;
    return tree_first_fit(2 * node + 1, mid + 1, hi, from, need);
}

static void hole_add(int start, int size)               /* records a new hole in all three views */
{
    hole_size[start] = size;
    hole_start_by_end[start + size - 1] = start;
    bit_set(starts_of_size[size], start);
    if (holes_of_size[size]++ == 0)
        bit_set(sizes_present, size);                   /* first hole of this size */
    tree_set(start, size);
    free_total += size;
}

static void hole_remove(int start)                      /* forgets the hole that starts here */
{
    int size = hole_size[start];

    hole_size[start] = 0;
    hole_start_by_end[start + size - 1] = -1;
    bit_clear(starts_of_size[size], start);
    if (--holes_of_size[size] == 0)
        bit_clear(sizes_present, size);                 /* last hole of this size is gone */
    tree_set(start, 0);
    free_total -= size;
}

/* Best Fit: smallest hole that fits, ties go to the lowest address. */
static int find_best_fit(int size)
{
    int s = bit_next(sizes_present, size, M + 1);       /* smallest size that exists and is big enough */

    return s < 0 ? -1 : bit_next(starts_of_size[s], 0, M);  /* lowest address with that size */
}

/* Worst Fit: largest hole, if it fits, ties go to the lowest address. */
static int find_worst_fit(int size)
{
    int largest = tree[1];                              /* the root knows the largest hole */

    if (largest == 0 || largest < size)                 /* fail if even the biggest is too small */
        return -1;
    return tree_first_fit(1, 0, M - 1, 0, largest);     /* lowest address with the largest size */
}

/*
 * Next Fit: first the holes starting at or after next_fit_start, in address
 * order, then, after wrapping to 0, the holes that start before it (full size).
 */
static int find_next_fit(int size)
{
    int a = tree_first_fit(1, 0, M - 1, next_fit_start, size);  /* first pass: from the saved position on */

    if (a < 0)                                          /* second pass: wrap to address 0 */
        a = tree_first_fit(1, 0, M - 1, 0, size);       /* anything found now starts before the position */
    return a;
}

static int contiguous_allocate(int size, MemBlock *out)
{
    int start = -1, hole;

    switch (policy) {
    case MEM_BEST_FIT:  start = find_best_fit(size);  break;
    case MEM_WORST_FIT: start = find_worst_fit(size); break;
    case MEM_NEXT_FIT:  start = find_next_fit(size);  break;
    }
    if (start < 0)                                      /* no hole is big enough */
        return -1;

    /* Take the lowest bytes of the hole, the rest stays free. */
    hole = hole_size[start];
    hole_remove(start);
    if (hole > size)
        hole_add(start + size, hole - size);            /* the leftover is a smaller hole after the block */
    out->start = start;                                 /* the block starts where the hole started */
    out->end = start + size - 1;

    if (policy == MEM_NEXT_FIT)                         /* only Next Fit remembers where it stopped */
        next_fit_start = (out->end + 1) % M;            /* next search starts after this block, 1024 becomes 0 */
    return 0;
}

static int contiguous_release(int start, int size)
{
    int after = start + size;                           /* first byte after the freed block */

    if (after < M && hole_size[after] > 0) {            /* the next hole touches this block */
        size += hole_size[after];                       /* so join it */
        hole_remove(after);
    }
    if (start > 0 && hole_start_by_end[start - 1] >= 0) {  /* the previous hole touches this block */
        int before = hole_start_by_end[start - 1];
        size += hole_size[before];                      /* so the joined hole starts where it started */
        hole_remove(before);
        start = before;
    }
    hole_add(start, size);                              /* one maximal hole */
    return 0;
}

/* ---------- Buddy System: one bitmap per block size ---------- */

/* buddy_free[k] has one bit per aligned 2^k-byte block: bit (start >> k) set = that block is free. */
static Word buddy_free[MEM_MAX_ORDER + 1][WORDS];
static int buddy_count[MEM_MAX_ORDER + 1];              /* how many free blocks of 2^k bytes */

/* Smallest k with 2^k >= size. */
static int order_for(int size)
{
    int k = 0;

    while ((1 << k) < size)                             /* double the size until it is big enough */
        k++;
    return k;
}

static void buddy_mark(int start, int k, int is_free)  /* marks the 2^k block at start free or used */
{
    if (is_free) {
        bit_set(buddy_free[k], start >> k);
        buddy_count[k]++;
        free_total += 1 << k;
    } else {
        bit_clear(buddy_free[k], start >> k);
        buddy_count[k]--;
        free_total -= 1 << k;
    }
}

static int buddy_allocate(int size, MemBlock *out)
{
    int need = order_for(size);                         /* the block size we need, as a power of two */
    int k = need;
    int start;

    while (k <= MEM_MAX_ORDER && buddy_count[k] == 0)   /* smallest size that has a free block */
        k++;
    if (k > MEM_MAX_ORDER)                              /* no block is big enough */
        return -1;

    start = bit_next(buddy_free[k], 0, M >> k) << k;    /* lowest free block of that size */
    buddy_mark(start, k, 0);                            /* take it */

    /* Split: keep the lower half, the upper half stays free one size down. */
    while (k > need) {                                  /* too big: cut it in half until it fits */
        k--;
        buddy_mark(start + (1 << k), k, 1);
    }

    out->start = start;                                 /* we keep the lower half */
    out->end = start + (1 << need) - 1;                 /* last byte of the whole block */
    return 0;
}

static int buddy_release(int start, int size)
{
    int k = order_for(size);

    if ((1 << k) != size || start % size != 0)          /* not a real buddy block */
        return -1;

    /* Merge only with the real buddy, only while it is free with the same size. */
    while (k < MEM_MAX_ORDER) {
        int buddy_start = start ^ (1 << k);             /* XOR gives the address of the buddy */
        if (!bit_test(buddy_free[k], buddy_start >> k)) /* the buddy is not free: stop merging */
            break;
        buddy_mark(buddy_start, k, 0);                  /* the buddy joins this block */
        if (buddy_start < start)
            start = buddy_start;                        /* the merged block starts at the lower one */
        k++;                                            /* the merged block is twice as big */
    }
    buddy_mark(start, k, 1);                            /* the final free block */
    return 0;
}

/* ---------- Public interface ---------- */

static void clear_all(void)                             /* empties every structure */
{
    int a;

    memset(hole_size, 0, sizeof hole_size);
    for (a = 0; a < M; a++)
        hole_start_by_end[a] = -1;
    memset(starts_of_size, 0, sizeof starts_of_size);
    memset(holes_of_size, 0, sizeof holes_of_size);
    memset(sizes_present, 0, sizeof sizes_present);
    memset(tree, 0, sizeof tree);
    memset(buddy_free, 0, sizeof buddy_free);
    memset(buddy_count, 0, sizeof buddy_count);
    free_total = 0;
}

int mem_init(int new_policy)
{
    mem_destroy();                                      /* start from a clean state */
    if (new_policy < MEM_POLICY_MIN || new_policy > MEM_POLICY_MAX)  /* unknown policy number */
        return -1;
    policy = new_policy;
    next_fit_start = 0;

    if (policy == MEM_BUDDY)
        buddy_mark(0, MEM_MAX_ORDER, 1);                /* one free 1024-byte block */
    else
        hole_add(0, M);                                 /* one free hole of 1024 bytes */
    return 0;
}

void mem_destroy(void)
{
    clear_all();
    policy = 0;
    next_fit_start = 0;
}

int mem_allocate(int size, MemBlock *out)
{
    if (!out || size < MEM_REQUEST_MIN || size > M || policy == 0)  /* refuse bad requests */
        return -1;
    if (policy == MEM_BUDDY)
        return buddy_allocate(size, out);               /* Buddy has its own bitmaps */
    return contiguous_allocate(size, out);              /* Best, Worst and Next Fit share the hole views */
}

int mem_release(const MemBlock *block)
{
    int size;

    if (!block || policy == 0 || block->start < 0 || block->end >= M ||
        block->end < block->start)
        return -1;
    size = block->end - block->start + 1;               /* size of the whole block */
    if (policy == MEM_BUDDY)
        return buddy_release(block->start, size);
    return contiguous_release(block->start, size);
}

int mem_block_size(int size)
{
    if (policy == MEM_BUDDY)
        return 1 << order_for(size);                    /* Buddy rounds up to a power of two */
    return size;                                        /* the other policies give exactly what was asked */
}

int mem_free_bytes(void)
{
    return free_total;                                  /* kept up to date by every change */
}

int mem_largest_free(void)
{
    int k;

    if (policy == MEM_BUDDY) {
        for (k = MEM_MAX_ORDER; k >= 0; k--)
            if (buddy_count[k] > 0)                     /* the biggest size that has a free block */
                return 1 << k;
        return 0;
    }
    return tree[1];                                     /* the root of the tree holds the largest hole */
}

int mem_external_fragmentation(void)
{
    return mem_free_bytes() - mem_largest_free();       /* free space that cannot be used as one block */
}

int mem_is_all_free(void)
{
    if (policy == MEM_BUDDY)
        return buddy_count[MEM_MAX_ORDER] == 1;         /* the 1024-byte block is free again */
    return hole_size[0] == M;                           /* one hole covering everything */
}

int mem_policy(void)
{
    return policy;
}

const char *mem_policy_name(int p)
{
    switch (p) {
    case MEM_WORST_FIT: return "Worst Fit";
    case MEM_NEXT_FIT:  return "Next Fit";
    case MEM_BUDDY:     return "Buddy";
    case MEM_BEST_FIT:  return "Best Fit";
    }
    return "unknown";
}

/* ---------- Rebuilding free memory after compaction ---------- */

static int cmp_block_start(const void *a, const void *b)
{
    return ((const MemBlock *)a)->start - ((const MemBlock *)b)->start;
}

/*
 * Calls emit(start, size) for each free block of the complement of used.
 * Contiguous policies: one block per gap. Buddy: each gap is cut greedily
 * into the largest aligned power-of-two blocks, which is the coalesced form.
 */
static int for_each_free(const MemBlock *used, int n, int buddy,
                         int (*emit)(int start, int size, void *ctx), void *ctx)
{
    MemBlock *sorted;
    int i, addr = 0;

    if (n < 0 || (n > 0 && !used))
        return -1;
    sorted = malloc(sizeof *sorted * (size_t)(n > 0 ? n : 1));
    if (!sorted)
        return -1;
    for (i = 0; i < n; i++)
        sorted[i] = used[i];
    qsort(sorted, (size_t)n, sizeof *sorted, cmp_block_start);  /* used blocks in address order */

    for (i = 0; i <= n; i++) {
        int gap_end = i < n ? sorted[i].start : MEM_TOTAL_SIZE;  /* the free gap ends where the next block starts */
        if (gap_end < addr) {            /* overlap: refuse */
            free(sorted);
            return -1;
        }
        while (addr < gap_end) {                        /* cut the gap into free blocks */
            int size = gap_end - addr;
            if (buddy) {
                int k = MEM_MAX_ORDER;
                while ((1 << k) > size || addr % (1 << k) != 0)  /* shrink until the block fits and is aligned */
                    k--;
                size = 1 << k;
            }
            if (emit(addr, size, ctx) != 0) {
                free(sorted);
                return -1;
            }
            addr += size;                               /* move past this free block */
        }
        if (i < n)
            addr = sorted[i].end + 1;                   /* jump over the used block */
    }
    free(sorted);
    return 0;
}

static int emit_free(int start, int size, void *ctx)
{
    (void)ctx;
    if (policy == MEM_BUDDY)
        buddy_mark(start, order_for(size), 1);          /* Buddy: into the bitmap for its size */
    else
        hole_add(start, size);                          /* others: a new hole */
    return 0;
}

static int emit_largest(int start, int size, void *ctx)
{
    int *largest = ctx;
    (void)start;
    if (size > *largest)
        *largest = size;
    return 0;
}

int mem_rebuild(const MemBlock *used, int n)
{
    if (policy == 0)
        return -1;
    clear_all();                                        /* policy and the Next Fit position stay */
    return for_each_free(used, n, policy == MEM_BUDDY, emit_free, NULL);  /* free memory = everything not used */
}

int mem_largest_free_for(const MemBlock *used, int n)
{
    int largest = 0;

    if (for_each_free(used, n, policy == MEM_BUDDY, emit_largest, &largest) != 0)  /* only measures, changes nothing */
        return -1;
    return largest;
}

void mem_set_next_fit(int address)
{
    if (address >= 0)
        next_fit_start = address % MEM_TOTAL_SIZE;      /* keep the address inside memory */
}

/* Free blocks in address order, e.g. "[0-255] [512-1023]". */
void mem_describe(char *buf, int size)
{
    int used = 0, addr;

    if (!buf || size <= 0)
        return;
    buf[0] = '\0';
    for (addr = 0; addr < M; ) {                        /* walk the addresses in order */
        int len = 0, k;

        if (policy == MEM_BUDDY) {
            for (k = MEM_MAX_ORDER; k >= 0 && !len; k--)  /* a free buddy block that starts here */
                if (addr % (1 << k) == 0 && bit_test(buddy_free[k], addr >> k))
                    len = 1 << k;
        } else {
            len = hole_size[addr];                      /* a hole that starts here */
        }
        if (!len) {
            addr++;                                     /* this byte is in use, try the next one */
            continue;
        }
        if (used < size)
            used += snprintf(buf + used, (size_t)(size - used), "%s[%d-%d]",
                             used ? " " : "", addr, addr + len - 1);
        addr += len;                                    /* skip to the end of this free block */
    }
}
