# Tests

Memory cases come in three modes: the baseline, where processes wait for free memory,
and compaction and swapping, which only run with a flag.

## Quick start

```
make unit-tests          # every module alone, in memory (~1 s, Linux or macOS)
make check SANITIZE=1    # fast checks, stopping on any memory error or undefined behaviour
./run_tests.sh           # every end-to-end case in tests/cases/ (needs the full program)
./run_tests.sh rr_mixed_q3_cs1          # one case
./run_tests.sh --random 20 42 3         # 20 random processes, seed 42, algorithm 3
./run_tests.sh --random 20 42 2 4 1 3   # RR, quantum 4, context switch 1, Buddy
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
- `memory.log`: exists only for RR; only event lines in the exact
  format; one allocation per process; every allocated block freed once
- if `expected.log` / `expected.perf` / `expected.memory` exist: `diff` must be empty

## Case folder layout

```
tests/cases/<name>/
    processes.txt     tab separated, as in the assignment
    resources.txt     optional
    input             what is typed to process_generator.out
    expected.log      optional
    expected.perf     optional
    expected.memory   optional, compared with memory.log (RR only)
```

`input` must follow the prompt order: algorithm number, then for RR the
quantum, the context-switch time and the memory policy
(1 Worst Fit, 2 Next Fit, 3 Buddy, 4 Best Fit). Example for RR, quantum 3,
switch 1, Best Fit:

```
2
3
1
4
```

`processes.txt` has five tab-separated fields: id, arrival, runtime,
priority, memsize (1..256).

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
| doc_buddy_q10_cs1 | RR q=10 cs=1, Buddy | yes (from the assignment) | memory.log example of the document |
| mem_wait_queue_best_q2_cs0 | RR q=2 cs=0, Best Fit | yes (hand-computed) | wait queue: a new arrival is allocated while others wait; a failing waiter keeps its place; admission before re-enqueue |
| mem_compare_worst_q3_cs1 | RR q=3 cs=1, Worst Fit | yes (reference model) | policy comparison workload |
| mem_compare_next_q3_cs1 | RR q=3 cs=1, Next Fit | yes (reference model) | same workload |
| mem_compare_buddy_q3_cs1 | RR q=3 cs=1, Buddy | yes (reference model) | same workload |
| mem_compare_best_q3_cs1 | RR q=3 cs=1, Best Fit | yes (reference model) | same workload |
| rr_idle_gap_q2_cs1 | RR q=2 cs=1 | yes | idle CPU, start with no switch overhead |
| rr_same_second_q1_cs0 | RR q=1 cs=0 | yes | assumption 6 (ID order), zero switch time |
| edge_sjf_runtime1_same_second | SJF | yes (hand-checked) | comments, blank line, runtime 1, same second |
| edge_sjf_long_idle | SJF | yes (hand-checked) | 17 idle seconds |
| edge_hpf_equal_priorities | HPF | yes (hand-checked) | equal priority never preempts |
| edge_hpf_three_waiters | HPF | yes (hand-checked) | one blocked waiter; holder inherits 1 and runs ahead of P3, P4 |
| edge_hpf_release_equals_capture | HPF | yes (hand-checked) | release and capture in the same second |
| edge_aging_starvation | HPF aging | yes (hand-checked) | low priority process waits > 20 s |
| edge_hpf_three_blocked_waiters | HPF | yes (hand-checked) | three processes blocked on one resource; inherited priority 5 → 3 → 1; hand-over by priority |

## Compaction and swapping cases

These live in `tests/mode_cases/`, apart from the other cases, so
`./run_tests.sh` (no option) runs the scheduling and baseline memory cases only.

```
./run_tests.sh --modes            # every case, then its baseline twin
./run_tests.sh --modes CASE...    # only these
```

Each case holds, besides `processes.txt` and `input`:

```
    args           the flag: --compaction or --swapping
    expected.*     expected memory.log / scheduler.log WITH the flag
    baseline/      the same processes and input WITHOUT the flag, with its
                   own expected files
    expect_error   (only the two refusal cases) the run must be refused:
                   exit status 1, no memory.log, and this text in the output
```

`--modes` runs both, checks both against their expected files, and prints
the impact of the mode for that case:

```
  impact:                         baseline   with mode
    finish time                   34         34
    CPU utilization               97%        97%
    avg WTA                       4.33       3.03
    avg waiting                   14         13
    processes in the memory wait queue 1     0
    compactions / bytes moved     -          1 / 256
    swap-outs                     -          0
```

With a flag, memory.log may also contain these lines:

```
At time x moved y bytes of process z from i to j to k to l
At time x swapped out y bytes of process z from i to j
At time x swapped in y bytes for process z from i to j
```

Every RR run's memory.log is replayed by `tests/tools/mem_frag.c` (built by
the runner): each allocated / swapped-in block must be the one the policy
gives, blocks never overlap, each process is allocated and freed once and
swapped in as often as out, and memory ends fully free.

| Case | Setup | What it shows |
|---|---|---|
| cli_both_flags | `--compaction --swapping` | refused: the two never run together |
| cli_sjf_flag | SJF with `--swapping` | refused: only RR uses memory |
| compact_split_best_q2_cs0 | Best Fit | holes of 150 + 150 bytes, request 200: partial compaction moves only process 2 (256 bytes); process 6 starts at 15 instead of 32 (turnaround 7 instead of 24) |
| compact_next_q2_cs0 | Next Fit | same workload; search restarts at the new hole |
| compact_buddy_q2_cs0 | Buddy | four free 128-byte blocks, none buddies, request 200: blocks already in their slot stay, 256 bytes move, [512-1023] becomes free |
| compact_only_if_fits_q3_cs1 | Best Fit | process 6 needs 256 with only 195 free: no compaction, it keeps waiting; process 7 (120) arrives later and compaction is done for it (every block moves: the free space is at both ends) |
| compact_not_needed_q3_cs1 | Worst Fit | memory never short: no compaction, output identical to the baseline |
| compact_compare_*_q3_cs1 | each policy | the comparison workload with compaction |
| swap_belady_best_q2_cs1 | Best Fit | memory full of 4 x 256 bytes; process 5 enters the ready queue at once; victims are the process that runs last; swap-ins are prefetched, so the CPU never waits; process 5's turnaround 27 instead of 38 |
| swap_buddy_q2_cs1 | Buddy | same workload with Buddy windows (aligned blocks) |
| swap_thrash_q1_cs0 | Best Fit | 6 x 256 bytes, quantum 1, free switches: the worst case for swapping |
| swap_not_needed_q3_cs1 | Best Fit | memory never short: no swap, output identical to the baseline |
| swap_compare_*_q3_cs1 | each policy | the comparison workload with swapping |

Impact on every case (from the expected files; baseline → with the flag):

| Case | Finish | Avg WTA | Avg waiting | In memory wait queue | Compactions / bytes moved | Swap-outs |
|---|---|---|---|---|---|---|
| compact_buddy_q2_cs0 | 47 → 47 | 5.93 → 4.92 | 21.4 → 20.1 | 1 → 0 | 1 / 256 | 0 |
| compact_compare_best_q3_cs1 | 60 → 60 | 6.34 → 6.43 | 20.0 → 20.3 | 4 → 3 | 2 / 396 | 0 |
| compact_compare_buddy_q3_cs1 | 60 → 60 | 6.44 → 6.44 | 19.9 → 19.9 | 5 → 5 | 1 / 384 | 0 |
| compact_compare_next_q3_cs1 | 60 → 60 | 6.43 → 6.43 | 20.3 → 20.3 | 4 → 3 | 1 / 105 | 0 |
| compact_compare_worst_q3_cs1 | 60 → 60 | 6.34 → 6.43 | 20.0 → 20.3 | 4 → 3 | 2 / 1140 | 0 |
| compact_next_q2_cs0 | 34 → 34 | 4.33 → 3.03 | 14.8 → 13.0 | 1 → 0 | 1 / 256 | 0 |
| compact_not_needed_q3_cs1 | 22 → 22 | 5.59 → 5.59 | 10.2 → 10.2 | 0 → 0 | 0 / 0 | 0 |
| compact_only_if_fits_q3_cs1 | 174 → 174 | 17.09 → 11.32 | 105.9 → 90.4 | 2 → 1 | 1 / 829 | 0 |
| compact_split_best_q2_cs0 | 34 → 34 | 4.33 → 3.03 | 14.8 → 13.0 | 1 → 0 | 1 / 256 | 0 |
| swap_belady_best_q2_cs1 | 40 → 41 | 6.60 → 6.53 | 26.6 → 28.4 | 1 → 0 | 0 / 0 | 3 |
| swap_buddy_q2_cs1 | 40 → 41 | 6.60 → 6.53 | 26.6 → 28.4 | 1 → 0 | 0 / 0 | 3 |
| swap_compare_best_q3_cs1 | 60 → 60 | 6.34 → 6.96 | 20.0 → 22.7 | 4 → 0 | 0 / 0 | 2 |
| swap_compare_buddy_q3_cs1 | 60 → 60 | 6.44 → 6.96 | 19.9 → 22.7 | 5 → 0 | 0 / 0 | 2 |
| swap_compare_next_q3_cs1 | 60 → 60 | 6.43 → 6.96 | 20.3 → 22.7 | 4 → 0 | 0 / 0 | 1 |
| swap_compare_worst_q3_cs1 | 60 → 60 | 6.34 → 6.96 | 20.0 → 22.7 | 4 → 0 | 0 / 0 | 2 |
| swap_not_needed_q3_cs1 | 22 → 22 | 5.59 → 5.59 | 10.2 → 10.2 | 0 → 0 | 0 / 0 | 0 |
| swap_thrash_q1_cs0 | 19 → 19 | 4.28 → 5.17 | 9.8 → 12.5 | 2 → 0 | 0 / 0 | 6 |

What the table shows:

- Compaction only runs when an allocation would otherwise fail and it is
  sure to succeed. In every case here it leaves the same or fewer processes
  waiting for memory, and waiting processes start earlier
  (compact_only_if_fits: avg WTA 17.09 → 11.32). It is not a guarantee: in 60
  of the 640 evaluation runs more processes had to wait, because moving blocks
  changes where later requests land. Averages can also rise a little, because
  an admitted process shares the CPU with the others (compact_compare_best:
  avg WTA 6.34 → 6.43).
- Swapping always empties the memory wait queue, but on small workloads it
  can raise average waiting and WTA: more processes share the CPU in Round
  Robin, and swap-ins cost time (swap_thrash is the worst case on purpose).
  Over 160 generated workloads it still lowers average WTA (run `make eval`).
- The not_needed cases are identical with and without the flag.

Expected files of these cases (and of their baseline/ twins) come from the
reference model `tests/eval/model.c`, written separately from the program
(it shares no code with `src/` and uses plain arrays and linear scans);
the small cases were also checked by hand. The program must match them
line by line. The baseline/ twin of each comparison case is identical to the
case `mem_compare_*` in `tests/cases/`.

```
make model-check     # the model against every RR test case (45 runs)
```

Usage of the model on its own:
`tests/eval/model.out processes.txt QUANTUM CS POLICY [none|compaction|swapping]`
(POLICY 1 Worst, 2 Next, 3 Buddy, 4 Best). It prints memory.log, a line
`---`, then the scheduler.log lines.

## Evaluation

```
make eval                        # 160 generated workloads x 4 policies x 3 modes
make eval EVAL_ARGS="40 0"       # the same with free context switches
```

`tests/eval/evaluate.c` generates 40 workloads in each of four families
(light, small, mixed, heavy) and runs each one with every policy, without a
flag, with compaction and with swapping. It uses the real memory code
(`memory.c`, `mem_manager.c`) and the real Round Robin queue (`rr.c`), with a
copy of the scheduler's one-second loop that does not wait for the clock, so
all 1920 runs take about a second. It prints average tables per family and in
total. It writes a scratch `memory.log` in `tests/eval/`.
That loop gives the same memory.log and finish time as the real program on
every RR test case (baseline, compaction and swapping).

## Fragmentation and log replay

```
make frag-tool
./tests/tools/mem_frag.out POLICY processes.txt memory.log
```

Replays a memory.log through the allocator (and fails if a logged block is not
the one the policy gives). For each second with an arrival, an allocation or
a free, it prints the state after that second's memory events:
`time free largest external internal waiting free-blocks`.
It is a test tool only; the simulation does not use it.

## Memory map

```
tests/tools/memory_map.sh OUT.svg TITLE memory.log [TITLE memory.log]...
```

Draws memory over time as an SVG, one panel per log. The images in the main README
come from the expected logs of `compact_split_best_q2_cs0` and `mem_compare_*`.

## Allocator speed

```
make bench
```

`tests/tools/mem_bench.c` cuts memory into 512 free blocks (every other byte
free, plus 3 bytes at the end), then allocates and frees a block that fits
only at the end, 200,000 times per policy. It prints the average time of one
allocate or free. The allocator never walks the holes one by one, so in our
runs this was 20 to 70 ns for Best, Worst and Next Fit and under 10 ns for
Buddy (an earlier sorted-list version took 850 to 1600 ns here, 20 to 40
times slower). Times depend on the machine.

## Memory check

`valgrind --leak-check=full --trace-children=yes ./process_generator.out`
