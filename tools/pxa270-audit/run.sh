#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
build_dir="${TMPDIR:-/tmp}/cloudpilot-pxa270-audit"
mkdir -p "$build_dir"

# Build the same objects and sanitizers as the normal uARM tests.
make -C "$root/src/uarm" test/test
objects=()
while IFS= read -r object; do objects+=("$object"); done < <(
    find "$root/src/uarm/.build-test" -name '*.o' ! -path '*/test/*' ! -name 'pxa270_WMMX.o'
)
includes=(-I "$root/src/uarm/uarm" -I "$root/src/uarm" -I "$root/src/common" \
          -I "$root/src/common/zip" -I "$root/src/argparse")
compiler="${CXX:-clang++}"
"$compiler" -std=gnu++17 -fsanitize=address,undefined "${includes[@]}" \
    "$root/tools/pxa270-audit/cpu_probe.cpp" \
    "${objects[@]}" "$root/src/common/libcommon.a" -lcurl -o "$build_dir/cpu-probe"

if [ "$(uname -s)" = Darwin ]; then
    dead_strip=-Wl,-dead_strip
else
    dead_strip=-Wl,--gc-sections
fi
"$compiler" -std=gnu++17 -ffunction-sections -fdata-sections "$dead_strip" \
    "${includes[@]}" "$root/tools/pxa270-audit/timer_probe.cpp" -o "$build_dir/timer-probe"

export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}"
"$build_dir/cpu-probe"
"$build_dir/timer-probe"

if [ "${1:-}" = --hazards ]; then
    # These operations originally aborted or hung. Keep isolating them while
    # repairs are in progress, and inspect successful exits for guest behavior.
    python3 - "$build_dir" <<'PY'
import os
import subprocess
import sys

build_dir = sys.argv[1]
for executable, scenario in (("cpu-probe", "fault"), ("cpu-probe", "dma"),
                             ("cpu-probe", "uart"), ("timer-probe", "watchdog"),
                             ("timer-probe", "usb")):
    try:
        result = subprocess.run([os.path.join(build_dir, executable), scenario],
                                text=True, capture_output=True, timeout=3)
        print(f"{scenario}: exit {result.returncode}")
        lines = result.stderr.splitlines()
        if lines:
            print("\n".join(lines[:8]))
    except subprocess.TimeoutExpired:
        print(f"{scenario}: timed out after 3 seconds")
PY
fi
