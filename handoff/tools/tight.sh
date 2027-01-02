#!/bin/bash
# tight.sh TAG: how lists scroll with as little memory as a watch has: rows drawn on the way, rows with no memory (Git Bash)
cd "$(dirname "$0")/../.."
for k in 4270 900 700 500 300; do (FIGOS_HOST_FREE_KB=$k FLAGS="--moves -v" T=-t$1$k bash handoff/tools/sim-run.sh wp2de handoff/tools/scn/tight.scn >/dev/null; echo "-- $k KB free"; grep -a "scrolled\|can't read" handoff/out/wp2de-t$1$k/tight.log | sed 's/.*scrolled//') > /tmp/tight-$k.txt & done; wait
for k in 4270 900 700 500 300; do cat /tmp/tight-$k.txt; done
