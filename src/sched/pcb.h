/* Process Control Block and the PCB table, indexed by process ID. */
#ifndef PCB_H
#define PCB_H

#include <sys/types.h>

typedef enum {
    PS_NOT_ARRIVED = 0,
    PS_READY,
    PS_RUNNING,
    PS_BLOCKED,
    PS_MEM_WAIT,    /* RR: arrived, waiting for memory (not logged) */
    PS_FINISHED
} ProcState;

typedef struct PCB {
    int   id;
    pid_t os_pid;
    int   arrival;
    int   runtime;
    /*
     * original = from the file, effective = after aging, inherited = from a
     * blocked waiter (-1 if none).
     */
    int   original_priority;
    int   effective_priority;
    int   inherited_priority;
    ProcState state;
    int   executed;
    int   remaining;
    int   waiting;
    int   start_time;
    int   finish_time;
    int   has_run;
    int   ready_since;
    int   held_resource;
    int   waiting_resource;
    /* Position in the ready heap (-1 if not in it). */
    int   heap_index;
    int   ipc_slot;
    /* Memory (RR only): requested bytes and the block, inclusive. */
    int   memsize;
    int   mem_start;
    int   mem_end;
    int   has_memory;
    /* Swapping: image on disk, time its swap-in completes. */
    int   has_image;
    int   load_done;
    int   queue_pos;    /* scratch: position in the ready queue */
} PCB;

int pcb_table_init(int expected_count);

void pcb_table_destroy(void);

PCB *pcb_create(int id, int arrival, int runtime, int priority);

PCB *pcb_get(int id);

void pcb_destroy(PCB *pcb);

int pcb_count(void);

void pcb_add_executed(PCB *pcb, int seconds);

/* wait = now - arrival - executed (never negative). */
int pcb_update_waiting(PCB *pcb, int now);

int pcb_turnaround(const PCB *pcb);

double pcb_wta(const PCB *pcb);

const char *pcb_state_name(ProcState state);
#endif
