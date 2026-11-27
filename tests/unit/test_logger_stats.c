/* Unit tests: log format and statistics. */
#include <stdlib.h>
#include "test_util.h"
#include "logger.h"
#include "stats.h"

#define TMP_LOG  "test_tmp.log"
#define TMP_PERF "test_tmp.perf"

static const char *slurp(const char *path)
{
    static char buf[8192];
    FILE *f = fopen(path, "r");
    if (!f) return "";
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static void test_logger_format(void)
{
    CHECK(logger_open(TMP_LOG) == 0);

    PCB p = {0};
    p.id = 1; p.arrival = 1; p.runtime = 6;
    p.remaining = 6; log_event(1, &p, LOG_STARTED);
    p.remaining = 3; log_event(4, &p, LOG_STOPPED);
    p.remaining = 3; log_event(6, &p, LOG_RESUMED);
    p.remaining = 0; log_event(9, &p, LOG_FINISHED);

    log_line(9,  2, LOG_FINISHED, 1, 3, 0);
    log_line(5,  3, LOG_FINISHED, 1, 4, 0);
    log_line(14, 4, LOG_FINISHED, 1, 8, 0);
    log_line(5,  5, LOG_FINISHED, 1, 6, 2);
    log_event(3, NULL, LOG_STARTED);
    logger_close();
    logger_close();

    CHECK_STR(slurp(TMP_LOG),
        "#At time x process y state arr w total z remain y wait k\n"
        "At time 1 process 1 started arr 1 total 6 remain 6 wait 0\n"
        "At time 4 process 1 stopped arr 1 total 6 remain 3 wait 0\n"
        "At time 6 process 1 resumed arr 1 total 6 remain 3 wait 2\n"
        "At time 9 process 1 finished arr 1 total 6 remain 0 wait 2 TA 8 WTA 1.33\n"
        "At time 9 process 2 finished arr 1 total 3 remain 0 wait 5 TA 8 WTA 2.67\n"
        "At time 5 process 3 finished arr 1 total 4 remain 0 wait 0 TA 4 WTA 1.00\n"
        "At time 14 process 4 finished arr 1 total 8 remain 0 wait 5 TA 13 WTA 1.62\n"
        "At time 5 process 5 finished arr 1 total 6 remain 2 wait 0 TA 4 WTA 0.67\n");

    log_line(1, 1, LOG_STARTED, 1, 1, 1);
    remove(TMP_LOG);
}

static void test_stats_example(void)
{
    stats_init();
    stats_add(1, 6, 7, 0);
    stats_add(3, 3, 11, 5);
    stats_add(4, 4, 14, 6);

    CHECK(stats_write(TMP_PERF) == 0);
    CHECK_STR(slurp(TMP_PERF),
        "CPU utilization = 92%\n"
        "Avg WTA = 2.06\n"
        "Avg Waiting = 3\n"
        "Std WTA = 0.75\n");

    StatsSummary s = stats_summary();
    CHECK(s.count == 3);
    CHECK(s.cpu_utilization == 92);
    remove(TMP_PERF);
}

static void test_stats_edges(void)
{
    stats_init();
    CHECK(stats_write(TMP_PERF) == 0);
    CHECK_STR(slurp(TMP_PERF),
        "CPU utilization = 0%\n"
        "Avg WTA = 0.00\n"
        "Avg Waiting = 0\n"
        "Std WTA = 0.00\n");

    stats_init();
    stats_add(1, 5, 6, 0);
    stats_add(6, 5, 11, 0);
    StatsSummary s = stats_summary();
    CHECK(s.cpu_utilization == 90);
    CHECK(s.std_wta == 0.0);

    stats_init();
    stats_add(0, 789, 1000, 211);
    CHECK(stats_summary().cpu_utilization == 78);

    stats_init();
    stats_add(1, 0, 1, 0);
    CHECK(stats_summary().count == 0);

    stats_init();
    stats_count_context_switch();
    stats_count_context_switch();
    stats_count_preemption();
    CHECK(stats_context_switches() == 2);
    CHECK(stats_preemptions() == 1);
    remove(TMP_PERF);
}

static void test_unrounded_mean(void)
{
    stats_init();
    stats_add(0, 3, 5, 0);
    stats_add(0, 3, 5, 0);
    stats_add(0, 3, 4, 0);

    StatsSummary s = stats_summary();
    char buf[64];
    snprintf(buf, sizeof buf, "%.2f %.2f", s.avg_wta, s.std_wta);
    CHECK_STR(buf, "1.56 0.16");
}

int main(void)
{
    test_logger_format();
    test_stats_example();
    test_stats_edges();
    test_unrounded_mean();
    return TEST_SUMMARY("logger/stats");
}
