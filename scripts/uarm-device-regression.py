#!/usr/bin/env python3
"""Exercise Palm OS sound and pen input on a user-supplied uARM session.

Requires the native emulator, SDL's disk audio driver, and a Palm Toolchain.
The input session is not overwritten. The output directory contains a session
snapshot and exported databases and must be kept private.
"""

import argparse
import array
import collections
import io
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time
import wave
import zipfile


ROOT = Path(__file__).resolve().parents[1]
PROBE = ROOT / "src/uarm/test/device_probe"


def quote(value):
    return '"' + str(value).replace('\\', '\\\\').replace('"', '\\"') + '"'


class Emulator:
    def __init__(self, binary, device, session, output, suffix, audio=True):
        self.log_path = output / f"{suffix}.log"
        self.audio_path = output / f"{suffix}.raw"
        # An output directory may be reused; do not mistake a previous audio
        # capture for output produced by this run, especially with host mute.
        self.audio_path.unlink(missing_ok=True)
        self.log = self.log_path.open("w", encoding="utf-8")
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="disk",
                   SDL_DISKAUDIOFILE=str(self.audio_path))
        command = [str(binary), "--device", device, "--small-window"]
        if not audio:
            command.append("--no-sound")
        self.process = subprocess.Popen(
            command + [str(session)],
            stdin=subprocess.PIPE, stdout=self.log, stderr=subprocess.STDOUT,
            text=True, env=env,
        )

    def wait_for(self, marker, offset=0, timeout=60):
        markers = (marker,) if isinstance(marker, str) else marker
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.log_path.exists():
                with self.log_path.open(encoding="utf-8", errors="replace") as stream:
                    stream.seek(offset)
                    text = stream.read()
                if any(item in text for item in markers):
                    return text
            if self.process.poll() is not None:
                raise RuntimeError(f"emulator exited while waiting for {marker!r}; see {self.log_path}")
            time.sleep(0.1)
        raise RuntimeError(f"timed out waiting for {marker!r}; see {self.log_path}")

    def send(self, command, marker, timeout=60):
        offset = self.log_path.stat().st_size
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()
        return self.wait_for(marker, offset, timeout)

    def close(self):
        if self.process.poll() is None:
            self.process.stdin.write("quit\n")
            self.process.stdin.flush()
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.log.close()


def read_report(archive):
    with zipfile.ZipFile(archive) as backup:
        names = [name for name in backup.namelist() if name.startswith("uARM Probe Results.")]
        if len(names) != 1:
            raise AssertionError(f"probe report missing in {archive}: {names}")
        data = backup.read(names[0])
    if len(data) < 88 or struct.unpack_from(">H", data, 76)[0] != 1:
        raise AssertionError("probe report is not a one-record Palm database")
    record_offset = struct.unpack_from(">I", data, 78)[0]
    report = data[record_offset:record_offset + 192]
    if len(report) != 192 or report[:4] != b"CPR1":
        raise AssertionError("invalid probe report")
    values = struct.unpack_from(">9I", report, 4)
    ticks, muted, alarm, system, alarm_volume, restored_system, restored_alarm, old_system, old_alarm = values
    if not ticks or muted > max(2, ticks // 20):
        raise AssertionError(f"muted alarm blocked for {muted} ticks, rate {ticks}")
    expected = (ticks * 1860 + 999) // 1000
    if alarm < expected or alarm > expected + max(5, ticks // 4):
        raise AssertionError(f"alarm took {alarm} ticks; expected about {expected}")
    if (system, alarm_volume) != (64, 32):
        raise AssertionError(f"preferences were not applied: {system}, {alarm_volume}")
    if (restored_system, restored_alarm) != (old_system, old_alarm):
        raise AssertionError("probe did not restore the original preferences")
    strokes = struct.unpack_from(">H", report, 40)[0]
    midi_error = struct.unpack_from(">H", report, 42)[0]
    midi_ticks = struct.unpack_from(">I", report, 44)[0]
    if midi_error or not ticks - max(2, ticks // 20) <= midi_ticks <= ticks + max(5, ticks // 4):
        raise AssertionError(f"MIDI playback failed or had incorrect timing: {midi_error}, {midi_ticks}")
    scheduled_error, triggered, displayed, scheduled_ticks, before, after = struct.unpack_from(
        ">6I", report, 128)
    if (scheduled_error or triggered != 1 or displayed != 1 or
            not expected <= scheduled_ticks <= expected + max(5, ticks // 4) or before != after):
        raise AssertionError(f"scheduled alarm failed: {scheduled_error}, {triggered}, "
                             f"{displayed}, {scheduled_ticks}, preferences {before}/{after}")
    if strokes > 8:
        raise AssertionError(f"invalid stroke count {strokes}")
    return ticks, [struct.unpack_from(">hhhhH", report, 48 + 10 * i) +
                   struct.unpack_from(">hh", report, 160 + 4 * i) for i in range(strokes)]


def read_wave_resources(archive):
    with zipfile.ZipFile(archive) as backup:
        names = [name for name in backup.namelist() if name.startswith("uARM Probe Waves.")]
        if len(names) != 1:
            raise AssertionError(f"ROM sound export missing in {archive}: {names}")
        data = backup.read(names[0])
    if len(data) < 78:
        raise AssertionError("invalid ROM sound export")
    count = struct.unpack_from(">H", data, 76)[0]
    if count != 7 or len(data) < 78 + 8 * count:
        raise AssertionError(f"expected seven sound resources, got {count}")
    offsets = [struct.unpack_from(">I", data, 78 + 8 * i)[0] for i in range(count)] + [len(data)]
    result = {}
    for start, end in zip(offsets, offsets[1:]):
        if start > end or end > len(data) or end - start < 6:
            raise AssertionError("invalid ROM sound record")
        sound, length = struct.unpack_from(">HI", data, start)
        if sound not in range(1, 8) or sound in result or length != end - start - 6:
            raise AssertionError("invalid ROM sound record header")
        result[sound] = data[start + 6:end]
    return result


def trunc_div(value, divisor):
    return value // divisor if value >= 0 else -((-value) // divisor)


def render_wave(resource, volume):
    with wave.open(io.BytesIO(resource), "rb") as source:
        channels, width, rate, frames = (source.getnchannels(), source.getsampwidth(),
                                         source.getframerate(), source.getnframes())
        raw = source.readframes(frames)
    if channels not in (1, 2) or width not in (1, 2) or not frames:
        raise AssertionError("unsupported ROM sound format")
    if width == 1:
        values = [(value - 128) * 256 for value in raw]
    else:
        values = [item[0] for item in struct.iter_unpack("<h", raw)]
    rendered = array.array("h")
    index = phase = 0
    while index < frames:
        next_index = min(index + 1, frames - 1)
        for channel in (0, channels - 1):
            a = values[index * channels + channel]
            b = values[next_index * channels + channel]
            sample = trunc_div(a * (44100 - phase) + b * phase, 44100)
            rendered.append(trunc_div(sample * volume, 64))
        phase += rate
        index += phase // 44100
        phase %= 44100
    if os.sys.byteorder != "little":
        rendered.byteswap()
    return rendered.tobytes()


def samples(path, start=0):
    raw = path.read_bytes()[start:]
    raw = raw[:len(raw) - len(raw) % 4]
    result = array.array("h")
    result.frombytes(raw)
    if os.sys.byteorder != "little":
        result.byteswap()
    return result


def verify_audio(path, start, resources):
    audio = samples(path, start)
    if len(audio) < 44100 * 2 * 5:
        raise AssertionError("audio capture is too short")
    # The probe waits a second, plays a muted click, then waits another second.
    # Exclude the initial buffering margin when checking that mute was honored.
    muted_window = audio[44100:44100 * 3]
    if any(muted_window):
        raise AssertionError("the system-muted interval contained audible samples")
    captured = path.read_bytes()[start:]
    offset = 0
    for sound, volume in ((7, 16), (7, 64), (1, 64), (2, 64), (3, 64), (4, 64), (6, 64)):
        if not resources.get(sound):
            raise AssertionError(f"ROM sound {sound} is missing; cannot compare its waveform")
        expected = render_wave(resources[sound], volume)
        frames = len(expected) // 4
        length = min(256, frames)
        starts = sorted({0, frames // 3, frames * 2 // 3, frames - length})
        for frame in starts:
            piece = expected[frame * 4:(frame + length) * 4]
            found = captured.find(piece, offset)
            if found < 0:
                raise AssertionError(f"captured sound {sound} at volume {volume} differs from the ROM")
            offset = found + len(piece)
    counts = collections.Counter(audio)
    if counts[3000] + counts[-3000] < 100000:
        raise AssertionError("the half-volume alarm did not play to completion")
    if counts[1500] + counts[-1500] < 60000:
        raise AssertionError("the MIDI melody did not produce the expected tones")
    # In stereo samples, a half-wave at 440 Hz is about 100 samples and one
    # at 659 Hz is about 67. Check both notes, not just that audio is present.
    half_waves = collections.Counter()
    previous, run = 0, 0
    for sample in audio:
        if sample in (-1500, 1500) and sample == previous:
            run += 1
        else:
            if previous in (-1500, 1500):
                half_waves[run] += 1
            previous, run = sample, 1
    if (sum(half_waves[n] for n in range(98, 103)) < 100 or
            sum(half_waves[n] for n in range(64, 71)) < 100):
        raise AssertionError("the MIDI melody did not contain both expected pitches")


def wait_for_alarm(emulator, start, timeout=30):
    # The two target ROMs use the Palm tone fallback for sndAlarm. Detect its
    # sustained half-volume samples rather than relying on host startup speed.
    offset = start
    run = 0
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        audio = samples(emulator.audio_path, offset)
        offset += len(audio) * audio.itemsize
        for sample in audio:
            run = run + 1 if abs(sample) == 3000 else 0
            if run >= 1000:
                return
        if emulator.process.poll() is not None:
            raise RuntimeError(f"emulator exited before the alarm; see {emulator.log_path}")
        time.sleep(0.1)
    raise RuntimeError(f"timed out waiting for the alarm; see {emulator.log_path}")


def wait_for_scheduled_alarm(emulator, start, timeout=30):
    # The scheduled alarm follows the long half-volume MIDI melody.
    offset = start
    midi_samples = 0
    alarm_samples = 0
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        audio = samples(emulator.audio_path, offset)
        offset += len(audio) * audio.itemsize
        for sample in audio:
            if midi_samples < 60000:
                if abs(sample) == 1500:
                    midi_samples += 1
            elif abs(sample) == 3000:
                alarm_samples += 1
                if alarm_samples >= 1000:
                    return
        if emulator.process.poll() is not None:
            raise RuntimeError(f"emulator exited before the scheduled alarm; see {emulator.log_path}")
        time.sleep(0.1)
    raise RuntimeError(f"timed out waiting for the scheduled alarm; see {emulator.log_path}")


def wait_for_rom_sound(emulator, start, timeout=10):
    # The probe starts a ROM sound in response to the first tap. Wait until
    # that PCM reaches the output before delivering the next tap.
    offset = start
    non_tone_samples = 0
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        audio = samples(emulator.audio_path, offset)
        offset += len(audio) * audio.itemsize
        non_tone_samples += sum(1 for sample in audio if sample and abs(sample) not in (1500, 3000))
        if non_tone_samples >= 100:
            return
        if emulator.process.poll() is not None:
            raise RuntimeError(f"emulator exited before the ROM sound; see {emulator.log_path}")
        time.sleep(0.05)
    raise RuntimeError(f"timed out waiting for the ROM sound; see {emulator.log_path}")


def near(actual, expected, tolerance=10):
    return abs(actual - expected) <= tolerance


def verify_strokes(strokes, device):
    if len(strokes) < 6:
        raise AssertionError(f"expected three taps and three drags, received {strokes}")
    for actual, expected in zip(strokes[:3], ((25, 50), (10, 40), (150, 125))):
        if not (near(actual[0], expected[0], 2) and near(actual[1], expected[1], 2)
                and near(actual[2], expected[0], 2) and near(actual[3], expected[1], 2)):
            raise AssertionError(f"tap at {expected} arrived as {actual}")
    for drag in strokes[3:6]:
        if not (near(drag[0], 35, 2) and near(drag[1], 120, 2) and
                near(drag[2], 110, 2) and near(drag[3], 80, 2)):
            raise AssertionError(f"drag arrived at the wrong coordinates: {drag}")
        if not (drag[4] and 37 < drag[5] < 108 and 82 < drag[6] < 118):
            raise AssertionError(f"drag did not expose an intermediate pen position: {drag}")
    if device == "tx":
        if len(strokes) < 7:
            raise AssertionError(f"missing the TX landscape tap: {strokes}")
        landscape = strokes[-1]
        # The status-bar control may select either landscape direction.
        expected = ((60, 124), (179, 35))
        if not any(near(landscape[0], x, 3) and near(landscape[1], y, 3)
                   for x, y in expected):
            raise AssertionError(f"landscape tap arrived at the wrong coordinates: {landscape}")


def prepare_probe(emulator, args):
    # Device initialization and restored UI processing start after SDL opens.
    time.sleep(3)
    if args.initial_tap:
        emulator.send(f"tap {args.initial_tap[0]} {args.initial_tap[1]}", "tap queued")
        time.sleep(4)
    emulator.send("automation-status", "automation ready", timeout=60)
    if args.power_cycle:
        def wait_for_display(desired):
            deadline = time.monotonic() + 60
            while time.monotonic() < deadline:
                status = emulator.send("display-status", ("display on", "display off"))
                if f"display {desired}" in status:
                    return
                time.sleep(0.5)
            raise RuntimeError(f"display did not turn {desired}; see {emulator.log_path}")

        wait_for_display("on")
        emulator.send("press-power", "power button queued")
        wait_for_display("off")
        time.sleep(3)
        emulator.send("press-power", "power button queued")
        wait_for_display("on")
        time.sleep(4)
        emulator.send("automation-status", "automation ready", timeout=60)
    for attempt in range(10):
        response = emulator.send(
            f"install {quote(PROBE / 'build/DeviceProbe.prc')}",
            ("installation successful", "db installation not currently possible"),
        )
        if "installation successful" in response:
            break
        time.sleep(2)
    else:
        raise RuntimeError(f"probe installation never became ready; see {emulator.log_path}")
    emulator.send('launch "uARM Device Probe"', "launch successful")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", choices=("zire72", "tx"), required=True)
    parser.add_argument("--session", type=Path, required=True,
                        help="initialized portrait session; it is not modified")
    parser.add_argument("--toolchain-root", type=Path, required=True)
    parser.add_argument("--emulator", type=Path, default=ROOT / "src/uarm/cp-uarm")
    parser.add_argument("--initial-tap", nargs=2, type=int, metavar=("X", "Y"),
                        help="optional tap to dismiss a dialog in the supplied session")
    parser.add_argument("--power-cycle", action="store_true",
                        help="switch the device off and wake it before testing the app")
    parser.add_argument("--output-dir", type=Path,
                        help="private directory for logs, audio and a session snapshot")
    args = parser.parse_args()
    session = args.session.resolve(strict=True)
    binary = args.emulator.resolve(strict=True)
    output = args.output_dir.resolve() if args.output_dir else Path(tempfile.mkdtemp(prefix="uarm-device-test-"))
    output.mkdir(mode=0o700, parents=True, exist_ok=True)
    print(f"Private test artifacts: {output}", flush=True)
    subprocess.run(["make", "-C", str(PROBE), f"PALM_TOOLCHAIN_ROOT={args.toolchain_root.resolve()}",
                    "test"], check=True)

    emulator = Emulator(binary, args.device, session, output, "initial")
    try:
        emulator.wait_for("audio running", timeout=60)
        prepare_probe(emulator, args)
        audio_start = emulator.audio_path.stat().st_size

        # Save while the alarm is playing, then verify the remaining tone after
        # restore. The probe's tones identify the alarm in the audio capture.
        wait_for_alarm(emulator, audio_start)
        snapshot = output / "during-alarm.session"
        emulator.send(f"save-session {quote(snapshot)}", "wrote session", timeout=90)
        wait_for_scheduled_alarm(emulator, audio_start)
        time.sleep(3)
        before_rom_sound = emulator.audio_path.stat().st_size
        emulator.send("tap 50 100", "tap queued")
        wait_for_rom_sound(emulator, before_rom_sound)
        gestures = [("tap 20 80", "tap queued"), ("tap 300 250", "tap queued")]
        gestures += [("stroke 70 240 100 220 150 200 220 160", "stroke queued")] * 3
        for command, marker in gestures:
            emulator.send(command, marker)
            time.sleep(2)
        if args.device == "tx":
            emulator.send("tap 266 464", "tap queued")
            time.sleep(3)
            emulator.send("tap 70 120", "tap queued")
            time.sleep(2)
        archive = output / "results.zip"
        emulator.send(f"db-export {quote(archive)}", "export written", timeout=120)
        emulator.send("automation-status", "automation ready")
    finally:
        emulator.close()
    verify_audio(emulator.audio_path, audio_start, read_wave_resources(archive))
    _, strokes = read_report(archive)
    verify_strokes(strokes, args.device)

    restored = Emulator(binary, args.device, snapshot, output, "restored")
    try:
        restored.wait_for("audio running", timeout=60)
        time.sleep(20)
        restored_archive = output / "restored-results.zip"
        restored.send(f"db-export {quote(restored_archive)}", "export written", timeout=120)
        restored.send("automation-status", "automation ready")
    finally:
        restored.close()
    read_report(restored_archive)
    recorded = collections.Counter(samples(restored.audio_path)[:44100 * 2 * 5])
    if recorded[3000] + recorded[-3000] < 1000:
        raise AssertionError("the saved alarm did not resume after restoring the session")

    # Host audio can be disabled independently of Palm's preferences; the
    # guest's synchronous alarm must still wait without producing host audio.
    silent = Emulator(binary, args.device, session, output, "host-muted", audio=False)
    try:
        prepare_probe(silent, args)
        time.sleep(25)
        silent_archive = output / "host-muted-results.zip"
        silent.send(f"db-export {quote(silent_archive)}", "export written", timeout=120)
        silent.send("automation-status", "automation ready")
    finally:
        silent.close()
    read_report(silent_archive)
    if silent.audio_path.exists() and silent.audio_path.stat().st_size:
        raise AssertionError("host-muted execution unexpectedly produced an audio capture")
    print(f"{args.device}: ROM audio, preferences, scheduled alarm, MIDI, touch, restore and host mute passed")


if __name__ == "__main__":
    main()
