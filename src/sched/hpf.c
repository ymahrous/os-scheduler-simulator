/* Preemptive HPF with priority inheritance, and the aging used by algorithm 4. */
#include <stdlib.h>
#include "heap.h"
#include "hpf.h"
#include "resources.h"

#define HPF_MIN_HEAP_SIZE 16

static Heap *ready_heap = NULL;
static int   aging_enabled = 0;
static int   last_aged = -1;

/* Ready order: the better of effective and inherited priority, then ID. */
static int hpf_key(const PCB *p)
{
    int key = p->effective_priority;

    if (p->inherited_priority >= 0 && p->inherited_priority < key)
        key = p->inherited_priority;
    return key;
}

static int hpf_compare(const void *a, const void *b)
{
    const PCB *p = a, *q = b;
    int kp = hpf_key(p), kq = hpf_key(q);

    if (kp != kq)
        return kp < kq ? -1 : 1;
    if (p->id != q->id)
        return p->id < q->id ? -1 : 1;
    return 0;
}

static void hpf_set_index(void *elem, int index)
{
    ((PCB *)elem)->heap_index = index;
}

/* w = seconds in a row in Ready. Boost 0 below 20 s, then +1 every 5 s. */
static int aging_boost(int w)
{
    if (w < AGING_START_SECONDS)
        return 0;
    return (w - AGING_START_SECONDS) / AGING_STEP_SECONDS + 1;
}

static void age_ready_processes(int now)
{
    int i;

    if (!aging_enabled || !ready_heap || now == last_aged)
        return;
    last_aged = now;
    /*
     * Keys only go down while waiting, so one pass with heap_update keeps the
     * heap valid.
     */
    for (i = 0; i < ready_heap->size; i++) {
        PCB *p = ready_heap->data[i];
        int effective = p->original_priority - aging_boost(now - p->ready_since);

        if (effective < 0)
            effective = 0;
        if (effective != p->effective_priority) {
            p->effective_priority = effective;
            heap_update(ready_heap, i);
        }
    }
}

static void hpf_make_ready(PCB *pcb, int now)
{
    pcb->state = PS_READY;
    pcb->ready_since = now;
    pcb->effective_priority = pcb->original_priority;
    heap_insert(ready_heap, pcb);
}

static void hpf_priority_changed(PCB *pcb)
{
    if (pcb->state == PS_READY && pcb->heap_index >= 0)
        heap_update(ready_heap, pcb->heap_index);
}

static const ResourceHooks hpf_hooks = {
    .make_ready = hpf_make_ready,
    .priority_changed = hpf_priority_changed,
};

int hpf_core_init(const AlgoParams *params, int aging)
{
    int capacity = HPF_MIN_HEAP_SIZE;

    if (params && params->process_count > capacity)
        capacity = params->process_count;
    aging_enabled = aging;
    last_aged = -1;
    ready_heap = heap_create(capacity, hpf_compare, hpf_set_index);
    return ready_heap ? 0 : -1;
}

void hpf_core_on_arrival(PCB *pcb)
{
    if (!pcb || !ready_heap)
        return;
    pcb->state = PS_READY;
    pcb->effective_priority = pcb->original_priority;
    heap_insert(ready_heap, pcb);
}

void hpf_core_on_ready(PCB *pcb)
{
    hpf_core_on_arrival(pcb);
}

PCB *hpf_core_pick_next(int now)
{
    PCB *next;

    age_ready_processes(now);
    next = heap_extract_min(ready_heap);
    if (next)
        /*
         * Demotion: a process that gets the CPU goes back to its original
         * priority.
         */
        next->effective_priority = next->original_priority;
    return next;
}

int hpf_core_should_preempt(PCB *running, int now)
{
    PCB *best;

    if (!running)
        return 0;
    age_ready_processes(now);
    best = heap_peek(ready_heap);
    return best && hpf_key(best) < hpf_key(running);
}

void hpf_core_on_tick(int now)
{
    age_ready_processes(now);
}

int hpf_core_ready_count(void)
{
    return heap_size(ready_heap);
}

void hpf_core_cleanup(void)
{
    heap_destroy(ready_heap);
    ready_heap = NULL;
    res_cleanup();
}

int hpf_core_load_resources(const ResourceEntry *entries, int count)
{
    return res_load(entries, count);
}

int hpf_core_on_cpu_second(PCB *running, int now)
{
    return res_on_cpu_second(running, now, &hpf_hooks);
}

static int hpf_init(const AlgoParams *params)
{
    HPF_ALGO.context_switch_time = HPF_CONTEXT_SWITCH;
    return hpf_core_init(params, 0);
}

SchedAlgo HPF_ALGO = {
    .name = "Preemptive HPF",
    .uses_resources = 1,
    .context_switch_time = HPF_CONTEXT_SWITCH,
    .init = hpf_init,
    .on_arrival = hpf_core_on_arrival,
    .on_ready = hpf_core_on_ready,
    .pick_next = hpf_core_pick_next,
    .should_preempt = hpf_core_should_preempt,
    .on_tick = NULL,
    .ready_count = hpf_core_ready_count,
    .cleanup = hpf_core_cleanup,
    .load_resources = hpf_core_load_resources,
    .on_cpu_second = hpf_core_on_cpu_second,
};
