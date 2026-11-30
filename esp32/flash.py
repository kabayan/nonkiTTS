#!/usr/bin/env python3
"""Flash the pinned AtomS3R image; requires esptool 4.12.0. Restore other firmware separately."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True)
    parser.add_argument('--voice', choices=['man2', 'female2'], default='man2')
    parser.add_argument('--built', action='store_true', help='Use output of esp32/build.sh')
    parser.add_argument('--dry-run', action='store_true')
    args = parser.parse_args()
    manifest = json.loads((ROOT / 'manifest.json').read_text())
    directory = ROOT / 'esp32' / ('.build' if args.built else 'firmware') / args.voice
    files = [(0, directory / ('bootloader/bootloader.bin' if args.built else 'bootloader.bin')),
             (0x8000, directory / ('partition_table/partition-table.bin' if args.built else 'partition-table.bin')),
             (0x10000, directory / 'nonkitts_m5.bin')]
    for offset, path in files:
        if not path.is_file():
            parser.error(f'Missing {path}; build or download the firmware first')
        if not args.built:
            expected = manifest['files'][path.relative_to(ROOT).as_posix()]
            assert path.stat().st_size == expected['bytes'] and digest(path.read_bytes()) == expected['sha256'], path
    for name in ['dict.bin.gz', 'user.bin']:
        path = ROOT / 'assets' / name
        assert digest(path.read_bytes()) == manifest['files'][path.relative_to(ROOT).as_posix()]['sha256'], path
    work = ROOT / 'esp32/.build/flash-assets'
    work.mkdir(parents=True, exist_ok=True)
    dictionary = gzip.decompress((ROOT / 'assets/dict.bin.gz').read_bytes())
    assert digest(dictionary) == json.loads((ROOT / 'release.json').read_text())['dictionary']['sha256']
    (work / 'dict.bin').write_bytes(dictionary)
    user = (ROOT / 'assets/user.bin').read_bytes()
    assert len(user) + 64 <= 0x80000
    image = b'SUD1' + struct.pack('<I', len(user)) + hashlib.sha256(user).digest() + bytes(24) + user
    (work / 'user-image.bin').write_bytes(image)
    files += [(0x310000, work / 'dict.bin'), (0x5f0000, work / 'user-image.bin')]
    assert files[2][1].stat().st_size <= 0x300000
    assert len(dictionary) <= 0x2e0000
    command = [sys.executable, '-m', 'esptool', '--chip', 'esp32s3', '--port', args.port,
               '--baud', '921600', 'write_flash', '--flash_mode', 'dio', '--flash_freq', '80m', '--flash_size', '8MB']
    for offset, path in files:
        command += [hex(offset), str(path)]
    if args.dry_run:
        print(json.dumps({'chip': 'esp32s3', 'voice': args.voice, 'writes': [
            {'offset': hex(offset), 'bytes': path.stat().st_size, 'sha256': digest(path.read_bytes())}
            for offset, path in files]}, indent=2))
    else:
        subprocess.run(command, check=True)


def digest(data):
    return hashlib.sha256(data).hexdigest()


if __name__ == '__main__':
    main()
