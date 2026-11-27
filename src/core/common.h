/* Definitions shared by every program. */
#ifndef COMMON_H
#define COMMON_H

#define ALGO_SJF        1
#define ALGO_RR         2
#define ALGO_HPF        3
#define ALGO_HPF_AGING  4
#define ALGO_MIN        ALGO_SJF
#define ALGO_MAX        ALGO_HPF_AGING

#define PRIORITY_MIN    0
#define PRIORITY_MAX    10

#define DEFAULT_CONTEXT_SWITCH  1

#define PROCESSES_FILE  "processes.txt"
#define RESOURCES_FILE  "resources.txt"
#define SCHED_LOG_FILE  "scheduler.log"
#define SCHED_PERF_FILE "scheduler.perf"

#define CLOCK_EXEC      "./clk.out"
#define SCHEDULER_EXEC  "./scheduler.out"
#define PROCESS_EXEC    "./process.out"

#define RESOURCE_NAME_LEN 32

typedef struct ProcessInfo {
    int id;
    int arrival;
    int runtime;
    int priority;
} ProcessInfo;

typedef struct ResourceEntry {
    int  pid;
    char resource[RESOURCE_NAME_LEN];
    int  capture;
    int  release;
} ResourceEntry;

typedef struct SimConfig {
    int algorithm;
    int quantum;
    int context_switch_time;
    int process_count;
    int resource_count;
} SimConfig;

#endif
