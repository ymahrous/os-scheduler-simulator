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

static FILE  *memory_log = NULL;
static Queue *wait_queue = NULL;                        /* FIFO, oldest first */
static int    mode = MODE_NONE;
static MemReadyAtFn ready_at = NULL;                    /* reads the RR ready queue (swapping) */

/* Processes that hold memory now, in no particular order. */
static PCB  **resident = NULL;
static int    resident_count = 0;
static int    resident_cap = 0;                         /* one slot per process */

/* Mode counters, printed at the end. */
static int compactions = 0, bytes_moved = 0;
static int swap_outs = 0, swap_ins = 0, bytes_out = 0, bytes_in = 0;

/* ---------- Resident set ---------- */

static void resident_add(PCB *pcb)
{
    if (resident_count < resident_cap)
        resident[resident_count++] = pcb;
}

static void resident_remove(const PCB *pcb)
{
    int i;

    for (i = 0; i < resident_count; i++)
        if (resident[i] == pcb) {
            resident[i] = resident[--resident_count];   /* order is not kept */
            return;
        }
}

static int cmp_pcb_start(const void *a, const void *b)
{
    return (*(PCB *const *)a)->mem_start - (*(PCB *const *)b)->mem_start;
}

/* ---------- Allocation ---------- */

static int try_allocate(PCB *pcb, int now)
{
    MemBlock block;

    if (mem_allocate(pcb->memsize, &block) != 0)
        return 0;
    pcb->mem_start = block.start;
    pcb->mem_end = block.end;
    pcb->has_memory = 1;
    resident_add(pcb);

    /* Swapping: a process with an image on disk must be read back first. */
    if (pcb->has_image) {
        pcb->load_done = now + SWAP_IN_TIME;
        swap_ins++;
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

/* ---------- Compaction ---------- */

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

    while (i < n) {                                     /* one size class per pass */
        int size = resident[order[i]]->mem_end - resident[order[i]]->mem_start + 1;
        int j = i, count, first_slot, s, b;
        char *taken;

        while (j < n && resident[order[j]]->mem_end - resident[order[j]]->mem_start + 1 == size)
            j++;
        count = j - i;
        first_slot = from_top ? pos - count * size : pos;
        taken = calloc((size_t)count, 1);               /* slots already occupied */
        if (!taken)
            return -1;
        for (b = i; b < j; b++)
            place[order[b]] = -1;
        /* Blocks already in a slot of their class stay. */
        for (b = i; b < j; b++) {
            int start = resident[order[b]]->mem_start;
            s = (start - first_slot) / size;
            if (start >= first_slot && (start - first_slot) % size == 0 && s < count &&
                !taken[s]) {
                taken[s] = 1;
                place[order[b]] = start;
            }
        }
        /* The others fill the free slots, in address order. */
        for (b = i, s = 0; b < j; b++) {
            if (place[order[b]] >= 0)
                continue;
            while (taken[s])
                s++;
            taken[s] = 1;
            place[order[b]] = first_slot + s * size;
            cost += size;
        }
        free(taken);
        pos = from_top ? first_slot : first_slot + count * size;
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
 * chosen (O(n) with prefix sums). k = n slides every block down, k = 0 slides
 * every block up.
 *
 * Buddy: blocks are placed largest first, from address 0 (or from 1023
 * down), so each lands on a multiple of its own size; the free memory left is
 * then the fewest, largest aligned blocks. Blocks already in a slot of their
 * size class stay (buddy_pack). The direction moving fewer bytes is chosen.
 */
static int plan_compaction(int *new_start, int *hole_start)
{
    int n = resident_count, i, best_cost = INT_MAX;

    qsort(resident, (size_t)n, sizeof *resident, cmp_pcb_start);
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
        /* low_cost[k]: bytes moved if blocks 0..k-1 slide down (0 for a block already in place). */
        low_cost[0] = 0;
        for (i = 0, pos = 0; i < n; i++) {
            int size = resident[i]->mem_end - resident[i]->mem_start + 1;
            low_cost[i + 1] = low_cost[i] + (resident[i]->mem_start != pos ? size : 0);
            pos += size;
        }
        /* high_cost[k]: bytes moved if blocks k..n-1 slide up. */
        high_cost[n] = 0;
        for (i = n - 1, pos = MEM_TOTAL_SIZE; i >= 0; i--) {
            int size = resident[i]->mem_end - resident[i]->mem_start + 1;
            pos -= size;
            high_cost[i] = high_cost[i + 1] + (resident[i]->mem_start != pos ? size : 0);
        }
        for (k = n; k >= 0; k--)
            if (low_cost[k] + high_cost[k] < best_cost) {
                best_cost = low_cost[k] + high_cost[k];
                best_k = k;
            }
        for (i = 0, pos = 0; i < best_k; i++) {
            new_start[i] = pos;                         /* below the split: slide down */
            pos += resident[i]->mem_end - resident[i]->mem_start + 1;
        }
        *hole_start = pos;
        for (i = n - 1, pos = MEM_TOTAL_SIZE; i >= best_k; i--) {
            pos -= resident[i]->mem_end - resident[i]->mem_start + 1;
            new_start[i] = pos;                         /* above the split: slide up */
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
        for (i = 1; i < n; i++) {                       /* insertion sort, n is small */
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
        cost_low = buddy_pack(order, n, 0, low);        /* packed from address 0 */
        cost_high = buddy_pack(order, n, 1, high);      /* packed from address 1023 */
        best_cost = cost_low <= cost_high ? cost_low : cost_high;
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
 * Returns 1 if compacted, 0 if it would not help, -1 on error.
 */
static int compact_for(int size, int now)
{
    int n = resident_count, i, hole_start, cost, largest;
    int *new_start;
    MemBlock *planned;

    if (mode != MODE_COMPACTION || n == 0)
        return 0;
    /* A contiguous request fits after compaction iff the free bytes suffice. */
    if (mem_policy() != MEM_BUDDY && mem_free_bytes() < size)
        return 0;

    new_start = malloc(sizeof(int) * (size_t)n);
    planned = malloc(sizeof(MemBlock) * (size_t)n);
    if (!new_start || !planned) {
        free(new_start);
        free(planned);
        return -1;
    }
    cost = plan_compaction(new_start, &hole_start);
    for (i = 0; i < n; i++) {
        planned[i].start = new_start[i];
        planned[i].end = new_start[i] + (resident[i]->mem_end - resident[i]->mem_start);
    }
    largest = mem_largest_free_for(planned, n);
    if (cost <= 0 || largest < mem_block_size(size)) {  /* planning failed, or it would not help */
        free(new_start);
        free(planned);
        return cost < 0 ? -1 : 0;
    }

    for (i = 0; i < n; i++) {
        PCB *p = resident[i];
        if (new_start[i] == p->mem_start)
            continue;
        if (memory_log)
            fprintf(memory_log, "At time %d moved %d bytes of process %d from %d to %d "
                    "to %d to %d\n", now, p->memsize, p->id, p->mem_start, p->mem_end,
                    planned[i].start, planned[i].end);
        p->mem_start = planned[i].start;
        p->mem_end = planned[i].end;
    }
    if (mem_rebuild(planned, n) != 0) {
        free(new_start);
        free(planned);
        return -1;
    }
    if (mem_policy() == MEM_NEXT_FIT)
        mem_set_next_fit(hole_start);                   /* the search continues at the new hole */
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
 * wins (lowest address on ties). Returns 1 if done, 0 if no window works, -1 on
 * error.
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

    for (i = 0; ok && i <= n; i++) {
        int ws = i == 0 ? 0 : resident[i - 1]->mem_end + 1;  /* window start */
        int we = ws + size - 1, cost = 0, nin = 0, nholes = 0, addr, placed_all = 1;

        if (we >= MEM_TOTAL_SIZE)
            break;
        for (j = 0; j < n; j++)
            if (!(resident[j]->mem_end < ws || resident[j]->mem_start > we)) {
                inside[nin++] = j;
                cost += resident[j]->mem_end - resident[j]->mem_start + 1;
            }
        if (nin == 0 || cost >= best_cost)
            continue;

        /* Free space if the window were taken: gaps between the other blocks. */
        for (j = 0, addr = 0; j <= n; j++) {
            int gs, ge;                                 /* next occupied range, in address order */
            if (j < n && resident[j]->mem_end < ws) {
                gs = resident[j]->mem_start;
                ge = resident[j]->mem_end;
            } else if (j < n && resident[j]->mem_start > we) {
                gs = resident[j]->mem_start;
                ge = resident[j]->mem_end;
            } else if (j < n) {
                continue;                               /* inside the window: it will move */
            } else {
                gs = ge = MEM_TOTAL_SIZE;
            }
            /* The window itself is occupied; it lies between the blocks. */
            if (addr <= ws && ws < gs) {
                if (ws > addr) {
                    hole_start[nholes] = addr;
                    hole_size[nholes++] = ws - addr;
                }
                addr = we + 1;
            }
            if (gs > addr) {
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
        for (b = 0; b < nin && placed_all; b++) {
            int r = inside[b], sz = resident[r]->mem_end - resident[r]->mem_start + 1, h = -1;
            for (j = 0; j < nholes; j++)
                if (hole_size[j] >= sz && (h < 0 || hole_size[j] < hole_size[h] ||  /* best fit */
                    (hole_size[j] == hole_size[h] && hole_start[j] < hole_start[h])))
                    h = j;
            if (h < 0) {                                /* no room: reject this window */
                placed_all = 0;
                break;
            }
            place[r] = hole_start[h];
            hole_start[h] += sz;
            hole_size[h] -= sz;
        }
        if (!placed_all)
            continue;
        best_cost = cost;
        best_ws = ws;
        for (j = 0; j < n; j++)
            best_place[j] = resident[j]->mem_start;
        for (b = 0; b < nin; b++)
            best_place[inside[b]] = place[inside[b]];
    }

    if (ok && best_cost != INT_MAX) {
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
                p->mem_start = best_place[j];
                p->mem_end = best_place[j] + len;
                planned[j].start = p->mem_start;
                planned[j].end = p->mem_end;
            }
            if (mem_rebuild(planned, n) != 0)
                ok = 0;
            if (mem_policy() == MEM_NEXT_FIT)
                mem_set_next_fit(best_ws);              /* the search continues at the new hole */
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
    if (try_allocate(pcb, now))
        return 1;
    if (mode != MODE_COMPACTION || resident_count == 0)
        return 0;
    /* Partial compaction is cheaper, so it is tried first. */
    if ((mem_policy() != MEM_BUDDY && mem_free_bytes() >= pcb->memsize &&
         partial_compact(pcb->memsize, now) == 1) ||
        compact_for(pcb->memsize, now) == 1)
        return try_allocate(pcb, now);
    return 0;
}

/* ---------- Swapping ---------- */

static void swap_out(PCB *pcb, int now)
{
    MemBlock block = {pcb->mem_start, pcb->mem_end};

    mem_release(&block);
    resident_remove(pcb);
    pcb->has_memory = 0;
    pcb->has_image = 1;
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
        resident[i]->queue_pos = -1;
    for (i = 0; ready_at && (p = ready_at(i)) != NULL; i++)
        p->queue_pos = i;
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
    mark_queue_positions();

    if (mem_policy() == MEM_BUDDY) {
        int size = mem_block_size(need), w;
        for (w = 0; w < MEM_TOTAL_SIZE; w += size) {    /* aligned blocks only */
            int first = -1, last = -2, ok = 1, minpos = INT_MAX, bytes = 0;
            for (i = 0; i < n; i++) {
                PCB *p = resident[i];
                if (p->mem_end < w || p->mem_start > w + size - 1)
                    continue;
                if (p->queue_pos < 0) {                 /* not evictable */
                    ok = 0;
                    break;
                }
                if (first < 0)
                    first = i;
                last = i;
                if (p->queue_pos < minpos)
                    minpos = p->queue_pos;
                bytes += p->mem_end - p->mem_start + 1;
            }
            if (!ok)
                continue;
            if (!found || minpos > best_pos || (minpos == best_pos && bytes < best_bytes)) {
                found = 1;
                best_pos = minpos;
                best_bytes = bytes;
                best_lo = first < 0 ? 0 : first;
                best_hi = first < 0 ? -1 : last;
            }
        }
    } else {
        /* Each start is a gap start or a block start; extend over evictable blocks. */
        for (i = 0; i <= n; i++) {
            int start = i == 0 ? 0 : resident[i - 1]->mem_end + 1;
            int minpos = INT_MAX, bytes = 0, end;
            /* Window from the gap before block i (or after the last block). */
            for (j = i; ; j++) {
                end = j < n ? resident[j]->mem_start : MEM_TOTAL_SIZE;  /* gap end */
                if (end - start >= need)
                    break;
                if (j == n || resident[j]->queue_pos < 0)  /* end of memory, or not evictable */
                    break;
                if (resident[j]->queue_pos < minpos)
                    minpos = resident[j]->queue_pos;
                bytes += resident[j]->mem_end - resident[j]->mem_start + 1;
            }
            if (end - start < need)
                continue;
            if (!found || minpos > best_pos || (minpos == best_pos && bytes < best_bytes)) {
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

    if (try_allocate(target, now))
        return 0;
    /* Pinned processes are not in the ready queue, so they are not evictable. */
    (void)pin_a;
    (void)pin_b;
    if (choose_window(target, &lo, &hi) != 0)
        return -1;
    n = hi - lo + 1;
    victims = malloc(sizeof(PCB *) * (size_t)(n > 0 ? n : 1));
    if (!victims)
        return -1;
    /* swap_out changes resident, so the victims are copied first. */
    for (i = 0; i < n; i++)
        victims[i] = resident[lo + i];
    for (i = 0; i < n; i++)
        if (victims[i] != pin_a && victims[i] != pin_b && victims[i] != target)
            swap_out(victims[i], now);
    free(victims);
    return try_allocate(target, now) ? 0 : -1;
}

/* ---------- Public interface ---------- */

int memmgr_open(int policy, int process_count, int memory_mode, MemReadyAtFn ready_fn)
{
    if (mem_init(policy) != 0) {
        fprintf(stderr, "memory: unknown memory policy %d\n", policy);
        return -1;
    }
    mode = memory_mode;
    ready_at = ready_fn;
    if (mode == MODE_SWAPPING && !ready_at) {
        fprintf(stderr, "memory: swapping needs the ready-queue order\n");
        return -1;
    }
    resident_cap = process_count > 0 ? process_count : 1;
    resident = calloc((size_t)resident_cap, sizeof *resident);
    resident_count = 0;
    compactions = bytes_moved = swap_outs = swap_ins = bytes_out = bytes_in = 0;
    wait_queue = queue_create(process_count > 0 ? process_count : 1);
    memory_log = fopen(MEMORY_LOG_FILE, "w");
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
    if (allocate_or_compact(pcb, now))
        return 1;
    if (mode == MODE_SWAPPING)
        return 2;                                       /* ready, loaded before it runs */
    pcb->state = PS_MEM_WAIT;
    return queue_enqueue(wait_queue, pcb) == 0 ? 0 : -1;
}

int memmgr_release(PCB *pcb, int now)
{
    MemBlock block;

    if (!pcb || !pcb->has_memory)
        return -1;
    block.start = pcb->mem_start;
    block.end = pcb->mem_end;
    if (mem_release(&block) != 0) {
        fprintf(stderr, "memory: cannot free the block of process %d\n", pcb->id);
        return -1;
    }
    resident_remove(pcb);
    pcb->has_memory = 0;
    if (memory_log)
        fprintf(memory_log, "At time %d freed %d bytes from process %d from %d to %d\n",
                now, pcb->memsize, pcb->id, block.start, block.end);
    return 0;
}

void memmgr_scan_waiting(int now, MemAdmitFn on_admit)
{
    int n, i;

    if (mode == MODE_SWAPPING) {
        PCB *p;
        for (i = 0; (p = ready_at(i)) != NULL; i++)
            if (!p->has_memory)
                try_allocate(p, now);
        return;
    }
    /* Each waiting process is tried exactly once, from the head. */
    n = queue_size(wait_queue);
    for (i = 0; i < n; i++) {
        PCB *pcb = queue_dequeue(wait_queue);
        if (allocate_or_compact(pcb, now)) {
            if (on_admit)
                on_admit(pcb, now);
        } else {
            queue_enqueue(wait_queue, pcb);             /* failures keep their relative order */
        }
    }
}

int memmgr_waiting_count(void)
{
    return wait_queue ? queue_size(wait_queue) : 0;
}

void memmgr_counters(int *compactions_done, int *moved, int *swap_outs_done, int *swapped)
{
    *compactions_done = compactions;
    *moved = bytes_moved;
    *swap_outs_done = swap_outs;
    *swapped = bytes_out + bytes_in;
}

int memmgr_make_resident(PCB *pcb, int now, const PCB *pin_a, const PCB *pin_b)
{
    if (!pcb)
        return -1;
    if (pcb->has_memory)
        return 0;
    if (make_room(pcb, now, pin_a, pin_b) != 0) {
        fprintf(stderr, "memory: no room for process %d at time %d\n", pcb->id, now);
        return -1;
    }
    return 0;
}

void memmgr_prefetch(int now, const PCB *running, const PCB *switching_to,
                     int running_will_finish)
{
    PCB *head;

    if (mode != MODE_SWAPPING || !ready_at || !(head = ready_at(0)) || head->has_memory)
        return;
    if (try_allocate(head, now))
        return;
    /*
     * The running process frees its block before head runs. If head loads
     * instantly (first load, no image) waiting costs nothing: no eviction.
     * A swap-in takes time, so it starts now to overlap the running process.
     */
    if (running_will_finish && !head->has_image)
        return;
    make_room(head, now, running, switching_to);
}

int memmgr_close(void)
{
    int ok = 1;

    if (wait_queue && !queue_is_empty(wait_queue)) {
        fprintf(stderr, "memory: warning, %d process(es) still wait for memory\n",
                queue_size(wait_queue));
        ok = 0;
    }
    if (mem_policy() != 0 && !mem_is_all_free()) {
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
        fclose(memory_log);
        memory_log = NULL;
    }
    queue_destroy(wait_queue);
    wait_queue = NULL;
    free(resident);
    resident = NULL;
    resident_count = resident_cap = 0;
    mem_destroy();
    return ok ? 0 : -1;
}
