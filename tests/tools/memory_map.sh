#!/usr/bin/env bash
# Draws memory over time as an SVG, straight from one or more memory.log files.
# x = simulated seconds, y = addresses 0..1023, one colour per process.
# Usage: memory_map.sh OUT.svg TITLE memory.log [TITLE memory.log]...
[ $# -ge 3 ] && [ $(( ($# - 1) % 2 )) -eq 0 ] || {
    echo "usage: $0 OUT.svg TITLE memory.log [TITLE memory.log]..." >&2; exit 1; }
out=$1; shift
args=(); titles=""
while [ $# -gt 0 ]; do
    [ -r "$2" ] || { echo "$0: cannot read $2" >&2; exit 1; }
    titles+="$1"$'\x1f'; args+=("$2"); shift 2
done
TITLES=$titles awk '
function esc(s) { gsub(/&/, "\\&amp;", s); gsub(/</, "\\&lt;", s); return s }
function begin(p, pid, t, a, b) { on[p, pid] = 1; st[p, pid] = t; lo[p, pid] = a; hi[p, pid] = b }
function finish(p, pid, t) {                 # a block ends: keep it as one rectangle
    if (!on[p, pid]) return
    n++; rp[n] = p; rid[n] = pid; rs[n] = st[p, pid]; re[n] = t; ra[n] = lo[p, pid]; rb[n] = hi[p, pid]
    on[p, pid] = 0
}
FNR == 1 { panel++ }
$1 == "At" {
    t = $3; if (t > last) last = t
    if ($4 == "allocated") begin(panel, $9, t, $11, $13)
    else if ($4 == "freed") finish(panel, $9, t)
    else if ($4 == "moved") { finish(panel, $9, t); begin(panel, $9, t, $15, $17)
                              m++; mp[m] = panel; mt[m] = t }
    else if ($4 == "swapped" && $5 == "in") begin(panel, $10, t, $12, $14)
    else if ($4 == "swapped" && $5 == "out") finish(panel, $10, t)
}
END {
    split(ENVIRON["TITLES"], title, "\037")
    nc = split("#4e9bd9 #e08e45 #5cb377 #b07cd6 #d9626b #e3c14b #4fb8b8 #c98aa6 #8fa3bf #a3b84f #d07ab8 #7f8ce0", col, " ")
    W = 900; X = 64; PW = W - X - 24; PH = 230; H = panel * (PH + 82) + 6
    font = "font-family=\"-apple-system,Segoe UI,Helvetica,Arial,sans-serif\""
    printf "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %d %d\" role=\"img\" %s>\n", W, H, font
    printf "<title>Memory over time</title>\n<rect width=\"%d\" height=\"%d\" rx=\"8\" fill=\"#161b22\"/>\n", W, H
    for (p = 1; p <= panel; p++) {
        Y = (p - 1) * (PH + 82) + 42
        printf "<text x=\"%d\" y=\"%d\" fill=\"#e6edf3\" font-size=\"16\" font-weight=\"600\">%s</text>\n", X, Y - 14, esc(title[p])
        printf "<rect x=\"%d\" y=\"%d\" width=\"%d\" height=\"%d\" fill=\"#0d1117\" stroke=\"#30363d\"/>\n", X, Y, PW, PH
        for (a = 0; a <= 1024; a += 256)
            printf "<text x=\"%d\" y=\"%.1f\" fill=\"#9da7b3\" font-size=\"12\" text-anchor=\"end\">%d</text>\n", X - 8, Y + PH * a / 1024 + 4, a
        for (s = 0; s <= last; s += 5)
            printf "<text x=\"%.1f\" y=\"%d\" fill=\"#9da7b3\" font-size=\"12\" text-anchor=\"middle\">%d</text>\n", X + PW * s / last, Y + PH + 17, s
        for (i = 1; i <= n; i++) if (rp[i] == p) {
            x = X + PW * rs[i] / last; w = PW * (re[i] - rs[i]) / last
            y = Y + PH * ra[i] / 1024; h = PH * (rb[i] - ra[i] + 1) / 1024
            printf "<rect x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"%.1f\" fill=\"%s\" stroke=\"#0d1117\"/>\n", x, y, w, h, col[(rid[i] - 1) % nc + 1]
            if (w > 22 && h > 13)
                printf "<text x=\"%.1f\" y=\"%.1f\" fill=\"#0d1117\" font-size=\"13\" font-weight=\"600\" text-anchor=\"middle\">P%d</text>\n", x + w / 2, y + h / 2 + 5, rid[i]
        }
        for (i = 1; i <= m; i++) if (mp[i] == p && !((p, mt[i]) in drawn)) {
            drawn[p, mt[i]] = 1; x = X + PW * mt[i] / last
            printf "<line x1=\"%.1f\" x2=\"%.1f\" y1=\"%d\" y2=\"%d\" stroke=\"#fff\" stroke-dasharray=\"4 3\"/>\n", x, x, Y, Y + PH
        }
    }
    printf "<text x=\"%d\" y=\"%d\" fill=\"#9da7b3\" font-size=\"12\">x: simulated seconds   y: memory address (bytes)   dark: free memory%s</text>\n</svg>\n", X, H - 14, m ? "   dashed: compaction" : ""
}' "${args[@]}" > "$out" && echo "wrote $out"
