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
#define MEMORY_LOG      "memory.log"

/* What to do when memory is full. Selected with a command-line flag of the generator. */
#define MODE_NONE        0
#define MODE_COMPACTION  1
#define MODE_SWAPPING    2
/* Seconds to read a swapped-out process back from disk. */
#define SWAP_IN_TIME      1

#define MEMSIZE_MIN     1
#define MEMSIZE_MAX     256

#define CLOCK_EXEC      "./clk.out"
#define SCHEDULER_EXEC  "./scheduler.out"
#define PROCESS_EXEC    "./process.out"

#define RESOURCE_NAME_LEN 32

typedef struct ProcessInfo {
    int id;
    int arrival;
    int runtime;
    int priority;
    int memsize;    /* bytes requested, 1..256 */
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
    int memory_policy;  /* RR only: 1 Worst, 2 Next, 3 Buddy, 4 Best; 0 otherwise */
    int memory_mode;     /* RR only: MODE_NONE, _COMPACTION, _SWAPPING */
} SimConfig;

#endif
