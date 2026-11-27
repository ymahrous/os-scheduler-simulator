#!/usr/bin/env bash
# Runs every HPF case with algorithms 3 and 4 and prints one CSV row per run.
# Run from the project folder. Takes about 25 minutes (real clock).
cd "$(dirname "$0")/../.." || exit 2
make build >/dev/null || exit 2
echo "case,algorithm,cpu_util,avg_wta,avg_wait,std_wta,longest_wait,context_switches,preemptions"
for d in tests/cases/doc_hpf_* tests/cases/edge_hpf_* tests/cases/edge_aging_* tests/aging_eval/*/; do
  d=${d%/}; [ -f "$d/processes.txt" ] || continue
  cp "$d/processes.txt" processes.txt
  if [ -f "$d/resources.txt" ]; then cp "$d/resources.txt" resources.txt
  else printf '#pid\tresourceid\tcapturetime\treleasetime\n' > resources.txt; fi
  for a in 3 4; do
    out=$(echo $a | ./process_generator.out 2>&1)
    p=$(awk -F'= ' '{gsub(/%/,"",$2); printf "%s,", $2}' scheduler.perf)
    lw=$(awk '$6=="finished"{print $14}' scheduler.log | sort -n | tail -1)
    cs=$(echo "$out" | grep -o 'switches: [0-9]*' | grep -o '[0-9]*')
    pr=$(echo "$out" | grep -o 'preemptions: [0-9]*' | grep -o '[0-9]*')
    echo "$(basename "$d"),$a,${p%,},$lw,$cs,$pr" | sed 's/,,/,/'
    sleep 1
  done
done
