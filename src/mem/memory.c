/*
 * Memory allocator: Best Fit, Worst Fit, Next Fit and the Buddy System.
 * See memory.h for the data structures.
 */
#include <stdio.h>
#include <stdlib.h>
#include "memory.h"

/* One free hole (contiguous policies) or one free buddy block. */
typedef struct FreeNode {
    int start;
    int size;
    struct FreeNode *prev;
    struct FreeNode *next;
} FreeNode;

static int policy = 0;

/* Contiguous policies: free holes sorted by start address, always maximal. */
static FreeNode *holes = NULL;
/* Next Fit: address where the next search starts. */
static int next_fit_start = 0;

/* Buddy: free_lists[k] holds free blocks of 2^k bytes, sorted by address. */
static FreeNode *free_lists[MEM_MAX_ORDER + 1];

/* ---------- Sorted doubly linked list helpers ---------- */

static FreeNode *node_new(int start, int size)
{
    FreeNode *n = malloc(sizeof *n);
    if (!n) {
        perror("memory: out of memory");
        return NULL;
    }
    n->start = start;
    n->size = size;
    n->prev = n->next = NULL;
    return n;
}

static void list_unlink(FreeNode **head, FreeNode *n)
{
    if (n->prev)
        n->prev->next = n->next;
    else
        *head = n->next;
    if (n->next)
        n->next->prev = n->prev;
    n->prev = n->next = NULL;
}

/* Inserts n so that the list stays sorted by start address. */
static void list_insert_sorted(FreeNode **head, FreeNode *n)
{
    FreeNode *prev = NULL, *cur = *head;

    while (cur && cur->start < n->start) {
        prev = cur;
        cur = cur->next;
    }
    n->prev = prev;
    n->next = cur;
    if (prev)
        prev->next = n;
    else
        *head = n;
    if (cur)
        cur->prev = n;
}

static void list_free_all(FreeNode **head)
{
    FreeNode *n = *head;

    while (n) {
        FreeNode *next = n->next;
        free(n);
        n = next;
    }
    *head = NULL;
}

/* ---------- Buddy helpers ---------- */

/* Smallest k with 2^k >= size. */
static int order_for(int size)
{
    int k = 0;

    while ((1 << k) < size)
        k++;
    return k;
}

static int buddy_allocate(int size, MemBlock *out)
{
    int need = order_for(size);
    int k = need;
    FreeNode *block;
    int start;

    /* Smallest free block that is big enough; its list head is the lowest address. */
    while (k <= MEM_MAX_ORDER && !free_lists[k])
        k++;
    if (k > MEM_MAX_ORDER)
        return -1;

    block = free_lists[k];
    list_unlink(&free_lists[k], block);
    start = block->start;
    free(block);

    /* Split: keep the lower half, put the upper half on the smaller list. */
    while (k > need) {
        FreeNode *upper;
        k--;
        upper = node_new(start + (1 << k), 1 << k);
        if (!upper)
            return -1;
        list_insert_sorted(&free_lists[k], upper);
    }

    out->start = start;
    out->end = start + (1 << need) - 1;
    return 0;
}

static int buddy_release(int start, int size)
{
    int k = order_for(size);
    FreeNode *n;

    if ((1 << k) != size || start % size != 0)
        return -1;

    /* Merge only with the real buddy, only while it is free with the same size. */
    while (k < MEM_MAX_ORDER) {
        int buddy_start = start ^ (1 << k);
        FreeNode *b = free_lists[k];

        while (b && b->start < buddy_start)
            b = b->next;
        if (!b || b->start != buddy_start)
            break;
        list_unlink(&free_lists[k], b);
        free(b);
        if (buddy_start < start)
            start = buddy_start;
        k++;
    }

    n = node_new(start, 1 << k);
    if (!n)
        return -1;
    list_insert_sorted(&free_lists[k], n);
    return 0;
}

/* ---------- Contiguous policies ---------- */

/* Best Fit: smallest hole that fits; ties go to the lowest address. */
static FreeNode *find_best_fit(int size)
{
    FreeNode *h, *best = NULL;

    for (h = holes; h; h = h->next)
        if (h->size >= size && (!best || h->size < best->size))
            best = h;
    return best;
}

/* Worst Fit: largest hole, if it fits; ties go to the lowest address. */
static FreeNode *find_worst_fit(int size)
{
    FreeNode *h, *worst = NULL;

    for (h = holes; h; h = h->next)
        if (!worst || h->size > worst->size)
            worst = h;
    return (worst && worst->size >= size) ? worst : NULL;
}

/*
 * Next Fit: first the holes starting at or after next_fit_start, in address
 * order; then, after wrapping to 0, the holes that start before it (full size).
 */
static FreeNode *find_next_fit(int size)
{
    FreeNode *h;

    for (h = holes; h; h = h->next)
        if (h->start >= next_fit_start && h->size >= size)
            return h;
    for (h = holes; h && h->start < next_fit_start; h = h->next)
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
    if (!hole)
        return -1;

    /* Take the lowest bytes of the hole; the rest stays free. */
    out->start = hole->start;
    out->end = hole->start + size - 1;
    if (hole->size == size) {
        list_unlink(&holes, hole);
        free(hole);
    } else {
        hole->start += size;
        hole->size -= size;
    }

    if (policy == MEM_NEXT_FIT)
        next_fit_start = (out->end + 1) % MEM_TOTAL_SIZE;
    return 0;
}

static int contiguous_release(int start, int size)
{
    FreeNode *n = node_new(start, size);
    FreeNode *prev, *next;

    if (!n)
        return -1;
    list_insert_sorted(&holes, n);

    /* Merge with the hole right after, then with the hole right before. */
    next = n->next;
    if (next && n->start + n->size == next->start) {
        n->size += next->size;
        list_unlink(&holes, next);
        free(next);
    }
    prev = n->prev;
    if (prev && prev->start + prev->size == n->start) {
        prev->size += n->size;
        list_unlink(&holes, n);
        free(n);
    }
    return 0;
}

/* ---------- Public interface ---------- */

int mem_init(int new_policy)
{
    mem_destroy();
    if (new_policy < MEM_POLICY_MIN || new_policy > MEM_POLICY_MAX)
        return -1;
    policy = new_policy;
    next_fit_start = 0;

    if (policy == MEM_BUDDY) {
        free_lists[MEM_MAX_ORDER] = node_new(0, MEM_TOTAL_SIZE);
        return free_lists[MEM_MAX_ORDER] ? 0 : -1;
    }
    holes = node_new(0, MEM_TOTAL_SIZE);
    return holes ? 0 : -1;
}

void mem_destroy(void)
{
    int k;

    list_free_all(&holes);
    for (k = 0; k <= MEM_MAX_ORDER; k++)
        list_free_all(&free_lists[k]);
    policy = 0;
    next_fit_start = 0;
}

int mem_allocate(int size, MemBlock *out)
{
    if (!out || size < MEM_REQUEST_MIN || size > MEM_TOTAL_SIZE || policy == 0)
        return -1;
    if (policy == MEM_BUDDY)
        return buddy_allocate(size, out);
    return contiguous_allocate(size, out);
}

int mem_release(const MemBlock *block)
{
    int size;

    if (!block || policy == 0 || block->start < 0 || block->end >= MEM_TOTAL_SIZE ||
        block->end < block->start)
        return -1;
    size = block->end - block->start + 1;
    if (policy == MEM_BUDDY)
        return buddy_release(block->start, size);
    return contiguous_release(block->start, size);
}

int mem_block_size(int size)
{
    if (policy == MEM_BUDDY)
        return 1 << order_for(size);
    return size;
}

int mem_free_bytes(void)
{
    int total = 0, k;
    FreeNode *n;

    for (n = holes; n; n = n->next)
        total += n->size;
    for (k = 0; k <= MEM_MAX_ORDER; k++)
        for (n = free_lists[k]; n; n = n->next)
            total += n->size;
    return total;
}

int mem_largest_free(void)
{
    int largest = 0, k;
    FreeNode *n;

    if (policy == MEM_BUDDY) {
        for (k = MEM_MAX_ORDER; k >= 0; k--)
            if (free_lists[k])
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
    return mem_free_bytes() - mem_largest_free();
}

int mem_is_all_free(void)
{
    if (policy == MEM_BUDDY)
        return free_lists[MEM_MAX_ORDER] != NULL;
    return holes && !holes->next && holes->start == 0 && holes->size == MEM_TOTAL_SIZE;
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
    qsort(sorted, (size_t)n, sizeof *sorted, cmp_block_start);

    for (i = 0; i <= n; i++) {
        int gap_end = i < n ? sorted[i].start : MEM_TOTAL_SIZE;
        if (gap_end < addr) {            /* overlap: refuse */
            free(sorted);
            return -1;
        }
        while (addr < gap_end) {
            int size = gap_end - addr;
            if (buddy) {
                int k = MEM_MAX_ORDER;
                while ((1 << k) > size || addr % (1 << k) != 0)
                    k--;
                size = 1 << k;
            }
            if (emit(addr, size, ctx) != 0) {
                free(sorted);
                return -1;
            }
            addr += size;
        }
        if (i < n)
            addr = sorted[i].end + 1;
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
        list_insert_sorted(&free_lists[order_for(size)], n);
    else
        list_insert_sorted(&holes, n);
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
    int k, keep_next = next_fit_start, p = policy;

    if (policy == 0)
        return -1;
    list_free_all(&holes);
    for (k = 0; k <= MEM_MAX_ORDER; k++)
        list_free_all(&free_lists[k]);
    policy = p;
    next_fit_start = keep_next;
    return for_each_free(used, n, policy == MEM_BUDDY, emit_into_lists, NULL);
}

int mem_largest_free_for(const MemBlock *used, int n)
{
    int largest = 0;

    if (for_each_free(used, n, policy == MEM_BUDDY, emit_largest, &largest) != 0)
        return -1;
    return largest;
}

void mem_set_next_fit(int address)
{
    if (address >= 0)
        next_fit_start = address % MEM_TOTAL_SIZE;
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
            addr++;
            continue;
        }
        if (used < size)
            used += snprintf(buf + used, (size_t)(size - used), "%s[%d-%d]",
                             used ? " " : "", found->start, found->start + found->size - 1);
        addr += found->size;
    }
}
