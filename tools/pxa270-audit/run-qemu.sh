#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
build_dir="${TMPDIR:-/tmp}/cloudpilot-pxa270-audit"
mkdir -p "$build_dir"
compiler="${ARM_CC:-arm-none-eabi-gcc}"
qemu="${QEMU_PXA:-qemu-system-arm}"
"$compiler" -march=armv5te -marm -nostdlib -Wl,-Ttext=0x10000 -Wl,-e,_start \
    "$root/tools/pxa270-audit/qemu_adcs.S" -o "$build_dir/qemu-adcs.elf"
"$compiler" -march=iwmmxt -marm -O2 -nostdlib -Wl,-Ttext=0x10000 -Wl,-e,_start \
    "$root/tools/pxa270-audit/qemu_wmmx_guest.S" \
    "$root/tools/pxa270-audit/qemu_wmmx_guest.c" -o "$build_dir/qemu-wmmx.elf"
"$qemu" -M integratorcp -cpu pxa270-c0 -kernel "$build_dir/qemu-adcs.elf" -semihosting -nographic
printf '%s\n' 'WOR, WADD.b, WADD.bus (four hex words per case):'
"$qemu" -M integratorcp -cpu pxa270-c0 -kernel "$build_dir/qemu-wmmx.elf" -semihosting -nographic
