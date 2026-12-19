/*
 * Allocator speed test on the worst layout for a search: memory cut into
 * 512 holes (every other byte free), plus one 3-byte hole at the very end.
 * A 2-byte request (1 byte for Buddy) then fits only at the end, so a
 * search that walks the holes one by one would visit all of them.
 *
 * Build and run:  make bench
 */
#include <stdio.h>
#include <time.h>
#include "memory.h"

#define ROUNDS 200000                                   /* allocate + free pairs per policy */

int main(void)
{
    int policy;

    for (policy = MEM_POLICY_MIN; policy <= MEM_POLICY_MAX; policy++) {
        MemBlock b[MEM_TOTAL_SIZE];
        int i, need = policy == MEM_BUDDY ? 1 : 2;
        clock_t t0;
        double seconds;

        mem_init(policy);
        for (i = 0; i < MEM_TOTAL_SIZE; i++)
            mem_allocate(1, &b[i]);                     /* fill memory with 1-byte blocks */
        for (i = 0; i < MEM_TOTAL_SIZE - 2; i += 2)
            mem_release(&b[i]);                         /* free every other byte: 511 tiny holes */
        mem_release(&b[MEM_TOTAL_SIZE - 1]);            /* and the last 3 bytes, as one hole */
        mem_release(&b[MEM_TOTAL_SIZE - 3]);

        t0 = clock();
        for (i = 0; i < ROUNDS; i++) {
            MemBlock x;
            if (mem_allocate(need, &x) == 0)
                mem_release(&x);                        /* give it straight back */
        }
        seconds = (double)(clock() - t0) / CLOCKS_PER_SEC;
        printf("%-9s %4.0f ns per allocate or free (512 free blocks)\n", mem_policy_name(policy),
               seconds * 1e9 / (2.0 * ROUNDS));
        mem_destroy();
    }
    return 0;
}
