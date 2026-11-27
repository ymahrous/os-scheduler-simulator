/* Shared core of HPF (algorithm 3) and HPF with aging (algorithm 4). */
#ifndef HPF_H
#define HPF_H

#include "sched_algo.h"

#define AGING_START_SECONDS 20
#define AGING_STEP_SECONDS  5

#define HPF_CONTEXT_SWITCH  1

int  hpf_core_init(const AlgoParams *params, int aging);
void hpf_core_on_arrival(PCB *pcb);
void hpf_core_on_ready(PCB *pcb);
PCB *hpf_core_pick_next(int now);
int  hpf_core_should_preempt(PCB *running, int now);
void hpf_core_on_tick(int now);
int  hpf_core_ready_count(void);
void hpf_core_cleanup(void);
int  hpf_core_load_resources(const ResourceEntry *entries, int count);
int  hpf_core_on_cpu_second(PCB *running, int now);

#endif
