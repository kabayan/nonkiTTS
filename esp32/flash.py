#!/usr/bin/env python3
"""Flash the pinned AtomS3R image and one voice; requires esptool 4.12.0. Restore other firmware separately."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
BUILT = {0: 'bootloader/bootloader.bin', 0x8000: 'partition_table/partition-table.bin', 0x10000: 'nonkitts_m5.bin'}


def main():
    catalog = json.loads((ROOT / 'esp32/firmware.json').read_text())
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', required=True)
    parser.add_argument('--voice', choices=list(catalog['voices']), default='man2')
    parser.add_argument('--dialect', choices=['standard', 'kansai'], default='standard', help='Japanese voices only')
    parser.add_argument('--built', action='store_true', help='Use output of esp32/build.sh')
    parser.add_argument('--dry-run', action='store_true')
    args = parser.parse_args()
    files = []
    voice = catalog['voices'][args.voice]
    records = voice['files']
    if args.dialect == 'kansai':
        if voice['lang'] != 'ja':
            parser.error('--dialect kansai needs a Japanese voice')
        records = records[:-1] + [voice['kansaiUserdict']]
    for record in records:
        offset, path = record['address'], (ROOT / 'esp32' / record['file']).resolve()
        if args.built and offset in BUILT:
            path = ROOT / 'esp32/.build' / BUILT[offset]
            if not path.is_file():
                parser.error(f'Missing {path}; run esp32/build.sh first')
        elif path.stat().st_size != record['bytes'] or digest(path) != record['sha256']:
            parser.error(f'{path} does not match esp32/firmware.json')
        files.append((offset, path))
    assert files[2][1].stat().st_size <= 0x1c0000
    command = [sys.executable, '-m', 'esptool', '--chip', 'esp32s3', '--port', args.port,
               '--baud', '921600', 'write_flash', '--flash_mode', 'dio', '--flash_freq', '80m', '--flash_size', '8MB']
    for offset, path in files:
        command += [hex(offset), str(path)]
    if args.dry_run:
        print(json.dumps({'chip': 'esp32s3', 'voice': args.voice, 'dialect': args.dialect, 'writes': [
            {'offset': hex(offset), 'bytes': path.stat().st_size, 'sha256': digest(path)} for offset, path in files]}, indent=2))
    else:
        subprocess.run(command, check=True)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


if __name__ == '__main__':
    main()
