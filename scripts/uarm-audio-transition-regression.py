#!/usr/bin/env python3
"""Exercise native Palm WAV playback across active save/restore, sleep and reset.

Uses a private supplied session and the Palm Toolchain. Output includes ROM/RAM,
guest databases and captured audio; keep it private. The input is preserved.
"""

import argparse
import array
import importlib.util
from pathlib import Path
import secrets
import statistics
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]


def load_script(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / "scripts" / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


device = load_script("uarm-device-regression")
power = load_script("uarm-power-regression")


def pcm(path, start=0):
    if not path.exists():
        return array.array("h")
    with path.open("rb") as stream:
        stream.seek(start)
        data = stream.read()
    result = array.array("h")
    result.frombytes(data[:len(data) // 4 * 4])
    return result[::2]


def wait_for_wave(emulator, start, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if sum(abs(v) > 1000 for v in pcm(emulator.audio_path, start)) >= 1024:
            return
        time.sleep(0.05)
    raise RuntimeError(f"native WAV did not produce PCM; see {emulator.log_path}")


def verify_wave(path, start, minimum_seconds=3):
    samples = pcm(path, start)
    active = [i for i, v in enumerate(samples) if abs(v) > 1000]
    if len(active) < minimum_seconds * 44100:
        raise RuntimeError(f"too little native PCM in {path}: {len(active)} active frames")
    # Snapshot compression can pause the main thread while SDL drains its
    # queue. Use the median cycle period so host underrun silence does not
    # count as part of the tone's period. Require enough total PCM above.
    crossings = [i for i in range(1, len(samples)) if samples[i - 1] <= 0 < samples[i]]
    periods = [b - a for a, b in zip(crossings, crossings[1:])]
    if len(periods) < minimum_seconds * 400:
        raise RuntimeError(f"too few native tone cycles in {path}")
    period = statistics.median(periods)
    frequency = 44100 / period
    if sum(abs(p - period) <= 4 for p in periods) < 0.8 * len(periods):
        raise RuntimeError(f"native PCM has inconsistent tone periods in {path}")
    if not 480 <= frequency <= 520:
        raise RuntimeError(f"native PCM frequency {frequency:.1f} Hz, expected 500 Hz")
    return {"active_frames": len(active), "frequency_hz": frequency}


def report(emulator, output, name, nonce, count):
    archive = output / (name + ".zip")
    response = emulator.send(f"db-export {device.quote(archive)}",
                             ("export written", "failed to initialize export"), timeout=30)
    if "export written" not in response:
        raise RuntimeError(f"native audio did not return to a launchable UI; see {emulator.log_path}")
    with zipfile.ZipFile(archive) as backup:
        pdb = backup.read("uARM Native Audio Results.pdb")
    if len(pdb) < 86 or struct.unpack_from(">H", pdb, 76)[0] != 1:
        raise RuntimeError("invalid native audio database")
    offset = struct.unpack_from(">I", pdb, 78)[0]
    data = pdb[offset:]
    if len(data) != 192 or data[:4] != b"CPA1":
        raise RuntimeError("invalid native audio report")
    actual_nonce, actual_count, phase, err, start, elapsed, rate = struct.unpack_from(">7I", data, 4)
    if (actual_nonce, actual_count, phase, err) != (nonce, count, 2, 0):
        raise RuntimeError(f"native playback report: nonce={actual_nonce}, count={actual_count}, phase={phase}, err={err}")
    if not rate or not 3 * rate <= elapsed <= 30 * rate:
        raise RuntimeError(f"unexpected synchronous playback duration: {elapsed}/{rate} ticks")
    return {"count": actual_count, "elapsed_ticks": elapsed, "ticks_per_second": rate}


def install(emulator, prc):
    response = emulator.send(f"install {device.quote(prc)}",
                             ("installation successful", "db installation not currently possible",
                              "db cannot is open"))
    if "installation successful" not in response:
        raise RuntimeError(f"probe installation blocked; see {emulator.log_path}")
    response = emulator.send('launch "uARM Device Probe"', ("launch successful", "launch failed"))
    if "launch successful" not in response:
        raise RuntimeError(f"probe launch blocked; see {emulator.log_path}")
    time.sleep(1)


def start_wave(emulator):
    start = emulator.audio_path.stat().st_size
    emulator.send("tap 160 160", "tap queued")
    wait_for_wave(emulator, start)
    return start


def reset_guest(emulator, args, output, name):
    emulator.process.stdin.write("reset\n")
    emulator.process.stdin.flush()
    time.sleep(15)
    power.wait_for_ready(emulator)
    emulator.send(f"screenshot {device.quote(output / (name + '.png'))}", "screenshot saved")
    for x, y in args.post_reset_tap or []:
        emulator.send(f"tap {x} {y}", "tap queued")
        time.sleep(1)
    if args.post_reset_tap:
        time.sleep(2)
        emulator.send(f"screenshot {device.quote(output / (name + '-ready.png'))}", "screenshot saved")


def close_emulator(emulator, output):
    if sys.exc_info()[0] is not None:
        try:
            stem = emulator.log_path.stem + "-failure"
            emulator.send(f"screenshot {device.quote(output / (stem + '.png'))}", "screenshot saved", timeout=5)
            emulator.send(f"save-session {device.quote(output / (stem + '.session'))}", "wrote session", timeout=10)
        except Exception as error:
            print(f"Could not capture failure state: {error}", flush=True)
    emulator.close()


def saved_sleep_mode(path):
    # Check the saved CPU/power state, not just whether the LCD went dark.
    # SessionFile5 v4 and these versioned chunks are defined in src/common
    # and uarm/{soc_generic_impl.h,pxa_PwrClk.cpp}. Reject other layouts.
    data = path.read_bytes()
    header = struct.unpack_from("<10I", data)
    if header[:2] != (0x19800819, 4) or sum(header[5:]) > 256 * 1024 * 1024:
        raise RuntimeError("unsupported session layout for sleep assertion")
    payload = zlib.decompress(data[40:])
    if len(payload) != sum(header[5:]):
        raise RuntimeError("invalid session payload")
    state = payload[sum(header[5:9]):]
    count = struct.unpack_from("<I", state)[0]
    cursor = 4 + 8 * count
    chunks = {}
    for index in range(count):
        kind, words = struct.unpack_from("<II", state, 4 + 8 * index)
        chunks[kind] = state[cursor:cursor + words * 4]
        cursor += words * 4
    soc, power_state = chunks[0x10], chunks[0xe0]
    power_version = struct.unpack_from("<I", power_state)[0]
    if struct.unpack_from("<I", soc)[0] != 2 or power_version not in (3, 4):
        raise RuntimeError("unsupported power-state chunk version")
    asleep = struct.unpack_from("<I", soc, 4)[0] & 1
    # Version 4 appends the source of the receiver-disable hold.
    mode = struct.unpack_from("<I", power_state, len(power_state) - (12 if power_version == 4 else 8))[0]
    if not asleep or mode not in (2, 3, 7):
        raise RuntimeError(f"display-off snapshot was not in a deep power mode: sleeping={asleep}, mode={mode}")
    return mode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", choices=("zire72", "tx"), required=True)
    parser.add_argument("--session", type=Path, required=True)
    parser.add_argument("--toolchain-root", type=Path, required=True)
    parser.add_argument("--binary", type=Path, default=ROOT / "src/uarm/cp-uarm")
    parser.add_argument("--initial-tap", type=int, nargs=2)
    parser.add_argument("--post-reset-tap", type=int, nargs=2, action="append",
                        help="repeat to complete a known post-reset dialog/setup sequence")
    parser.add_argument("--reset-first", action="store_true",
                        help="also boot the ROM afresh before the first playback")
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    output = args.output_dir or Path(tempfile.mkdtemp(prefix="uarm-native-audio-"))
    output.mkdir(parents=True, exist_ok=True, mode=0o700)
    output = output.resolve()
    print(f"Private output: {output}", flush=True)
    nonce = secrets.randbits(32)
    build = output / "probe"
    with (output / "build.log").open("w") as log:
        subprocess.run(["make", "-C", str(device.PROBE),
                        f"PALM_TOOLCHAIN_ROOT={args.toolchain_root.resolve()}", f"BUILD_DIR={build}",
                        f"CFLAGS_EXTRA=-DPROBE_NATIVE_AUDIO -DPROBE_NATIVE_AUDIO_NONCE={nonce}UL", "test"],
                       stdout=log, stderr=subprocess.STDOUT, check=True)
    prc = build / "DeviceProbe.prc"
    emulator = device.Emulator(args.binary.resolve(), args.device, args.session.resolve(), output, "initial")
    snapshot = output / "playing.session"
    try:
        time.sleep(3)
        if args.initial_tap:
            emulator.send(f"tap {args.initial_tap[0]} {args.initial_tap[1]}", "tap queued")
            time.sleep(3)
        power.wait_for_ready(emulator)
        if args.reset_first:
            reset_guest(emulator, args, output, "initial-reset")
        install(emulator, prc)
        start = start_wave(emulator)
        # Capture shortly after PCM starts, while the synchronous call is active.
        emulator.send(f"save-session {device.quote(snapshot)}", "wrote session")
        emulator.send(f"screenshot {device.quote(output / 'playing.png')}", "screenshot saved")
        time.sleep(5)
        result = report(emulator, output, "initial-results", nonce, 1)
        result.update(verify_wave(emulator.audio_path, start))
        print("initial WAV and active snapshot:", result, flush=True)
    finally:
        close_emulator(emulator, output)

    emulator = device.Emulator(args.binary.resolve(), args.device, snapshot, output, "restored")
    try:
        time.sleep(6)
        result = report(emulator, output, "restored-results", nonce, 1)
        result.update(verify_wave(emulator.audio_path, 0, minimum_seconds=2))
        print("active native WAV restored:", result, flush=True)

        start = start_wave(emulator)
        power_request_time = time.monotonic()
        emulator.send("press-power", "power button queued")
        power.wait_for_display(emulator, "off")
        print(f"power request to display off: {time.monotonic() - power_request_time:.2f} seconds (ROM may defer until WAV completes)", flush=True)
        time.sleep(1)
        sleeping = output / "sleeping.session"
        emulator.send(f"save-session {device.quote(sleeping)}", "wrote session")
        print("saved deep power mode:", saved_sleep_mode(sleeping), flush=True)
        emulator.send("press-power", "power button queued")
        power.wait_for_display(emulator, "on")
        time.sleep(6)
        report(emulator, output, "wake-results", nonce, 2)
        start = start_wave(emulator)
        time.sleep(5)
        result = report(emulator, output, "after-wake-results", nonce, 3)
        result.update(verify_wave(emulator.audio_path, start))
        print("sleep/wake and subsequent WAV:", result, flush=True)
    finally:
        close_emulator(emulator, output)

    emulator = device.Emulator(args.binary.resolve(), args.device, sleeping, output, "sleep-restored")
    try:
        time.sleep(3)
        power.wait_for_display(emulator, "off")
        emulator.send("press-power", "power button queued")
        power.wait_for_display(emulator, "on")
        time.sleep(6)
        report(emulator, output, "sleep-restored-results", nonce, 2)
        start = start_wave(emulator)
        time.sleep(5)
        result = report(emulator, output, "after-sleep-restore-results", nonce, 3)
        result.update(verify_wave(emulator.audio_path, start))
        print("sleep snapshot restored and subsequent WAV:", result, flush=True)

        start_wave(emulator)
        reset_guest(emulator, args, output, "after-reset")
        install(emulator, prc)
        start = start_wave(emulator)
        time.sleep(5)
        result = report(emulator, output, "after-reset-results", nonce, 1)
        result.update(verify_wave(emulator.audio_path, start))
        print("reset during WAV and subsequent WAV:", result, flush=True)
    finally:
        close_emulator(emulator, output)
    emulator = device.Emulator(args.binary.resolve(), args.device, args.session.resolve(),
                               output, "host-muted", audio=False)
    try:
        time.sleep(3)
        if args.initial_tap:
            emulator.send(f"tap {args.initial_tap[0]} {args.initial_tap[1]}", "tap queued")
            time.sleep(3)
        power.wait_for_ready(emulator)
        if args.reset_first:
            reset_guest(emulator, args, output, "muted-reset")
        install(emulator, prc)
        emulator.send("tap 160 160", "tap queued")
        time.sleep(6)
        result = report(emulator, output, "host-muted-results", nonce, 1)
        if result["elapsed_ticks"] > 6 * result["ticks_per_second"]:
            raise RuntimeError("host mute slowed the guest codec clock")
        if emulator.audio_path.exists() and emulator.audio_path.stat().st_size:
            raise RuntimeError("host-muted playback produced host PCM")
        print("host-muted native WAV:", result, flush=True)
    finally:
        close_emulator(emulator, output)
    print("PASS: active WAV restore and native playback after Sleep/wake, reset and host mute")


if __name__ == "__main__":
    main()
