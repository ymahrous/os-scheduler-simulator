/*
 * Plug-in interface: each algorithm fills one SchedAlgo, so the engine never
 * knows which algorithm runs.
 */
#ifndef SCHED_ALGO_H
#define SCHED_ALGO_H

#include "pcb.h"
#include "common.h"

typedef struct AlgoParams {
    int quantum;
    int context_switch_time;
    int process_count;
} AlgoParams;

typedef struct SchedAlgo {
    const char *name;
    int uses_resources;
    int context_switch_time;

    int  (*init)(const AlgoParams *params);
    void (*on_arrival)(PCB *pcb);
    void (*on_ready)(PCB *pcb);
    PCB *(*pick_next)(int now);
    int  (*should_preempt)(PCB *running, int now);
    void (*on_tick)(int now);
    int  (*ready_count)(void);
    /* Ready process at position i (0 = next to run), or NULL. RR only. */
    PCB *(*ready_at)(int i);
    void (*cleanup)(void);

    /* HPF only (NULL for SJF and RR): */
    int  (*load_resources)(const ResourceEntry *entries, int count);

    int  (*on_cpu_second)(PCB *running, int now);
} SchedAlgo;

extern SchedAlgo SJF_ALGO;
extern SchedAlgo RR_ALGO;
extern SchedAlgo HPF_ALGO;
extern SchedAlgo HPF_AGING_ALGO;

#endif
