#!/usr/bin/env bash
# Test runner. Usage:
#   ./run_tests.sh                   all cases in tests/cases/
#   ./run_tests.sh CASE...           only the named cases
#   ./run_tests.sh unit              unit tests only
#   ./run_tests.sh --bless CASE      save CASE output as expected (check it first)
#   ./run_tests.sh --random N SEED ALGO [Q CS POLICY]   test_generator input, sanity checks only
#   ./run_tests.sh --modes [CASE...] compaction and swapping cases in tests/mode_cases/: each runs
#                                    with its flag and again without it (baseline/), then
#                                    prints the impact of the mode

set -u
cd "$(dirname "$0")" || exit 2

# macOS has no setsid: emulate it with Perl.
if command -v setsid >/dev/null 2>&1; then
    SETSID=(setsid)
else
    SETSID=(perl -MPOSIX -e 'POSIX::setsid(); exec @ARGV or die "setsid: $ARGV[0]: $!\n"')
fi
ROOT=$(pwd)
CASES_DIR="$ROOT/tests/cases"
WORK_DIR="$ROOT/tests/.work"
TIMEOUT=${TIMEOUT:-600}
ME=$(id -un)

pass=0; fail=0
red()   { printf '\033[31m%s\033[0m\n' "$*"; }
green() { printf '\033[32m%s\033[0m\n' "$*"; }

ipc_count() { ipcs -q -m -s 2>/dev/null | awk -v u="$ME" '$3 == u' | wc -l; }

ensure_built() {
    if [ ! -x process_generator.out ] || [ ! -x scheduler.out ] ||
       [ ! -x process.out ] || [ ! -x clk.out ]; then
        make build >/dev/null || { red "BUILD FAILED (a non-compiling project gets ZERO)"; exit 2; }
    fi
    # memory.log replay checker (tests/tools/mem_frag.c).
    [ -x tests/tools/mem_frag.out ] || make frag-tool >/dev/null 2>&1
}

check_sanity() {
    local procs=$1 bad=0
    if [ ! -f scheduler.log ]; then echo "  missing scheduler.log"; return 1; fi
    if [ ! -f scheduler.perf ]; then echo "  missing scheduler.perf"; return 1; fi

    if [ "$(head -n 1 scheduler.log)" != "#At time x process y state arr w total z remain y wait k" ]; then
        echo "  scheduler.log: wrong or missing header line"; bad=1
    fi
    if grep -v '^#' scheduler.log | grep -Evq \
        '^At time [0-9]+ process [0-9]+ (started|resumed|stopped) arr [0-9]+ total [0-9]+ remain [0-9]+ wait [0-9]+$|^At time [0-9]+ process [0-9]+ finished arr [0-9]+ total [0-9]+ remain 0 wait [0-9]+ TA [0-9]+ WTA [0-9]+\.[0-9]{2}$'; then
        echo "  scheduler.log: badly formatted line(s):"
        grep -v '^#' scheduler.log | grep -Ev \
        '^At time [0-9]+ process [0-9]+ (started|resumed|stopped) arr [0-9]+ total [0-9]+ remain [0-9]+ wait [0-9]+$|^At time [0-9]+ process [0-9]+ finished arr [0-9]+ total [0-9]+ remain 0 wait [0-9]+ TA [0-9]+ WTA [0-9]+\.[0-9]{2}$' | head -3 | sed 's/^/    /'
        bad=1
    fi
    local want got dup
    want=$(grep -Ev '^[[:space:]]*(#|$)' "$procs" | awk -F'\t' '{print $1}' | sort -n)
    got=$(awk '$6 == "finished" {print $5}' scheduler.log | sort -n)
    dup=$(echo "$got" | uniq -d)
    if [ "$want" != "$got" ]; then
        echo "  scheduler.log: finished set differs from processes.txt"
        [ -n "$dup" ] && echo "    finished twice: $(echo $dup)"
        bad=1
    fi
    if [ "$(wc -l < scheduler.perf)" -ne 4 ] ||
       ! sed -n 1p scheduler.perf | grep -Eq '^CPU utilization = [0-9]+%$' ||
       ! sed -n 2p scheduler.perf | grep -Eq '^Avg WTA = [0-9]+\.[0-9]{2}$' ||
       ! sed -n 3p scheduler.perf | grep -Eq '^Avg Waiting = [0-9]+$' ||
       ! sed -n 4p scheduler.perf | grep -Eq '^Std WTA = [0-9]+\.[0-9]{2}$'; then
        echo "  scheduler.perf: must be exactly the four formatted lines"; bad=1
    fi
    return $bad
}

# memory.log exists only for RR, holds only event lines, and every
# allocation is matched by one free of the same block.
check_memory_log() {
    local dir=$1 bad=0
    if [ "$(head -n 1 "$dir/input")" != "2" ]; then
        if [ -e memory.log ]; then echo "  memory.log must not be created for SJF/HPF"; return 1; fi
        return 0
    fi
    if [ ! -f memory.log ]; then echo "  missing memory.log"; return 1; fi
    # With a mode flag (args file) moves and swaps are allowed too.
    local re='^At time [0-9]+ (allocated [0-9]+ bytes for|freed [0-9]+ bytes from) process [0-9]+ from [0-9]+ to [0-9]+$'
    if [ -f "$dir/args" ]; then
        re='^At time [0-9]+ ((allocated|swapped in) [0-9]+ bytes for|(freed [0-9]+ bytes from|(swapped out|moved) [0-9]+ bytes of)) process [0-9]+ from [0-9]+ to [0-9]+( to [0-9]+ to [0-9]+)?$'
    fi
    if grep -Evq "$re" memory.log; then
        echo "  memory.log: badly formatted line(s):"
        grep -Ev "$re" memory.log | head -3 | sed 's/^/    /'
        bad=1
    fi
    if [ ! -f "$dir/args" ]; then
        local a f
        a=$(awk '$4 == "allocated" {print $9, $11, $13}' memory.log | sort)
        f=$(awk '$4 == "freed" {print $9, $11, $13}' memory.log | sort)
        if [ "$a" != "$f" ]; then
            echo "  memory.log: allocations and frees do not match"; bad=1
        fi
    fi
    # Replay through the allocator: every block is the one the policy gives.
    if [ -x tests/tools/mem_frag.out ] &&
       ! tests/tools/mem_frag.out "$(sed -n 4p "$dir/input")" "$dir/processes.txt" memory.log \
            > /dev/null 2> "$WORK_DIR/replay.txt"; then
        echo "  memory.log does not replay:"; sed 's/^/    /' "$WORK_DIR/replay.txt" | head -3; bad=1
    fi
    if [ "$(awk '$4 == "allocated"' memory.log | wc -l)" -ne \
         "$(grep -Ev '^[[:space:]]*(#|$)' "$dir/processes.txt" | wc -l)" ]; then
        echo "  memory.log: not one allocation per process"; bad=1
    fi
    return $bad
}

run_simulation() {
    local dir=$1
    rm -f scheduler.log scheduler.perf memory.log
    cp "$dir/processes.txt" processes.txt
    if [ -f "$dir/resources.txt" ]; then
        cp "$dir/resources.txt" resources.txt
    else
        printf '#pid\tresourceid\tcapturetime\treleasetime\n' > resources.txt
    fi

    local args=()
    [ -f "$dir/args" ] && read -r -a args < "$dir/args"
    "${SETSID[@]}" ./process_generator.out "${args[@]}" < "$dir/input" > "$WORK_DIR/stdout.txt" 2>&1 &
    local pgid=$! waited=0
    while kill -0 "$pgid" 2>/dev/null; do
        if [ "$waited" -ge "$TIMEOUT" ]; then
            echo "  TIMEOUT after ${TIMEOUT}s"
            kill -INT -- "-$pgid" 2>/dev/null; sleep 2
            kill -KILL -- "-$pgid" 2>/dev/null
            wait "$pgid" 2>/dev/null
            return 1
        fi
        sleep 1; waited=$((waited + 1))
    done
    wait "$pgid"
    local status=$?
    sleep 1   # let the clock and children finish their own cleanup
    # Cases with an expect_error file must be refused (exit 1, no memory.log).
    if [ -f "$dir/expect_error" ]; then
        if [ "$status" -ne 1 ] || [ -e memory.log ] ||
           ! grep -qF "$(cat "$dir/expect_error")" "$WORK_DIR/stdout.txt"; then
            echo "  expected an error containing: $(cat "$dir/expect_error")"
            tail -n 3 "$WORK_DIR/stdout.txt" | sed 's/^/    /'
            return 1
        fi
        return 2
    fi
    # SIGINT is the expected cleanup status.
    if [ "$status" -ne 0 ] && [ "$status" -ne 130 ]; then
        echo "  process_generator exited with status $status (crash?). Last output:"
        tail -n 5 "$WORK_DIR/stdout.txt" | sed 's/^/    /'
        return 1
    fi
    if pgrep -g "$pgid" >/dev/null 2>&1; then
        echo "  processes still alive after the run:"
        pgrep -g "$pgid" -l | sed 's/^/    /'
        kill -KILL -- "-$pgid" 2>/dev/null
        return 1
    fi
    return 0
}

run_case() {
    local name=$1 bless=${2:-0} dir="$CASES_DIR/$1" ok=1
    if [ ! -f "$dir/processes.txt" ] || [ ! -f "$dir/input" ]; then
        red "SKIP $name (needs processes.txt and input)"; return
    fi
    echo "--- $name"
    local ipc_before ipc_after
    ipc_before=$(ipc_count)

    local ran=1 rs=0
    run_simulation "$dir" || rs=$?
    if [ "$rs" -eq 2 ]; then
        green "PASS $name (refused as expected)"; pass=$((pass + 1)); return
    fi
    [ "$rs" -ne 0 ] && { ok=0; ran=0; }

    ipc_after=$(ipc_count)
    if [ "$ipc_after" -gt "$ipc_before" ]; then
        echo "  IPC leak: $((ipc_after - ipc_before)) object(s) left (see ipcs)"; ok=0
    fi

    if [ "$ran" -eq 0 ]; then
        red "FAIL $name"; fail=$((fail + 1)); return
    fi

    check_sanity "$dir/processes.txt" || ok=0
    check_memory_log "$dir" || ok=0

    if [ "$bless" -eq 1 ] && [ "$ok" -eq 1 ]; then
        cp scheduler.log "$dir/expected.log"
        cp scheduler.perf "$dir/expected.perf"
        [ -f memory.log ] && cp memory.log "$dir/expected.memory"
        echo "  saved expected.log / expected.perf / expected.memory - CHECK THEM BY HAND before committing"
    else
        for f in log perf memory; do
            local actual="scheduler.$f"
            [ "$f" = memory ] && actual=memory.log
            if [ -f "$dir/expected.$f" ]; then
                if ! diff -u "$dir/expected.$f" "$actual" > "$WORK_DIR/diff.txt"; then
                    echo "  $actual differs from expected.$f:"
                    sed 's/^/    /' "$WORK_DIR/diff.txt" | head -40
                    ok=0
                fi
            fi
        done
        [ -f "$dir/expected.log" ] || echo "  (no expected output: sanity checks only)"
    fi

    if [ "$ok" -eq 1 ]; then green "PASS $name"; pass=$((pass + 1))
    else red "FAIL $name"; fail=$((fail + 1)); fi
}

# Copies the outputs of the run that just finished, for the impact table.
keep_outputs() {
    mkdir -p "$1"
    for f in scheduler.log scheduler.perf memory.log; do
        if [ -f "$f" ]; then cp "$f" "$1/"; else rm -f "$1/$f"; fi
    done
}

# Prints baseline vs mode for one case: $1 baseline outputs, $2 mode outputs, $3 processes.txt,
# $4 the mode flag. With swapping there is no memory wait queue, so nobody waits in it.
print_impact() {
    local base=$1 with=$2 procs=$3 flag=${4:-}
    [ -f "$base/scheduler.log" ] && [ -f "$with/scheduler.log" ] || return
    metric() {   # dir -> "finish wta wait cpu waited compactions moved swaps"
        local d=$1
        local finish wta wait cpu waited comp moved swaps
        finish=$(awk '$6 == "finished" {t = $3} END {print t + 0}' "$d/scheduler.log")
        wta=$(awk -F' = ' '/Avg WTA/ {print $2}' "$d/scheduler.perf")
        wait=$(awk -F' = ' '/Avg Waiting/ {print $2}' "$d/scheduler.perf")
        cpu=$(awk -F' = ' '/CPU utilization/ {print $2}' "$d/scheduler.perf")
        # Waited for memory: first allocation later than arrival.
        waited=$(awk -F'\t' 'NR == FNR { if ($0 !~ /^[[:space:]]*(#|$)/) arr[$1] = $2; next }
                 $4 == "allocated" && !($9 in seen) { seen[$9] = 1; if ($3 > arr[$9]) n++ }
                 END { print n + 0 }' "$procs" FS=' ' "$d/memory.log")
        comp=$(awk '$4 == "moved" {t[$3] = 1} END {print length(t)}' "$d/memory.log")
        moved=$(awk '$4 == "moved" {b += $13 - $11 + 1} END {print b + 0}' "$d/memory.log")
        swaps=$(awk '$4 == "swapped" && $5 == "out" {n++} END {print n + 0}' "$d/memory.log")
        echo "$finish $wta $wait $cpu $waited $comp $moved $swaps"
    }
    read -r f1 w1 a1 c1 m1 _ _ _ <<< "$(metric "$base")"
    read -r f2 w2 a2 c2 m2 k2 b2 s2 <<< "$(metric "$with")"
    [ "$flag" = "--swapping" ] && m2=0
    printf '  impact:                         %-10s %s\n' "baseline" "with mode"
    printf '    finish time                   %-10s %s\n' "$f1" "$f2"
    printf '    CPU utilization               %-10s %s\n' "$c1" "$c2"
    printf '    avg WTA                       %-10s %s\n' "$w1" "$w2"
    printf '    avg waiting                   %-10s %s\n' "$a1" "$a2"
    printf '    processes in the memory wait queue %-5s %s\n' "$m1" "$m2"
    printf '    compactions / bytes moved     %-10s %s\n' "-" "$k2 / $b2"
    printf '    swap-outs                     %-10s %s\n' "-" "$s2"
}

mkdir -p "$WORK_DIR"

case "${1:-}" in
unit)
    make unit-tests
    exit $?
    ;;
--bless)
    [ $# -eq 2 ] || { echo "usage: $0 --bless CASE"; exit 2; }
    ensure_built
    run_case "$2" 1
    ;;
--random)
    [ $# -ge 4 ] || { echo "usage: $0 --random N SEED ALGO [Q CS]"; exit 2; }
    ensure_built
    name="random_n$2_s$3_a$4"
    dir="$CASES_DIR/.$name"; mkdir -p "$dir"
    ( cd "$dir" && printf '%s\n3\n' "$2" | "$ROOT/test_generator.out" "$3" >/dev/null )
    if [ "$4" -eq 2 ]; then printf '2\n%s\n%s\n%s\n' "${5:-3}" "${6:-1}" "${7:-4}" > "$dir/input"
    else printf '%s\n' "$4" > "$dir/input"; fi
    run_case ".$name"
    ;;
--modes)
    shift
    ensure_built
    CASES_DIR="$ROOT/tests/mode_cases"
    if [ $# -gt 0 ]; then names=("$@")
    else names=(); for d in "$CASES_DIR"/*/; do names+=("$(basename "$d")"); done; fi
    for n in "${names[@]}"; do
        run_case "$n"
        keep_outputs "$WORK_DIR/impact/mode"
        if [ -d "$CASES_DIR/$n/baseline" ]; then
            run_case "$n/baseline"
            keep_outputs "$WORK_DIR/impact/baseline"
            print_impact "$WORK_DIR/impact/baseline" "$WORK_DIR/impact/mode" "$CASES_DIR/$n/processes.txt" \
                "$(cat "$CASES_DIR/$n/args")"
        fi
    done
    ;;
*)
    ensure_built
    if [ $# -gt 0 ]; then names=("$@")
    else names=(); for d in "$CASES_DIR"/*/; do names+=("$(basename "$d")"); done; fi
    for n in "${names[@]}"; do run_case "$n"; done
    ;;
esac

echo
echo "passed: $pass  failed: $fail"
[ "$fail" -eq 0 ]
