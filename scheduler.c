/*
 * Scheduler: simulates one clock second at a time in the order of the project
 * document and writes scheduler.log and scheduler.perf.
 *
 * With RR, a process needs a memory block before it enters the
 * ready queue (see mem_manager.h). Order inside one second:
 *   1. termination and memory frees
 *   2. if memory was freed, one scan of the memory wait queue
 *   3. arrivals in ID order, each trying to allocate
 *   4. CPU scheduling (switch end, quantum expiry, next pick)
 *
 * Memory modes (selected by a generator flag, RR only, never both):
 *   compaction  steps 2 and 3 compact memory when that makes an allocation fit.
 *   swapping    every arrival enters the ready queue; step 2 loads ready
 *               processes into free memory; step 4 makes the chosen process
 *               resident before it runs (swapping out the processes that run
 *               last); 5. the next process is swapped in ahead of time.
 */
#include <errno.h>
#include <string.h>
#include "headers.h"
#include "common.h"
#include "ipc.h"
#include "pcb.h"
#include "sched_algo.h"
#include "logger.h"
#include "stats.h"
#include "mem_manager.h"

#pragma weak HPF_ALGO
#pragma weak HPF_AGING_ALGO

#define CHILD_ACK_TIMEOUT_MS   2000
#define FINISH_TIMEOUT_MS      5000

#define SLOT_NOT_READY (-1)

static SchedAlgo *algo = NULL;
static SimConfig  config;
static ResourceEntry *resource_table = NULL;
static ProcSlot  *proc_table = NULL;
static pid_t     *child_pids = NULL;
static int        context_switch_time = 0;

static PCB *running = NULL;
static PCB *switching_to = NULL;
static int  switch_end = 0;
static int  arrived_count = 0;
static int  finished_count = 0;
static int  all_sent = 0;
/* Memory is managed only when RR runs. */
static int  uses_memory = 0;                            /* 1 only for Round Robin */
static int  freed_this_second = 0;                      /* set when a finishing process frees memory */
static int  swapping = 0;                               /* 1 only with --swapping */
/* Executed seconds of the running process when its turn started. */
static int  executed_at_turn = 0;                       /* tells if the running process ends in this turn */

static void kill_children(void)
{
    int i;

    for (i = 0; child_pids && i < config.process_count; i++) {
        if (child_pids[i] > 0) {
            kill(child_pids[i], SIGKILL);
            waitpid(child_pids[i], NULL, 0);
            child_pids[i] = 0;
        }
    }
}

static void on_terminate(int signum)
{
    (void)signum;
    kill_children();
    _exit(130);
}

static SchedAlgo *select_algorithm(int id)
{
    switch (id) {
    case ALGO_SJF:
        return &SJF_ALGO;
    case ALGO_RR:
        return &RR_ALGO;
    case ALGO_HPF:
        if (&HPF_ALGO)
            return &HPF_ALGO;
        fprintf(stderr, "scheduler: algorithm 3 (HPF) is not built yet (hpf.c missing).\n");
        return NULL;
    case ALGO_HPF_AGING:
        if (&HPF_AGING_ALGO)
            return &HPF_AGING_ALGO;
        fprintf(stderr, "scheduler: algorithm 4 (HPF aging) is not built yet "
                        "(hpf_aging.c missing).\n");
        return NULL;
    }
    fprintf(stderr, "scheduler: unknown algorithm %d\n", id);
    return NULL;
}

static int receive_gen(GenMsg *msg)
{
    while (ipc_recv_gen(msg) != 0) {
        if (errno != EINTR) {
            fprintf(stderr, "scheduler: lost the generator (message queue gone).\n");
            return -1;
        }
    }
    return 0;
}

static int receive_setup(void)
{
    GenMsg msg;
    int i;

    if (receive_gen(&msg) != 0)
        return -1;
    if (msg.kind != GEN_CONFIG) {
        fprintf(stderr, "scheduler: protocol error, expected the configuration first.\n");
        return -1;
    }
    config = msg.body.config;
    if (config.process_count <= 0 || config.resource_count < 0) {
        fprintf(stderr, "scheduler: bad configuration.\n");
        return -1;
    }
    if (config.resource_count > 0) {
        resource_table = malloc(sizeof(ResourceEntry) * (size_t)config.resource_count);
        if (!resource_table) {
            perror("scheduler: cannot allocate the resource table");
            return -1;
        }
    }
    for (i = 0; i < config.resource_count; i++) {
        if (receive_gen(&msg) != 0)
            return -1;
        if (msg.kind != GEN_RESOURCE) {
            fprintf(stderr, "scheduler: protocol error, expected a resource entry.\n");
            return -1;
        }
        resource_table[i] = msg.body.resource;
    }
    return 0;
}

static int wait_until(int (*cond)(const PCB *), const PCB *pcb, int timeout_ms)
{
    int waited;

    for (waited = 0; waited < timeout_ms; waited++) {
        if (cond(pcb))
            return 1;
        ipc_short_sleep();
    }
    return cond(pcb);
}

/*
 * The process counts seconds on its own. Stop it only after it has counted the
 * second the engine just counted, so both agree on its remaining time.
 */
static int child_caught_up(const PCB *pcb)
{
    int r = proc_table[pcb->ipc_slot].remaining;
    return r != SLOT_NOT_READY && r <= pcb->remaining;
}

static int dispatch(PCB *pcb, int now)
{
    if (pcb->os_pid == 0) {
        char id_arg[16], runtime_arg[16], slot_arg[16], clock_arg[16];
        pid_t pid;

        snprintf(id_arg, sizeof id_arg, "%d", pcb->id);
        snprintf(runtime_arg, sizeof runtime_arg, "%d", pcb->runtime);
        snprintf(slot_arg, sizeof slot_arg, "%d", pcb->ipc_slot);
        snprintf(clock_arg, sizeof clock_arg, "%d", now);
        proc_table[pcb->ipc_slot].remaining = SLOT_NOT_READY;

        pid = fork();
        if (pid == -1) {
            perror("scheduler: fork failed");
            return -1;
        }
        if (pid == 0) {
            signal(SIGINT, SIG_DFL);
            signal(SIGTERM, SIG_DFL);
            execl(PROCESS_EXEC, PROCESS_EXEC, id_arg, runtime_arg, slot_arg,
                  clock_arg, (char *)NULL);
            perror("scheduler: exec process.out failed");
            _exit(127);
        }
        pcb->os_pid = pid;
        child_pids[pcb->ipc_slot] = pid;
        pcb->start_time = now;
    } else if (ipc_continue_process(pcb->os_pid, &proc_table[pcb->ipc_slot],
                                    now, pcb->remaining) != 0) {
        fprintf(stderr, "scheduler: cannot continue process %d\n", pcb->id);
    }

    pcb_update_waiting(pcb, now);
    log_event(now, pcb, pcb->has_run ? LOG_RESUMED : LOG_STARTED);
    pcb->has_run = 1;
    pcb->state = PS_RUNNING;
    running = pcb;
    executed_at_turn = pcb->executed;                   /* its turn starts now */
    return 0;
}

static void stop_running(int now, ProcState new_state)
{
    PCB *pcb = running;

    if (!wait_until(child_caught_up, pcb, CHILD_ACK_TIMEOUT_MS))
        fprintf(stderr, "scheduler: warning, process %d is late at time %d\n", pcb->id, now);
    if (ipc_stop_process(pcb->os_pid) != 0)
        fprintf(stderr, "scheduler: warning, could not stop process %d\n", pcb->id);

    pcb_update_waiting(pcb, now);
    log_event(now, pcb, LOG_STOPPED);
    pcb->state = new_state;
    pcb->ready_since = now;
    running = NULL;
}

static void finish_running(int now)
{
    PCB *pcb = running;
    int waited, notified = 0, id;

    for (waited = 0; waited < FINISH_TIMEOUT_MS && !notified; waited++) {
        int r = ipc_try_recv_finish(&id);
        if (r == 1 && id == pcb->id)
            notified = 1;
        else if (r == 1)
            fprintf(stderr, "scheduler: unexpected finish message from %d\n", id);
        else if (r < 0)
            break;
        else
            ipc_short_sleep();
    }
    if (!notified)
        fprintf(stderr, "scheduler: warning, process %d did not report its finish\n", pcb->id);
    while (waitpid(pcb->os_pid, NULL, 0) == -1 && errno == EINTR)
        ;
    child_pids[pcb->ipc_slot] = 0;

    pcb->finish_time = now;
    pcb->state = PS_FINISHED;
    pcb_update_waiting(pcb, now);
    log_event(now, pcb, LOG_FINISHED);
    stats_add(pcb->arrival, pcb->runtime, now, pcb->waiting);
    if (uses_memory && memmgr_release(pcb, now) == 0)   /* free its block and log it */
        freed_this_second = 1;                          /* so the wait queue is checked this second */
    finished_count++;
    running = NULL;
    pcb_destroy(pcb);
}

static int admit(const ProcessInfo *info, int now)
{
    PCB *pcb;

    if (arrived_count >= config.process_count) {
        fprintf(stderr, "scheduler: more arrivals than announced.\n");
        return -1;
    }
    pcb = pcb_create(info->id, info->arrival, info->runtime, info->priority);
    if (!pcb) {
        fprintf(stderr, "scheduler: cannot create PCB for process %d\n", info->id);
        return -1;
    }
    pcb->ipc_slot = arrived_count++;
    pcb->memsize = info->memsize;                       /* bytes this process asked for */

    if (uses_memory) {
        /* No memory: the process waits; it is not forked and not ready. */
        int r = memmgr_admit_arrival(pcb, now);         /* try to give it memory now */
        if (r < 0)
            return -1;
        if (r == 0)                                     /* no memory: it waits and is not ready yet */
            return 0;
        /* r == 2 (swapping): ready now, loaded before it runs. */
    }
    pcb->state = PS_READY;
    pcb->ready_since = now;
    algo->on_arrival(pcb);
    return 0;
}

/* A waiting process got memory: it now enters the ready queue like an arrival. */
static void admit_from_memory_queue(PCB *pcb, int now)
{
    pcb->state = PS_READY;
    pcb->ready_since = now;
    algo->on_arrival(pcb);
}

static int receive_arrivals(int now)
{
    GenMsg msg;

    while (!all_sent) {
        if (receive_gen(&msg) != 0)
            return -1;
        switch (msg.kind) {
        case GEN_ARRIVAL:
            if (admit(&msg.body.process, now) != 0)
                return -1;
            break;
        case GEN_TICK_DONE:
            if (msg.body.tick >= now)
                return 0;
            break;
        case GEN_ALL_SENT:
            all_sent = 1;
            break;
        default:
            fprintf(stderr, "scheduler: unexpected message kind %d\n", msg.kind);
            break;
        }
    }
    return 0;
}

/* One clock second, in the order of the assignment. */
static int simulate_second(int now)
{
    int left_cpu = 0;

    freed_this_second = 0;                              /* nothing freed yet in this second */

    /* 1. Running process: release, capture (may block), finish (frees memory). */
    if (running) {
        pcb_add_executed(running, 1);
        if (algo->uses_resources && algo->on_cpu_second &&
            algo->on_cpu_second(running, now)) {
            stop_running(now, PS_BLOCKED);
            left_cpu = 1;
        } else if (running->remaining == 0) {
            finish_running(now);
            left_cpu = 1;
        }
    }

    /*
     * 2. Memory was freed: scan the wait queue once. Admitted processes enter
     * the ready queue before this second's arrivals.
     */
    if (uses_memory && freed_this_second)               /* only a free can help someone who waits */
        memmgr_scan_waiting(now, admit_from_memory_queue);  /* before this second's arrivals */

    /* 3. Arrivals of this second, in ID order (each tries to allocate). */
    if (receive_arrivals(now) != 0)
        return -1;

    /*
     * 4. CPU scheduling. A process re-enqueued at quantum expiry goes after
     * the admissions above.
     */
    /* 4a. A context switch ends: the chosen process starts. */
    if (switching_to && now >= switch_end) {
        PCB *next = switching_to;
        switching_to = NULL;
        if (dispatch(next, now) != 0)
            return -1;
    }

    /* 4b. RR quantum expiry or HPF preemption. */
    if (running && algo->should_preempt(running, now)) {
        PCB *preempted = running;
        stop_running(now, PS_READY);
        stats_count_preemption();
        algo->on_ready(preempted);
        left_cpu = 1;
    } else if (running && swapping &&
               running->executed - executed_at_turn >= config.quantum) {
        executed_at_turn = running->executed;   /* RR gave it a new turn */
    }

    /* 4c. Aging (algorithm 4). */
    if (algo->on_tick)
        algo->on_tick(now);

    /*
     * 4d. CPU free: pick the next process. A switch costs time only if a
     * process left the CPU this second.
     */
    if (!running && !switching_to) {
        PCB *next = algo->pick_next(now);
        if (next) {
            int start_at = now + (left_cpu ? context_switch_time : 0);  /* a switch costs time only after a process left */
            if (left_cpu)
                stats_count_context_switch();
            /* Swapping: it runs only once its swap-in has completed. */
            if (swapping) {
                if (memmgr_make_resident(next, now, NULL, NULL) != 0)  /* load it, swapping others out if needed */
                    return -1;
                if (next->load_done > start_at)         /* still reading it from disk */
                    start_at = next->load_done;         /* so it starts when the read is done */
            }
            if (start_at > now) {                       /* it cannot start in this second */
                switching_to = next;
                switch_end = start_at;
            } else if (dispatch(next, now) != 0) {
                return -1;
            }
        }
    }

    /*
     * 5. Swapping: load the next process to run while this one runs. If the
     * running process ends within its turn, its block will be free then.
     */
    if (swapping) {
        int will_finish = running &&
            running->remaining <= config.quantum - (running->executed - executed_at_turn);
        memmgr_prefetch(now, running, switching_to, will_finish);  /* load the next process while this one runs */
    }
    return 0;
}

int main(int argc, char *argv[])
{
    AlgoParams params;
    int processed = 0, status = 0;

    (void)argc;
    (void)argv;
    signal(SIGINT, on_terminate);
    signal(SIGTERM, on_terminate);

    if (ipc_attach_queue() == -1 || receive_setup() != 0)
        return 1;
    proc_table = ipc_attach_proc_table();
    child_pids = calloc((size_t)config.process_count, sizeof(pid_t));
    if (!proc_table || !child_pids) {
        free(resource_table);
        return 1;
    }

    algo = select_algorithm(config.algorithm);
    params.quantum = config.quantum;
    params.context_switch_time = config.context_switch_time;
    params.process_count = config.process_count;
    if (!algo || algo->init(&params) != 0) {
        if (algo)
            fprintf(stderr, "scheduler: cannot initialise %s\n", algo->name);
        free(resource_table);
        free(child_pids);
        ipc_detach_proc_table();
        return 1;
    }
    context_switch_time = algo->context_switch_time;
    if (algo->uses_resources && algo->load_resources &&
        algo->load_resources(resource_table, config.resource_count) != 0) {
        fprintf(stderr, "scheduler: %s rejected the resource table\n", algo->name);
        status = 1;
    }

    if (status == 0 && (pcb_table_init(config.process_count) != 0 ||
                        logger_open(SCHED_LOG_FILE) != 0))
        status = 1;
    /* memory.log is created (or truncated) only for RR. */
    uses_memory = config.algorithm == ALGO_RR;          /* SJF and HPF never use memory */
    swapping = uses_memory && config.memory_mode == MODE_SWAPPING;  /* never true without the flag */
    if (status == 0 && uses_memory &&
        memmgr_open(config.memory_policy, config.process_count,
                    config.memory_mode, algo->ready_at) != 0)
        status = 1;
    stats_init();

    if (status == 0) {
        ipc_wait_for_clock();
        initClk();

        while (finished_count < config.process_count) {
            int now = getClk();
            /*
             * Simulate seconds one by one, so none is skipped even if we fall
             * behind.
             */
            if (now <= processed) {
                ipc_short_sleep();
                continue;
            }
            if (simulate_second(processed + 1) != 0) {
                status = 1;
                break;
            }
            processed++;
        }

        if (status == 0) {
            stats_write(SCHED_PERF_FILE);
            if (uses_memory)
                printf("scheduler: %s with %s%s done at time %d\n", algo->name,
                       mem_policy_name(config.memory_policy),
                       config.memory_mode == MODE_COMPACTION ? " + compaction" :
                       config.memory_mode == MODE_SWAPPING ? " + swapping" : "",
                       processed);
            else
                printf("scheduler: %s done at time %d\n", algo->name, processed);
            stats_print_counters(stdout);
        }
        logger_close();
        destroyClk(false);
    }
    /* Checks the end state: empty wait queue, one free block of 1024 bytes. */
    if (uses_memory)
        memmgr_close();                                 /* checks the end state and saves memory.log */

    if (status != 0)
        kill_children();

    algo->cleanup();
    pcb_table_destroy();
    free(resource_table);
    free(child_pids);
    ipc_detach_proc_table();
    return status;
}
