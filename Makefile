# Build file for the OS scheduler and memory manager simulator.

CC         = gcc
# gnu11: headers.h defines its own bool, which C23 compilers reject.
STD        = -std=gnu11
# clk.c and headers.h are starter files; the project modules are in src/.
SRC        = src
INCLUDES   = -I. -I$(SRC)/core -I$(SRC)/ds -I$(SRC)/sched -I$(SRC)/output -I$(SRC)/mem
CFLAGS     = -Wall -Wextra $(STD) $(INCLUDES)

IPC      = $(SRC)/core/ipc.c
PARSER   = $(SRC)/core/file_parser.c
QUEUE    = $(SRC)/ds/queue.c
HEAP     = $(SRC)/ds/heap.c
DS       = $(QUEUE) $(HEAP)
PCB      = $(SRC)/sched/pcb.c
PRIORITY = $(SRC)/sched/resources.c $(SRC)/sched/hpf.c $(SRC)/sched/hpf_aging.c
SCHED    = $(PCB) $(SRC)/sched/sjf.c $(SRC)/sched/rr.c $(PRIORITY)
MEM      = $(SRC)/mem/memory.c $(SRC)/mem/mem_manager.c
OUTPUT   = $(SRC)/output/logger.c $(SRC)/output/stats.c

UNIT_DIR   = tests/unit
UNIT_FLAGS = -Wall -Wextra -g $(STD) $(INCLUDES)
# make check SANITIZE=1 also reports memory errors and undefined behaviour.
ifdef SANITIZE
UNIT_FLAGS += -fsanitize=address,undefined -fno-sanitize-recover=all
endif

build:
	$(CC) $(CFLAGS) process_generator.c $(PARSER) $(IPC) -o process_generator.out
	$(CC) $(STD) clk.c -o clk.out
	$(CC) $(CFLAGS) scheduler.c $(IPC) $(SCHED) $(DS) $(OUTPUT) $(MEM) -o scheduler.out -lm
	$(CC) $(CFLAGS) process.c $(IPC) -o process.out
	$(CC) $(STD) test_generator.c -o test_generator.out

clean:
	rm -f *.out scheduler.log scheduler.perf memory.log
	rm -f $(UNIT_DIR)/*.out tests/tools/*.out tests/eval/*.out tests/eval/memory.log

all: clean build

# Options: make run ARGS=--compaction  or  make run ARGS=--swapping
run: build
	./process_generator.out $(ARGS)
	./check_ipc.sh

# Fails if any IPC object owned by this user is left.
ipc-check:
	./check_ipc.sh

unit-tests:
	$(CC) $(UNIT_FLAGS) $(UNIT_DIR)/test_queue_heap.c $(QUEUE) $(HEAP) -o $(UNIT_DIR)/test_queue_heap.out
	$(CC) $(UNIT_FLAGS) $(UNIT_DIR)/test_logger_stats.c $(OUTPUT) -o $(UNIT_DIR)/test_logger_stats.out -lm
	$(CC) $(UNIT_FLAGS) $(UNIT_DIR)/test_rr.c $(SRC)/sched/rr.c $(QUEUE) $(OUTPUT) -o $(UNIT_DIR)/test_rr.out -lm
	$(CC) $(UNIT_FLAGS) $(UNIT_DIR)/test_doc_examples.c $(SRC)/sched/rr.c $(QUEUE) $(HEAP) $(OUTPUT) -o $(UNIT_DIR)/test_doc_examples.out -lm
	$(CC) $(UNIT_FLAGS) $(UNIT_DIR)/test_pcb.c $(PCB) -o $(UNIT_DIR)/test_pcb.out
	$(CC) $(UNIT_FLAGS) $(UNIT_DIR)/test_sjf.c $(SRC)/sched/sjf.c $(PCB) $(HEAP) -o $(UNIT_DIR)/test_sjf.out
	$(CC) $(UNIT_FLAGS) $(UNIT_DIR)/test_file_parser.c $(PARSER) -o $(UNIT_DIR)/test_file_parser.out
	$(CC) $(UNIT_FLAGS) $(UNIT_DIR)/test_hpf.c $(PRIORITY) $(PCB) $(HEAP) $(OUTPUT) -o $(UNIT_DIR)/test_hpf.out -lm
	$(CC) $(UNIT_FLAGS) $(UNIT_DIR)/test_memory.c $(SRC)/mem/memory.c -o $(UNIT_DIR)/test_memory.out
	cd $(UNIT_DIR) && ./test_memory.out && ./test_queue_heap.out && ./test_logger_stats.out && ./test_rr.out && ./test_doc_examples.out && ./test_pcb.out && ./test_sjf.out && ./test_file_parser.out && ./test_hpf.out

# Fragmentation replayed from memory.log (see tests/README.md).
frag-tool:
	$(CC) $(UNIT_FLAGS) tests/tools/mem_frag.c $(SRC)/mem/memory.c -o tests/tools/mem_frag.out

# Allocator speed on the worst layout (512 holes).
bench:
	$(CC) $(UNIT_FLAGS) -O2 tests/tools/mem_bench.c $(SRC)/mem/memory.c -o tests/tools/mem_bench.out
	./tests/tools/mem_bench.out

# Evaluation on generated workloads (see tests/README.md).
eval:
	$(CC) $(UNIT_FLAGS) tests/eval/evaluate.c $(MEM) $(QUEUE) $(PCB) $(SRC)/sched/rr.c -o tests/eval/evaluate.out
	cd tests/eval && ./evaluate.out $(EVAL_ARGS)

# Reference model checked against every RR test case (see tests/README.md).
model-check:
	$(CC) $(UNIT_FLAGS) tests/eval/model.c -o tests/eval/model.out
	./tests/eval/model_check.sh

# Fast checks that do not wait for the clock (used by CI).
check: unit-tests model-check eval

test: build
	./run_tests.sh

.PHONY: build clean all run ipc-check unit-tests test frag-tool eval bench model-check check
