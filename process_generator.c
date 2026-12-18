/*
 * Process generator: reads the input, asks for the algorithm, creates the IPC
 * objects, starts clk and the scheduler, then sends each second's arrivals.
 */
#include <errno.h>
#include <string.h>
#include "headers.h"
#include "common.h"
#include "ipc.h"
#include "file_parser.h"

#define INPUT_LINE_LEN 128

static pid_t clock_pid = -1;
static pid_t scheduler_pid = -1;
static int   scheduler_reaped = 0;
static int   scheduler_status = 0;
static int   clock_attached = 0;
static ProcessList  processes = {NULL, 0};
static ResourceList resources = {NULL, 0};

void clearResources(int signum);

static int read_line(char *buf, size_t size)
{
    if (!fgets(buf, (int)size, stdin))
        return -1;
    buf[strcspn(buf, "\r\n")] = '\0';
    return 0;
}

static int line_to_int(const char *text, int *value)
{
    char *end;
    long v;

    while (*text == ' ' || *text == '\t')
        text++;
    if (*text == '\0')
        return -1;
    errno = 0;
    v = strtol(text, &end, 10);
    while (*end == ' ' || *end == '\t')
        end++;
    if (errno != 0 || *end != '\0' || v < -1000000 || v > 1000000)
        return -1;
    *value = (int)v;
    return 0;
}

static int ask_int(const char *prompt, int min, int max, int empty_default, int *value)
{
    char buf[INPUT_LINE_LEN];

    for (;;) {
        printf("%s", prompt);
        fflush(stdout);
        if (read_line(buf, sizeof buf) != 0) {
            fprintf(stderr, "\nError: no more input.\n");
            return -1;
        }
        if (buf[0] == '\0' && empty_default >= min) {
            *value = empty_default;
            return 0;
        }
        if (line_to_int(buf, value) == 0 && *value >= min && *value <= max)
            return 0;
        printf("Invalid input, try again.\n");
    }
}

static int ask_user(SimConfig *cfg)
{
    printf("Choose a scheduling algorithm:\n"
           "  1. Shortest Job First (SJF)\n"
           "  2. Round Robin (RR)\n"
           "  3. Preemptive HPF with priority inheritance\n"
           "  4. HPF with aging\n");
    if (ask_int("Algorithm [1-4]: ", ALGO_MIN, ALGO_MAX, -1, &cfg->algorithm) != 0)
        return -1;

    cfg->quantum = 0;
    cfg->memory_policy = 0;                             /* 0 means no memory (SJF and HPF) */
    cfg->context_switch_time = DEFAULT_CONTEXT_SWITCH;
    if (cfg->algorithm == ALGO_RR) {
        if (ask_int("Quantum (> 0): ", 1, 1000000, -1, &cfg->quantum) != 0)
            return -1;
        if (ask_int("Context switch time (>= 0, Enter for 1): ", 0, 1000000,
                    DEFAULT_CONTEXT_SWITCH, &cfg->context_switch_time) != 0)
            return -1;
        /* Only RR uses memory. Asked after quantum and switch time. */
        printf("Choose a memory allocation policy:\n"
               "  1. Worst Fit\n"
               "  2. Next Fit\n"
               "  3. Buddy System\n"
               "  4. Best Fit\n");
        if (ask_int("Memory policy [1-4]: ", 1, 4, -1, &cfg->memory_policy) != 0)  /* only Round Robin asks this */
            return -1;
    }
    return 0;
}

static pid_t start_program(const char *program)
{
    pid_t pid = fork();

    if (pid == -1) {
        perror("generator: fork failed");
        return -1;
    }
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        execl(program, program, (char *)NULL);
        perror("generator: exec failed");
        _exit(127);
    }
    return pid;
}

static int scheduler_has_exited(void)
{
    int status;

    if (scheduler_reaped)
        return 1;
    if (scheduler_pid > 0 && waitpid(scheduler_pid, &status, WNOHANG) == scheduler_pid) {
        scheduler_reaped = 1;
        scheduler_status = status;
        return 1;
    }
    return 0;
}

static void wait_for_scheduler(void)
{
    int status;

    while (!scheduler_reaped && scheduler_pid > 0) {
        pid_t r = waitpid(scheduler_pid, &status, 0);
        if (r == scheduler_pid) {
            scheduler_reaped = 1;
            scheduler_status = status;
        } else if (r == -1 && errno != EINTR) {
            break;
        }
    }
}

/* Retries while the message queue is full. */
static int send_to_scheduler(GenMsg *msg)
{
    for (;;) {
        int r = ipc_send_gen(msg);
        if (r == 0)
            return 0;
        if (r < 0 || scheduler_has_exited())
            return -1;
        ipc_short_sleep();
    }
}

static void shutdown_simulation(void)
{
    free_process_list(&processes);
    free_resource_list(&resources);
    ipc_cleanup();
    if (clock_attached) {
        destroyClk(false);
        clock_attached = 0;
    }
    if (clock_pid > 0) {
        kill(clock_pid, SIGINT);
        while (waitpid(clock_pid, NULL, 0) == -1 && errno == EINTR)
            ;
        clock_pid = -1;
    }
}

/*
 * SIGINT / SIGTERM: remove every IPC object, stop the children, exit. Only
 * async-signal-safe calls.
 */
void clearResources(int signum)
{
    (void)signum;
    ipc_cleanup();
    if (scheduler_pid > 0 && !scheduler_reaped)
        kill(scheduler_pid, SIGINT);
    if (clock_pid > 0)
        kill(clock_pid, SIGINT);
    _exit(130);
}

/*
 * "--compaction" or "--swapping" selects one mechanism.
 * Without a flag the simulation is the baseline (waiting for free memory).
 */
static int parse_mode(int argc, char *argv[], int *mode)
{
    int i;

    *mode = MODE_NONE;                                 /* no flag: the baseline */
    for (i = 1; i < argc; i++) {
        int m;
        if (strcmp(argv[i], "--compaction") == 0)       /* compaction was asked for */
            m = MODE_COMPACTION;
        else if (strcmp(argv[i], "--swapping") == 0)    /* swapping was asked for */
            m = MODE_SWAPPING;
        else {
            fprintf(stderr, "usage: %s [--compaction | --swapping]\n", argv[0]);
            return -1;
        }
        if (*mode != MODE_NONE && *mode != m) {        /* both flags given */
            fprintf(stderr, "Error: compaction and swapping cannot run together.\n");
            return -1;
        }
        *mode = m;
    }
    return 0;
}

int main(int argc, char *argv[])
{
    SimConfig cfg;
    GenMsg msg;
    int next = 0, last_tick = 0, i, failed = 0, memory_mode;

    if (parse_mode(argc, argv, &memory_mode) != 0)      /* read the flags before anything else */
        return 1;
    signal(SIGINT, clearResources);
    signal(SIGTERM, clearResources);

    if (parse_processes(PROCESSES_FILE, &processes) != 0)
        return 1;
    if (processes.count == 0) {
        printf("%s has no processes: nothing to schedule.\n", PROCESSES_FILE);
        free_process_list(&processes);
        return 0;
    }

    memset(&cfg, 0, sizeof cfg);
    if (ask_user(&cfg) != 0) {
        free_process_list(&processes);
        return 1;
    }
    cfg.process_count = processes.count;
    if (memory_mode != MODE_NONE && cfg.algorithm != ALGO_RR) {  /* these modes only make sense with memory */
        fprintf(stderr, "Error: --compaction and --swapping need Round Robin "
                        "(only RR uses memory).\n");
        free_process_list(&processes);
        return 1;
    }
    cfg.memory_mode = memory_mode;                        /* sent to the scheduler with the config */

    if (cfg.algorithm == ALGO_HPF || cfg.algorithm == ALGO_HPF_AGING) {
        if (parse_resources(RESOURCES_FILE, &processes, &resources, 1) != 0) {
            free_process_list(&processes);
            return 1;
        }
    }
    cfg.resource_count = resources.count;

    ipc_remove_stale_clock();
    if (ipc_create_all(processes.count) != 0) {
        free_process_list(&processes);
        free_resource_list(&resources);
        return 1;
    }
    clock_pid = start_program(CLOCK_EXEC);
    scheduler_pid = clock_pid > 0 ? start_program(SCHEDULER_EXEC) : -1;
    if (clock_pid <= 0 || scheduler_pid <= 0) {
        shutdown_simulation();
        return 1;
    }

    memset(&msg, 0, sizeof msg);
    msg.kind = GEN_CONFIG;
    msg.body.config = cfg;
    failed = send_to_scheduler(&msg) != 0;
    for (i = 0; !failed && i < cfg.resource_count; i++) {
        memset(&msg, 0, sizeof msg);
        msg.kind = GEN_RESOURCE;
        msg.body.resource = resources.items[i];
        failed = send_to_scheduler(&msg) != 0;
    }

    ipc_wait_for_clock();
    initClk();
    clock_attached = 1;

    while (!failed && next < processes.count) {
        int now = getClk();

        while (!failed && last_tick < now && next < processes.count) {
            int t = ++last_tick;
            while (!failed && next < processes.count && processes.items[next].arrival == t) {
                memset(&msg, 0, sizeof msg);
                msg.kind = GEN_ARRIVAL;
                msg.body.process = processes.items[next++];
                failed = send_to_scheduler(&msg) != 0;
            }
            memset(&msg, 0, sizeof msg);
            if (next == processes.count) {
                msg.kind = GEN_ALL_SENT;
            } else {
                /* End-of-second marker (see ipc.h). */
                msg.kind = GEN_TICK_DONE;
                msg.body.tick = t;
            }
            if (!failed)
                failed = send_to_scheduler(&msg) != 0;
        }
        if (!failed && scheduler_has_exited())
            failed = 1;
        if (!failed && next < processes.count)
            ipc_short_sleep();
    }

    wait_for_scheduler();
    if (!WIFEXITED(scheduler_status) || WEXITSTATUS(scheduler_status) != 0) {
        fprintf(stderr, "generator: the scheduler stopped with an error.\n");
        failed = 1;
    }
    shutdown_simulation();
    if (failed)
        printf("Simulation aborted.\n");
    else
        printf("Simulation finished. Output: %s, %s%s\n", SCHED_LOG_FILE, SCHED_PERF_FILE,
               cfg.algorithm == ALGO_RR ? ", " MEMORY_LOG : "");
    return failed ? 1 : 0;
}
