#!/usr/bin/env bash

set -euo pipefail

usage() {
    echo "usage: $0 <zire72|tx> <session> [sd-image]" >&2
    echo "set SMOKE_OUTPUT_DIR to choose where logs and screenshots are written" >&2
    exit 2
}

[[ $# -ge 2 && $# -le 3 ]] || usage

device=$1
session=$2
card=${3:-}

case "$device" in
    zire72)
        browser="WebProV"
        browser_url_x=140
        browser_url="http://example.com"
        card_info="Card Info"
        ;;
    tx)
        browser="Blazer"
        browser_url_x=135
        browser_url="example.com"
        card_info="CardInfo-cinf"
        ;;
    *)
        usage
        ;;
esac

[[ -r "$session" ]] || {
    echo "session is not readable: $session" >&2
    exit 2
}
[[ -z "$card" || -r "$card" ]] || {
    echo "SD image is not readable: $card" >&2
    exit 2
}

script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
repo_dir=$(cd "$script_dir/.." && pwd)
emulator=${UARM_EMULATOR:-"$repo_dir/src/uarm/cp-uarm"}
[[ -x "$emulator" ]] || {
    echo "cp-uarm is not executable: $emulator" >&2
    echo "build it with: make -C \"$repo_dir/src/uarm\" bin" >&2
    exit 2
}

timestamp=$(date +%Y%m%d-%H%M%S)
output_dir=${SMOKE_OUTPUT_DIR:-"$repo_dir/.smoke/uarm-$device-$timestamp"}
mkdir -p "$output_dir"
output_dir=$(cd "$output_dir" && pwd)

runtime_dir=$(mktemp -d "${TMPDIR:-/tmp}/uarm-smoke.XXXXXX")
input_fifo="$runtime_dir/input"
mkfifo "$input_fifo"

emulator_pid=
cleanup() {
    exec 3>&- 2>/dev/null || true
    if [[ -n "$emulator_pid" ]] && kill -0 "$emulator_pid" 2>/dev/null; then
        kill "$emulator_pid" 2>/dev/null || true
        wait "$emulator_pid" 2>/dev/null || true
    fi
    rm -rf "$runtime_dir"
}
trap cleanup EXIT INT TERM

arguments=(--device "$device" --small-window --net-native --trace-netlib)
if [[ -n "$card" ]]; then
    arguments+=(--sd "$card")
fi
arguments+=("$session")

"$emulator" "${arguments[@]}" <"$input_fifo" >"$output_dir/emulator.log" 2>&1 &
emulator_pid=$!
exec 3>"$input_fifo"

send() {
    local command=$1
    local delay=${2:-1}
    printf '%s\n' "$command" >&3
    sleep "$delay"
    if ! kill -0 "$emulator_pid" 2>/dev/null; then
        echo "emulator stopped while running: $command" >&2
        return 1
    fi
}

wait_for_exit() {
    for _ in {1..100}; do
        kill -0 "$emulator_pid" 2>/dev/null || break
        sleep 0.1
    done
    if kill -0 "$emulator_pid" 2>/dev/null; then
        echo "emulator did not quit after the smoke test" >&2
        return 1
    fi
    wait "$emulator_pid"
    emulator_pid=
}

send "automation-status" 2
send "screenshot $output_dir/01-start.png"

send "launch $browser" 3
if [[ "$device" == "tx" ]]; then
    send "tap 50 293" 2
fi
send "tap $browser_url_x 44" 1
send "type-text $browser_url" 3
send "tap 303 43" 6
send "screenshot $output_dir/02-browser.png"

send "tap 35 345" 4
if [[ -n "$card" ]]; then
    send "launch \"$card_info\"" 3
    send "screenshot $output_dir/03-card-info.png"
    send "tap 35 345" 4
fi

if [[ "$device" == "zire72" ]]; then
    send "launch Capture-Kcpt" 4
    send "screenshot $output_dir/04-camera-preview.png"
    send "tap 255 282" 6
    send "screenshot $output_dir/05-camera-capture.png"
    send "tap 35 345" 2
fi

roundtrip_session="$output_dir/roundtrip.session"
if [[ -n "$card" ]]; then
    send "save-session $roundtrip_session $output_dir/roundtrip.img" 3
else
    send "save-session $roundtrip_session" 3
fi
send "automation-status" 1
printf 'quit\n' >&3
exec 3>&-
wait_for_exit

restore_arguments=(--device "$device" --small-window --net-native)
if [[ -n "$card" ]]; then
    restore_arguments+=(--sd "$output_dir/roundtrip.img")
fi
restore_arguments+=("$roundtrip_session")

"$emulator" "${restore_arguments[@]}" <"$input_fifo" >"$output_dir/restore.log" 2>&1 &
emulator_pid=$!
exec 3>"$input_fifo"
send "automation-status" 2
send "screenshot $output_dir/06-roundtrip.png"
printf 'quit\n' >&3
exec 3>&-
wait_for_exit

if grep -Eq \
    "failed to restore savestate|failed to remount SD card|could not locate Net.lib|launch failed" \
    "$output_dir/emulator.log" "$output_dir/restore.log"; then
    echo "smoke test found a startup or restore failure" >&2
    exit 1
fi
grep -q "native NetLib redirection enabled" "$output_dir/emulator.log" || {
    echo "native NetLib was not enabled" >&2
    exit 1
}
grep -Eq "get-host-by-name|GetHostByName" "$output_dir/emulator.log" || {
    echo "the browser did not attempt DNS resolution" >&2
    exit 1
}
grep -q "automation ready" "$output_dir/emulator.log" || {
    echo "Palm OS automation did not become ready" >&2
    exit 1
}
[[ -s "$roundtrip_session" ]]
[[ -s "$output_dir/01-start.png" ]]
[[ -s "$output_dir/02-browser.png" ]]
[[ -s "$output_dir/06-roundtrip.png" ]]
if [[ -n "$card" ]]; then
    [[ -s "$output_dir/03-card-info.png" ]]
    [[ -s "$output_dir/roundtrip.img" ]]
fi
if [[ "$device" == "zire72" ]]; then
    [[ -s "$output_dir/04-camera-preview.png" ]]
    [[ -s "$output_dir/05-camera-capture.png" ]]
fi

echo "uARM $device smoke test passed"
echo "artifacts: $output_dir"
