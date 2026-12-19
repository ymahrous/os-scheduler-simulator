#!/bin/bash
# Compares the reference model (model.c) with the expected files of every
# Round Robin test case: memory.log and scheduler.log, line by line.
# Usage: make model-check
cd "$(dirname "$0")/../.." || exit 1
pass=0
fail=0
out=$(mktemp)
for dir in tests/cases/* tests/mode_cases/* tests/mode_cases/*/baseline; do
    [ -f "$dir/expected.memory" ] || continue           # only cases that use memory (RR)
    mapfile -t in < "$dir/input"                        # algorithm, quantum, switch time, policy
    mode=none
    case "$(cat "$dir/args" 2>/dev/null)" in
        --compaction) mode=compaction ;;
        --swapping)   mode=swapping ;;
    esac
    tests/eval/model.out "$dir/processes.txt" "${in[1]}" "${in[2]}" "${in[3]}" "$mode" > "$out"
    if sed '/^---$/,$d' "$out" | diff -q - "$dir/expected.memory" > /dev/null &&
       sed '1,/^---$/d' "$out" | diff -q - <(grep -v '^#' "$dir/expected.log") > /dev/null; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "DIFF $dir"
    fi
done
rm -f "$out"
echo "model vs expected files: passed: $pass  failed: $fail"
[ "$fail" -eq 0 ]
