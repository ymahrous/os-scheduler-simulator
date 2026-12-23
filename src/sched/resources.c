/* Resources: capture, release, blocking and priority inheritance. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "heap.h"
#include "resources.h"

#define NO_ENTRY (-1)

typedef struct Resource {
    char  name[RESOURCE_NAME_LEN];
    PCB  *holder;
    Heap *waiters;
} Resource;

typedef struct ProcResources {
    int pid;
    int first;
    int count;
    int next;
    int held_entry;
    int blocked_entry;
} ProcResources;

static ResourceEntry *entries = NULL;
static int           *entry_resource = NULL;
static int            entry_count = 0;
static Resource      *resources = NULL;
static int            resource_count = 0;
static ProcResources *procs = NULL;
static int            proc_count = 0;

static int entry_compare(const void *a, const void *b)
{
    const ResourceEntry *p = a, *q = b;

    if (p->pid != q->pid)
        return p->pid < q->pid ? -1 : 1;
    if (p->capture != q->capture)
        return p->capture < q->capture ? -1 : 1;
    return 0;
}

static int waiter_compare(const void *a, const void *b)
{
    const PCB *p = a, *q = b;

    if (p->original_priority != q->original_priority)
        return p->original_priority < q->original_priority ? -1 : 1;
    if (p->id != q->id)
        return p->id < q->id ? -1 : 1;
    return 0;
}

static int resource_index(const char *name)
{
    int i;

    for (i = 0; i < resource_count; i++)
        if (strcmp(resources[i].name, name) == 0)
            return i;
    resources[i].waiters = heap_create(4, waiter_compare, NULL);
    if (!resources[i].waiters)
        return -1;
    snprintf(resources[i].name, sizeof resources[i].name, "%s", name);
    resources[i].holder = NULL;
    resource_count++;
    return i;
}

static ProcResources *find_proc(int pid)
{
    int lo = 0, hi = proc_count - 1;

    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (procs[mid].pid == pid)
            return &procs[mid];
        if (procs[mid].pid < pid)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return NULL;
}

/*
 * The holder takes the best waiter's priority if it is strictly better than
 * its own.
 */
static void update_inheritance(Resource *r, const ResourceHooks *hooks)
{
    PCB *holder = r->holder;
    PCB *top;
    int inherited = -1;

    if (!holder)
        return;
    top = heap_peek(r->waiters);
    if (top && top->original_priority < holder->original_priority)
        inherited = top->original_priority;
    if (inherited != holder->inherited_priority) {
        holder->inherited_priority = inherited;
        if (hooks && hooks->priority_changed)
            hooks->priority_changed(holder);
    }
}

/*
 * The resource passes directly to the best waiter, which becomes Ready (it must
 * still be chosen).
 */
static void release_resource(ProcResources *pr, PCB *pcb, int now,
                             const ResourceHooks *hooks)
{
    int r_index = entry_resource[pr->held_entry];
    Resource *r = &resources[r_index];
    PCB *waiter;

    pr->held_entry = NO_ENTRY;
    pcb->held_resource = -1;
    r->holder = NULL;
    if (pcb->inherited_priority != -1) {
        pcb->inherited_priority = -1;
        if (hooks && hooks->priority_changed)
            hooks->priority_changed(pcb);
    }

    waiter = heap_extract_min(r->waiters);
    if (!waiter)
        return;

    {
        ProcResources *wp = find_proc(waiter->id);
        if (wp) {
            wp->held_entry = wp->blocked_entry;
            wp->blocked_entry = NO_ENTRY;
        }
    }
    r->holder = waiter;
    waiter->held_resource = r_index;
    waiter->waiting_resource = -1;
    update_inheritance(r, hooks);
    if (hooks && hooks->make_ready)
        hooks->make_ready(waiter, now);
}

int res_load(const ResourceEntry *table, int count)
{
    int i;

    res_cleanup();
    if (count <= 0)
        return 0;

    entries = malloc(sizeof(ResourceEntry) * (size_t)count);
    entry_resource = malloc(sizeof(int) * (size_t)count);
    resources = calloc((size_t)count, sizeof(Resource));
    procs = calloc((size_t)count, sizeof(ProcResources));
    if (!entries || !entry_resource || !resources || !procs) {
        res_cleanup();
        return -1;
    }
    memcpy(entries, table, sizeof(ResourceEntry) * (size_t)count);
    entry_count = count;
    qsort(entries, (size_t)count, sizeof(ResourceEntry), entry_compare);

    for (i = 0; i < count; i++) {
        entry_resource[i] = resource_index(entries[i].resource);
        if (entry_resource[i] < 0) {
            res_cleanup();
            return -1;
        }
        if (proc_count == 0 || procs[proc_count - 1].pid != entries[i].pid) {
            ProcResources *pr = &procs[proc_count++];
            pr->pid = entries[i].pid;
            pr->first = i;
            pr->count = 0;
            pr->next = i;
            pr->held_entry = NO_ENTRY;
            pr->blocked_entry = NO_ENTRY;
        }
        procs[proc_count - 1].count++;
    }
    return 0;
}

int res_on_cpu_second(PCB *running, int now, const ResourceHooks *hooks)
{
    ProcResources *pr;
    int e;
    Resource *r;

    if (!running)
        return 0;
    pr = find_proc(running->id);
    if (!pr)
        return 0;

    /*
     * Release before capture, so a release equal to the next capture works in
     * the same second.
     */
    if (pr->held_entry != NO_ENTRY &&
        entries[pr->held_entry].release <= running->executed)
        release_resource(pr, running, now, hooks);

    if (pr->next >= pr->first + pr->count ||
        entries[pr->next].capture > running->executed)
        return 0;
    e = pr->next++;
    r = &resources[entry_resource[e]];
    if (!r->holder) {
        r->holder = running;
        running->held_resource = entry_resource[e];
        pr->held_entry = e;
        return 0;
    }

    pr->blocked_entry = e;
    running->waiting_resource = entry_resource[e];
    running->state = PS_BLOCKED;
    if (heap_insert(r->waiters, running) != 0) {
        fprintf(stderr, "resources: out of memory\n");
        return 0;
    }
    update_inheritance(r, hooks);
    return 1;
}

void res_cleanup(void)
{
    int i;

    for (i = 0; resources && i < resource_count; i++)
        heap_destroy(resources[i].waiters);
    free(resources);
    free(entries);
    free(entry_resource);
    free(procs);
    resources = NULL;
    entries = NULL;
    entry_resource = NULL;
    procs = NULL;
    resource_count = entry_count = proc_count = 0;
}
