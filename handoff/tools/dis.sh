# dis.sh 0xSTART 0xEND: Thumb disassembly of the stock app image (read only; for finding addresses)
R=$(cd "$(dirname "$0")/../.." && pwd); APP=$R/../cmf-watch-utils/dumps/binaries/app/app_073.bin
/c/msys64/clang64/bin/arm-none-eabi-objdump -D -b binary -marm -Mforce-thumb --adjust-vma=0x10000000 --start-address=$1 --stop-address=$2 "$APP" | tail -n +8 | cut -f1,3-
