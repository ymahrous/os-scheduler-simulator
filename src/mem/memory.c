/*
 * Memory allocator: Best Fit, Worst Fit, Next Fit and the Buddy System.
 * See memory.h for the data structures.
 */
#include <stdio.h>
#include <stdlib.h>
#include "memory.h"

/* One free hole (contiguous policies) or one free buddy block. */
typedef struct FreeNode {
    int start;                                          /* first byte of the free block */
    int size;                                           /* its size in bytes */
    struct FreeNode *prev;                              /* the block before it in the list */
    struct FreeNode *next;                              /* the block after it in the list */
} FreeNode;

static int policy = 0;                                  /* policy in use, 0 before mem_init */

/* Contiguous policies: free holes sorted by start address, always maximal. */
static FreeNode *holes = NULL;                          /* first free hole, lowest address */
/* Next Fit: address where the next search starts. */
static int next_fit_start = 0;                          /* the first search starts at address 0 */

/* Buddy: free_lists[k] holds free blocks of 2^k bytes, sorted by address. */
static FreeNode *free_lists[MEM_MAX_ORDER + 1];         /* one list per size, 1 to 1024 bytes */

/* ---------- Sorted doubly linked list helpers ---------- */

static FreeNode *node_new(int start, int size)
{
    FreeNode *n = malloc(sizeof *n);                    /* get memory for the new list node */
    if (!n) {
        perror("memory: out of memory");                /* the real computer has no memory left */
        return NULL;
    }
    n->start = start;
    n->size = size;
    n->prev = n->next = NULL;                           /* not linked to anything yet */
    return n;
}

static void list_unlink(FreeNode **head, FreeNode *n)
{
    if (n->prev)
        n->prev->next = n->next;                        /* the one before now skips n */
    else
        *head = n->next;                                /* n was first, so the next one becomes first */
    if (n->next)
        n->next->prev = n->prev;                        /* the one after now points back past n */
    n->prev = n->next = NULL;
}

/* Inserts n so that the list stays sorted by start address. */
static void list_insert_sorted(FreeNode **head, FreeNode *n)
{
    FreeNode *prev = NULL, *cur = *head;

    while (cur && cur->start < n->start) {              /* walk until we pass the new address */
        prev = cur;
        cur = cur->next;
    }
    n->prev = prev;                                     /* n goes between prev and cur */
    n->next = cur;
    if (prev)
        prev->next = n;
    else
        *head = n;                                      /* n has the lowest address, so it is first */
    if (cur)
        cur->prev = n;
}

static void list_free_all(FreeNode **head)
{
    FreeNode *n = *head;

    while (n) {
        FreeNode *next = n->next;
        free(n);                                        /* give the node back */
        n = next;
    }
    *head = NULL;                                       /* the list is empty now */
}

/* ---------- Buddy helpers ---------- */

/* Smallest k with 2^k >= size. */
static int order_for(int size)
{
    int k = 0;

    while ((1 << k) < size)                             /* double the size until it is big enough */
        k++;
    return k;
}

static int buddy_allocate(int size, MemBlock *out)
{
    int need = order_for(size);                         /* the block size we need, as a power of two */
    int k = need;
    FreeNode *block;
    int start;

    /* Smallest free block that is big enough; its list head is the lowest address. */
    while (k <= MEM_MAX_ORDER && !free_lists[k])        /* look for a free block, trying bigger sizes */
        k++;
    if (k > MEM_MAX_ORDER)                              /* no block is big enough */
        return -1;

    block = free_lists[k];                              /* first in the list = lowest address */
    list_unlink(&free_lists[k], block);                 /* take it out of the free list */
    start = block->start;
    free(block);

    /* Split: keep the lower half, put the upper half on the smaller list. */
    while (k > need) {                                  /* too big: cut it in half until it fits */
        FreeNode *upper;
        k--;
        upper = node_new(start + (1 << k), 1 << k);     /* the upper half stays free */
        if (!upper)
            return -1;
        list_insert_sorted(&free_lists[k], upper);      /* put the upper half on the smaller list */
    }

    out->start = start;                                 /* we keep the lower half */
    out->end = start + (1 << need) - 1;                 /* last byte of the whole block */
    return 0;
}

static int buddy_release(int start, int size)
{
    int k = order_for(size);
    FreeNode *n;

    if ((1 << k) != size || start % size != 0)          /* not a real buddy block */
        return -1;

    /* Merge only with the real buddy, only while it is free with the same size. */
    while (k < MEM_MAX_ORDER) {
        int buddy_start = start ^ (1 << k);             /* XOR gives the address of the buddy */
        FreeNode *b = free_lists[k];

        while (b && b->start < buddy_start)             /* look for the buddy in its list */
            b = b->next;
        if (!b || b->start != buddy_start)              /* the buddy is not free: stop merging */
            break;
        list_unlink(&free_lists[k], b);                 /* the buddy joins this block */
        free(b);
        if (buddy_start < start)
            start = buddy_start;                        /* the merged block starts at the lower one */
        k++;                                            /* the merged block is twice as big */
    }

    n = node_new(start, 1 << k);
    if (!n)
        return -1;
    list_insert_sorted(&free_lists[k], n);              /* add the final free block to its list */
    return 0;
}

/* ---------- Contiguous policies ---------- */

/* Best Fit: smallest hole that fits; ties go to the lowest address. */
static FreeNode *find_best_fit(int size)
{
    FreeNode *h, *best = NULL;

    for (h = holes; h; h = h->next)                     /* check every hole once */
        if (h->size >= size && (!best || h->size < best->size))  /* fits, and smaller than the best so far */
            best = h;                                   /* equal sizes keep the earlier (lower) hole */
    return best;
}

/* Worst Fit: largest hole, if it fits; ties go to the lowest address. */
static FreeNode *find_worst_fit(int size)
{
    FreeNode *h, *worst = NULL;

    for (h = holes; h; h = h->next)                     /* check every hole once */
        if (!worst || h->size > worst->size)            /* bigger than the biggest so far */
            worst = h;
    return (worst && worst->size >= size) ? worst : NULL;  /* fail if even the biggest is too small */
}

/*
 * Next Fit: first the holes starting at or after next_fit_start, in address
 * order; then, after wrapping to 0, the holes that start before it (full size).
 */
static FreeNode *find_next_fit(int size)
{
    FreeNode *h;

    for (h = holes; h; h = h->next)                     /* first pass: holes from the saved position on */
        if (h->start >= next_fit_start && h->size >= size)  /* starts at or after the position and fits */
            return h;
    for (h = holes; h && h->start < next_fit_start; h = h->next)  /* second pass: wrap to the holes before it */
        if (h->size >= size)
            return h;
    return NULL;
}

static int contiguous_allocate(int size, MemBlock *out)
{
    FreeNode *hole = NULL;

    switch (policy) {
    case MEM_BEST_FIT:  hole = find_best_fit(size);  break;
    case MEM_WORST_FIT: hole = find_worst_fit(size); break;
    case MEM_NEXT_FIT:  hole = find_next_fit(size);  break;
    }
    if (!hole)                                          /* no hole is big enough */
        return -1;

    /* Take the lowest bytes of the hole; the rest stays free. */
    out->start = hole->start;                           /* the block starts where the hole starts */
    out->end = hole->start + size - 1;
    if (hole->size == size) {                           /* the hole is used up exactly */
        list_unlink(&holes, hole);                      /* so remove it from the list */
        free(hole);
    } else {
        hole->start += size;                            /* otherwise the hole now starts after the block */
        hole->size -= size;                             /* and is smaller by the block size */
    }

    if (policy == MEM_NEXT_FIT)                         /* only Next Fit remembers where it stopped */
        next_fit_start = (out->end + 1) % MEM_TOTAL_SIZE;  /* next search starts after this block, 1024 becomes 0 */
    return 0;
}

static int contiguous_release(int start, int size)
{
    FreeNode *n = node_new(start, size);
    FreeNode *prev, *next;

    if (!n)
        return -1;
    list_insert_sorted(&holes, n);                      /* put the freed block back in address order */

    /* Merge with the hole right after, then with the hole right before. */
    next = n->next;
    if (next && n->start + n->size == next->start) {    /* the next hole touches this one */
        n->size += next->size;                          /* so join them into one hole */
        list_unlink(&holes, next);
        free(next);
    }
    prev = n->prev;
    if (prev && prev->start + prev->size == n->start) {  /* the previous hole touches this one */
        prev->size += n->size;                          /* so the previous hole grows to cover it */
        list_unlink(&holes, n);
        free(n);
    }
    return 0;
}

/* ---------- Public interface ---------- */

int mem_init(int new_policy)
{
    mem_destroy();                                      /* start from a clean state */
    if (new_policy < MEM_POLICY_MIN || new_policy > MEM_POLICY_MAX)  /* unknown policy number */
        return -1;
    policy = new_policy;
    next_fit_start = 0;

    if (policy == MEM_BUDDY) {
        free_lists[MEM_MAX_ORDER] = node_new(0, MEM_TOTAL_SIZE);  /* one free 1024-byte block */
        return free_lists[MEM_MAX_ORDER] ? 0 : -1;
    }
    holes = node_new(0, MEM_TOTAL_SIZE);                /* one free hole of 1024 bytes */
    return holes ? 0 : -1;
}

void mem_destroy(void)
{
    int k;

    list_free_all(&holes);                              /* drop all free holes */
    for (k = 0; k <= MEM_MAX_ORDER; k++)
        list_free_all(&free_lists[k]);
    policy = 0;
    next_fit_start = 0;
}

int mem_allocate(int size, MemBlock *out)
{
    if (!out || size < MEM_REQUEST_MIN || size > MEM_TOTAL_SIZE || policy == 0)  /* refuse bad requests */
        return -1;
    if (policy == MEM_BUDDY)
        return buddy_allocate(size, out);               /* Buddy has its own lists */
    return contiguous_allocate(size, out);              /* Best, Worst and Next Fit share the hole list */
}

int mem_release(const MemBlock *block)
{
    int size;

    if (!block || policy == 0 || block->start < 0 || block->end >= MEM_TOTAL_SIZE ||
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
    int total = 0, k;
    FreeNode *n;

    for (n = holes; n; n = n->next)
        total += n->size;                               /* add up every free hole */
    for (k = 0; k <= MEM_MAX_ORDER; k++)
        for (n = free_lists[k]; n; n = n->next)
            total += n->size;                           /* add up every free buddy block */
    return total;
}

int mem_largest_free(void)
{
    int largest = 0, k;
    FreeNode *n;

    if (policy == MEM_BUDDY) {
        for (k = MEM_MAX_ORDER; k >= 0; k--)
            if (free_lists[k])                          /* the biggest size that has a free block */
                return 1 << k;
        return 0;
    }
    for (n = holes; n; n = n->next)
        if (n->size > largest)
            largest = n->size;
    return largest;
}

int mem_external_fragmentation(void)
{
    return mem_free_bytes() - mem_largest_free();       /* free space that cannot be used as one block */
}

int mem_is_all_free(void)
{
    if (policy == MEM_BUDDY)
        return free_lists[MEM_MAX_ORDER] != NULL;       /* the 1024-byte block is free again */
    return holes && !holes->next && holes->start == 0 && holes->size == MEM_TOTAL_SIZE;  /* exactly one hole covering everything */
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

static int emit_into_lists(int start, int size, void *ctx)
{
    FreeNode *n = node_new(start, size);
    (void)ctx;
    if (!n)
        return -1;
    if (policy == MEM_BUDDY)
        list_insert_sorted(&free_lists[order_for(size)], n);  /* Buddy: into the list for its size */
    else
        list_insert_sorted(&holes, n);                  /* others: into the hole list */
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
    int k, keep_next = next_fit_start, p = policy;      /* remember what must survive the rebuild */

    if (policy == 0)
        return -1;
    list_free_all(&holes);
    for (k = 0; k <= MEM_MAX_ORDER; k++)
        list_free_all(&free_lists[k]);
    policy = p;
    next_fit_start = keep_next;
    return for_each_free(used, n, policy == MEM_BUDDY, emit_into_lists, NULL);  /* free memory = everything not used */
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
    /* Walk addresses in order across all lists; memory is only 1024 bytes. */
    for (addr = 0; addr < MEM_TOTAL_SIZE; ) {
        FreeNode *found = NULL, *n;
        int k;

        for (n = holes; n && !found; n = n->next)
            if (n->start == addr)
                found = n;
        for (k = 0; k <= MEM_MAX_ORDER && !found; k++)
            for (n = free_lists[k]; n && !found; n = n->next)
                if (n->start == addr)
                    found = n;
        if (!found) {
            addr++;                                     /* this byte is in use, try the next one */
            continue;
        }
        if (used < size)
            used += snprintf(buf + used, (size_t)(size - used), "%s[%d-%d]",
                             used ? " " : "", found->start, found->start + found->size - 1);
        addr += found->size;                            /* skip to the end of this free block */
    }
}
