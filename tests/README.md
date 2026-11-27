# Tests

## Quick start

```
make unit-tests          # every module alone, in memory (~1 s, Linux or macOS)
./run_tests.sh           # every end-to-end case in tests/cases/ (needs the full program)
./run_tests.sh rr_mixed_q3_cs1          # one case
./run_tests.sh --random 20 42 3         # 20 random processes, seed 42, algorithm 3
./run_tests.sh --random 20 42 2 4 1     # same with RR, quantum 4, context switch 1
TIMEOUT=120 ./run_tests.sh              # change the per-case limit (default 600 s)
```

The clock ticks once per real second, so a case lasts about as long as its
last finish time.

## What every end-to-end run checks

- the program exits by itself (no crash, no timeout)
- no message queue / shared memory / semaphore is left (`ipcs`)
- no process of the simulation is still alive (no orphans)
- `scheduler.log`: exact header, every line in the exact format, every
  process finished exactly once
- `scheduler.perf`: exactly four lines in the exact format
- if `expected.log` / `expected.perf` exist: `diff` must be empty

## Case folder layout

```
tests/cases/<name>/
    processes.txt     tab separated, as in the assignment
    resources.txt     optional
    input             what is typed to process_generator.out
    expected.log      optional
    expected.perf     optional
```

`input` must follow P1's prompt order: algorithm number, then for RR the
quantum and the context-switch time. Example for RR, quantum 3, switch 1:

```
2
3
1
```

## Current cases

| Case | Algorithm | Expected output | What it covers |
|---|---|---|---|
| doc_sjf | SJF | yes (from the assignment) | document SJF example |
| doc_rr_q3_cs1 | RR q=3 cs=1 | yes (from the assignment) | document RR example |
| doc_hpf_resources | HPF | yes (from the assignment) | blocking on x, inheritance, hand-over |
| doc_hpf_output_example | HPF | yes (from the assignment) | the Output files section example |
| doc_hpf_aging | HPF aging | yes (from the assignment) | aging and demotion |
| rr_mixed_q3_cs1 | RR q=3 cs=1 | yes (hand-computed) | quantum expiry, assumptions 4 and 7, resume |
| rr_single_q3_cs1 | RR q=3 cs=1 | yes | assumption 5: no stop line when alone |
| rr_idle_gap_q2_cs1 | RR q=2 cs=1 | yes | idle CPU, start with no switch overhead |
| rr_same_second_q1_cs0 | RR q=1 cs=0 | yes | assumption 6 (ID order), zero switch time |
| edge_sjf_runtime1_same_second | SJF | yes (hand-checked) | comments, blank line, runtime 1, same second |
| edge_sjf_long_idle | SJF | yes (hand-checked) | 17 idle seconds |
| edge_hpf_equal_priorities | HPF | yes (hand-checked) | equal priority never preempts |
| edge_hpf_three_waiters | HPF | yes (hand-checked) | one blocked waiter; holder inherits 1 and runs ahead of P3, P4 |
| edge_hpf_release_equals_capture | HPF | yes (hand-checked) | release and capture in the same second |
| edge_aging_starvation | HPF aging | yes (hand-checked) | low priority process waits > 20 s |
| edge_hpf_three_blocked_waiters | HPF | yes (hand-checked) | three processes blocked on one resource; inherited priority 5 → 3 → 1; hand-over by priority |

## Memory check

`valgrind --leak-check=full --trace-children=yes ./process_generator.out`
