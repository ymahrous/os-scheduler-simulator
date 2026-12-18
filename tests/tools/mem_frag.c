/*
 * Test tool (not part of the simulation): replays a memory.log through the
 * allocator, checks it, and measures fragmentation.
 *
 * Checks: every "allocated" / "swapped in" block is the one the policy gives;
 * frees and swap-outs release a block the process holds; "moved" lines
 * (compaction) never overlap; each process is allocated and freed exactly
 * once and swapped in as often as swapped out; memory ends fully free.
 *
 * Usage: mem_frag.out [--summary] POLICY processes.txt memory.log
 * Default output, one line per second with an arrival or a memory event,
 * after that second's events:
 *   time free largest external internal waiting free-blocks
 * (waiting = arrived, never allocated yet). With --summary, one line of
 * averages over seconds 1..last event:
 *   avg_used_bytes avg_external avg_internal events compactions moved swaps
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "memory.h"

#define MAX_PROCS 4096

typedef struct {
    int id, arrival, memsize, alloc_time;
    int start, end, held;
    int allocs, frees, ins, outs;
} Proc;

static Proc procs[MAX_PROCS];
static int nprocs = 0;
static int summary = 0;
static double sum_used = 0, sum_ext = 0, sum_int = 0;
static int seconds = 0, last_reported = 0;
static int compactions = 0, moved_bytes = 0, swaps = 0, events = 0;
static int last_move_time = -1;

static Proc *find(int id)
{
    for (int i = 0; i < nprocs; i++)
        if (procs[i].id == id)
            return &procs[i];
    return NULL;
}

static int has_arrival(int t)
{
    for (int i = 0; i < nprocs; i++)
        if (procs[i].arrival == t)
            return 1;
    return 0;
}

static void state(int *used, int *internal, int *waiting, int t)
{
    *used = *internal = *waiting = 0;
    for (int i = 0; i < nprocs; i++) {
        if (procs[i].held) {
            *used += procs[i].memsize;
            *internal += procs[i].end - procs[i].start + 1 - procs[i].memsize;
        }
        if (procs[i].arrival <= t && (procs[i].alloc_time < 0 || procs[i].alloc_time > t))
            (*waiting)++;
    }
}

/* Accumulates seconds last_reported+1 .. t-1 with the state before t's events. */
static void advance_to(int t)
{
    int used, internal, waiting;
    for (int s = last_reported + 1; s < t; s++) {
        state(&used, &internal, &waiting, s);
        sum_used += used;
        sum_ext += mem_external_fragmentation();
        sum_int += internal;
        seconds++;
        if (!summary && has_arrival(s)) {
            char blocks[4096];
            mem_describe(blocks, sizeof blocks);
            printf("%d %d %d %d %d %d %s\n", s, mem_free_bytes(), mem_largest_free(),
                   mem_external_fragmentation(), internal, waiting, blocks);
        }
    }
    if (t - 1 > last_reported)
        last_reported = t - 1;
}

static void report(int t)
{
    int used, internal, waiting;
    char blocks[4096];

    state(&used, &internal, &waiting, t);
    sum_used += used;
    sum_ext += mem_external_fragmentation();
    sum_int += internal;
    seconds++;
    last_reported = t;
    if (summary)
        return;
    mem_describe(blocks, sizeof blocks);
    printf("%d %d %d %d %d %d %s\n", t, mem_free_bytes(), mem_largest_free(),
           mem_external_fragmentation(), internal, waiting, blocks);
}

/* Rebuilds free memory from the blocks held now (after compaction moves). */
static int rebuild(void)
{
    MemBlock used[MAX_PROCS];
    int n = 0;
    for (int i = 0; i < nprocs; i++)
        if (procs[i].held)
            used[n++] = (MemBlock){procs[i].start, procs[i].end};
    return mem_rebuild(used, n);
}

static int fail(const char *what, const char *line)
{
    fprintf(stderr, "mem_frag: %s: %s", what, line);
    return 1;
}

int main(int argc, char *argv[])
{
    FILE *pf, *lf;
    char line[256];
    int policy, argi = 1, pending_rebuild = 0, after_compaction = 0;

    if (argc > 1 && strcmp(argv[1], "--summary") == 0) {
        summary = 1;
        argi++;
    }
    if (argc - argi != 3 || (policy = atoi(argv[argi])) < MEM_POLICY_MIN ||
        policy > MEM_POLICY_MAX) {
        fprintf(stderr, "usage: %s [--summary] POLICY processes.txt memory.log\n", argv[0]);
        return 2;
    }
    pf = fopen(argv[argi + 1], "r");
    lf = fopen(argv[argi + 2], "r");
    if (!pf || !lf) {
        perror("mem_frag");
        return 2;
    }
    while (fgets(line, sizeof line, pf) && nprocs < MAX_PROCS) {
        int id, arr, rt, pr, mem;
        if (line[0] == '#' || sscanf(line, "%d %d %d %d %d", &id, &arr, &rt, &pr, &mem) != 5)
            continue;
        procs[nprocs++] = (Proc){id, arr, mem, -1, 0, 0, 0, 0, 0, 0, 0};
    }
    fclose(pf);

    /* First pass: first allocation times (for the waiting count). */
    while (fgets(line, sizeof line, lf)) {
        int t, y, z, i, j;
        if (sscanf(line, "At time %d allocated %d bytes for process %d from %d to %d",
                   &t, &y, &z, &i, &j) == 5 && find(z) && find(z)->alloc_time < 0)
            find(z)->alloc_time = t;
    }
    rewind(lf);

    mem_init(policy);
    while (fgets(line, sizeof line, lf)) {
        int t, y, z, i, j, k, l;
        MemBlock b;
        Proc *p;

        if (sscanf(line, "At time %d", &t) != 1)
            return fail("bad line", line);
        advance_to(t);
        events++;

        if (sscanf(line, "At time %d moved %d bytes of process %d from %d to %d to %d to %d",
                   &t, &y, &z, &i, &j, &k, &l) == 7) {
            p = find(z);
            if (!p || !p->held || p->start != i || p->end != j || l - k != j - i ||
                y != p->memsize)
                return fail("bad move", line);
            p->start = k;
            p->end = l;
            if (last_move_time != t) {
                compactions++;
                last_move_time = t;
            }
            moved_bytes += j - i + 1;
            pending_rebuild = 1;
        } else {
            if (pending_rebuild) {
                if (rebuild() != 0)
                    return fail("compaction left overlapping blocks before", line);
                pending_rebuild = 0;
                after_compaction = 1;
            }
            if (sscanf(line, "At time %d allocated %d bytes for process %d from %d to %d",
                       &t, &y, &z, &i, &j) == 5 ||
                sscanf(line, "At time %d swapped in %d bytes for process %d from %d to %d",
                       &t, &y, &z, &i, &j) == 5) {
                int swap_in = strstr(line, "swapped in") != NULL;
                p = find(z);
                /*
                 * Next Fit after a compaction: the scheduler restarts the
                 * search at the hole it made, which is where this block starts.
                 */
                if (after_compaction && mem_policy() == MEM_NEXT_FIT)
                    mem_set_next_fit(i);
                after_compaction = 0;
                if (!p || p->held || y != p->memsize || mem_allocate(y, &b) != 0 ||
                    b.start != i || b.end != j)
                    return fail("block is not the one the policy gives", line);
                p->held = 1;
                p->start = i;
                p->end = j;
                if (swap_in)
                    p->ins++;
                else
                    p->allocs++;
                if (swap_in && p->ins > p->outs)
                    return fail("swapped in without a swap-out", line);
            } else if (sscanf(line, "At time %d freed %d bytes from process %d from %d to %d",
                              &t, &y, &z, &i, &j) == 5 ||
                       sscanf(line, "At time %d swapped out %d bytes of process %d from %d to %d",
                              &t, &y, &z, &i, &j) == 5) {
                int out = strstr(line, "swapped out") != NULL;
                p = find(z);
                b.start = i;
                b.end = j;
                if (!p || !p->held || p->start != i || p->end != j || y != p->memsize ||
                    mem_release(&b) != 0)
                    return fail("releases a block the process does not hold", line);
                p->held = 0;
                if (out) {
                    p->outs++;
                    swaps++;
                } else {
                    p->frees++;
                }
            } else {
                return fail("bad line", line);
            }
        }

        /* Report after the last event of this second. */
        {
            long pos = ftell(lf);
            int nt = -1;
            char peek[256];
            if (fgets(peek, sizeof peek, lf))
                sscanf(peek, "At time %d", &nt);
            fseek(lf, pos, SEEK_SET);
            if (nt != t) {
                if (pending_rebuild) {
                    if (rebuild() != 0)
                        return fail("compaction left overlapping blocks", line);
                    pending_rebuild = 0;
                }
                report(t);
            }
        }
    }
    fclose(lf);

    for (int i = 0; i < nprocs; i++)
        if (procs[i].allocs != 1 || procs[i].frees != 1 || procs[i].ins != procs[i].outs) {
            fprintf(stderr, "mem_frag: process %d: %d allocation(s), %d free(s), "
                    "%d swap-in(s), %d swap-out(s)\n", procs[i].id, procs[i].allocs,
                    procs[i].frees, procs[i].ins, procs[i].outs);
            return 1;
        }
    if (!mem_is_all_free()) {
        fprintf(stderr, "mem_frag: memory is not fully free at the end\n");
        return 1;
    }
    if (summary && seconds > 0)
        printf("%.1f %.1f %.1f %d %d %d %d\n", sum_used / seconds, sum_ext / seconds,
               sum_int / seconds, events, compactions, moved_bytes, swaps);
    mem_destroy();
    return 0;
}
