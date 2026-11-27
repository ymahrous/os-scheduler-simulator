/*
 * Simulated CPU-bound process: counts its own running seconds and tells the
 * scheduler when it is done.
 */
#include <errno.h>
#include <string.h>
#include "headers.h"
#include "common.h"
#include "ipc.h"

static volatile sig_atomic_t resumed = 0;

static void on_continue(int signum)
{
    (void)signum;
    resumed = 1;
}

static int arg_to_int(const char *text, int *value)
{
    char *end;
    long v;

    errno = 0;
    v = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || v < 0 || v > 1000000000L)
        return -1;
    *value = (int)v;
    return 0;
}

int main(int argc, char *argv[])
{
    int id, runtime, slot_index, last_clock;
    int remaining;
    ProcSlot *table, *slot;
    sigset_t cont_mask, old_mask;
    struct sigaction sa;

    if (argc != 5 || arg_to_int(argv[1], &id) || arg_to_int(argv[2], &runtime) ||
        arg_to_int(argv[3], &slot_index) || arg_to_int(argv[4], &last_clock) ||
        runtime < 1) {
        fprintf(stderr, "usage: process.out <id> <runtime> <slot> <start_clock>\n");
        return 1;
    }

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_continue;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGCONT, &sa, NULL);
    sigemptyset(&cont_mask);
    sigaddset(&cont_mask, SIGCONT);

    if (ipc_attach_queue() == -1)
        return 1;
    table = ipc_attach_proc_table();
    if (!table)
        return 1;
    slot = &table[slot_index];

    initClk();
    remaining = runtime;
    slot->remaining = remaining;

    for (;;) {
        int now, done;

        /*
         * SIGCONT is blocked during one step, so a resume is never applied
         * halfway.
         */
        sigprocmask(SIG_BLOCK, &cont_mask, &old_mask);
        /*
         * After SIGCONT: restart from the values the scheduler wrote, so
         * paused time is not counted.
         */
        if (resumed) {
            resumed = 0;
            last_clock = slot->resume_clock;
            remaining = slot->resume_remaining;
            slot->remaining = remaining;
        }
        now = getClk();
        if (now > last_clock) {
            remaining -= now - last_clock;
            if (remaining < 0)
                remaining = 0;
            last_clock = now;
            slot->remaining = remaining;
        }
        done = remaining <= 0;
        sigprocmask(SIG_SETMASK, &old_mask, NULL);

        if (done && !resumed)
            break;
    }

    ipc_send_finish(id, getClk());
    ipc_detach_proc_table();
    destroyClk(false);
    return 0;
}
