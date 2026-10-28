#!/usr/bin/env python3
"""Check SD mount and persisted VFS reads/writes on a supplied Palm OS session.

The inputs are preserved. Private output includes copied card data and guest
databases. Requires the native emulator and Palm Toolchain. Does not reset or
mute Palm OS; --host-muted only disables the host's audio output.
"""

import argparse
import hashlib
import importlib.util
from pathlib import Path
import secrets
import shutil
import struct
import subprocess
import tempfile
import time
import zipfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("device_regression", ROOT / "scripts/uarm-device-regression.py")
device = importlib.util.module_from_spec(spec)
spec.loader.exec_module(device)


def wait_for_automation(emulator, timeout=60):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        status = emulator.send("automation-status", ("automation ready", "automation busy"))
        if "automation ready" in status:
            return
        time.sleep(0.5)
    raise RuntimeError(f"guest automation did not become ready after SD insertion; see {emulator.log_path}")


def read_report(archive, nonce, created):
    with zipfile.ZipFile(archive) as backup:
        names = [n for n in backup.namelist() if n.startswith("uARM SD Probe Results.")]
        if len(names) != 1:
            raise RuntimeError("guest did not complete the VFS probe")
        pdb = backup.read(names[0])
    if len(pdb) < 86 or struct.unpack_from(">H", pdb, 76)[0] != 1:
        raise RuntimeError("invalid SD probe database")
    offset = struct.unpack_from(">I", pdb, 78)[0]
    report = pdb[offset:]
    if len(report) != 48 or report[:4] != b"CPS1":
        raise RuntimeError("invalid SD probe record")
    if struct.unpack_from(">II", report, 40) != (nonce, int(created)):
        raise RuntimeError("stale report or unexpected create/remount result")
    size = struct.unpack_from(">I", report, 4)[0]
    path = report[8:40].split(b"\0", 1)[0].decode("ascii")
    if size != 16401 or path != f"/C{nonce:07X}.BIN":
        raise RuntimeError("unexpected VFS file description")
    return path, size


def read_fat_file(image, path):
    """Read a root 8.3 file independently of the emulated Palm FAT driver."""
    data = image.read_bytes()
    start = 0
    if struct.unpack_from("<H", data, 11)[0] != 512:
        start = struct.unpack_from("<I", data, 454)[0] * 512
    boot = data[start:start + 512]
    if len(boot) != 512 or boot[510:] != b"\x55\xaa":
        raise RuntimeError("invalid FAT boot sector")
    bps, spc, reserved, fats, entries, sectors = struct.unpack_from("<HBHBHH", boot, 11)
    fat_sectors = struct.unpack_from("<H", boot, 22)[0]
    sectors = sectors or struct.unpack_from("<I", boot, 32)[0]
    if bps != 512 or not spc or spc & (spc - 1) or not reserved or not fats or not entries or not fat_sectors:
        raise RuntimeError("expected a FAT12/FAT16 volume")
    root_sectors = (entries * 32 + bps - 1) // bps
    first_data = reserved + fats * fat_sectors + root_sectors
    clusters = (sectors - first_data) // spc
    if clusters <= 0 or clusters >= 65525 or start + sectors * bps > len(data):
        raise RuntimeError("unsupported or truncated FAT volume")
    fat = data[start + reserved * bps:start + (reserved + fat_sectors) * bps]
    root_start = start + (reserved + fats * fat_sectors) * bps
    base, extension = path.lstrip("/").split(".")
    name = (base.ljust(8) + extension.ljust(3)).encode("ascii")
    for offset in range(root_start, root_start + entries * 32, 32):
        entry = data[offset:offset + 32]
        if entry[0] == 0:
            break
        if entry[:11] != name or entry[11] & 0x18:
            continue
        cluster = struct.unpack_from("<H", entry, 26)[0]
        size = struct.unpack_from("<I", entry, 28)[0]
        contents = bytearray()
        visited = set()
        while len(contents) < size:
            if not 2 <= cluster < clusters + 2 or cluster in visited:
                raise RuntimeError("invalid or cyclic FAT chain")
            visited.add(cluster)
            sector = first_data + (cluster - 2) * spc
            contents.extend(data[start + sector * bps:start + (sector + spc) * bps])
            index = cluster * 2 if clusters >= 4085 else cluster * 3 // 2
            value = int.from_bytes(fat[index:index + 2], "little")
            cluster = value if clusters >= 4085 else (value >> 4 if cluster & 1 else value & 0xfff)
        return bytes(contents[:size])
    raise RuntimeError(f"{path} is absent from exported card")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", choices=("zire72", "tx"), required=True)
    parser.add_argument("--session", type=Path, required=True)
    parser.add_argument("--image", type=Path, required=True)
    parser.add_argument("--toolchain-root", type=Path, required=True)
    parser.add_argument("--binary", type=Path, default=ROOT / "src/uarm/cp-uarm")
    parser.add_argument("--initial-tap", type=int, nargs=2)
    parser.add_argument("--post-insert-tap", type=int, nargs=2, metavar=("X", "Y"),
                        help="dismiss a known dialog after insertion/restart and automation readiness")
    parser.add_argument("--host-muted", action="store_true")
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    output = args.output_dir or Path(tempfile.mkdtemp(prefix="uarm-sd-regression-"))
    output.mkdir(parents=True, exist_ok=True, mode=0o700)
    output = output.resolve()
    print(f"Private output: {output}", flush=True)
    nonce = secrets.randbits(28)
    build = output / "probe"
    with (output / "build.log").open("w") as log:
        subprocess.run(["make", "-C", str(device.PROBE),
                        f"PALM_TOOLCHAIN_ROOT={args.toolchain_root.resolve()}",
                        f"BUILD_DIR={build}", f"CFLAGS_EXTRA=-DPROBE_SD_ONLY -DPROBE_SD_NONCE={nonce}",
                        "test"], check=True, stdout=log, stderr=subprocess.STDOUT)
    original_hash = hashlib.sha256(args.image.read_bytes()).digest()
    card = output / "input.img"
    shutil.copyfile(args.image, card)
    for round_index in range(2):
        emulator = device.Emulator(args.binary.resolve(), args.device, args.session.resolve(),
                                   output, f"round-{round_index}", audio=not args.host_muted)
        try:
            time.sleep(3)
            if args.initial_tap:
                emulator.send(f"tap {args.initial_tap[0]} {args.initial_tap[1]}", "tap queued")
                time.sleep(3)
            emulator.process.stdin.write(f"mount {device.quote(card)}\n")
            emulator.process.stdin.flush()
            # Detection and the mount notification are asynchronous. Keep the
            # settling interval, then also wait out a TX restart/PACE reload.
            time.sleep(10)
            wait_for_automation(emulator)
            if args.post_insert_tap:
                emulator.send(f"tap {args.post_insert_tap[0]} {args.post_insert_tap[1]}", "tap queued")
                time.sleep(3)
            # A TX restart can discard a just-installed RAM database before
            # NVFS commits it. Install only after boot and dialog handling.
            installed = emulator.send(f"install {device.quote(build / 'DeviceProbe.prc')}",
                                      ("installation successful", "db installation not currently possible"))
            if "installation successful" not in installed:
                raise RuntimeError(f"guest installation blocked after SD insertion; see {emulator.log_path}")
            response = emulator.send('launch "uARM Device Probe"',
                                     ("launch successful", "launch failed"), timeout=15)
            if "launch successful" not in response:
                raise RuntimeError(f"guest launch blocked after SD insertion; see {emulator.log_path}")
            time.sleep(5)
            archive = output / f"round-{round_index}.zip"
            emulator.send(f"db-export {device.quote(archive)}", "export written", timeout=60)
            path, size = read_report(archive, nonce, created=round_index == 0)
            exported = output / f"round-{round_index}.img"
            emulator.send(f"save-sd {device.quote(exported)}", "wrote SD image")
            emulator.send(f"screenshot {device.quote(output / f'round-{round_index}.png')}", "screenshot saved")
        finally:
            emulator.close()
        expected = bytes(((i * 37) ^ (i >> 8) ^ 0xa5) & 255 for i in range(size))
        if read_fat_file(exported, path) != expected:
            raise RuntimeError("exported SD file differs from the guest's expected bytes")
        card = exported
        print(f"Round {round_index + 1}: {'create/write/reopen/read' if round_index == 0 else 'read after remount'} and host byte comparison passed", flush=True)
    if hashlib.sha256(args.image.read_bytes()).digest() != original_hash:
        raise RuntimeError("input card changed")
    print("PASS: mounted twice; 16,401 bytes survived close, export and a fresh emulator process. Input image unchanged.")


if __name__ == "__main__":
    main()
