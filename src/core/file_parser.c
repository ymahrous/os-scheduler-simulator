/* Reads and checks processes.txt and resources.txt. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "file_parser.h"

#define FIELD_SEPARATORS "\t "

static void strip_line_end(char *line)
{
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
        line[--len] = '\0';
}

static int is_data_line(const char *line)
{
    while (*line == ' ' || *line == '\t')
        line++;
    return *line != '\0' && *line != '#' && *line != '\n' && *line != '\r';
}

static int parse_int(const char *text, int *value)
{
    char *end;
    long v;

    if (!text || !*text)
        return -1;
    errno = 0;
    v = strtol(text, &end, 10);
    if (errno != 0 || *end != '\0' || v < INT_MIN || v > INT_MAX)
        return -1;
    *value = (int)v;
    return 0;
}

static int split_fields(char *line, char **fields, int max_fields)
{
    char *save = NULL;
    char *tok = strtok_r(line, FIELD_SEPARATORS, &save);
    int n = 0;

    while (tok) {
        if (n == max_fields)
            return max_fields + 1;
        fields[n++] = tok;
        tok = strtok_r(NULL, FIELD_SEPARATORS, &save);
    }
    return n;
}

/* First pass: count data lines, so memory is sized exactly. */
static int count_data_lines(FILE *f)
{
    char *line = NULL;
    size_t cap = 0;
    int count = 0;

    while (getline(&line, &cap, f) != -1)
        if (is_data_line(line))
            count++;
    free(line);
    rewind(f);
    return count;
}

static int cmp_arrival_then_id(const void *a, const void *b)
{
    const ProcessInfo *p = a, *q = b;
    if (p->arrival != q->arrival)
        return p->arrival < q->arrival ? -1 : 1;
    return (p->id > q->id) - (p->id < q->id);
}

static int cmp_id(const void *a, const void *b)
{
    const ProcessInfo *p = a, *q = b;
    return (p->id > q->id) - (p->id < q->id);
}

static int cmp_pid_then_capture(const void *a, const void *b)
{
    const ResourceEntry *p = a, *q = b;
    if (p->pid != q->pid)
        return p->pid < q->pid ? -1 : 1;
    return (p->capture > q->capture) - (p->capture < q->capture);
}

int parse_processes(const char *path, ProcessList *out)
{
    FILE *f;
    char *line = NULL;
    size_t cap = 0;
    int line_no = 0, n = 0, capacity, i, sorted = 1;
    ProcessInfo *items = NULL;

    if (!out)
        return -1;
    out->items = NULL;
    out->count = 0;

    f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "Error: cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }

    capacity = count_data_lines(f);
    if (capacity > 0) {
        items = malloc(sizeof(ProcessInfo) * (size_t)capacity);
        if (!items) {
            fprintf(stderr, "Error: out of memory reading %s\n", path);
            fclose(f);
            return -1;
        }
    }

    while (getline(&line, &cap, f) != -1) {
        char *fields[5];
        ProcessInfo p;

        line_no++;
        strip_line_end(line);
        if (!is_data_line(line))
            continue;
        if (n == capacity)
            break;
        /* memsize is the fifth field. */
        if (split_fields(line, fields, 5) != 5 ||       /* exactly five fields per line */
            parse_int(fields[0], &p.id) || parse_int(fields[1], &p.arrival) ||
            parse_int(fields[2], &p.runtime) || parse_int(fields[3], &p.priority) ||
            parse_int(fields[4], &p.memsize)) {         /* the fifth field is the memory size */
            fprintf(stderr, "Error: %s line %d: expected 5 integers "
                    "\"id<TAB>arrival<TAB>runtime<TAB>priority<TAB>memsize\"\n",
                    path, line_no);
            goto fail;
        }
        if (p.id < 0 || p.id > PROCESS_ID_MAX) {
            fprintf(stderr, "Error: %s line %d: id %d must be 0..%d\n",
                    path, line_no, p.id, PROCESS_ID_MAX);
            goto fail;
        }
        if (p.arrival < 1) {
            fprintf(stderr, "Error: %s line %d: arrival %d must be >= 1 "
                    "(the clock starts at 1)\n", path, line_no, p.arrival);
            goto fail;
        }
        if (p.runtime < 1) {
            fprintf(stderr, "Error: %s line %d: runtime %d must be >= 1\n",
                    path, line_no, p.runtime);
            goto fail;
        }
        if (p.priority < PRIORITY_MIN || p.priority > PRIORITY_MAX) {
            fprintf(stderr, "Error: %s line %d: priority %d must be %d..%d\n",
                    path, line_no, p.priority, PRIORITY_MIN, PRIORITY_MAX);
            goto fail;
        }
        if (p.memsize < MEMSIZE_MIN || p.memsize > MEMSIZE_MAX) {  /* must be 1 to 256 bytes */
            fprintf(stderr, "Error: %s line %d: memsize %d must be %d..%d\n",
                    path, line_no, p.memsize, MEMSIZE_MIN, MEMSIZE_MAX);
            goto fail;
        }
        if (n > 0 && cmp_arrival_then_id(&items[n - 1], &p) > 0)
            sorted = 0;
        items[n++] = p;
    }
    free(line);
    line = NULL;
    fclose(f);
    f = NULL;

    if (n > 1) {
        ProcessInfo *by_id = malloc(sizeof(ProcessInfo) * (size_t)n);
        if (!by_id) {
            fprintf(stderr, "Error: out of memory reading %s\n", path);
            goto fail;
        }
        memcpy(by_id, items, sizeof(ProcessInfo) * (size_t)n);
        qsort(by_id, (size_t)n, sizeof(ProcessInfo), cmp_id);
        for (i = 1; i < n; i++) {
            if (by_id[i].id == by_id[i - 1].id) {
                fprintf(stderr, "Error: %s: process id %d appears twice\n",
                        path, by_id[i].id);
                free(by_id);
                goto fail;
            }
        }
        free(by_id);
    }

    if (!sorted) {
        fprintf(stderr, "Warning: %s is not sorted by arrival; sorting it.\n", path);
        qsort(items, (size_t)n, sizeof(ProcessInfo), cmp_arrival_then_id);
    }

    out->items = items;
    out->count = n;
    return 0;

fail:
    free(line);
    free(items);
    if (f)
        fclose(f);
    return -1;
}

static const ProcessInfo *find_process(const ProcessInfo *by_id, int n, int id)
{
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (by_id[mid].id == id)
            return &by_id[mid];
        if (by_id[mid].id < id)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return NULL;
}

int parse_resources(const char *path, const ProcessList *procs,
                    ResourceList *out, int missing_ok)
{
    FILE *f;
    char *line = NULL;
    size_t cap = 0;
    int line_no = 0, n = 0, capacity, i;
    ResourceEntry *items = NULL;
    ProcessInfo *by_id = NULL;
    int proc_count = procs ? procs->count : 0;

    if (!out)
        return -1;
    out->items = NULL;
    out->count = 0;

    f = fopen(path, "r");
    if (!f) {
        if (errno == ENOENT && missing_ok) {
            fprintf(stderr, "Warning: %s not found; running without resources.\n", path);
            return 0;
        }
        fprintf(stderr, "Error: cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }

    capacity = count_data_lines(f);
    if (capacity == 0) {
        fclose(f);
        return 0;
    }
    items = malloc(sizeof(ResourceEntry) * (size_t)capacity);
    if (proc_count > 0)
        by_id = malloc(sizeof(ProcessInfo) * (size_t)proc_count);
    if (!items || (proc_count > 0 && !by_id)) {
        fprintf(stderr, "Error: out of memory reading %s\n", path);
        goto fail;
    }
    if (proc_count > 0) {
        memcpy(by_id, procs->items, sizeof(ProcessInfo) * (size_t)proc_count);
        qsort(by_id, (size_t)proc_count, sizeof(ProcessInfo), cmp_id);
    }

    while (getline(&line, &cap, f) != -1) {
        char *fields[4];
        ResourceEntry r;
        const ProcessInfo *owner;

        line_no++;
        strip_line_end(line);
        if (!is_data_line(line))
            continue;
        if (n == capacity)
            break;
        memset(&r, 0, sizeof r);
        if (split_fields(line, fields, 4) != 4 ||
            parse_int(fields[0], &r.pid) || parse_int(fields[2], &r.capture) ||
            parse_int(fields[3], &r.release)) {
            fprintf(stderr, "Error: %s line %d: expected "
                    "\"pid<TAB>resource<TAB>capture<TAB>release\"\n", path, line_no);
            goto fail;
        }
        if (strlen(fields[1]) >= RESOURCE_NAME_LEN) {
            fprintf(stderr, "Error: %s line %d: resource name longer than %d characters\n",
                    path, line_no, RESOURCE_NAME_LEN - 1);
            goto fail;
        }
        strcpy(r.resource, fields[1]);

        owner = proc_count > 0 ? find_process(by_id, proc_count, r.pid) : NULL;
        if (!owner) {
            fprintf(stderr, "Error: %s line %d: process %d is not in the process file\n",
                    path, line_no, r.pid);
            goto fail;
        }
        if (r.capture < 1 || r.capture >= r.release || r.release > owner->runtime) {
            fprintf(stderr, "Error: %s line %d: need 1 <= capture < release <= runtime "
                    "(got capture %d, release %d, runtime %d)\n",
                    path, line_no, r.capture, r.release, owner->runtime);
            goto fail;
        }
        items[n++] = r;
    }
    free(line);
    line = NULL;
    fclose(f);
    f = NULL;
    free(by_id);
    by_id = NULL;

    qsort(items, (size_t)n, sizeof(ResourceEntry), cmp_pid_then_capture);
    for (i = 1; i < n; i++) {
        if (items[i].pid == items[i - 1].pid && items[i].capture < items[i - 1].release) {
            fprintf(stderr, "Error: %s: process %d uses %s [%d,%d] and %s [%d,%d]; a "
                    "process may hold only one resource at a time\n", path, items[i].pid,
                    items[i - 1].resource, items[i - 1].capture, items[i - 1].release,
                    items[i].resource, items[i].capture, items[i].release);
            goto fail;
        }
    }

    out->items = items;
    out->count = n;
    return 0;

fail:
    free(line);
    free(items);
    free(by_id);
    if (f)
        fclose(f);
    return -1;
}

void free_process_list(ProcessList *list)
{
    if (!list)
        return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
}

void free_resource_list(ResourceList *list)
{
    if (!list)
        return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
}
