# OS Scheduler and Memory Manager Simulator

![Language: C](https://img.shields.io/badge/language-C11-blue)
![Platform: Linux](https://img.shields.io/badge/platform-Linux-lightgrey)
![Dependencies: none](https://img.shields.io/badge/dependencies-none-brightgreen)

An operating system scheduler that runs **real Linux processes**. It forks them,
pauses and resumes them with signals, talks to them over System V IPC, and gives
them blocks of a simulated 1024-byte memory. It is written in C with no external
libraries.

- **4 scheduling algorithms:** SJF, Round Robin, preemptive priority with
  priority inheritance, and priority with aging
- **4 memory allocation policies:** Best Fit, Worst Fit, Next Fit and the Buddy System
- **2 ways to deal with full memory:** compaction and swapping
- **Checked line by line** against expected logs and an independent reference model

![Memory over time, with and without compaction](docs/images/compaction.svg)

*Drawn from real `memory.log` files. Process 6 needs 200 bytes when 300 are free,
but split into two holes of 150. Without compaction it waits 20 seconds. With
compaction, moving one block lets it in at once.*

## Contents

[Quick start](#quick-start) ·
[How it works](#how-it-works) ·
[Engineering highlights](#engineering-highlights) ·
[Results](#results) ·
[Testing](#testing) ·
[Project layout](#project-layout) ·
[Team](#team) ·
[Design document](docs/DESIGN.md)

## Quick start

You need Linux (or WSL), `gcc`, `make` and `bash`.

```bash
make                                # build
cp examples/processes.txt .         # sample workload: 6 processes
make run                            # answer the prompts: 2, 2, 0, 4
make run ARGS=--compaction          # same answers, now with compaction
```

The answers `2, 2, 0, 4` mean Round Robin, quantum 2, context switch 0, Best Fit.
To skip the prompts:

```bash
printf '2\n2\n0\n4\n' | ./process_generator.out --compaction
```

The clock ticks once per real second, so this example takes about 35 seconds.

### Input

`processes.txt` has one process per line, separated by tabs. Lines starting with
`#` are comments.

```
#id	arrival	runtime	priority	memsize
1	1	2	5	150
2	1	9	5	256
```

| Field | Allowed values |
|---|---|
| `id` | Unique number |
| `arrival`, `runtime` | Whole seconds, 1 or more |
| `priority` | 0 (highest) to 10 |
| `memsize` | 1 to 256 bytes, used by Round Robin only |

The priority algorithms can also read `resources.txt`, which says when each process
takes and releases a shared resource. To try it, choose 3 at the first prompt:

```bash
cp examples/processes_hpf.txt processes.txt
cp examples/resources_hpf.txt resources.txt
make run
```

### Output

| File | Contents |
|---|---|
| `scheduler.log` | Every start, stop, resume and finish |
| `scheduler.perf` | CPU utilization, average waiting, average and standard deviation of weighted turnaround |
| `memory.log` | Every allocation, free, move and swap (Round Robin only) |

```
At time 7 freed 150 bytes from process 3 from 406 to 555
At time 10 moved 256 bytes of process 2 from 150 to 405 to 200 to 455
At time 10 allocated 200 bytes for process 6 from 0 to 199
```

## How it works

```mermaid
flowchart LR
    F["processes.txt<br/>resources.txt"] --> G[Process generator]
    G -- "settings and arrivals<br/>(message queue)" --> S
    C["Clock<br/>(shared memory)"] -.-> G
    C -.-> S
    C -.-> P
    subgraph S[Scheduler]
        direction TB
        E["Engine<br/>one step per second"] --> A["Algorithm<br/>SJF, RR, HPF, HPF + aging"]
        E --> M["Memory manager<br/>wait queue, compaction, swapping"]
        M --> L["Allocator<br/>Best, Worst, Next, Buddy"]
    end
    S -- "fork, SIGSTOP, SIGCONT" --> P[Real processes]
    P -- "finished<br/>(message queue)" --> S
    S --> O["scheduler.log<br/>scheduler.perf<br/>memory.log"]
```

With Round Robin, every simulated second follows the same order:

1. A process that finishes frees its memory.
2. If memory was freed, waiting processes try again, oldest first.
3. New arrivals try to get memory, in ID order.
4. The CPU is scheduled.

A process is forked only when it first runs, so one that is still waiting for memory
never exists as a real process.

## Engineering highlights

**Allocator built around fixed-size structures.** Memory is always 1024 bytes, so the
allocator uses bitmaps and a segment tree in fixed arrays, with no `malloc`. Finding a
buddy is one XOR and one bit test. In our benchmark, on the worst layout of 512
separate free blocks, it was 20 to 40 times faster than our first version, which
used a sorted linked list.

| Policy | Structure | Search cost |
|---|---|---|
| Best Fit | One bitmap per hole size, plus one of the sizes in use | At most 33 word checks |
| Worst Fit, Next Fit | Segment tree of the largest hole per range | O(log M), 10 levels |
| Buddy | One bitmap per block size | At most 11 size checks and 16 word checks |

**Swapping that knows the future.** Belady's rule says to evict what will be needed
last, which real systems can only guess. Round Robin's queue order is known, so the
scheduler can apply the rule directly. It also loads the next process early, so the
CPU did not wait for the disk once in our evaluation.

**Compaction that moves as little as possible.** It runs only when an allocation
fails and compaction is certain to make it fit. It first tries to clear a single
window, then falls back to a full pass that picks the cheapest split point.

**Pluggable algorithms.** Each scheduling algorithm fills in one table of functions
([`sched_algo.h`](src/sched/sched_algo.h)), so the engine never needs to know which
one is running.

The reasoning, rejected alternatives and full complexity table are in the
[design document](docs/DESIGN.md).

## Results

Averages over 160 generated workloads with Best Fit. Run `make eval` to reproduce
them, along with the other three policies.

| Mode | Memory in use | External fragmentation | Processes waiting for memory | Average weighted turnaround | Average waiting |
|---|---|---|---|---|---|
| Baseline | 65.6% | 101 bytes | 2.59 | 17.35 | 72.5 s |
| Compaction | 69.6% | 76 bytes | 2.39 | 17.20 | 72.7 s |
| Swapping | 66.0% | 98 bytes | 0.00 | **16.31** | 78.3 s |

What we learned:

- **Compaction cut external fragmentation by about a quarter**, but barely changed
  turnaround. When processes need more than 1024 bytes in total, someone still waits.
- **Swapping gave the best turnaround, at a price.** Nobody waits for memory, but more
  processes share the CPU, so average waiting time goes up.
- **Buddy gains little from compaction.** Most of its waste is inside blocks, from
  rounding up to a power of two.
- **Priority aging did not help.** In our tests it caused up to 3.75 times as many
  context switches and did not reduce starvation. A process loses its raised priority
  as soon as it runs, so it is often stopped again in the same second.

![Best Fit and Buddy on the same 12 processes](docs/images/policies.svg)

*The same 12 processes under two policies. Best Fit packs blocks tightly. Buddy rounds
each block up, so P2 (217 bytes) takes 256.*

## Testing

```bash
make check                  # unit tests, reference model and evaluation (a few seconds)
make check SANITIZE=1       # the same, stopping on any memory error
./run_tests.sh              # 22 end-to-end cases, in real time
./run_tests.sh --modes      # 19 compaction and swapping cases, in real time
```

| Layer | What it checks |
|---|---|
| Unit tests | Nine test programs covering the allocator, algorithms, parser, data structures and output |
| End-to-end cases | 41 cases. Checks exact logs and error messages, and that no processes or IPC objects are left behind |
| Log replay | Every `memory.log` is replayed to prove each block is the one the policy should choose |
| Reference model | A separate program that shares no code with `src/` and must produce identical logs in 45 runs |

`make check` and five end-to-end cases run on every push through
[GitHub Actions](.github/workflows/ci.yml). See [tests/README.md](tests/README.md) for
every case and the file formats.

You can also draw your own memory map from any run:

```bash
tests/tools/memory_map.sh my_run.svg "My run" memory.log
```

## Project layout

```
process_generator.c   reads the input, asks for settings, sends arrivals
scheduler.c           the engine: one simulated second at a time
process.c             the program each simulated process runs
clk.c                 the shared clock
src/core/             input parsing, IPC, shared types
src/ds/               queue and heap
src/sched/            process table, SJF, Round Robin, priority, resources
src/mem/              allocator, memory wait queue, compaction, swapping
src/output/           log and statistics writers
tests/                unit, end-to-end, reference model, evaluation, tools
docs/                 design document and images
examples/             sample input files
```

## Known limits

- The clock runs in real time, so long workloads take as long as they simulate.
  `make eval` skips the clock to run its 1,920 simulations in about a second.
- Memory management applies to Round Robin only, as the assignment specified.
- Compaction takes no simulated time, and its cost is reported as bytes moved instead.
  Reading a swapped-out process back takes one second.
- The IPC keys are fixed, so run only one simulation at a time on a machine.

## Team

By a team of four.

| Team members |
|---|
| [Omar Emad](https://github.com/omar-emad-ali) |
| [Ibrahim Yasser](https://github.com/saytra14) |
| [Yousef Mahrous](https://github.com/ymahrous) |
| [Jana Mohamed](https://github.com/janagabr5) |

The course staff provided the assignment and the starter files, including the clock
(`clk.c`) and `headers.h`.
