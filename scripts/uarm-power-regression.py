#!/usr/bin/env python3
"""Test physical power-off and wake using a private Palm ROM-backed session.

The input session is not modified. The output directory contains a complete
sleeping session and must be kept private. Optionally reset the guest before
testing to verify the ROM's normal keypad initialization.
"""

import argparse
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location(
    "uarm_device_regression", ROOT / "scripts/uarm-device-regression.py"
)
device_test = importlib.util.module_from_spec(spec)
spec.loader.exec_module(device_test)


def wait_for_ready(emulator, timeout=90):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = emulator.send("automation-status", ("automation ready", "automation busy"))
        if "automation ready" in result:
            return
        time.sleep(0.5)
    raise RuntimeError(f"guest did not become ready; see {emulator.log_path}")


def wait_for_display(emulator, desired, timeout=60):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = emulator.send("display-status", ("display on", "display off"))
        if f"display {desired}" in result:
            return
        time.sleep(0.5)
    raise RuntimeError(f"display did not turn {desired}; see {emulator.log_path}")


def install_and_launch_probe(emulator):
    path = device_test.quote(device_test.PROBE / "build/DeviceProbe.prc")
    for _ in range(10):
        result = emulator.send(f"install {path}",
                               ("installation successful", "db installation not currently possible"))
        if "installation successful" in result:
            break
        time.sleep(2)
    else:
        raise RuntimeError(f"probe installation never became ready; see {emulator.log_path}")
    result = emulator.send('launch "uARM Device Probe"', ("launch successful", "launch failed"))
    if "launch successful" not in result:
        raise RuntimeError(f"probe launch failed; see {emulator.log_path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", choices=("zire72", "tx"), required=True)
    parser.add_argument("--session", type=Path, required=True)
    parser.add_argument("--toolchain-root", type=Path, required=True)
    parser.add_argument("--emulator", type=Path, default=ROOT / "src/uarm/cp-uarm")
    parser.add_argument("--initial-tap", nargs=2, type=int, metavar=("X", "Y"))
    parser.add_argument("--reset", action="store_true", help="reset the guest before testing")
    parser.add_argument("--output-dir", type=Path,
                        help="private directory for logs and a sleeping session")
    args = parser.parse_args()
    session = args.session.resolve(strict=True)
    binary = args.emulator.resolve(strict=True)
    output = (args.output_dir.resolve() if args.output_dir else
              Path(tempfile.mkdtemp(prefix="uarm-power-test-")))
    output.mkdir(mode=0o700, parents=True, exist_ok=True)
    print(f"Private test artifacts: {output}", flush=True)
    subprocess.run(["make", "-C", str(device_test.PROBE),
                    f"PALM_TOOLCHAIN_ROOT={args.toolchain_root.resolve()}", "test"], check=True)

    emulator = device_test.Emulator(binary, args.device, session, output, "power", audio=False)
    try:
        time.sleep(3)
        if args.initial_tap:
            emulator.send(f"tap {args.initial_tap[0]} {args.initial_tap[1]}", "tap queued")
            time.sleep(4)
        wait_for_ready(emulator)
        if args.reset:
            # The native reset command intentionally has no completion message.
            emulator.process.stdin.write("reset\n")
            emulator.process.stdin.flush()
            time.sleep(15)
            wait_for_ready(emulator)
        wait_for_display(emulator, "on")
        emulator.send("press-power", "power button queued")
        wait_for_display(emulator, "off")
        time.sleep(3)  # release the first press before saving and waking
        snapshot = output / "asleep.session"
        emulator.send(f"save-session {device_test.quote(snapshot)}", "wrote session", timeout=90)
        emulator.send("press-power", "power button queued")
        wait_for_display(emulator, "on")
        time.sleep(4)
        wait_for_ready(emulator)
        install_and_launch_probe(emulator)
    finally:
        emulator.close()

    restored = device_test.Emulator(binary, args.device, snapshot, output, "restored", audio=False)
    try:
        time.sleep(4)
        wait_for_display(restored, "off")
        restored.send("press-power", "power button queued")
        wait_for_display(restored, "on")
        time.sleep(4)
        wait_for_ready(restored)
        install_and_launch_probe(restored)
    finally:
        restored.close()
    print(f"{args.device}: physical power-off, wake, app launch and sleeping-session restore passed")


if __name__ == "__main__":
    main()
