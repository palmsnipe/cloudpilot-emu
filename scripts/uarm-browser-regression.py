#!/usr/bin/env python3
"""Run the web UI regression with a private ROM and initialized session.

Build the debug PWA and WebAssembly modules first. The private output directory
contains an exported backup of guest databases and original ROM sound data.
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
    parser.add_argument('--session', type=Path, required=True)
    parser.add_argument('--rom', type=Path, required=True)
    parser.add_argument('--toolchain-root', type=Path, required=True)
    parser.add_argument('--chrome', type=Path, required=True)
    parser.add_argument('--initial-tap', nargs=2, type=int, metavar=('X', 'Y'))
    parser.add_argument('--output-dir', type=Path)
    args = parser.parse_args()
    output = args.output_dir.resolve() if args.output_dir else Path(tempfile.mkdtemp(prefix='uarm-browser-test-'))
    output.mkdir(mode=0o700, parents=True, exist_ok=True)
    print(f'Private test artifacts: {output}', flush=True)
    subprocess.run(['make', '-C', str(regression.PROBE),
                    f'PALM_TOOLCHAIN_ROOT={args.toolchain_root.resolve()}', 'test'], check=True)
    command = ['node', str(ROOT / 'web/e2e/uarm-devices.mjs'), '--device', args.device,
               '--session', str(args.session.resolve(strict=True)), '--rom', str(args.rom.resolve(strict=True)),
               '--probe', str(regression.PROBE / 'build/DeviceProbe.prc'), '--output', str(output),
               '--chrome', str(args.chrome.resolve(strict=True))]
    if args.initial_tap:
        command.extend(['--tap-x', str(args.initial_tap[0]), '--tap-y', str(args.initial_tap[1])])
    subprocess.run(command, check=True)
    _, strokes = regression.read_report(output / 'results.zip')
    regression.verify_strokes(strokes, args.device)
    regression.read_wave_resources(output / 'results.zip')
    print(f'{args.device}: browser probe verified alarm timing, preferences and touch coordinates')


if __name__ == '__main__':
    main()
