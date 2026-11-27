/* Algorithm 4: HPF plus aging, with demotion when a process gets the CPU. */
#include "hpf.h"

static int hpf_aging_init(const AlgoParams *params)
{
    HPF_AGING_ALGO.context_switch_time = HPF_CONTEXT_SWITCH;
    return hpf_core_init(params, 1);
}

SchedAlgo HPF_AGING_ALGO = {
    .name = "HPF with priority demotion",
    .uses_resources = 1,
    .context_switch_time = HPF_CONTEXT_SWITCH,
    .init = hpf_aging_init,
    .on_arrival = hpf_core_on_arrival,
    .on_ready = hpf_core_on_ready,
    .pick_next = hpf_core_pick_next,
    .should_preempt = hpf_core_should_preempt,
    .on_tick = hpf_core_on_tick,
    .ready_count = hpf_core_ready_count,
    .cleanup = hpf_core_cleanup,
    .load_resources = hpf_core_load_resources,
    .on_cpu_second = hpf_core_on_cpu_second,
};
