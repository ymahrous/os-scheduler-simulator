# Design document

How the simulator works inside, and why it was built this way. For an overview and
instructions, see the [README](../README.md).

In the costs below, M is the memory size (1024 bytes), r the number of processes in
memory, w the number waiting for memory, and n the number of processes in the input.

## 1. Processes and communication

| Channel | Carries | Why this one |
|---|---|---|
| Message queue | Settings, arrivals, end-of-second markers, "I finished" | Keeps messages separate and in order, so settings always arrive before processes |
| Shared memory | The clock, and one slot per process for its remaining time | Read very often, with a single writer at a time |
| Signals | `SIGSTOP`, `SIGCONT` | Pause and resume a process without its cooperation |

The generator sends a marker after the last arrival of each second. Without it, the
scheduler could not tell whether another arrival was still on its way.

All input is checked before any IPC object is created, so a bad file leaves nothing
to clean up.

## 2. Scheduling

The engine calls each algorithm through a table of functions in
[`sched_algo.h`](../src/sched/sched_algo.h).

| Algorithm | Ready structure | Rule |
|---|---|---|
| SJF | Min-heap by runtime, arrival, ID | Runs to completion |
| Round Robin | Circular FIFO queue | Stopped after a quantum if another process is ready |
| Priority (HPF) | Min-heap by priority, ID | Preempts only for a strictly better priority |
| Priority with aging | Same heap | Priority improves after 20 seconds of waiting, and resets when the process runs |

**Priority inheritance.** A process holding a resource takes the priority of its best
waiter. This prevents a medium-priority process from holding up a high-priority one
indirectly. Each heap element stores its own position in the process record, so a
priority change is O(log n) with no search.

## 3. Memory allocation

### Order of events

Frees come first, then waiting processes, then new arrivals, then the CPU. Memory freed
in a second can be reused in that same second, and older processes are not overtaken by
newer ones that arrive at the same moment.

The wait queue is scanned only after a free, because nothing else can make a failed
request succeed. Every waiting process is tried once instead of stopping at the first
failure, so a large process at the front does not block small ones that would fit.

### Structures

Best, Worst and Next Fit share three views of the same holes:

| View | Answers | Cost |
|---|---|---|
| Hole size by start address, and hole start by end address | Is there a hole right before or after this block? | O(1) |
| One bitmap of start addresses per hole size, and one of the sizes in use | Which is the smallest hole that fits? | At most 33 word checks |
| Segment tree holding the largest hole in each address range | Which is the largest hole? Which is the first that fits after address X? | O(log M) |

Only `hole_add` and `hole_remove` change them, so they cannot disagree. All three
policies take the lowest address on a tie, which keeps every run repeatable.

The Buddy System keeps one bitmap per block size, 11 in total and 1,408 bytes. The buddy
of a block is at `start ^ size`, and one bit says whether it is free.

| Operation | Best, Worst, Next Fit | Buddy |
|---|---|---|
| Allocate | O(log M), plus the search | O(log M + M/64) |
| Free and merge | O(log M) | O(log M) |
| Space | About 145 KB, fixed | 1,408 bytes, fixed |

### Alternatives we rejected

| Alternative | Why not |
|---|---|
| Sorted linked list of holes (our first version) | Every search and free walks the holes, so it slows down as memory fragments |
| Balanced tree with pointers | Needs allocation and much more code, with no benefit when memory has a fixed size |
| Heap of holes | Finds the largest hole, but not the first that fits after an address |
| Free lists for Buddy | Checking whether a buddy is free needs a search, instead of one bit test |

The cost of our choice is space. The Best Fit bitmaps use about 128 KB to manage 1 KB,
which would not scale to a large memory.

## 4. Compaction

Selected with `--compaction`. It runs only when an allocation fails and compaction is
certain to make it fit.

1. **Partial** (Best, Worst, Next Fit). Look for one window of the needed size and move
   only the blocks inside it to other holes. The cheapest window wins. O(r³) in the worst
   case.
2. **Full.** Blocks before a split point slide down and the rest slide up, which leaves one
   hole. Running totals give the cost of every split in a single pass, and the cheapest is
   used. Sliding everything down is one of those splits, so this never moves more than
   the usual method.
3. **Buddy.** Blocks must stay aligned to their size, so the largest are packed first.
   Blocks already in a valid place stay there.

Free memory is then rebuilt from the blocks in use. That is simpler than updating each
structure move by move, and harder to get wrong.

## 5. Swapping

Selected with `--swapping`. Every arrival joins the ready queue at once and needs memory
only while it runs.

- **Choosing who leaves.** The victims must free one connected region. Among all regions,
  the scheduler picks the one whose processes run latest in the Round Robin order, then
  the one with the fewest bytes. This follows Belady's rule. The rule is proven optimal
  only for equal-sized pages, so here it is a good guide and not a guarantee. O(r²).
- **Loading early.** At the end of each second, the next process is loaded while the
  current one runs. The exception is when the current process is about to finish and the
  next one loads instantly: it simply waits for that block.

## 6. Assumptions

| Assumption | Reason |
|---|---|
| Compaction takes no simulated time | Copying up to 1 KB takes microseconds, and a tick is a full second. The cost is reported as bytes moved |
| Swapping in takes 1 second | A disk read is far slower than memory, and one tick is the smallest unit the clock has |
| Swapping out frees memory at once | The write is modelled as happening in the background |
| The first load is instant | The same as without swapping |
| A process may be moved while it runs | Addresses are bound at run time through a base register |
| Bad input stops the program | Guessing a missing value would silently change every result |

## 7. How we know it is correct

- **Reference model.** [`model.c`](../tests/eval/model.c) was written separately, shares no
  code with `src/` and uses only plain arrays and simple scans. It must match the expected
  logs of all 45 Round Robin runs line by line.
- **Paired tests.** Each of the 17 compaction and swapping cases also runs without its flag,
  which shows the effect of the feature and that it changes nothing when switched off.
- **Log replay.** [`mem_frag.c`](../tests/tools/mem_frag.c) replays every `memory.log` through
  the allocator and rejects any block the policy would not have chosen.
- **End-of-run check.** Every run confirms that the wait queue is empty and memory is one free
  block again.

## 8. What the evaluation does not show

- The 160 workloads are generated, not recorded from a real system.
- Compaction is not always an improvement. In 60 of 640 runs, more processes had to wait,
  because moving blocks changes where later requests land.
- Swapping lowers average weighted turnaround overall, but raises it on some small
  workloads. The `swap_thrash` test case shows this on purpose (4.28 to 5.17).
