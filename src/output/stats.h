/* Statistics for scheduler.perf. */
#ifndef STATS_H
#define STATS_H

#include <stdio.h>

#define PERF_FILE_NAME "scheduler.perf"

#ifndef STATS_TIME_ORIGIN
#define STATS_TIME_ORIGIN 0
#endif

typedef struct StatsSummary {
    int    count;
    int    cpu_utilization;
    double avg_wta;
    int    avg_waiting;
    double std_wta;
} StatsSummary;

void stats_init(void);

void stats_add(int arrival, int runtime, int finish, int wait);

StatsSummary stats_summary(void);

int stats_write(const char *path);

void stats_count_context_switch(void);
void stats_count_preemption(void);
int  stats_context_switches(void);
int  stats_preemptions(void);
void stats_print_counters(FILE *out);

#endif
