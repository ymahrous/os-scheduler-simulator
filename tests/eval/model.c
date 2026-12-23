/*
 * Reference model of the RR scheduler with memory, compaction and swapping.
 *
 * Written separately from the program, directly from the rules described in
 * docs/DESIGN.md, with the simplest structures (plain arrays, linear scans). It
 * shares no code with src/, so the two can be compared line by line. The
 * expected files of the mode test cases were made with it, and
 * tests/eval/model_check.sh compares it with every RR test case.
 *
 * Usage: model.out processes.txt QUANTUM CS POLICY [none|compaction|swapping]
 *        POLICY: 1 Worst Fit, 2 Next Fit, 3 Buddy, 4 Best Fit
 * Prints memory.log, a line "---", then the scheduler.log lines.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TOTAL        1024
#define SWAP_IN_TIME 1
#define MAXP         1024                               /* most processes in one input */
#define MAXH         (TOTAL + 1)                        /* most free blocks at once */
#define NONE         1000000000                         /* "no queue position" */

enum { WORST = 1, NEXT = 2, BUDDY = 3, BEST = 4 };

typedef struct { int start, size; } Hole;               /* a free block */
typedef struct { int start, end; } Blk;                 /* a used block */

typedef struct {
    int id, arr, rt, mem;                               /* from the input file */
    int exe, ran;                                       /* executed seconds, whether it has started */
    int has_blk;                                        /* holds memory now */
    Blk blk;                                            /* its block, if it holds memory */
    int image, load_done;                               /* has an image on disk, end of its swap-in */
} Proc;

/* ---------- Free memory: a list of free blocks sorted by address ---------- */

typedef struct { int policy, n, nf; Hole h[MAXH]; } Mem;  /* nf = Next Fit search start */

static int buddy_size(int n)                            /* smallest power of two >= n */
{
    int s = 1;
    while (s < n)
        s *= 2;
    return s;
}

static int cmp_hole(const void *a, const void *b) { return ((const Hole *)a)->start - ((const Hole *)b)->start; }
static int cmp_blk(const void *a, const void *b)  { return ((const Blk *)a)->start - ((const Blk *)b)->start; }

static void mem_add(Mem *m, int start, int size)        /* adds a free block, keeps address order */
{
    m->h[m->n].start = start;
    m->h[m->n].size = size;
    m->n++;
    qsort(m->h, (size_t)m->n, sizeof(Hole), cmp_hole);
}

static void mem_del(Mem *m, int i)                      /* removes free block i */
{
    memmove(&m->h[i], &m->h[i + 1], (size_t)(m->n - i - 1) * sizeof(Hole));
    m->n--;
}

static int mem_find(const Mem *m, int start, int size)  /* index of this exact free block, or -1 */
{
    int i;
    for (i = 0; i < m->n; i++)
        if (m->h[i].start == start && m->h[i].size == size)
            return i;
    return -1;
}

static int mem_free_bytes(const Mem *m)
{
    int i, s = 0;
    for (i = 0; i < m->n; i++)
        s += m->h[i].size;
    return s;
}

/* Allocates size bytes by the policy. Returns 1 and fills b, or 0. */
static int mem_alloc(Mem *m, int size, Blk *b)
{
    int i, pick = -1, start, hsize;

    if (m->policy == BUDDY) {
        int need = buddy_size(size);
        for (i = 0; i < m->n; i++)                      /* smallest block that fits, then lowest address */
            if (m->h[i].size >= need && (pick < 0 || m->h[i].size < m->h[pick].size))
                pick = i;
        if (pick < 0)
            return 0;
        start = m->h[pick].start;
        hsize = m->h[pick].size;
        mem_del(m, pick);
        while (hsize > need) {                          /* split, keep the lower half */
            hsize /= 2;
            mem_add(m, start + hsize, hsize);
        }
        b->start = start;
        b->end = start + need - 1;
        return 1;
    }
    if (m->policy == BEST) {
        for (i = 0; i < m->n; i++)                      /* smallest hole that fits, then lowest address */
            if (m->h[i].size >= size && (pick < 0 || m->h[i].size < m->h[pick].size))
                pick = i;
    } else if (m->policy == WORST) {
        for (i = 0; i < m->n; i++)                      /* largest hole, then lowest address */
            if (pick < 0 || m->h[i].size > m->h[pick].size)
                pick = i;
        if (pick >= 0 && m->h[pick].size < size)
            pick = -1;
    } else {
        for (i = 0; i < m->n && pick < 0; i++)          /* holes at or after nf, in address order */
            if (m->h[i].start >= m->nf && m->h[i].size >= size)
                pick = i;
        for (i = 0; i < m->n && pick < 0; i++)          /* then the holes before nf */
            if (m->h[i].start < m->nf && m->h[i].size >= size)
                pick = i;
    }
    if (pick < 0)
        return 0;
    start = m->h[pick].start;
    hsize = m->h[pick].size;
    mem_del(m, pick);
    if (hsize > size)
        mem_add(m, start + size, hsize - size);         /* the rest stays free */
    if (m->policy == NEXT)
        m->nf = (start + size) % TOTAL;
    b->start = start;
    b->end = start + size - 1;
    return 1;
}

static void mem_release(Mem *m, Blk b)
{
    int s = b.start, sz = b.end - b.start + 1, i;

    if (m->policy == BUDDY) {
        while (sz < TOTAL && (i = mem_find(m, s ^ sz, sz)) >= 0) {  /* the buddy is free: merge */
            mem_del(m, i);
            if ((s ^ sz) < s)
                s ^= sz;
            sz *= 2;
        }
        mem_add(m, s, sz);
        return;
    }
    mem_add(m, s, sz);
    for (i = 0; i + 1 < m->n; ) {                       /* join touching holes */
        if (m->h[i].start + m->h[i].size == m->h[i + 1].start) {
            m->h[i].size += m->h[i + 1].size;
            mem_del(m, i + 1);
        } else {
            i++;
        }
    }
}

/* Free memory around the used blocks. Buddy: cut into aligned powers of two. */
static int complement(int policy, const Blk *used, int n, Hole *out)
{
    Blk u[MAXP + 1];
    int i, addr = 0, cnt = 0;

    memcpy(u, used, (size_t)n * sizeof(Blk));
    qsort(u, (size_t)n, sizeof(Blk), cmp_blk);
    u[n].start = TOTAL;
    u[n].end = TOTAL;
    for (i = 0; i <= n; i++) {
        while (addr < u[i].start) {
            int size = u[i].start - addr;
            if (policy == BUDDY) {
                int k = TOTAL;
                while (k > size || addr % k)
                    k /= 2;
                size = k;
            }
            out[cnt].start = addr;
            out[cnt].size = size;
            cnt++;
            addr += size;
        }
        addr = u[i].end + 1;
    }
    return cnt;
}

static void mem_set(Mem *m, const Blk *used, int n)     /* free memory = complement of these blocks */
{
    m->n = complement(m->policy, used, n, m->h);
}

/* ---------- Simulation state ---------- */

static Proc P[MAXP];
static int np;
static Mem mem;
static int q, cs, policy, compaction, swapping;
static int ready[MAXP], nready, waitq[MAXP], nwait, res[MAXP], nres;
static FILE *slog;                                      /* scheduler lines, printed after "---" */

static int bsize(int p) { return P[p].blk.end - P[p].blk.start + 1; }

static void list_del(int *list, int *n, int p)          /* removes process p from a list */
{
    int i;
    for (i = 0; i < *n; i++)
        if (list[i] == p) {
            memmove(&list[i], &list[i + 1], (size_t)(*n - i - 1) * sizeof(int));
            (*n)--;
            return;
        }
}

static int try_alloc(int p, int now)
{
    Blk b;

    if (!mem_alloc(&mem, P[p].mem, &b))
        return 0;
    P[p].blk = b;
    P[p].has_blk = 1;
    res[nres++] = p;
    if (P[p].image) {
        P[p].load_done = now + SWAP_IN_TIME;
        printf("At time %d swapped in %d bytes for process %d from %d to %d\n", now, P[p].mem, P[p].id, b.start, b.end);
    } else {
        P[p].load_done = now;
        printf("At time %d allocated %d bytes for process %d from %d to %d\n", now, P[p].mem, P[p].id, b.start, b.end);
    }
    return 1;
}

static int res_sorted(int *rs)                          /* residents in address order */
{
    int i, j, n = nres;

    memcpy(rs, res, (size_t)n * sizeof(int));
    for (i = 1; i < n; i++)                             /* insertion sort by block start */
        for (j = i; j > 0 && P[rs[j]].blk.start < P[rs[j - 1]].blk.start; j--) {
            int t = rs[j]; rs[j] = rs[j - 1]; rs[j - 1] = t;
        }
    return n;
}

static void log_move(int p, Blk to, int now)
{
    printf("At time %d moved %d bytes of process %d from %d to %d to %d to %d\n",
           now, P[p].mem, P[p].id, P[p].blk.start, P[p].blk.end, to.start, to.end);
    P[p].blk = to;
}

static void reset_free_memory(void)                     /* free memory = complement of the residents */
{
    Blk used[MAXP];
    int i;
    for (i = 0; i < nres; i++)
        used[i] = P[res[i]].blk;
    mem_set(&mem, used, nres);
}

/* ---------- Compaction ---------- */

/* Moves only the blocks inside the cheapest window into other free space. */
static int partial_compact(int size, int now)
{
    int rs[MAXP], n = res_sorted(rs), i, j;
    int best_cost = -1, best_ws = 0, best_n = 0, best_in[MAXP];
    Blk best_to[MAXP];

    for (i = 0; i <= n; i++) {
        int ws = i == 0 ? 0 : P[rs[i - 1]].blk.end + 1;  /* window starts after block i-1 */
        int we = ws + size - 1;
        int in[MAXP], nin = 0, cost = 0, nocc = 0, nh, ok = 1, order[MAXP];
        Blk occ[MAXP + 1], to[MAXP];
        Hole h[MAXH];

        if (we >= TOTAL)
            break;
        for (j = 0; j < n; j++)                         /* blocks that overlap the window */
            if (!(P[rs[j]].blk.end < ws || P[rs[j]].blk.start > we)) {
                in[nin++] = j;
                cost += bsize(rs[j]);
            } else {
                occ[nocc++] = P[rs[j]].blk;
            }
        if (best_cost >= 0 && cost >= best_cost)
            continue;
        occ[nocc].start = ws;                           /* the window is kept free */
        occ[nocc].end = we;
        nh = complement(WORST, occ, nocc + 1, h);
        for (j = 0; j < nin; j++)                       /* place the largest first (stable) */
            order[j] = j;
        for (j = 1; j < nin; j++) {
            int k;
            for (k = j; k > 0 && bsize(rs[in[order[k]]]) > bsize(rs[in[order[k - 1]]]); k--) {
                int t = order[k]; order[k] = order[k - 1]; order[k - 1] = t;
            }
        }
        for (j = 0; j < nin && ok; j++) {
            int sz = bsize(rs[in[order[j]]]), k, pick = -1;
            for (k = 0; k < nh; k++)                    /* best fit among the holes left */
                if (h[k].size >= sz && (pick < 0 || h[k].size < h[pick].size))
                    pick = k;
            if (pick < 0) {
                ok = 0;
                break;
            }
            to[order[j]].start = h[pick].start;
            to[order[j]].end = h[pick].start + sz - 1;
            h[pick].start += sz;
            h[pick].size -= sz;
        }
        if (ok && nin > 0) {
            best_cost = cost;
            best_ws = ws;
            best_n = nin;
            for (j = 0; j < nin; j++) {
                best_in[j] = rs[in[j]];
                best_to[j] = to[j];
            }
        }
    }
    if (best_cost < 0)
        return 0;
    for (j = 0; j < best_n; j++)                        /* already in address order */
        log_move(best_in[j], best_to[j], now);
    reset_free_memory();
    if (policy == NEXT)
        mem.nf = best_ws;
    return 1;
}

/* Buddy: pack blocks largest first from one end, a block already in a slot of its group stays. */
static int buddy_pack(const int *rs, const int *sz, int n, int top, int *place)
{
    int order[MAXP], i, j, cost = 0, pos = top ? TOTAL : 0;

    for (i = 0; i < n; i++)
        order[i] = i;
    for (i = 1; i < n; i++)                             /* size descending, then address */
        for (j = i; j > 0 && (sz[order[j]] > sz[order[j - 1]] ||
               (sz[order[j]] == sz[order[j - 1]] && P[rs[order[j]]].blk.start < P[rs[order[j - 1]]].blk.start)); j--) {
            int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t;
        }
    for (i = 0; i < n; i++)
        place[i] = -1;
    i = 0;
    while (i < n) {
        int size = sz[order[i]], g = 0, first, taken[MAXP], k, next_free = 0;
        while (i + g < n && sz[order[i + g]] == size)   /* the group of this size */
            g++;
        first = top ? pos - g * size : pos;
        for (k = 0; k < g; k++)
            taken[k] = 0;
        for (k = 0; k < g; k++) {                       /* blocks already in one of the group's slots */
            int b = order[i + k], s = P[rs[b]].blk.start;
            if (s >= first && s < first + g * size && (s - first) % size == 0 && !taken[(s - first) / size]) {
                taken[(s - first) / size] = 1;
                place[b] = s;
            }
        }
        for (k = 0; k < g; k++) {                       /* the others take the free slots in order */
            int b = order[i + k];
            if (place[b] >= 0)
                continue;
            while (taken[next_free])
                next_free++;
            taken[next_free] = 1;
            place[b] = first + next_free * size;
            cost += size;
        }
        pos = top ? first : first + g * size;
        i += g;
    }
    return cost;
}

static int compact_for(int size, int now)
{
    int rs[MAXP], sz[MAXP], newp[MAXP], n, i, k, cost, hole = 0, largest = 0, need, nh;
    Blk planned[MAXP];
    Hole h[MAXH];

    if (!compaction || nres == 0)
        return 0;
    if (policy != BUDDY && mem_free_bytes(&mem) >= size && partial_compact(size, now))
        return 1;
    if (policy != BUDDY && mem_free_bytes(&mem) < size)
        return 0;
    n = res_sorted(rs);
    for (i = 0; i < n; i++)
        sz[i] = bsize(rs[i]);
    if (policy != BUDDY) {
        int low[MAXP + 1], high[MAXP + 1], pos, best = -1, best_k = n;
        low[0] = 0;                                     /* bytes moved if blocks 0..i-1 slide down */
        for (i = 0, pos = 0; i < n; i++) {
            low[i + 1] = low[i] + (P[rs[i]].blk.start != pos ? sz[i] : 0);
            pos += sz[i];
        }
        high[n] = 0;                                    /* bytes moved if blocks i..n-1 slide up */
        for (i = n - 1, pos = TOTAL; i >= 0; i--) {
            pos -= sz[i];
            high[i] = high[i + 1] + (P[rs[i]].blk.start != pos ? sz[i] : 0);
        }
        for (k = n; k >= 0; k--)                        /* cheapest split, ties go to the higher k */
            if (best < 0 || low[k] + high[k] < best) {
                best = low[k] + high[k];
                best_k = k;
            }
        for (i = 0, pos = 0; i < best_k; i++) {
            newp[i] = pos;
            pos += sz[i];
        }
        hole = pos;
        for (i = n - 1, pos = TOTAL; i >= best_k; i--) {
            pos -= sz[i];
            newp[i] = pos;
        }
        cost = best;
    } else {
        int lo[MAXP], hi[MAXP];
        int cl = buddy_pack(rs, sz, n, 0, lo), ch = buddy_pack(rs, sz, n, 1, hi);
        for (i = 0; i < n; i++)
            newp[i] = cl <= ch ? lo[i] : hi[i];
        cost = cl < ch ? cl : ch;
    }
    for (i = 0; i < n; i++) {
        planned[i].start = newp[i];
        planned[i].end = newp[i] + sz[i] - 1;
    }
    nh = complement(policy, planned, n, h);
    for (i = 0; i < nh; i++)
        if (h[i].size > largest)
            largest = h[i].size;
    need = policy == BUDDY ? buddy_size(size) : size;
    if (cost <= 0 || largest < need)                    /* nothing to move, or it would not help */
        return 0;
    for (i = 0; i < n; i++)
        if (newp[i] != P[rs[i]].blk.start)
            log_move(rs[i], planned[i], now);
    mem_set(&mem, planned, n);
    if (policy == NEXT)
        mem.nf = hole % TOTAL;
    return 1;
}

static int alloc_or_compact(int p, int now)
{
    if (try_alloc(p, now))
        return 1;
    if (compact_for(P[p].mem, now))
        return try_alloc(p, now);
    return 0;
}

/* ---------- Swapping ---------- */

static void swap_out(int p, int now)
{
    mem_release(&mem, P[p].blk);
    list_del(res, &nres, p);
    printf("At time %d swapped out %d bytes of process %d from %d to %d\n",
           now, P[p].mem, P[p].id, P[p].blk.start, P[p].blk.end);
    P[p].has_blk = 0;
    P[p].image = 1;
}

/*
 * Frees a window for target by swapping out ready processes after queue
 * position `after`: the window whose soonest process runs latest, then the
 * fewest bytes, then the lowest address.
 */
static int make_room(int target, int now, int after)
{
    int qpos[MAXP], rs[MAXP], n, i, j, k;
    int best_min = -1, best_b = 0, best_n = -1, best_list[MAXP];

    if (try_alloc(target, now))
        return 1;
    for (i = 0; i < np; i++)
        qpos[i] = -1;                                   /* -1: may not be swapped out */
    for (i = after + 1; i < nready; i++)
        qpos[ready[i]] = i;
    n = res_sorted(rs);
    if (policy == BUDDY) {
        int size = buddy_size(P[target].mem), w;
        for (w = 0; w < TOTAL; w += size) {             /* every aligned window */
            int in[MAXP], nin = 0, minpos = NONE, b = 0, ok = 1;
            for (i = 0; i < n; i++)
                if (!(P[rs[i]].blk.end < w || P[rs[i]].blk.start > w + size - 1)) {
                    if (qpos[rs[i]] < 0)
                        ok = 0;
                    in[nin++] = i;
                }
            if (!ok)
                continue;
            for (i = 0; i < nin; i++) {
                if (qpos[rs[in[i]]] < minpos)
                    minpos = qpos[rs[in[i]]];
                b += bsize(rs[in[i]]);
            }
            if (best_n < 0 || minpos > best_min || (minpos == best_min && b < best_b)) {
                best_min = minpos;
                best_b = b;
                best_n = nin;
                memcpy(best_list, in, (size_t)nin * sizeof(int));
            }
        }
    } else {
        for (i = 0; i <= n; i++) {                      /* runs of blocks after each block */
            int start = i == 0 ? 0 : P[rs[i - 1]].blk.end + 1, minpos = NONE, b = 0, end;
            j = i;
            for (;;) {
                end = j < n ? P[rs[j]].blk.start : TOTAL;
                if (end - start >= P[target].mem)
                    break;
                if (j == n || qpos[rs[j]] < 0)
                    break;
                if (qpos[rs[j]] < minpos)
                    minpos = qpos[rs[j]];
                b += bsize(rs[j]);
                j++;
            }
            if (end - start < P[target].mem)
                continue;
            if (best_n < 0 || minpos > best_min || (minpos == best_min && b < best_b)) {
                best_min = minpos;
                best_b = b;
                best_n = j - i;
                for (k = 0; k < best_n; k++)
                    best_list[k] = i + k;
            }
        }
    }
    if (best_n < 0)
        return 0;
    for (i = 0; i < best_n; i++)
        swap_out(rs[best_list[i]], now);
    return try_alloc(target, now);
}

/* ---------- Scheduler ---------- */

static void slog_line(int now, int p, const char *state)
{
    int wait = now - P[p].arr - P[p].exe;

    fprintf(slog, "At time %d process %d %s arr %d total %d remain %d wait %d",
            now, P[p].id, state, P[p].arr, P[p].rt, P[p].rt - P[p].exe, wait);
    if (strcmp(state, "finished") == 0) {
        int ta = now - P[p].arr;
        fprintf(slog, " TA %d WTA %.2f", ta, (double)ta / P[p].rt);
    }
    fprintf(slog, "\n");
}

static int read_procs(const char *path)
{
    char line[256];
    FILE *f = fopen(path, "r");
    int i, j;

    if (!f)
        return -1;
    np = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        int id, a, r, pr, m;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s == '#' || *s == '\n' || *s == '\0')      /* comments and blank lines */
            continue;
        if (sscanf(s, "%d %d %d %d %d", &id, &a, &r, &pr, &m) != 5 || np == MAXP)
            return -1;
        memset(&P[np], 0, sizeof(Proc));
        P[np].id = id;
        P[np].arr = a;
        P[np].rt = r;
        P[np].mem = m;
        np++;
    }
    fclose(f);
    for (i = 1; i < np; i++)                            /* arrival order, then ID */
        for (j = i; j > 0 && (P[j].arr < P[j - 1].arr || (P[j].arr == P[j - 1].arr && P[j].id < P[j - 1].id)); j--) {
            Proc t = P[j]; P[j] = P[j - 1]; P[j - 1] = t;
        }
    return 0;
}

int main(int argc, char *argv[])
{
    int t = 0, finished = 0, next = 0, running = -1, switching = -1;
    int switch_end = 0, slice_start = 0, turn_start = 0, c;
    const char *mode = argc > 5 ? argv[5] : "none";

    if (argc < 5 || read_procs(argv[1]) != 0) {
        fprintf(stderr, "usage: %s processes.txt QUANTUM CS POLICY [none|compaction|swapping]\n", argv[0]);
        return 1;
    }
    q = atoi(argv[2]);
    cs = atoi(argv[3]);
    policy = atoi(argv[4]);
    compaction = strcmp(mode, "compaction") == 0;
    swapping = strcmp(mode, "swapping") == 0;
    mem.policy = policy;
    mem.n = 0;
    mem.nf = 0;
    mem_add(&mem, 0, TOTAL);
    slog = tmpfile();

    while (finished < np) {
        int left = 0, freed = 0, i;
        t++;
        if (running >= 0) {                             /* 1. run one second */
            P[running].exe++;
            if (P[running].exe == P[running].rt) {
                slog_line(t, running, "finished");
                mem_release(&mem, P[running].blk);
                list_del(res, &nres, running);
                P[running].has_blk = 0;
                printf("At time %d freed %d bytes from process %d from %d to %d\n",
                       t, P[running].mem, P[running].id, P[running].blk.start, P[running].blk.end);
                freed = 1;
                running = -1;
                left = 1;
                finished++;
            }
        }
        if (freed) {                                    /* 2. memory was freed */
            if (swapping) {
                for (i = 0; i < nready; i++)
                    if (!P[ready[i]].has_blk)
                        try_alloc(ready[i], t);
            } else {
                int still[MAXP], ns = 0;
                for (i = 0; i < nwait; i++) {
                    if (alloc_or_compact(waitq[i], t))
                        ready[nready++] = waitq[i];
                    else
                        still[ns++] = waitq[i];
                }
                memcpy(waitq, still, (size_t)ns * sizeof(int));
                nwait = ns;
            }
        }
        while (next < np && P[next].arr == t) {         /* 3. arrivals */
            int p = next++;
            if (alloc_or_compact(p, t) || swapping)
                ready[nready++] = p;
            else
                waitq[nwait++] = p;
        }
        if (switching >= 0 && t >= switch_end) {        /* 4a. switch ends */
            running = switching;
            switching = -1;
            slog_line(t, running, P[running].ran ? "resumed" : "started");
            P[running].ran = 1;
            slice_start = turn_start = P[running].exe;
        }
        if (running >= 0 && P[running].exe - slice_start >= q && P[running].rt - P[running].exe > 0) {
            if (nready == 0) {                          /* 4b. alone: keeps running */
                slice_start = turn_start = P[running].exe;
            } else {
                slog_line(t, running, "stopped");
                ready[nready++] = running;
                running = -1;
                left = 1;
            }
        }
        if (running < 0 && switching < 0 && nready > 0) {  /* 4d. next process */
            int nxt = ready[0], start_at = t + (left ? cs : 0);
            list_del(ready, &nready, nxt);
            if (swapping) {
                if (!P[nxt].has_blk && !make_room(nxt, t, -1)) {
                    fprintf(stderr, "model: no room\n");
                    return 1;
                }
                if (P[nxt].load_done > start_at)
                    start_at = P[nxt].load_done;
            }
            if (start_at > t) {
                switching = nxt;
                switch_end = start_at;
            } else {
                running = nxt;
                slog_line(t, running, P[running].ran ? "resumed" : "started");
                P[running].ran = 1;
                slice_start = turn_start = P[running].exe;
            }
        }
        if (swapping && nready > 0 && !P[ready[0]].has_blk) {  /* 5. load the head early */
            int head = ready[0];
            if (!try_alloc(head, t)) {
                int will_finish = running >= 0 &&
                    P[running].rt - P[running].exe <= q - (P[running].exe - turn_start);
                if (!(will_finish && !P[head].image))
                    make_room(head, t, 0);              /* the head itself is not a victim */
            }
        }
        if (t > 1000000) {
            fprintf(stderr, "model: runaway\n");
            return 1;
        }
    }
    printf("---\n");
    fflush(stdout);
    rewind(slog);
    while ((c = fgetc(slog)) != EOF)
        putchar(c);
    return 0;
}
