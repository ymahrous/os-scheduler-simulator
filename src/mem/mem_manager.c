/*
 * Memory manager: allocation at arrival, the memory wait queue, memory.log,
 * and the memory modes (compaction or swapping).
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include "mem_manager.h"
#include "common.h"
#include "queue.h"

static FILE  *memory_log = NULL;                        /* the open memory.log file */
static Queue *wait_queue = NULL;                        /* processes waiting for memory, oldest first */
static int    mode = MODE_NONE;                        /* the baseline unless a flag was given */
static MemReadyAtFn ready_at = NULL;                    /* lets us read the RR ready queue in order */

/* Processes that hold memory now, in no particular order. */
static PCB  **resident = NULL;                          /* every process that holds memory now */
static int    resident_count = 0;                       /* how many of them there are */
static int    resident_cap = 0;                         /* room in the array (one slot per process) */

/* Mode counters, printed at the end. */
static int compactions = 0, bytes_moved = 0;            /* printed at the end in compaction mode */
static int swap_outs = 0, swap_ins = 0, bytes_out = 0, bytes_in = 0;  /* printed at the end in swapping mode */

/* ---------- Resident set ---------- */

static void resident_add(PCB *pcb)
{
    if (resident_count < resident_cap)
        resident[resident_count++] = pcb;               /* add it at the end */
}

static void resident_remove(const PCB *pcb)
{
    int i;

    for (i = 0; i < resident_count; i++)
        if (resident[i] == pcb) {
            resident[i] = resident[--resident_count];   /* move the last one into its place */
            return;
        }
}

static int cmp_pcb_start(const void *a, const void *b)
{
    return (*(PCB *const *)a)->mem_start - (*(PCB *const *)b)->mem_start;  /* sort by start address */
}

/* ---------- Allocation ---------- */

static int try_allocate(PCB *pcb, int now)
{
    MemBlock block;

    if (mem_allocate(pcb->memsize, &block) != 0)        /* ask the selected policy for a block */
        return 0;                                       /* no room right now */
    pcb->mem_start = block.start;                       /* remember the block in the PCB */
    pcb->mem_end = block.end;
    pcb->has_memory = 1;                                /* the process now holds memory */
    resident_add(pcb);                                  /* track it with the others in memory */

    /* Swapping: a process with an image on disk must be read back first. */
    if (pcb->has_image) {                               /* it was swapped out before */
        pcb->load_done = now + SWAP_IN_TIME;            /* reading it back from disk takes time */
        swap_ins++;                                     /* count it for the summary */
        bytes_in += pcb->memsize;
        if (memory_log)
            fprintf(memory_log, "At time %d swapped in %d bytes for process %d from %d to %d\n",
                    now, pcb->memsize, pcb->id, block.start, block.end);
    } else {
        pcb->load_done = now;                           /* a first load is instant */
        if (memory_log)
            fprintf(memory_log, "At time %d allocated %d bytes for process %d from %d to %d\n",
                    now, pcb->memsize, pcb->id, block.start, block.end);
    }
    return 1;
}

/* ---------- compaction ---------- */

/*
 * Buddy compaction, one side. Blocks are packed largest first from address 0
 * (from_top = 0) or from 1023 down (from_top = 1). Each size class gets a run
 * of aligned slots; a block that already sits in one of its class's slots
 * keeps it, the others take the remaining slots in address order. Fills
 * place[] (by resident index) and returns the bytes moved.
 */
static int buddy_pack(const int *order, int n, int from_top, int *place)
{
    int i = 0, pos = from_top ? MEM_TOTAL_SIZE : 0, cost = 0;

    while (i < n) {                                     /* one size class at a time, largest first */
        int size = resident[order[i]]->mem_end - resident[order[i]]->mem_start + 1;
        int j = i, count, first_slot, s, b;
        char *taken;

        while (j < n && resident[order[j]]->mem_end - resident[order[j]]->mem_start + 1 == size)  /* find all blocks of this size */
            j++;
        count = j - i;
        first_slot = from_top ? pos - count * size : pos;  /* where this size class begins */
        taken = calloc((size_t)count, 1);               /* which slots are already used */
        if (!taken)
            return -1;
        for (b = i; b < j; b++)
            place[order[b]] = -1;
        /* Blocks already in a slot of their class stay. */
        for (b = i; b < j; b++) {
            int start = resident[order[b]]->mem_start;
            s = (start - first_slot) / size;            /* which slot this block sits in, if any */
            if (start >= first_slot && (start - first_slot) % size == 0 && s < count &&
                !taken[s]) {
                taken[s] = 1;                           /* it already sits in a valid slot */
                place[order[b]] = start;                /* so it does not move */
            }
        }
        /* The others fill the free slots, in address order. */
        for (b = i, s = 0; b < j; b++) {
            if (place[order[b]] >= 0)
                continue;
            while (taken[s])                            /* find the next empty slot */
                s++;
            taken[s] = 1;
            place[order[b]] = first_slot + s * size;    /* move the block there */
            cost += size;                               /* count the bytes that move */
        }
        free(taken);
        pos = from_top ? first_slot : first_slot + count * size;  /* the next size class starts after this one */
        i = j;
    }
    return cost;
}

/*
 * Plans where every resident block goes (new_start[i] for resident[i], with
 * resident sorted by address) and returns the bytes that would move.
 *
 * Contiguous policies: blocks before a split point k slide down to 0, blocks
 * from k on slide up to 1023, leaving one hole in between. Every k gives the
 * same single hole of all free bytes; the k that moves the fewest bytes is
 * chosen (O(n) with prefix sums). k = n is the classic "slide everything
 * down"; k = 0 slides everything up.
 *
 * Buddy: blocks are placed largest first, from address 0 (or from 1023
 * down), so each lands on a multiple of its own size; the free memory left is
 * then the fewest, largest aligned blocks. Blocks already in a slot of their
 * size class stay (buddy_pack). The direction moving fewer bytes is chosen.
 */
static int plan_compaction(int *new_start, int *hole_start)
{
    int n = resident_count, i, best_cost = INT_MAX;

    qsort(resident, (size_t)n, sizeof *resident, cmp_pcb_start);  /* blocks in address order */
    *hole_start = 0;

    if (mem_policy() != MEM_BUDDY) {
        int *low_cost = malloc(sizeof(int) * (size_t)(n + 1));
        int *high_cost = malloc(sizeof(int) * (size_t)(n + 1));
        int pos, k, best_k = n;

        if (!low_cost || !high_cost) {
            free(low_cost);
            free(high_cost);
            return -1;
        }
        /* low_cost[k]: bytes moved if blocks 0..k-1 slide down. */
        low_cost[0] = 0;                                /* cost of sliding the first k blocks down */
        for (i = 0, pos = 0; i < n; i++) {
            int size = resident[i]->mem_end - resident[i]->mem_start + 1;
            low_cost[i + 1] = low_cost[i] + (resident[i]->mem_start != pos ? size : 0);  /* count it only if it really moves */
            pos += size;
        }
        /* high_cost[k]: bytes moved if blocks k..n-1 slide up. */
        high_cost[n] = 0;                               /* cost of sliding the last blocks up */
        for (i = n - 1, pos = MEM_TOTAL_SIZE; i >= 0; i--) {
            int size = resident[i]->mem_end - resident[i]->mem_start + 1;
            pos -= size;
            high_cost[i] = high_cost[i + 1] + (resident[i]->mem_start != pos ? size : 0);  /* count it only if it really moves */
        }
        for (k = n; k >= 0; k--)                        /* try every split point */
            if (low_cost[k] + high_cost[k] < best_cost) {  /* keep the split that moves the least */
                best_cost = low_cost[k] + high_cost[k];
                best_k = k;
            }
        for (i = 0, pos = 0; i < best_k; i++) {
            new_start[i] = pos;                         /* blocks before the split slide down */
            pos += resident[i]->mem_end - resident[i]->mem_start + 1;
        }
        *hole_start = pos;
        for (i = n - 1, pos = MEM_TOTAL_SIZE; i >= best_k; i--) {
            pos -= resident[i]->mem_end - resident[i]->mem_start + 1;
            new_start[i] = pos;                         /* blocks after the split slide up */
        }
        free(low_cost);
        free(high_cost);
        return best_cost;
    } else {
        /* order[]: resident indexes by size, largest first (stable by address). */
        int *order = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
        int *low = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
        int *high = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
        int j, cost_low, cost_high;

        if (!order || !low || !high) {
            free(order);
            free(low);
            free(high);
            return -1;
        }
        for (i = 0; i < n; i++)
            order[i] = i;
        for (i = 1; i < n; i++) {          /* insertion sort, n is small */
            int x = order[i];
            int sx = resident[x]->mem_end - resident[x]->mem_start + 1;
            for (j = i - 1; j >= 0; j--) {
                int y = order[j];
                if (resident[y]->mem_end - resident[y]->mem_start + 1 >= sx)
                    break;
                order[j + 1] = y;
            }
            order[j + 1] = x;
        }
        cost_low = buddy_pack(order, n, 0, low);        /* pack from address 0 upward */
        cost_high = buddy_pack(order, n, 1, high);      /* or pack from 1023 downward */
        best_cost = cost_low <= cost_high ? cost_low : cost_high;  /* use the cheaper direction */
        for (i = 0; i < n; i++)
            new_start[i] = cost_low <= cost_high ? low[i] : high[i];
        free(order);
        free(low);
        free(high);
        return best_cost;
    }
}

/*
 * Compacts only if that makes a request of `size` bytes fit. Moved blocks
 * are logged; memory is rebuilt as one hole (or the largest buddy blocks).
 * 1 if compacted, 0 if it would not help, -1 on error.
 */
static int compact_for(int size, int now)
{
    int n = resident_count, i, hole_start, cost, largest;
    int *new_start;
    MemBlock *planned;

    if (mode != MODE_COMPACTION || n == 0)             /* compaction is off, or nothing to move */
        return 0;
    /* A contiguous request fits after compaction iff the free bytes suffice. */
    if (mem_policy() != MEM_BUDDY && mem_free_bytes() < size)  /* not enough free bytes in total: moving cannot help */
        return 0;

    new_start = malloc(sizeof(int) * (size_t)n);
    planned = malloc(sizeof(MemBlock) * (size_t)n);
    if (!new_start || !planned) {
        free(new_start);
        free(planned);
        return -1;
    }
    cost = plan_compaction(new_start, &hole_start);     /* plan where each block goes */
    for (i = 0; i < n; i++) {
        planned[i].start = new_start[i];
        planned[i].end = new_start[i] + (resident[i]->mem_end - resident[i]->mem_start);
    }
    largest = mem_largest_free_for(planned, n);         /* biggest free block the plan would give */
    if (cost <= 0 || largest < mem_block_size(size)) {  /* the plan failed or would not help: do nothing */
        free(new_start);
        free(planned);
        return cost < 0 ? -1 : 0;
    }

    for (i = 0; i < n; i++) {
        PCB *p = resident[i];
        if (new_start[i] == p->mem_start)               /* this block stays where it is */
            continue;
        if (memory_log)
            fprintf(memory_log, "At time %d moved %d bytes of process %d from %d to %d "
                    "to %d to %d\n", now, p->memsize, p->id, p->mem_start, p->mem_end,
                    planned[i].start, planned[i].end);
        p->mem_start = planned[i].start;                /* the process now uses its new block */
        p->mem_end = planned[i].end;
    }
    if (mem_rebuild(planned, n) != 0) {                 /* recompute the free memory */
        free(new_start);
        free(planned);
        return -1;
    }
    if (mem_policy() == MEM_NEXT_FIT)
        mem_set_next_fit(hole_start);                   /* Next Fit continues at the new hole */
    compactions++;
    bytes_moved += cost;
    free(new_start);
    free(planned);
    return 1;
}

/*
 * Partial compaction (Best, Worst, Next Fit): frees one window of `size`
 * bytes by moving only the blocks inside it into free space elsewhere
 * (largest block first, each into the smallest hole that holds it). Windows
 * start at address 0 or right after a block; the one moving the fewest bytes
 * wins (lowest address on ties). 1 if done, 0 if no window works, -1 error.
 */
static int partial_compact(int size, int now)
{
    int n = resident_count, i, j, b, best_cost = INT_MAX, best_ws = 0, ok = 1;
    int *place = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    int *best_place = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    int *inside = malloc(sizeof(int) * (size_t)(n > 0 ? n : 1));
    int *hole_start = malloc(sizeof(int) * (size_t)(n + 2));
    int *hole_size = malloc(sizeof(int) * (size_t)(n + 2));

    if (!place || !best_place || !inside || !hole_start || !hole_size)
        ok = 0;
    qsort(resident, (size_t)n, sizeof *resident, cmp_pcb_start);

    for (i = 0; ok && i <= n; i++) {                    /* try a window after every block */
        int ws = i == 0 ? 0 : resident[i - 1]->mem_end + 1;  /* window start */
        int we = ws + size - 1, cost = 0, nin = 0, nholes = 0, addr, placed_all = 1;

        if (we >= MEM_TOTAL_SIZE)                       /* window would run past the end of memory */
            break;
        for (j = 0; j < n; j++)
            if (!(resident[j]->mem_end < ws || resident[j]->mem_start > we)) {  /* this block is inside the window */
                inside[nin++] = j;
                cost += resident[j]->mem_end - resident[j]->mem_start + 1;  /* so it would have to move */
            }
        if (nin == 0 || cost >= best_cost)              /* not cheaper than the best window so far */
            continue;

        /* Free space if the window were taken: gaps between the other blocks. */
        for (j = 0, addr = 0; j <= n; j++) {
            int gs, ge;            /* next occupied range, in address order */
            if (j < n && resident[j]->mem_end < ws) {
                gs = resident[j]->mem_start;
                ge = resident[j]->mem_end;
            } else if (j < n && resident[j]->mem_start > we) {
                gs = resident[j]->mem_start;
                ge = resident[j]->mem_end;
            } else if (j < n) {
                continue;          /* inside the window: it will move */
            } else {
                gs = ge = MEM_TOTAL_SIZE;
            }
            /* The window itself is occupied; it lies between the blocks. */
            if (addr <= ws && ws < gs) {                /* the window sits before this block */
                if (ws > addr) {
                    hole_start[nholes] = addr;
                    hole_size[nholes++] = ws - addr;
                }
                addr = we + 1;                          /* the window itself is not free */
            }
            if (gs > addr) {                            /* free space before the next block */
                hole_start[nholes] = addr;
                hole_size[nholes++] = gs - addr;
            }
            if (ge + 1 > addr)
                addr = ge + 1;
        }

        /* Place the moving blocks, largest first (stable by address). */
        for (b = 1; b < nin; b++) {
            int x = inside[b], sx = resident[x]->mem_end - resident[x]->mem_start + 1;
            for (j = b - 1; j >= 0; j--) {
                int y = inside[j];
                if (resident[y]->mem_end - resident[y]->mem_start + 1 >= sx)
                    break;
                inside[j + 1] = y;
            }
            inside[j + 1] = x;
        }
        for (b = 0; b < nin && placed_all; b++) {       /* place each moving block, largest first */
            int r = inside[b], sz = resident[r]->mem_end - resident[r]->mem_start + 1, h = -1;
            for (j = 0; j < nholes; j++)
                if (hole_size[j] >= sz && (h < 0 || hole_size[j] < hole_size[h] ||  /* the smallest hole that holds it */
                    (hole_size[j] == hole_size[h] && hole_start[j] < hole_start[h])))
                    h = j;
            if (h < 0) {                                /* it fits nowhere: this window does not work */
                placed_all = 0;
                break;
            }
            place[r] = hole_start[h];                   /* the block goes to the start of that hole */
            hole_start[h] += sz;
            hole_size[h] -= sz;
        }
        if (!placed_all)
            continue;
        best_cost = cost;                               /* best window so far */
        best_ws = ws;
        for (j = 0; j < n; j++)
            best_place[j] = resident[j]->mem_start;
        for (b = 0; b < nin; b++)
            best_place[inside[b]] = place[inside[b]];
    }

    if (ok && best_cost != INT_MAX) {                   /* a window was found: move the blocks now */
        MemBlock *planned = malloc(sizeof(MemBlock) * (size_t)(n > 0 ? n : 1));
        if (!planned) {
            ok = 0;
        } else {
            for (j = 0; j < n; j++) {
                PCB *p = resident[j];
                int len = p->mem_end - p->mem_start;
                if (best_place[j] != p->mem_start && memory_log)
                    fprintf(memory_log, "At time %d moved %d bytes of process %d from %d to %d "
                            "to %d to %d\n", now, p->memsize, p->id, p->mem_start, p->mem_end,
                            best_place[j], best_place[j] + len);
                p->mem_start = best_place[j];           /* the process now uses its new block */
                p->mem_end = best_place[j] + len;
                planned[j].start = p->mem_start;
                planned[j].end = p->mem_end;
            }
            if (mem_rebuild(planned, n) != 0)           /* recompute the free memory */
                ok = 0;
            if (mem_policy() == MEM_NEXT_FIT)
                mem_set_next_fit(best_ws);              /* Next Fit continues at the new hole */
            compactions++;
            bytes_moved += best_cost;
            free(planned);
        }
    }
    free(place);
    free(best_place);
    free(inside);
    free(hole_start);
    free(hole_size);
    if (!ok)
        return -1;
    return best_cost != INT_MAX ? 1 : 0;
}

/* Allocation, with one compaction if that makes it succeed. */
static int allocate_or_compact(PCB *pcb, int now)
{
    if (try_allocate(pcb, now))                         /* a normal allocation worked */
        return 1;
    if (mode != MODE_COMPACTION || resident_count == 0)  /* no compaction in this run */
        return 0;
    /* Cheapest first: move only one window's blocks; else compact fully. */
    if ((mem_policy() != MEM_BUDDY && mem_free_bytes() >= pcb->memsize &&  /* enough free bytes in total */
         partial_compact(pcb->memsize, now) == 1) ||    /* cheapest: move only one window */
        compact_for(pcb->memsize, now) == 1)            /* otherwise: compact everything */
        return try_allocate(pcb, now);                  /* now the request fits */
    return 0;
}

/* ---------- swapping ---------- */

static void swap_out(PCB *pcb, int now)
{
    MemBlock block = {pcb->mem_start, pcb->mem_end};

    mem_release(&block);                                /* its memory becomes free */
    resident_remove(pcb);
    pcb->has_memory = 0;
    pcb->has_image = 1;                                 /* its copy is now on disk */
    swap_outs++;
    bytes_out += pcb->memsize;
    if (memory_log)
        fprintf(memory_log, "At time %d swapped out %d bytes of process %d from %d to %d\n",
                now, pcb->memsize, pcb->id, block.start, block.end);
}

/* Marks queue_pos for every ready process (0 = next to run); others -1. */
static void mark_queue_positions(void)
{
    int i;
    PCB *p;

    for (i = 0; i < resident_count; i++)
        resident[i]->queue_pos = -1;                    /* -1 means "not in the ready queue" */
    for (i = 0; ready_at && (p = ready_at(i)) != NULL; i++)
        p->queue_pos = i;                               /* 0 = runs next, larger = runs later */
}

/*
 * Chooses the address window to free for `target`, as a range [*lo, *hi] of
 * resident (sorted) indexes to evict; *lo > *hi means none. Window rules:
 * contiguous policies, any run of free gaps and evictable blocks at least
 * memsize long; Buddy, an aligned block of the request's buddy size.
 * A block is evictable if it is in the ready queue and not pinned.
 *
 * Choice (Belady's rule on the known RR order): the window whose victims are
 * needed latest, i.e. the largest smallest queue position; then the fewest
 * bytes swapped out; then the lowest address. Returns 0, or -1 if none.
 */
static int choose_window(const PCB *target, int *lo, int *hi)
{
    int n = resident_count, i, j, found = 0;
    int best_pos = -1, best_bytes = INT_MAX, best_lo = 0, best_hi = -1;
    int need = target->memsize;

    qsort(resident, (size_t)n, sizeof *resident, cmp_pcb_start);
    mark_queue_positions();                             /* find out when each process runs next */

    if (mem_policy() == MEM_BUDDY) {
        int size = mem_block_size(need), w;
        for (w = 0; w < MEM_TOTAL_SIZE; w += size) {    /* Buddy: try every aligned block of the needed size */
            int first = -1, last = -2, ok = 1, minpos = INT_MAX, bytes = 0;
            for (i = 0; i < n; i++) {
                PCB *p = resident[i];
                if (p->mem_end < w || p->mem_start > w + size - 1)  /* this block is outside the window */
                    continue;
                if (p->queue_pos < 0) {                 /* running or being switched to: cannot be swapped out */
                    ok = 0;
                    break;
                }
                if (first < 0)
                    first = i;
                last = i;
                if (p->queue_pos < minpos)              /* the victim that is needed soonest */
                    minpos = p->queue_pos;
                bytes += p->mem_end - p->mem_start + 1;
            }
            if (!ok)
                continue;
            if (!found || minpos > best_pos || (minpos == best_pos && bytes < best_bytes)) {  /* its victims are needed latest */
                found = 1;
                best_pos = minpos;
                best_bytes = bytes;
                best_lo = first < 0 ? 0 : first;
                best_hi = first < 0 ? -1 : last;
            }
        }
    } else {
        /* Each start is a gap start or a block start; extend over evictable blocks. */
        for (i = 0; i <= n; i++) {                      /* others: a window may start after every block */
            int start = i == 0 ? 0 : resident[i - 1]->mem_end + 1;
            int minpos = INT_MAX, bytes = 0, end;
            /* Window from the gap before block i (or after the last block). */
            for (j = i; ; j++) {
                end = j < n ? resident[j]->mem_start : MEM_TOTAL_SIZE;   /* gap end */
                if (end - start >= need)                /* the window is big enough */
                    break;
                if (j == n || resident[j]->queue_pos < 0)  /* end of memory, or a block that cannot be swapped out */
                    break;
                if (resident[j]->queue_pos < minpos)
                    minpos = resident[j]->queue_pos;
                bytes += resident[j]->mem_end - resident[j]->mem_start + 1;  /* this block would be swapped out */
            }
            if (end - start < need)                     /* this window is too small */
                continue;
            if (!found || minpos > best_pos || (minpos == best_pos && bytes < best_bytes)) {  /* its victims are needed latest */
                found = 1;
                best_pos = minpos;
                best_bytes = bytes;
                best_lo = i;
                best_hi = j - 1;
            }
        }
    }
    (void)target;
    *lo = best_lo;
    *hi = best_hi;
    return found ? 0 : -1;
}

static int make_room(PCB *target, int now, const PCB *pin_a, const PCB *pin_b)
{
    int lo, hi, i, n;
    PCB **victims;

    if (try_allocate(target, now))                      /* free memory is enough: nobody is swapped out */
        return 0;
    /* Pinned processes are not in the ready queue, so they are not evictable. */
    (void)pin_a;
    (void)pin_b;
    if (choose_window(target, &lo, &hi) != 0)           /* pick which processes to swap out */
        return -1;
    n = hi - lo + 1;
    victims = malloc(sizeof(PCB *) * (size_t)(n > 0 ? n : 1));
    if (!victims)
        return -1;
    for (i = 0; i < n; i++)
        victims[i] = resident[lo + i];                  /* copy first, the list changes while we swap */
    for (i = 0; i < n; i++)
        if (victims[i] != pin_a && victims[i] != pin_b && victims[i] != target)
            swap_out(victims[i], now);                  /* write it to disk and free its block */
    free(victims);
    return try_allocate(target, now) ? 0 : -1;          /* now the target fits */
}

/* ---------- Public interface ---------- */

int memmgr_open(int policy, int process_count, int memory_mode, MemReadyAtFn ready_fn)
{
    if (mem_init(policy) != 0) {
        fprintf(stderr, "memory: unknown memory policy %d\n", policy);
        return -1;
    }
    mode = memory_mode;                                  /* none, compaction or swapping */
    ready_at = ready_fn;
    if (mode == MODE_SWAPPING && !ready_at) {          /* swapping must see the ready queue */
        fprintf(stderr, "memory: swapping needs the ready-queue order\n");
        return -1;
    }
    resident_cap = process_count > 0 ? process_count : 1;
    resident = calloc((size_t)resident_cap, sizeof *resident);
    resident_count = 0;
    compactions = bytes_moved = swap_outs = swap_ins = bytes_out = bytes_in = 0;
    wait_queue = queue_create(process_count > 0 ? process_count : 1);
    memory_log = fopen(MEMORY_LOG_FILE, "w");           /* create memory.log, or empty an old one */
    if (!wait_queue || !memory_log || !resident) {
        perror("memory: cannot start the memory manager");
        memmgr_close();
        return -1;
    }
    return 0;
}

int memmgr_admit_arrival(PCB *pcb, int now)
{
    if (!pcb)
        return -1;
    if (allocate_or_compact(pcb, now))                  /* got memory: it can be ready */
        return 1;
    if (mode == MODE_SWAPPING)
        return 2;           /* ready without memory: loaded before it runs */
    pcb->state = PS_MEM_WAIT;                           /* no memory: it waits, it is not ready */
    return queue_enqueue(wait_queue, pcb) == 0 ? 0 : -1;  /* join the end of the wait queue */
}

int memmgr_release(PCB *pcb, int now)
{
    MemBlock block;

    if (!pcb || !pcb->has_memory)                       /* nothing to free */
        return -1;
    block.start = pcb->mem_start;
    block.end = pcb->mem_end;
    if (mem_release(&block) != 0) {
        fprintf(stderr, "memory: cannot free the block of process %d\n", pcb->id);
        return -1;
    }
    resident_remove(pcb);                               /* it no longer holds memory */
    pcb->has_memory = 0;
    if (memory_log)
        fprintf(memory_log, "At time %d freed %d bytes from process %d from %d to %d\n",
                now, pcb->memsize, pcb->id, block.start, block.end);
    return 0;
}

void memmgr_scan_waiting(int now, MemAdmitFn on_admit)
{
    int n, i;

    if (mode == MODE_SWAPPING) {                       /* swapping has no wait queue */
        PCB *p;
        for (i = 0; (p = ready_at(i)) != NULL; i++)
            if (!p->has_memory)                         /* a ready process without memory */
                try_allocate(p, now);                   /* load it if there is free room */
        return;
    }
    /* Each waiting process is tried exactly once, from the head. */
    n = queue_size(wait_queue);                         /* try each waiting process exactly once */
    for (i = 0; i < n; i++) {
        PCB *pcb = queue_dequeue(wait_queue);           /* take it from the front */
        if (allocate_or_compact(pcb, now)) {            /* it got memory */
            if (on_admit)
                on_admit(pcb, now);                     /* so it joins the ready queue */
        } else {
            queue_enqueue(wait_queue, pcb);             /* still no room: back to the end, order kept */
        }
    }
}

int memmgr_waiting_count(void)
{
    return wait_queue ? queue_size(wait_queue) : 0;
}

void memmgr_counters(int *compactions_done, int *moved, int *swap_outs_done, int *swapped)
{
    *compactions_done = compactions;                    /* how many times memory was compacted */
    *moved = bytes_moved;                               /* bytes copied by those compactions */
    *swap_outs_done = swap_outs;                        /* how many processes were swapped out */
    *swapped = bytes_out + bytes_in;                    /* bytes written to and read from the disk */
}

int memmgr_make_resident(PCB *pcb, int now, const PCB *pin_a, const PCB *pin_b)
{
    if (!pcb)
        return -1;
    if (pcb->has_memory)                                /* already in memory */
        return 0;
    if (make_room(pcb, now, pin_a, pin_b) != 0) {       /* swap others out if needed, then load it */
        fprintf(stderr, "memory: no room for process %d at time %d\n", pcb->id, now);
        return -1;
    }
    return 0;
}

void memmgr_prefetch(int now, const PCB *running, const PCB *switching_to,
                     int running_will_finish)
{
    PCB *head;

    if (mode != MODE_SWAPPING || !ready_at || !(head = ready_at(0)) || head->has_memory)  /* nothing to load ahead of time */
        return;
    if (try_allocate(head, now))                        /* free room was enough */
        return;
    /*
     * The running process frees its block before head runs. If head loads
     * instantly (first load, no image) waiting costs nothing: no eviction.
     * A swap-in takes time, so then it is started now to hide it.
     */
    if (running_will_finish && !head->has_image)        /* room is coming soon and loading is instant: just wait */
        return;
    make_room(head, now, running, switching_to);        /* load it now so the disk read is hidden */
}

int memmgr_close(void)
{
    int ok = 1;

    if (wait_queue && !queue_is_empty(wait_queue)) {    /* nobody should still be waiting */
        fprintf(stderr, "memory: warning, %d process(es) still wait for memory\n",
                queue_size(wait_queue));
        ok = 0;
    }
    if (mem_policy() != 0 && !mem_is_all_free()) {      /* all memory should be free again */
        fprintf(stderr, "memory: warning, memory is not one free block of %d bytes\n",
                MEM_TOTAL_SIZE);
        ok = 0;
    }
    if (mode == MODE_COMPACTION && memory_log)
        printf("memory: %d compaction(s), %d bytes moved\n", compactions, bytes_moved);
    if (mode == MODE_SWAPPING && memory_log)
        printf("memory: %d swap-out(s) (%d bytes), %d swap-in(s) (%d bytes)\n",
               swap_outs, bytes_out, swap_ins, bytes_in);
    if (memory_log) {
        fclose(memory_log);                             /* save memory.log */
        memory_log = NULL;
    }
    queue_destroy(wait_queue);
    wait_queue = NULL;
    free(resident);
    resident = NULL;
    resident_count = resident_cap = 0;
    mem_destroy();                                      /* free the allocator lists */
    return ok ? 0 : -1;
}
