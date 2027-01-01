#!/bin/bash
# sim-run.sh BUILD SCN…|LIST: scenarios, 8 (or JOBS) at a time (Git Bash). BUILD: wp2, wp2de (the watch) or os-test (generic).
# FLAGS=--moves | --whole ; T=-name names the output. Pictures: handoff/out/BUILD$T/SCENARIO/contact.png, log beside it.
export PATH=/c/msys64/clang64/bin:$PATH FIGOS_HOST_TIMING=warn
R=$(cd "$(dirname "$0")/../.." && pwd -W); B=$1; shift; A=()
for a in "$@"; do case $a in *.list) while read -r l; do [ -n "$l" ] && A+=("$l"); done < "$a";; *) A+=("$a");; esac; done
cd $R; for i in "${!A[@]}"; do [ -f "${A[$i]}" ] || { echo "no ${A[$i]}"; exit 1; }; A[$i]=$(realpath "${A[$i]}" | xargs cygpath -m); done
cd $R/tools/host; P="--profile $R/tools/figos/profiles/cmf-watch-pro-2.json"; [ $B = os-test ] && P=
one() { local a=$1 n al= d; n=$(echo $a | sed "s|.*/handoff/tools/scn/||; s|.*apps/||; s|.*host/scenarios/||; s|/scenarios/|-|; s|/|-|g; s|\.scn||")
 d=$(dirname $(dirname $a)); [ -f $d/allow.txt ] && al="--allow $d/allow.txt"; local O=$R/handoff/out/$B$T/$n; rm -rf $O; mkdir -p $O
 timeout 110 build/$B/figos-host.exe run $a --out $O --check $FLAGS $al --contact $O/contact.png $P > $O.log 2>&1
 echo "== $n exit $?"; grep -aE "FAIL|ESP_LOGE|^E \(|ERROR|budget.*over|err " $O.log | cut -c1-220 | head -${MAXL:-4}; }
for a in "${A[@]}"; do while [ $(jobs -rp | wc -l) -ge ${JOBS:-8} ]; do wait -n; done; one $a & done; wait
