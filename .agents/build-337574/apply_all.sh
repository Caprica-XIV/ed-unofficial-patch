#!/bin/sh
# Replays the whole retarget from a clean src/ and tools/ (agent material).  Run from the repository root.
set -e
A=C:/Users/sean/projects/elite-analysis
git checkout 1912dea2 -- src tools   # the last commit before the retarget (run on the retarget branch: this puts src and tools back to build 337337)
rm -f .agents/build-337574/retarget_applied.json
python -B .agents/build-337574/retarget.py --apply | head -2
python -B .agents/build-337574/pins.py --mode post --apply-new .agents/build-337574/pins_pre.json | tail -1
python -B .agents/build-337574/hand_edits.py
python tools/hook_signatures.py generate --exe $A/EliteDangerous64-337574.exe --rvas .agents/build-337574/sig_targets_337574.txt --out build/sig_337574.json --emit-cpp src/common/game_signatures.inc --build 337574 | tail -1
python tools/build_diff.py capture --exe $A/EliteDangerous64-337574.exe --out tools/build_diff_targets.json | tail -1
python -B .agents/build-337574/pins.py --mode post > .agents/build-337574/pins_report.txt 2>&1 || true
grep SUMMARY .agents/build-337574/pins_report.txt
python tools/hook_signatures.py audit 2>&1 | tail -5 | cut -c1-230
