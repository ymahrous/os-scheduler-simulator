/*
 * Memory manager used by the scheduler when RR runs: allocation at arrival,
 * the memory wait queue, frees, and memory.log.
 *
 * Wait queue: FIFO. New failures are appended at the tail; since arrivals
 * come in (arrival time, ID) order, the queue stays in that order. A scan
 * takes each waiting process once from the head: a success leaves the queue,
 * a failure is appended again, so failures keep their relative order.
 *
 * Memory modes (one per run, see common.h):
 *   MODE_COMPACTION  when an allocation fails and compaction makes it fit:
 *                     first try moving only the blocks of the cheapest window
 *                     (partial), else compact fully (fewest bytes moved).
 *   MODE_SWAPPING    every arrival enters the ready queue; a process is
 *                     swapped in before it runs, evicting the resident
 *                     processes that run last (furthest back in the RR queue).
 */
#ifndef MEM_MANAGER_H
#define MEM_MANAGER_H

#include "pcb.h"
#include "memory.h"

#define MEMORY_LOG_FILE   "memory.log"                  /* written only when Round Robin runs */

/* Called for each process that gets memory, in allocation order. */
typedef void (*MemAdmitFn)(PCB *pcb, int now);          /* what to do when a waiting process gets memory */

/* Ready process at position i (0 = next to run), or NULL. */
typedef PCB *(*MemReadyAtFn)(int i);                    /* reads the ready queue without changing it */

/* Creates or truncates memory.log. 0 or -1. */
int memmgr_open(int policy, int process_count, int memory_mode, MemReadyAtFn ready_at);

/*
 * New arrival: tries to allocate (compaction mode: compacts if that makes it
 * fit). 1 allocated, 0 put in the wait queue, 2 (swapping) ready without
 * memory yet, -1 error.
 */
int memmgr_admit_arrival(PCB *pcb, int now);

/* Frees the process's block and logs it. 0 or -1. */
int memmgr_release(PCB *pcb, int now);

/*
 * After the frees of a second. Baseline and compaction: one scan of the wait
 * queue from its head, calling on_admit for each process that gets memory.
 * Swapping: loads ready processes without memory, in ready-queue order,
 * into free memory (no eviction).
 */
void memmgr_scan_waiting(int now, MemAdmitFn on_admit);

int memmgr_waiting_count(void);

/* Mode counters of this run, read by the evaluation tool (tests/eval/evaluate.c). */
void memmgr_counters(int *compactions_done, int *moved, int *swap_outs_done, int *swapped);

/*
 * Swapping: makes pcb resident before it runs, swapping out the resident
 * processes that run last if needed. pin_a and pin_b (may be NULL) are never
 * swapped out. Sets pcb->load_done. 0 or -1.
 */
int memmgr_make_resident(PCB *pcb, int now, const PCB *pin_a, const PCB *pin_b);

/*
 * Swapping, end of a second: starts loading the next process to run (head of
 * the ready queue) so its swap-in overlaps the running process. If the
 * running process ends within its turn (running_will_finish) and head has no
 * image, head waits for that free block instead of evicting anyone.
 */
void memmgr_prefetch(int now, const PCB *running, const PCB *switching_to,
                     int running_will_finish);

/*
 * Closes memory.log and prints the mode counters. Returns 0 if the queue is
 * empty and memory is one free block of 1024 bytes, -1 otherwise.
 */
int memmgr_close(void);

#endif
