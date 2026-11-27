/* Unit tests: HPF, resources, inheritance and aging. */
#include <stdlib.h>
#include "test_util.h"
#include "sched_algo.h"
#include "pcb.h"
#include "logger.h"
#include "stats.h"

#define CASES     "../cases/"
#define TMP_LOG   "test_hpf_tmp.log"
#define TMP_PERF  "test_hpf_tmp.perf"
#define MAX_PROCS 64
#define MAX_RES   64

static const char *slurp(const char *path)
{
    static char buf[16384];
    FILE *f = fopen(path, "r");
    size_t n;

    if (!f) return "";
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static char *read_all(const char *path)
{
    const char *s = slurp(path);
    size_t n = strlen(s) + 1;
    char *copy = malloc(n);
    memcpy(copy, s, n);
    return copy;
}

static int load_processes(const char *path, ProcessInfo *out)
{
    char line[256];
    int n = 0;
    FILE *f = fopen(path, "r");

    if (!f) return 0;
    while (n < MAX_PROCS && fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        if (sscanf(line, "%d %d %d %d", &out[n].id, &out[n].arrival,
                   &out[n].runtime, &out[n].priority) == 4)
            n++;
    }
    fclose(f);
    return n;
}

static int load_resources(const char *path, ResourceEntry *out)
{
    char line[256];
    int n = 0;
    FILE *f = fopen(path, "r");

    if (!f) return 0;
    while (n < MAX_RES && fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        if (sscanf(line, "%d %31s %d %d", &out[n].pid, out[n].resource,
                   &out[n].capture, &out[n].release) == 4)
            n++;
    }
    fclose(f);
    return n;
}

static void dispatch(PCB **running, PCB *p, int now)
{
    pcb_update_waiting(p, now);
    log_event(now, p, p->has_run ? LOG_RESUMED : LOG_STARTED);
    p->has_run = 1;
    p->state = PS_RUNNING;
    *running = p;
}

static void stop(PCB **running, int now, ProcState st)
{
    pcb_update_waiting(*running, now);
    log_event(now, *running, LOG_STOPPED);
    (*running)->state = st;
    (*running)->ready_since = now;
    *running = NULL;
}

static void run_engine(SchedAlgo *algo, const char *case_name)
{
    char path[256];
    ProcessInfo procs[MAX_PROCS];
    ResourceEntry res[MAX_RES];
    AlgoParams prm = {0, 1, 0};
    PCB *running = NULL, *switching_to = NULL;
    int n, nres, next = 0, finished = 0, switch_end = 0, t;

    snprintf(path, sizeof path, CASES "%s/processes.txt", case_name);
    n = load_processes(path, procs);
    snprintf(path, sizeof path, CASES "%s/resources.txt", case_name);
    nres = load_resources(path, res);
    CHECK(n > 0);
    prm.process_count = n;

    pcb_table_init(n);
    CHECK(algo->init(&prm) == 0);
    CHECK(algo->load_resources(res, nres) == 0);
    logger_open(TMP_LOG);
    stats_init();

    for (t = 1; finished < n && t < 100000; t++) {
        int left_cpu = 0;

        if (running) {
            pcb_add_executed(running, 1);
            if (algo->on_cpu_second(running, t)) {
                stop(&running, t, PS_BLOCKED);
                left_cpu = 1;
            } else if (running->remaining == 0) {
                running->finish_time = t;
                pcb_update_waiting(running, t);
                log_event(t, running, LOG_FINISHED);
                stats_add(running->arrival, running->runtime, t, running->waiting);
                pcb_destroy(running);
                running = NULL;
                finished++;
                left_cpu = 1;
            }
        }
        while (next < n && procs[next].arrival == t) {
            PCB *p = pcb_create(procs[next].id, procs[next].arrival,
                                procs[next].runtime, procs[next].priority);
            p->state = PS_READY;
            p->ready_since = t;
            algo->on_arrival(p);
            next++;
        }
        if (switching_to && t >= switch_end) {
            dispatch(&running, switching_to, t);
            switching_to = NULL;
        }
        if (running && algo->should_preempt(running, t)) {
            PCB *p = running;
            stop(&running, t, PS_READY);
            algo->on_ready(p);
            left_cpu = 1;
        }
        if (algo->on_tick)
            algo->on_tick(t);
        if (!running && !switching_to) {
            PCB *p = algo->pick_next(t);
            if (p && left_cpu && algo->context_switch_time > 0) {
                switching_to = p;
                switch_end = t + algo->context_switch_time;
            } else if (p) {
                dispatch(&running, p, t);
            }
        }
    }
    CHECK(finished == n);
    logger_close();
    stats_write(TMP_PERF);
    algo->cleanup();
    pcb_table_destroy();
}

static void check_case(SchedAlgo *algo, const char *case_name)
{
    char path[256];
    char *expected;

    run_engine(algo, case_name);
    snprintf(path, sizeof path, CASES "%s/expected.log", case_name);
    expected = read_all(path);
    CHECK_STR(slurp(TMP_LOG), expected);
    free(expected);
    snprintf(path, sizeof path, CASES "%s/expected.perf", case_name);
    expected = read_all(path);
    CHECK_STR(slurp(TMP_PERF), expected);
    free(expected);
}

int main(void)
{
    check_case(&HPF_ALGO, "doc_hpf_resources");
    check_case(&HPF_ALGO, "doc_hpf_output_example");
    check_case(&HPF_AGING_ALGO, "doc_hpf_aging");

    run_engine(&HPF_ALGO, "doc_hpf_aging");
    CHECK(strstr(slurp(TMP_LOG), "At time 25 process 1 stopped") != NULL);
    CHECK(strstr(slurp(TMP_LOG), "At time 36 process 1 finished") != NULL);
    CHECK(strstr(slurp(TMP_LOG), "At time 37 process 2 started") != NULL);

    run_engine(&HPF_ALGO, "edge_hpf_three_waiters");
    CHECK(strstr(slurp(TMP_LOG), "At time 4 process 2 stopped") != NULL);
    CHECK(strstr(slurp(TMP_LOG), "At time 5 process 1 resumed") != NULL);
    CHECK(strstr(slurp(TMP_LOG), "At time 10 process 1 stopped") != NULL);
    CHECK(strstr(slurp(TMP_LOG), "At time 11 process 2 resumed") != NULL);

    remove(TMP_LOG);
    remove(TMP_PERF);
    return TEST_SUMMARY("hpf");
}
