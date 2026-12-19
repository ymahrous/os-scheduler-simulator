/*
 * Evaluation: runs many generated workloads through the real memory
 * code (memory.c and mem_manager.c) with every memory policy, once with the
 * baseline, once with compaction and once with swapping. Same
 * processes, quantum and switch time each time, so only the memory mechanism
 * differs.
 *
 * The scheduler itself needs the clock, so this file has a small copy of its
 * Round Robin loop (scheduler.c, simulate_second) that runs without waiting.
 * It writes a scratch memory.log in the current folder.
 *
 * Build and run:  make eval            (or: make eval EVAL_ARGS="40 0")
 * Usage: evaluate.out [WORKLOADS_PER_FAMILY] [CONTEXT_SWITCH]  (defaults 40, 1)
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include "common.h"
#include "pcb.h"
#include "sched_algo.h"
#include "mem_manager.h"

#define MAX_PROCS 32
#define FAMILIES  4
#define POLICIES  4
#define MODES     3

static const char *FAMILY[FAMILIES] = {"light", "small", "mixed", "heavy"};
static const char *POLICY[POLICIES + 1] = {"", "Worst", "Next", "Buddy", "Best"};
static const char *MODE[MODES] = {"none", "compaction", "swapping"};

/* ---------- Workloads ---------- */

/* Jobs are in arrival order (then ID), as the generator sends them. */
typedef struct { int id, arrival, runtime, memsize; } Job;

static unsigned rng_state;                              /* small random number generator */

static int rnd(int lo, int hi)                          /* random whole number from lo to hi */
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return lo + (int)(rng_state % (unsigned)(hi - lo + 1));
}

/* Fills jobs and returns how many. Same family and seed give the same workload. */
static int make_workload(int family, int seed, Job *jobs, int *quantum)
{
    int n, i, t = 1;

    rng_state = 2654435761u * (unsigned)(seed + 1) + 97u * (unsigned)(family + 1);
    n = rnd(14, 22);
    for (i = 0; i < n; i++) {
        if (family == 0) {                              /* light: sizes 1..256, spread out */
            t += rnd(0, 4);
            jobs[i].memsize = rnd(1, 256);
        } else if (family == 1) {                       /* small: many small requests */
            t += rnd(0, 1);
            jobs[i].memsize = rnd(1, 64);
        } else if (family == 2) {                       /* mixed: small and large, so holes form */
            t += rnd(0, 2);
            jobs[i].memsize = rnd(0, 1) ? rnd(8, 64) : rnd(180, 256);
        } else {                                        /* heavy: large requests in bursts */
            t += rnd(0, 2) / 2;
            jobs[i].memsize = rnd(128, 256);
        }
        jobs[i].id = i + 1;
        jobs[i].arrival = t;
        jobs[i].runtime = rnd(1, 10);
    }
    *quantum = rnd(2, 4);
    return n;
}

/* ---------- One run: the scheduler's Round Robin loop without the clock ---------- */

typedef struct {
    double finish, cpu, wta, wait, mem_used, ext, internal, mem_waiting;
    double compactions, moved, swap_outs, swapped, stalls;
    int ever_waited;                                    /* processes that had to wait for memory */
} Result;

static PCB *procs[MAX_PROCS];
static PCB *running, *switching_to;
static int switch_end, executed_at_turn;

static void ready(PCB *p, int now)                      /* joins the end of the ready queue */
{
    p->state = PS_READY;
    p->ready_since = now;
    RR_ALGO.on_arrival(p);
}

static void dispatch(PCB *p, int now)                   /* p starts or resumes on the CPU */
{
    if (!p->has_run)
        p->start_time = now;
    p->has_run = 1;
    p->state = PS_RUNNING;
    running = p;
    executed_at_turn = p->executed;
}

static Result run(const Job *jobs, int n, int quantum, int cs, int policy, int mode)
{
    Result r = {0};
    AlgoParams prm = {quantum, cs, n};
    int now = 0, finished = 0, next_arrival = 0, busy = 0, i;
    double wta_sum = 0, wait_sum = 0;
    int swapping = mode == MODE_SWAPPING;

    pcb_table_init(n);
    RR_ALGO.init(&prm);
    memmgr_open(policy, n, mode, RR_ALGO.ready_at);
    running = switching_to = NULL;
    for (i = 0; i < n; i++) {
        procs[i] = pcb_create(jobs[i].id, jobs[i].arrival, jobs[i].runtime, 0);
        procs[i]->memsize = jobs[i].memsize;
        procs[i]->ipc_slot = i;                         /* its place in procs[] */
    }

    while (finished < n) {
        int left_cpu = 0, freed = 0;
        now++;

        /* 1. The running process runs one second and may finish (frees memory). */
        if (running) {
            pcb_add_executed(running, 1);
            busy++;
            if (running->remaining == 0) {
                PCB *p = running;
                wta_sum += (double)(now - p->arrival) / p->runtime;
                wait_sum += now - p->arrival - p->runtime;
                freed = memmgr_release(p, now) == 0;
                procs[p->ipc_slot] = NULL;              /* gone: not counted any more */
                pcb_destroy(p);
                running = NULL;
                left_cpu = 1;
                finished++;
            }
        }
        /* 2. Memory was freed: waiting processes try again, oldest first. */
        if (freed)
            memmgr_scan_waiting(now, ready);
        /* 3. Arrivals of this second, in ID order. */
        while (next_arrival < n && jobs[next_arrival].arrival == now) {
            PCB *p = procs[next_arrival++];
            int got = memmgr_admit_arrival(p, now);
            if (got == 0)
                r.ever_waited++;                        /* no memory: it waits */
            else
                ready(p, now);
        }
        /* 4a. A context switch ends. */
        if (switching_to && now >= switch_end) {
            PCB *p = switching_to;
            switching_to = NULL;
            dispatch(p, now);
        }
        /* 4b. Quantum expiry. */
        if (running && RR_ALGO.should_preempt(running, now)) {
            running->state = PS_READY;
            RR_ALGO.on_ready(running);
            running = NULL;
            left_cpu = 1;
        } else if (running && swapping && running->executed - executed_at_turn >= quantum) {
            executed_at_turn = running->executed;       /* a new turn with no stop */
        }
        /* 4d. CPU free: the next process starts, after the switch (and swap-in). */
        if (!running && !switching_to) {
            PCB *p = RR_ALGO.pick_next(now);
            if (p) {
                int start_at = now + (left_cpu ? cs : 0);
                if (swapping) {
                    memmgr_make_resident(p, now, NULL, NULL);
                    if (p->load_done > start_at) {
                        r.stalls += p->load_done - start_at;  /* seconds lost waiting for the disk */
                        start_at = p->load_done;
                    }
                }
                if (start_at > now) {
                    switching_to = p;
                    switch_end = start_at;
                } else {
                    dispatch(p, now);
                }
            }
        }
        /* 5. Swapping: load the next process while this one runs. */
        if (swapping) {
            int will_finish = running &&
                running->remaining <= quantum - (running->executed - executed_at_turn);
            memmgr_prefetch(now, running, switching_to, will_finish);
        }

        /* Memory state at the end of this second. */
        for (i = 0; i < n; i++)
            if (procs[i] && procs[i]->has_memory) {
                r.mem_used += procs[i]->memsize;
                r.internal += procs[i]->mem_end - procs[i]->mem_start + 1 - procs[i]->memsize;
            }
        r.ext += mem_external_fragmentation();
        r.mem_waiting += memmgr_waiting_count();
    }

    r.finish = now;
    r.cpu = 100.0 * busy / now;
    r.wta = wta_sum / n;
    r.wait = wait_sum / n;
    r.mem_used = 100.0 * r.mem_used / now / MEM_TOTAL_SIZE;  /* averages over all seconds */
    r.ext /= now;
    r.internal /= now;
    r.mem_waiting /= now;
    {
        int c, m, s, b, out, quiet;
        memmgr_counters(&c, &m, &s, &b);
        r.compactions = c;
        r.moved = m;
        r.swap_outs = s;
        r.swapped = b;
        fflush(stdout);                                 /* memmgr_close prints its counters: hide them */
        out = dup(STDOUT_FILENO);
        quiet = open("/dev/null", O_WRONLY);
        dup2(quiet, STDOUT_FILENO);
        if (memmgr_close() != 0)
            fprintf(stderr, "evaluate: bad end state (%s, %s)\n", POLICY[policy], MODE[mode]);
        fflush(stdout);
        dup2(out, STDOUT_FILENO);
        close(out);
        close(quiet);
    }
    RR_ALGO.cleanup();
    pcb_table_destroy();
    return r;
}

/* ---------- Tables ---------- */

static void add(Result *sum, const Result *r)
{
    sum->finish += r->finish;          sum->cpu += r->cpu;
    sum->wta += r->wta;                sum->wait += r->wait;
    sum->mem_used += r->mem_used;      sum->ext += r->ext;
    sum->internal += r->internal;      sum->mem_waiting += r->mem_waiting;
    sum->compactions += r->compactions; sum->moved += r->moved;
    sum->swap_outs += r->swap_outs;    sum->swapped += r->swapped;
    sum->stalls += r->stalls;
}

static void print_table(const char *title, Result sum[POLICIES + 1][MODES], int runs)
{
    int p, m;

    printf("\n## %s (%d workloads)\n", title, runs);
    printf("| Policy | Mode | Finish | CPU %% | Avg WTA | Avg wait | Mem used %% | Ext frag | "
           "Int frag | Mem-waiting | Compactions | Bytes moved | Swap-outs | Bytes swapped | Swap stalls |\n");
    printf("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
    for (p = 1; p <= POLICIES; p++)
        for (m = 0; m < MODES; m++) {
            Result *s = &sum[p][m];
            printf("| %s | %s | %.1f | %.1f | %.2f | %.1f | %.1f | %.1f | %.1f | %.2f | %.2f | %.0f | %.2f | %.0f | %.2f |\n",
                   POLICY[p], MODE[m], s->finish / runs, s->cpu / runs, s->wta / runs,
                   s->wait / runs, s->mem_used / runs, s->ext / runs, s->internal / runs,
                   s->mem_waiting / runs, s->compactions / runs, s->moved / runs,
                   s->swap_outs / runs, s->swapped / runs, s->stalls / runs);
        }
}

int main(int argc, char *argv[])
{
    int per_family = argc > 1 ? atoi(argv[1]) : 40;
    int cs_override = argc > 2 ? atoi(argv[2]) : -1;
    static Result total[POLICIES + 1][MODES];
    int more_waiting = 0, f, seed, p, m;

    if (per_family <= 0) {
        fprintf(stderr, "usage: %s [WORKLOADS_PER_FAMILY] [CONTEXT_SWITCH]\n", argv[0]);
        return 1;
    }
    for (f = 0; f < FAMILIES; f++) {
        static Result family[POLICIES + 1][MODES];
        for (p = 0; p <= POLICIES; p++)
            for (m = 0; m < MODES; m++)
                family[p][m] = (Result){0};
        for (seed = 0; seed < per_family; seed++) {
            Job jobs[MAX_PROCS];
            int quantum, n = make_workload(f, seed, jobs, &quantum);
            int cs = cs_override >= 0 ? cs_override : 1;
            for (p = 1; p <= POLICIES; p++) {
                Result base = {0};
                for (m = 0; m < MODES; m++) {
                    Result r = run(jobs, n, quantum, cs, p, m);
                    if (m == MODE_NONE)
                        base = r;
                    if (m == MODE_COMPACTION && r.ever_waited > base.ever_waited)
                        more_waiting++;                 /* compaction left more processes waiting */
                    add(&family[p][m], &r);
                    add(&total[p][m], &r);
                }
            }
        }
        print_table(FAMILY[f], family, per_family);
    }
    print_table("all families", total, FAMILIES * per_family);
    printf("\nCompaction left more processes waiting than the baseline in %d of %d runs.\n",
           more_waiting, FAMILIES * per_family * POLICIES);
    return 0;
}
