#!/usr/bin/env python3
"""Verify the optimized browser module using a private Zire 72 or TX session.

The output directory contains the guest's databases and ROM audio; keep it private.
"""
import argparse
import importlib.util
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('device_regression', ROOT / 'scripts/uarm-device-regression.py')
regression = importlib.util.module_from_spec(spec)
spec.loader.exec_module(regression)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', choices=('zire72', 'tx'), required=True)
    parser.add_argument('--session', required=True, type=Path)
    parser.add_argument('--toolchain-root', required=True, type=Path)
    parser.add_argument('--initial-tap', nargs=2, type=int, metavar=('X', 'Y'))
    parser.add_argument('--skip-power-cycle', action='store_true',
                        help='run the probe without the power cycle for comparison')
    parser.add_argument('--output-dir', type=Path)
    args = parser.parse_args()

    session = args.session.resolve(strict=True)
    output = args.output_dir.resolve() if args.output_dir else Path(tempfile.mkdtemp(prefix='uarm-wasm-test-'))
    output.mkdir(mode=0o700, parents=True, exist_ok=True)
    print(f'Private test artifacts: {output}', flush=True)
    subprocess.run(['make', '-C', str(regression.PROBE),
                    f'PALM_TOOLCHAIN_ROOT={args.toolchain_root.resolve()}', 'test'], check=True)
    command = ['node', str(ROOT / 'scripts/uarm-wasm-regression.mjs'), str(session), str(output), args.device]
    if args.initial_tap:
        command.extend(map(str, args.initial_tap))
    if args.skip_power_cycle:
        command.append('--skip-power-cycle')
    subprocess.run(command, check=True)

    archive = output / 'results.zip'
    regression.verify_audio(output / 'audio.raw', 0, regression.read_wave_resources(archive))
    _, strokes = regression.read_report(archive)
    if not strokes or any(abs(actual - expected) > 2 for actual, expected in zip(strokes[0][:4], (25, 50, 25, 50))):
        raise AssertionError(f'probe did not receive the expected touch: {strokes}')
    if args.device == 'tx' and (len(strokes) < 2 or not any(
            all(abs(a - b) <= 3 for a, b in zip(strokes[-1][:2], expected))
            for expected in ((60, 124), (179, 35)))):
        raise AssertionError(f'probe did not receive the expected TX landscape touch: {strokes}')
    power = '' if args.skip_power_cycle else 'power cycle, '
    print(f'Optimized {args.device} WebAssembly: {power}ROM audio, preferences, alarm, MIDI and touch passed')


if __name__ == '__main__':
    main()
