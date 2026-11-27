/* Resources: capture, release, blocking and priority inheritance. */
#ifndef RESOURCES_H
#define RESOURCES_H

#include "pcb.h"
#include "common.h"

typedef struct ResourceHooks {
    void (*make_ready)(PCB *pcb, int now);
    void (*priority_changed)(PCB *pcb);
} ResourceHooks;

int  res_load(const ResourceEntry *entries, int count);

/* Called once per second for the running process. Returns 1 if it is now Blocked. */
int  res_on_cpu_second(PCB *running, int now, const ResourceHooks *hooks);

void res_cleanup(void);

#endif
