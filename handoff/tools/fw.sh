# fw.sh 0x1002E: the firmware, in MSYS2's bash (Git Bash's fails). From Git Bash:
#   MSYSTEM=CLANG64 /c/msys64/usr/bin/bash handoff/tools/fw.sh 0x1002E
[ -n "$1" ] || { echo "fw.sh VERSION (one higher than the last)"; exit 1; }
R=$(cd "$(dirname "$0")/../.." && pwd); export USERPROFILE="${USERPROFILE:-C:\\Users\\$USER}"; mkdir -p "$R/handoff/out/tmp"
export PATH="/clang64/bin:/usr/bin:/c/Program Files/Git/cmd:/c/Windows/System32:/c/Windows" CARGO_NET_OFFLINE=true UV_OFFLINE=1
export TMP="$(cygpath -m "$R/handoff/out/tmp")"; export TEMP=$TMP TMPDIR=$TMP
cd "$R" && bash boards/wp2/firmware/build --ota --version-code "$1" || exit 1
D=boards/wp2/firmware/target; mkdir -p $D/$1/send
for f in S.pkg app-wp2.bin figos-fonts.bin figos.bin fw-wp2.bin wp2-stub.bin; do cp $D/$f $D/$1/; done
W=$(grep -a -o "build 0x[0-9a-fA-F]*/[0-9-]*" $D/figos.bin | head -1 | sed "s,.*/,,")   # when it was built, as Settings > About says it
cp $D/fw-wp2.bin $D/$1/send/VeloOS-$1-$W.bin; ls -la $D/$1/send
