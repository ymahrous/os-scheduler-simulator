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

#define MEM_TOTAL_SIZE   1024                           /* the whole memory, addresses 0 to 1023 */
#define MEM_REQUEST_MIN  1                              /* smallest request allowed */
#define MEM_REQUEST_MAX  256                            /* largest request allowed */
#define MEM_MAX_ORDER    10      /* 2^10 = 1024 */

/* Numbers are the ones typed at the generator's prompt. */
#define MEM_WORST_FIT    1                              /* numbers match the generator prompt */
#define MEM_NEXT_FIT     2
#define MEM_BUDDY        3
#define MEM_BEST_FIT     4
#define MEM_POLICY_MIN   MEM_WORST_FIT                  /* lowest valid policy number */
#define MEM_POLICY_MAX   MEM_BEST_FIT                   /* highest valid policy number */

/* A block, first and last byte inclusive. For Buddy: the whole rounded block. */
typedef struct MemBlock {
    int start;                                          /* first byte of the block */
    int end;                                            /* last byte of the block */
} MemBlock;

/* Starts with one free block of 1024 bytes. 0 or -1 (bad policy). */
int mem_init(int policy);

/* Marks all memory unmanaged and clears every structure. Safe to call twice. */
void mem_destroy(void);

/* 0 and *out on success, -1 if no hole (or buddy block) is large enough. */
int mem_allocate(int size, MemBlock *out);

/* Returns a block given by mem_allocate. 0 or -1 (not a valid block). */
int mem_release(const MemBlock *block);

/* Block size a request really takes (Buddy rounds up to a power of two). */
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
 * For compaction. The used blocks after relocation; free memory is
 * rebuilt as their complement (holes, or for Buddy the largest aligned
 * blocks). Blocks must not overlap. 0 or -1.
 */
int mem_rebuild(const MemBlock *used, int n);

/* Largest free block mem_rebuild(used, n) would give, without changing anything. */
int mem_largest_free_for(const MemBlock *used, int n);

/* Next Fit: sets the address where the next search starts. */
void mem_set_next_fit(int address);

/* Writes the free blocks as "[a-b] [c-d]" (for tests and debugging). */
void mem_describe(char *buf, int size);

#endif
