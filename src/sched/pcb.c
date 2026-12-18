/* PCB table, indexed by process ID. */
#include <stdio.h>
#include <stdlib.h>
#include "pcb.h"

#define PCB_MAX_ID      100000
#define PCB_MIN_CAP     16

static PCB **pcb_table = NULL;
static int pcb_table_capacity = 0;
static int pcb_live_count = 0;

int pcb_table_init(int expected_count)
{
    int capacity = expected_count + 1;

    pcb_table_destroy();
    if (capacity < PCB_MIN_CAP)
        capacity = PCB_MIN_CAP;

    pcb_table = calloc(capacity, sizeof(PCB *));
    if (!pcb_table) {
        perror("pcb: cannot allocate table");
        return -1;
    }
    pcb_table_capacity = capacity;
    pcb_live_count = 0;
    return 0;
}

void pcb_table_destroy(void)
{
    int i;

    if (!pcb_table)
        return;
    for (i = 0; i < pcb_table_capacity; i++)
        free(pcb_table[i]);
    free(pcb_table);
    pcb_table = NULL;
    pcb_table_capacity = 0;
    pcb_live_count = 0;
}

static int pcb_table_grow(int id)
{
    int new_capacity = pcb_table_capacity;
    PCB **bigger;
    int i;

    while (new_capacity <= id)
        new_capacity *= 2;

    bigger = realloc(pcb_table, new_capacity * sizeof(PCB *));
    if (!bigger)
        return -1;
    for (i = pcb_table_capacity; i < new_capacity; i++)
        bigger[i] = NULL;
    pcb_table = bigger;
    pcb_table_capacity = new_capacity;
    return 0;
}

PCB *pcb_create(int id, int arrival, int runtime, int priority)
{
    PCB *pcb;

    if (!pcb_table || id < 0 || id > PCB_MAX_ID)
        return NULL;
    if (arrival < 0 || runtime <= 0 || priority < 0 || priority > 10)
        return NULL;
    if (id >= pcb_table_capacity && pcb_table_grow(id) != 0)
        return NULL;
    if (pcb_table[id] != NULL)
        return NULL;

    pcb = calloc(1, sizeof(PCB));
    if (!pcb)
        return NULL;

    pcb->id = id;
    pcb->os_pid = 0;
    pcb->arrival = arrival;
    pcb->runtime = runtime;
    pcb->original_priority = priority;
    pcb->effective_priority = priority;
    pcb->inherited_priority = -1;
    pcb->state = PS_NOT_ARRIVED;
    pcb->executed = 0;
    pcb->remaining = runtime;
    pcb->waiting = 0;
    pcb->start_time = -1;
    pcb->finish_time = -1;
    pcb->has_run = 0;
    pcb->ready_since = arrival;
    pcb->held_resource = -1;
    pcb->waiting_resource = -1;
    pcb->heap_index = -1;
    pcb->ipc_slot = -1;
    pcb->memsize = 0;                                   /* set from the input when the process arrives */
    pcb->mem_start = -1;                                /* -1 means no block yet */
    pcb->mem_end = -1;
    pcb->has_memory = 0;                                /* does not hold memory yet */
    pcb->has_image = 0;                                 /* never swapped out yet */
    pcb->load_done = 0;                                 /* swapping: when its load finishes */
    pcb->queue_pos = -1;                                /* swapping: its place in the ready queue */

    pcb_table[id] = pcb;
    pcb_live_count++;
    return pcb;
}

PCB *pcb_get(int id)
{
    if (!pcb_table || id < 0 || id >= pcb_table_capacity)
        return NULL;
    return pcb_table[id];
}

void pcb_destroy(PCB *pcb)
{
    if (!pcb)
        return;
    if (pcb_table && pcb->id >= 0 && pcb->id < pcb_table_capacity
        && pcb_table[pcb->id] == pcb) {
        pcb_table[pcb->id] = NULL;
        pcb_live_count--;
    }
    free(pcb);
}

int pcb_count(void)
{
    return pcb_live_count;
}

void pcb_add_executed(PCB *pcb, int seconds)
{
    if (!pcb || seconds <= 0)
        return;
    pcb->executed += seconds;
    if (pcb->executed > pcb->runtime)
        pcb->executed = pcb->runtime;
    pcb->remaining = pcb->runtime - pcb->executed;
}

int pcb_update_waiting(PCB *pcb, int now)
{
    int wait;

    if (!pcb)
        return 0;
    wait = now - pcb->arrival - pcb->executed;
    if (wait < 0)
        wait = 0;
    pcb->waiting = wait;
    return wait;
}

int pcb_turnaround(const PCB *pcb)
{
    if (!pcb)
        return 0;
    return pcb->finish_time - pcb->arrival;
}

double pcb_wta(const PCB *pcb)
{
    if (!pcb || pcb->runtime <= 0)
        return 0.0;
    return (double)pcb_turnaround(pcb) / pcb->runtime;
}

const char *pcb_state_name(ProcState state)
{
    switch (state) {
    case PS_NOT_ARRIVED: return "not arrived";
    case PS_READY:       return "ready";
    case PS_RUNNING:     return "running";
    case PS_BLOCKED:     return "blocked";
    case PS_MEM_WAIT:    return "waiting for memory";
    case PS_FINISHED:    return "finished";
    }
    return "unknown";
}
