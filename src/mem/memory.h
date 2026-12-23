/*
 * Contiguous memory allocator (used with RR only).
 *
 * Memory is 1024 bytes, addresses 0..1023. Four policies:
 *   Best Fit, Worst Fit, Next Fit: holes are kept in arrays indexed by
 *          address, in size buckets (bitmaps) and in a segment tree, so every
 *          search and every free is O(log M) or a few word operations.
 *   Buddy: one bitmap per block size (1, 2, 4, ... 1024 bytes), one bit per
 *          aligned position, so finding a buddy is O(1).
 *
 * The module only manages addresses. Logging and the wait queue live in
 * mem_manager.c.
 */
#ifndef MEMORY_H
#define MEMORY_H

#define MEM_TOTAL_SIZE   1024                           /* bytes, addresses 0..1023 */
#define MEM_REQUEST_MIN  1
#define MEM_REQUEST_MAX  256
#define MEM_MAX_ORDER    10                             /* 2^10 = 1024 */

/* Policy numbers, as entered at the generator's prompt. */
#define MEM_WORST_FIT    1
#define MEM_NEXT_FIT     2
#define MEM_BUDDY        3
#define MEM_BEST_FIT     4
#define MEM_POLICY_MIN   MEM_WORST_FIT
#define MEM_POLICY_MAX   MEM_BEST_FIT

/* A block, first and last byte inclusive. For Buddy: the whole rounded block. */
typedef struct MemBlock {
    int start;
    int end;
} MemBlock;

/* Starts with one free block of 1024 bytes. Returns 0, or -1 for an unknown policy. */
int mem_init(int policy);

/* Clears every structure. Safe to call twice. */
void mem_destroy(void);

/* Returns 0 and sets *out, or -1 if no hole (or buddy block) is large enough. */
int mem_allocate(int size, MemBlock *out);

/* Frees a block given by mem_allocate. Returns 0, or -1 if the block is not valid. */
int mem_release(const MemBlock *block);

/* Block size a request occupies (Buddy rounds up to a power of two). */
int mem_block_size(int size);

int mem_free_bytes(void);

/* Largest single free block (for Buddy, non-buddy neighbours stay separate). */
int mem_largest_free(void);

/* External fragmentation = free bytes - largest free block. */
int mem_external_fragmentation(void);

/* 1 if memory is exactly one free block of 1024 bytes. */
int mem_is_all_free(void);

int mem_policy(void);

const char *mem_policy_name(int policy);

/*
 * For compaction: rebuilds free memory as the complement of the used blocks
 * (holes, or for Buddy the largest aligned blocks). Blocks must not overlap.
 * Returns 0, or -1 on error.
 */
int mem_rebuild(const MemBlock *used, int n);

/* Largest free block mem_rebuild(used, n) would give, without changing anything. */
int mem_largest_free_for(const MemBlock *used, int n);

/* Next Fit: sets the address where the next search starts. */
void mem_set_next_fit(int address);

/* Writes the free blocks as "[a-b] [c-d]" (for tests and debugging). */
void mem_describe(char *buf, int size);

#endif
