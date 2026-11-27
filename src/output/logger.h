/* Writes scheduler.log in the format of the assignment. */
#ifndef LOGGER_H
#define LOGGER_H

#include <stdio.h>
#include "pcb.h"

#define LOG_FILE_NAME "scheduler.log"

typedef enum {
    LOG_STARTED = 0,
    LOG_RESUMED,
    LOG_STOPPED,
    LOG_FINISHED
} LogState;

int logger_open(const char *path);

void log_event(int time, const PCB *pcb, LogState state);

void log_line(int time, int id, LogState state,
              int arrival, int total, int remain);

void logger_close(void);

const char *log_state_name(LogState state);

#endif
