/*
 * IPC protocol.
 * Generator -> scheduler (mtype MSG_TYPE_GEN), in this order:
 *   GEN_CONFIG once, then GEN_RESOURCE for every resource entry,
 *   then for every clock second t: GEN_ARRIVAL for each process arriving at t
 *   (ID order), then GEN_TICK_DONE(t). GEN_ALL_SENT after the last process.
 *   The scheduler handles second t only after GEN_TICK_DONE(t), so it never
 *   misses an arrival.
 * Process -> scheduler (mtype MSG_TYPE_FINISH): the process has finished.
 * Shared process table: one ProcSlot per process. The process writes
 *   remaining; the scheduler writes resume_clock and resume_remaining before
 *   SIGCONT.
 */
#ifndef IPC_H
#define IPC_H

#include <sys/types.h>
#include "common.h"

#define MSG_TYPE_GEN     1L
#define MSG_TYPE_FINISH  2L

typedef enum {
    GEN_CONFIG = 1,
    GEN_RESOURCE,
    GEN_ARRIVAL,
    GEN_TICK_DONE,
    GEN_ALL_SENT
} GenKind;

typedef struct GenMsg {
    long mtype;
    int  kind;
    union {
        SimConfig     config;
        ResourceEntry resource;
        ProcessInfo   process;
        int           tick;
    } body;
} GenMsg;

typedef struct FinishMsg {
    long mtype;
    int  id;
    int  clock;
} FinishMsg;

typedef struct ProcSlot {
    volatile int remaining;
    volatile int resume_clock;
    volatile int resume_remaining;
} ProcSlot;

/*
 * Generator: creates the queue and process table, removing stale ones first.
 * Returns 0, or -1 on error.
 */
int ipc_create_all(int process_count);

int ipc_attach_queue(void);

ProcSlot *ipc_attach_proc_table(void);

void ipc_detach_proc_table(void);

/* Non-blocking. Returns 0 if sent, 1 if the queue is full (retry), -1 on error. */
int ipc_send_gen(GenMsg *msg);

/* Blocking. Returns -1 if the queue was removed or a signal interrupted the wait. */
int ipc_recv_gen(GenMsg *msg);

int ipc_send_finish(int id, int clock);

/* Non-blocking. Returns 1 and sets *id if a finish message was waiting, 0 if none, -1 on error. */
int ipc_try_recv_finish(int *id);

int ipc_stop_process(pid_t pid);

int ipc_continue_process(pid_t pid, ProcSlot *slot, int now, int remaining);

void ipc_remove_stale_clock(void);

/* Sleeps (no busy waiting) until clk.out has created its memory. */
void ipc_wait_for_clock(void);

void ipc_short_sleep(void);

/* Removes the queue and the process table. Safe to call twice and from a signal handler. */
void ipc_cleanup(void);

#endif
