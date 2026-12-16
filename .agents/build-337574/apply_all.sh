#!/bin/sh
# Replays the whole retarget from the 337337 sources (agent material).  Run from the repository root on the retarget branch.
# Refuses on a dirty src/ or tools/; restores only the working files (never the index, so a plain commit is the retarget);
# every step's exit status is kept: nothing is piped into head or tail.
set -eu
A=C:/Users/sean/projects/elite-analysis
D=.agents/build-337574
# development as retargeted from: the last development commit whose src/ and tools/ hold build 337337 (the merge brought it in).
BASE=${BASE:-6f7b07d20cb82b503a6c539b4d2cd71f05288e6d}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT

for exe in "$A/EliteDangerous64-337337.exe" "$A/EliteDangerous64-337574.exe"; do
    [ -f "$exe" ] || { echo "missing $exe (restore it: analysis/AGENTS.md)" >&2; exit 1; }
done
git rev-parse --verify -q "$BASE^{commit}" >/dev/null || { echo "unknown base $BASE (git fetch origin)" >&2; exit 1; }
git diff --quiet HEAD -- src tools || { echo "src/ or tools/ differ from HEAD: commit or discard them first" >&2; exit 1; }

# run LABEL N COMMAND...: run, keep the output, show its last N lines, fail with the command's own status.
run() {
    label=$1; n=$2; shift 2
    if "$@" >"$T/out" 2>&1; then
        tail -n "$n" "$T/out"
    else
        rc=$?; cat "$T/out"; echo "FAILED ($rc): $label" >&2; exit "$rc"
    fi
}

git restore --source="$BASE" --worktree -- src tools
rm -f $D/retarget_applied.json
run "pins baseline" 1 python -B $D/pins.py --write-baseline
run "pins pre" 1 python -B $D/pins.py --mode pre --save-pre $D/pins_pre.json
run "retarget" 2 python -B $D/retarget.py --apply
run "pins apply-new" 1 python -B $D/pins.py --mode post --apply-new $D/pins_pre.json
run "hand edits" 1 python -B $D/hand_edits.py
run "signature table" 1 python tools/hook_signatures.py generate --exe $A/EliteDangerous64-337574.exe --rvas $D/sig_targets_337574.txt --out build/sig_337574.json --emit-cpp src/common/game_signatures.inc --build 337574
run "build_diff capture" 1 python tools/build_diff.py capture --exe $A/EliteDangerous64-337574.exe --out tools/build_diff_targets.json
python -B $D/pins.py --mode post >$D/pins_report.txt 2>&1 || { tail -n 40 $D/pins_report.txt; echo "FAILED: pins post" >&2; exit 1; }
grep SUMMARY $D/pins_report.txt
run "audit" 5 python tools/hook_signatures.py audit
