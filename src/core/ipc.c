/*
 * System V IPC helpers: message queue, shared process table, stop and
 * continue.
 */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/shm.h>
#include <sys/types.h>
#include <sys/wait.h>
#include "ipc.h"

#define CLOCK_SHM_KEY 300

#define KEY_BASE        0x5C000000
#define KEY_QUEUE_TAG   0x01
#define KEY_TABLE_TAG   0x02

static int       queue_id   = -1;
static int       table_id   = -1;
static ProcSlot *table_addr = NULL;

static key_t make_key(int tag)
{
    /*
     * The key includes the user ID, so two users on one machine never share
     * objects.
     */
    return (key_t)(KEY_BASE | ((getuid() & 0xFFFF) << 8) | tag);
}

/* msgsnd / msgrcv sizes do not include the mtype field. */
#define GEN_PAYLOAD    (sizeof(GenMsg) - sizeof(long))
#define FINISH_PAYLOAD (sizeof(FinishMsg) - sizeof(long))

static int create_queue(void)
{
    key_t key = make_key(KEY_QUEUE_TAG);
    /*
     * An existing object is left from a crashed run: remove it and create a
     * new one.
     */
    int id = msgget(key, IPC_CREAT | IPC_EXCL | 0600);

    if (id == -1 && errno == EEXIST) {
        int old = msgget(key, 0600);
        if (old != -1)
            msgctl(old, IPC_RMID, NULL);
        id = msgget(key, IPC_CREAT | IPC_EXCL | 0600);
    }
    if (id == -1)
        perror("ipc: cannot create message queue");
    return id;
}

static int create_table(int process_count)
{
    key_t key = make_key(KEY_TABLE_TAG);
    size_t size = sizeof(ProcSlot) * (size_t)(process_count > 0 ? process_count : 1);
    int id = shmget(key, size, IPC_CREAT | IPC_EXCL | 0600);

    if (id == -1 && errno == EEXIST) {
        int old = shmget(key, 0, 0600);
        if (old != -1)
            shmctl(old, IPC_RMID, NULL);
        id = shmget(key, size, IPC_CREAT | IPC_EXCL | 0600);
    }
    if (id == -1)
        perror("ipc: cannot create process table");
    return id;
}

int ipc_create_all(int process_count)
{
    queue_id = create_queue();
    if (queue_id == -1)
        return -1;
    table_id = create_table(process_count);
    if (table_id == -1) {
        ipc_cleanup();
        return -1;
    }
    return 0;
}

int ipc_attach_queue(void)
{
    queue_id = msgget(make_key(KEY_QUEUE_TAG), 0600);
    if (queue_id == -1)
        perror("ipc: cannot attach message queue");
    return queue_id;
}

ProcSlot *ipc_attach_proc_table(void)
{
    void *addr;

    if (table_addr)
        return table_addr;
    table_id = shmget(make_key(KEY_TABLE_TAG), 0, 0600);
    if (table_id == -1) {
        perror("ipc: cannot find process table");
        return NULL;
    }
    addr = shmat(table_id, NULL, 0);
    if (addr == (void *)-1) {
        perror("ipc: cannot attach process table");
        return NULL;
    }
    table_addr = addr;
    return table_addr;
}

void ipc_detach_proc_table(void)
{
    if (table_addr) {
        shmdt((void *)table_addr);
        table_addr = NULL;
    }
}

int ipc_send_gen(GenMsg *msg)
{
    if (!msg || queue_id == -1)
        return -1;
    msg->mtype = MSG_TYPE_GEN;
    for (;;) {
        if (msgsnd(queue_id, msg, GEN_PAYLOAD, IPC_NOWAIT) == 0)
            return 0;
        if (errno == EAGAIN)
            return 1;
        if (errno != EINTR) {
            perror("ipc: cannot send to scheduler");
            return -1;
        }
    }
}

int ipc_recv_gen(GenMsg *msg)
{
    if (!msg || queue_id == -1)
        return -1;
    if (msgrcv(queue_id, msg, GEN_PAYLOAD, MSG_TYPE_GEN, 0) == -1)
        return -1;
    return 0;
}

int ipc_send_finish(int id, int clock)
{
    FinishMsg msg;

    if (queue_id == -1)
        return -1;
    msg.mtype = MSG_TYPE_FINISH;
    msg.id = id;
    msg.clock = clock;
    while (msgsnd(queue_id, &msg, FINISH_PAYLOAD, 0) == -1) {
        if (errno != EINTR) {
            perror("ipc: cannot send finish notification");
            return -1;
        }
    }
    return 0;
}

int ipc_try_recv_finish(int *id)
{
    FinishMsg msg;

    if (queue_id == -1)
        return -1;
    if (msgrcv(queue_id, &msg, FINISH_PAYLOAD, MSG_TYPE_FINISH, IPC_NOWAIT) == -1)
        return (errno == ENOMSG || errno == EINTR) ? 0 : -1;
    if (id)
        *id = msg.id;
    return 1;
}

int ipc_stop_process(pid_t pid)
{
    int status;

    if (pid <= 0 || kill(pid, SIGSTOP) == -1)
        return -1;
    for (;;) {
        /* Wait until the process is really stopped. */
        pid_t r = waitpid(pid, &status, WUNTRACED);
        if (r == pid && WIFSTOPPED(status))
            return 0;
        if (r == pid)
            return -1;
        if (r == -1 && errno != EINTR)
            return -1;
    }
}

int ipc_continue_process(pid_t pid, ProcSlot *slot, int now, int remaining)
{
    if (pid <= 0)
        return -1;
    /*
     * Write the resume values before SIGCONT, so the process reads fresh
     * values.
     */
    if (slot) {
        slot->resume_clock = now;
        slot->resume_remaining = remaining;
    }
    return kill(pid, SIGCONT);
}

void ipc_remove_stale_clock(void)
{
    int id = shmget(CLOCK_SHM_KEY, 0, 0);
    if (id != -1)
        shmctl(id, IPC_RMID, NULL);
}

void ipc_wait_for_clock(void)
{
    while (shmget(CLOCK_SHM_KEY, 0, 0) == -1)
        ipc_short_sleep();
}

void ipc_short_sleep(void)
{
    usleep(1000);
}

void ipc_cleanup(void)
{
    ipc_detach_proc_table();
    if (table_id == -1)
        table_id = shmget(make_key(KEY_TABLE_TAG), 0, 0600);
    if (table_id != -1) {
        shmctl(table_id, IPC_RMID, NULL);
        table_id = -1;
    }
    if (queue_id == -1)
        queue_id = msgget(make_key(KEY_QUEUE_TAG), 0600);
    if (queue_id != -1) {
        msgctl(queue_id, IPC_RMID, NULL);
        queue_id = -1;
    }
}
