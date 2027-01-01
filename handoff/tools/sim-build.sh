#!/bin/bash
# sim-build.sh [watch] [generic]: the host simulators (Git Bash). Logs in handoff/out. Errors and warnings are printed.
R=$(cd "$(dirname "$0")/../.." && pwd -W); T=$R/handoff/tools; O=$R/handoff/out; mkdir -p $O; cd $R/tools/host
[ $# = 0 ] && set -- watch
for w in "$@"; do case $w in
watchx) python $T/mk.py . $O/mk-wp2.log B=build/${WP2:-wp2} MAIN_SRC=$R/tools/host/src/wp2_main.c TEST_MAIN= build/${WP2:-wp2}/figos-host.exe ;;
watch)
 W=${WP2:-wp2}   # (WP2=wp2x: another folder, while a window of the simulator holds the first)
 python $T/mk.py . $O/mk-wp2.log B=build/$W MAIN_SRC=$R/tools/host/src/wp2_main.c TEST_MAIN= build/$W/figos-host.exe
 python $T/mk.py . $O/mk-wp2de.log B=build/wp2de MAIN_SRC=$R/tools/host/src/wp2_main.c TEST_MAIN= SIZE_FLAGS="-DFIG_FRAME_HZ=30 -DGFX_HW_IMG565_SELFTEST -DGFX_HW_COV_SELFTEST ${DE_FLAGS}" build/wp2de/figos-host.exe ;;
generic) python $T/mk.py . $O/mk-gen.log B=build/os-test MAIN_SRC=src/os_test_main.c build/os-test/figos-host.exe ;;
esac; done
grep -hn "error\|warning:" $O/mk-*.log | sort -u | head -20
