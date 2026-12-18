/* Unit tests: input parsing and validation. */
#include <stdlib.h>
#include "test_util.h"
#include "file_parser.h"

#define TMP_P "test_parser_processes.tmp"
#define TMP_R "test_parser_resources.tmp"

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

static int parse_p(const char *text, ProcessList *list)
{
    write_file(TMP_P, text);
    return parse_processes(TMP_P, list);
}

static int parse_r(const char *text, const ProcessList *procs, ResourceList *list)
{
    write_file(TMP_R, text);
    return parse_resources(TMP_R, procs, list, 0);
}

int main(void)
{
    ProcessList p;
    ResourceList r;

    CHECK(parse_p("#id\tarrival\truntime\tpriority\tmemsize\n\n1\t1\t6\t5\t200\r\n"
                  "3\t2\t2\t4\t1\n2\t2\t3\t3\t256\n   \n# c\n4\t9\t1\t0\t64\n", &p) == 0);
    CHECK(p.count == 4);
    CHECK(p.count == 4 && p.items[1].id == 2 && p.items[2].id == 3);
    CHECK(p.count == 4 && p.items[0].runtime == 6 && p.items[0].priority == 5);
    CHECK(p.count == 4 && p.items[0].memsize == 200 && p.items[1].memsize == 256);

    CHECK(parse_r("#pid\tres\tcap\trel\n1\ty\t3\t5\n1\tx\t1\t3\n2\tz\t1\t3\n", &p, &r) == 0);
    CHECK(r.count == 3 && r.items[0].pid == 1 && r.items[0].capture == 1
          && strcmp(r.items[0].resource, "x") == 0);
    free_resource_list(&r);

    CHECK(parse_r("1\tx\t1\t4\n1\ty\t3\t5\n", &p, &r) == -1);
    CHECK(parse_r("1\tx\t0\t4\n", &p, &r) == -1);
    CHECK(parse_r("1\tx\t4\t4\n", &p, &r) == -1);
    CHECK(parse_r("2\tx\t1\t4\n", &p, &r) == -1);
    CHECK(parse_r("9\tx\t1\t2\n", &p, &r) == -1);
    CHECK(parse_r("1\tx\t1\n", &p, &r) == -1);
    CHECK(parse_r("# only a comment\n", &p, &r) == 0 && r.count == 0);
    CHECK(parse_resources("does_not_exist.txt", &p, &r, 1) == 0 && r.count == 0);
    CHECK(parse_resources("does_not_exist.txt", &p, &r, 0) == -1);
    free_process_list(&p);

    CHECK(parse_p("", &p) == 0 && p.count == 0);
    CHECK(parse_p("#id\tarrival\truntime\tpriority\n", &p) == 0 && p.count == 0);

    CHECK(parse_p("1\t1\t6\t5\n", &p) == -1);          /* memsize missing */
    CHECK(parse_p("1\t1\t6\t5\t9\t9\n", &p) == -1);
    CHECK(parse_p("1\ta\t6\t5\t9\n", &p) == -1);
    CHECK(parse_p("1\t1\t6\t11\t9\n", &p) == -1);
    CHECK(parse_p("1\t1\t6\t-1\t9\n", &p) == -1);
    CHECK(parse_p("1\t0\t6\t5\t9\n", &p) == -1);
    CHECK(parse_p("1\t1\t0\t5\t9\n", &p) == -1);
    CHECK(parse_p("1\t1\t6\t5\t0\n", &p) == -1);       /* memsize < 1 */
    CHECK(parse_p("1\t1\t6\t5\t257\n", &p) == -1);     /* memsize > 256 */
    CHECK(parse_p("1\t1\t6\t5\t9\n1\t2\t3\t3\t9\n", &p) == -1);
    CHECK(parse_processes("does_not_exist.txt", &p) == -1);

    CHECK(parse_p("2\t5\t1\t1\t8\n1\t3\t1\t1\t8\n", &p) == 0 && p.count == 2 && p.items[0].id == 1);
    free_process_list(&p);

    remove(TMP_P);
    remove(TMP_R);
    return TEST_SUMMARY("file_parser");
}
