/* Reads and checks processes.txt and resources.txt. */
#ifndef FILE_PARSER_H
#define FILE_PARSER_H

#include "common.h"

#define PROCESS_ID_MAX 100000

typedef struct ProcessList {
    ProcessInfo *items;
    int count;
} ProcessList;

typedef struct ResourceList {
    ResourceEntry *items;
    int count;
} ResourceList;

int parse_processes(const char *path, ProcessList *out);

int parse_resources(const char *path, const ProcessList *procs,
                    ResourceList *out, int missing_ok);

void free_process_list(ProcessList *list);
void free_resource_list(ResourceList *list);

#endif
