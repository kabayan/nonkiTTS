#!/usr/bin/env python3
"""Freeze/check the distribution manifest, or stage the exact Pages file set."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parent.parent
JS_FILES = ['index.html', 'main.js', 'engine.js', 'voices.json', 'nonki_web5.mjs', 'nonki_web5.wasm', 'embedding.js', 'embed.html', 'example.html',
            'icon-32.png', 'icon-192.png', 'LICENSE.txt', 'NOTICE.txt', 'NOTICE-dictionary.txt', 'NOTICE-openjtalk.txt', 'NOTICE-english.txt', 'NOTICE-kansai.txt']


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=['freeze', 'check', 'site'])
    parser.add_argument('--out', type=Path, default=ROOT / 'dist')
    args = parser.parse_args()
    manifest_path = ROOT / 'manifest.json'
    if args.command == 'freeze':
        paths = sorted(set(subprocess.check_output(
            ['git', '-C', str(ROOT), 'ls-files', '--cached', '--others', '--exclude-standard'], text=True).splitlines()))
        entries = {}
        for name in paths:
            if name == 'manifest.json':
                continue
            p = ROOT / name
            assert p.is_file() and not p.is_symlink(), name
            assert name.split('/')[0] in {'js', 'esp32', 'assets', 'csrc', 'scripts', '.github',
                                             'README.md', 'README.en.md', 'LICENSE', 'NOTICE.md', 'release.json', '.gitignore', 'index.html'}, name
            entries[name] = {'bytes': p.stat().st_size, 'sha256': digest(p)}
        manifest_path.write_text(json.dumps({'version': 1, 'files': entries}, indent=2, sort_keys=True) + '\n')
    manifest = json.loads(manifest_path.read_text())
    for name, value in manifest['files'].items():
        p = ROOT / name
        assert p.resolve().is_relative_to(ROOT) and p.is_file() and not p.is_symlink(), name
        assert p.stat().st_size == value['bytes'] and digest(p) == value['sha256'], name
    voices = json.loads((ROOT / 'js/voices.json').read_text())
    firmware = json.loads((ROOT / 'esp32/firmware.json').read_text())
    release = json.loads((ROOT / 'release.json').read_text())
    ids = [v['id'] for v in voices['voices']]
    assert len(ids) == len(set(ids)) == 17 and ids == list(firmware['voices']) == [v['id'] for v in release['voices']]
    assert release['version'] == firmware['version']
    assert release['wasmSha256'] == digest(ROOT / 'js/nonki_web5.wasm') and release['firmware']['sha256'] == digest(ROOT / 'esp32/firmware/app/nonkitts_m5.bin')
    for record in [f for v in firmware['voices'].values() for f in v['files'] + ([v['kansaiUserdict']] if v['lang'] == 'ja' else [])]:
        p = (ROOT / 'esp32' / record['file']).resolve()
        assert p.is_relative_to(ROOT) and p.stat().st_size == record['bytes'] and digest(p) == record['sha256'], p
    for record in list(voices['dicts'].values()) + [v[k] for v in voices['voices'] for k in ['model', 'userdict', 'userdictKansai', 'reference', 'irodori'] if k in v]:
        p = (ROOT / 'js' / record['file']).resolve()
        assert p.is_relative_to(ROOT / 'assets')
        assert p.stat().st_size == record['bytes'] and digest(p) == record['sha256'], p
    assert {s['lang'] for s in voices['songs']} == {'ja', 'en'} and all('sing' in v for v in voices['voices'])
    for record in voices['songs']:
        p = (ROOT / 'js' / record['file']).resolve()
        assert p.is_relative_to(ROOT / 'js/songs') and p.stat().st_size == record['bytes'] and digest(p) == record['sha256'], p
    print(f'OK distribution: {len(manifest["files"])} files, fixed voices and assets verified')
    if args.command == 'site':
        out = args.out.resolve()
        assert out != ROOT and not ROOT.is_relative_to(out)
        if out.exists():
            shutil.rmtree(out)
        names = ['index.html', 'release.json', 'LICENSE', 'NOTICE.md'] + ['js/' + n for n in JS_FILES] + [n for n in manifest['files'] if n.startswith('js/songs/')]
        names += [n for n in manifest['files'] if n.startswith('assets/')]
        names += ['esp32/' + n for n in ['index.html', 'installer.css', 'installer.js', 'install-core.js', 'bluetooth.js', 'firmware.json']]
        names += [n for n in manifest['files'] if n.startswith(('esp32/firmware/', 'esp32/vendor/', 'esp32/licenses/'))]

        for name in names:
            assert name in manifest['files'], name
            p = out / name
            p.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, p)
        (out / '.nojekyll').touch()
        assert {p.relative_to(out).as_posix() for p in out.rglob('*') if p.is_file()} == set(names) | {'.nojekyll'}
        print(f'OK Pages: {len(names)} allowed files staged to {out}')


if __name__ == '__main__':
    main()
