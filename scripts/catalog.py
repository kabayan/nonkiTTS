#!/usr/bin/env python3
"""Regenerate js/voices.json, esp32/firmware.json and release.json from the voice table and the files in assets/."""
import gzip
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VERSION = 'v5-20261219-01'
JA_RUNS = {
    'man2': 'voice-v5-man2pf-r256-20261206', 'man3': 'voice-v5-man3pf-r256-20261206',
    'man4': 'voice-v5-man4-6c359668-20261214', 'man5': 'voice-v5-man5pf-r256-20261206',
    'man6': 'voice-v5-man6qx-r256-20261206', 'female2': 'voice-v5-female2pf-r256-20261206',
    'female3': 'voice-v5-female3pf-r256-20261206', 'female4': 'voice-v5-femaile4pf-r256-20261206',
    'female5': 'voice-v5-female5xl-r256n-20261213'}
EN_RUNS = {
    'man2': 'voice-v5-man2-en-20261208', 'man3': 'voice-v5-man3-en-20261208', 'man4': 'voice-v5-man4-en-20261215',
    'man5': 'voice-v5-man5-en-20261210', 'man6': 'voice-v5-man6-en-20261214', 'female2': 'female2-en-r256',
    'female3': 'voice-v5-female3-en-20261210', 'female4': 'voice-v5-female4-en-20261209'}
# The app, the voice, the dictionary and the user dictionary (partitions_atoms3r_kanji_ud512k.csv)
BOOT, TABLE, APP, MODEL, DICT, USER = 0, 0x8000, 0x10000, 0x1d0000, 0x310000, 0x5f0000
IRODORI_TEXT = 'ミリェノヴィッチが企画した、街のどこからでもワイファイを使えるサービスが始まる。'


def record(base, name):
    data = (ROOT / name).read_bytes()
    file = name[len(base) + 1:] if name.startswith(base + '/') else '../' + name
    return {'file': file, 'bytes': len(data), 'sha256': hashlib.sha256(data).hexdigest()}


def dictionary(name):
    raw = (ROOT / f'assets/{name}.bin').read_bytes()
    assert gzip.decompress((ROOT / f'assets/{name}.bin.gz').read_bytes()) == raw, name
    return {**record('js', f'assets/{name}.bin.gz'), 'raw_bytes': len(raw), 'raw_sha256': hashlib.sha256(raw).hexdigest()}


def write(path, value):
    (ROOT / path).write_text(json.dumps(value, ensure_ascii=False, indent=2) + '\n')


def main():
    voices, flash = [], {}
    for lang, runs in (('ja', JA_RUNS), ('en', EN_RUNS)):
        for name, run in runs.items():
            vid = name + ('-en' if lang == 'en' else '')
            man = name.startswith('man')
            kind = ('男声' if man else '女声') + ('・英語' if lang == 'en' else '')
            model = f'assets/model-{vid}.bin'
            voice = {'id': vid, 'label': f'{name}（{kind}）', 'lang': lang, 'icon': 'man' if man else 'woman', 'run': run,
                     'model': record('js', model)}
            files = [(BOOT, 'esp32/firmware/app/bootloader.bin', 'ブートローダー'), (TABLE, 'esp32/firmware/app/partition-table.bin', '区画表'),
                     (APP, 'esp32/firmware/app/nonkitts_m5.bin', 'ファームウェア'), (MODEL, model, '声')]
            if lang == 'ja':
                suffix = '-man4' if name == 'man4' else ''    # man4 だけ専用のユーザー辞書
                voice['userdict'] = record('js', f'assets/user{suffix}.bin')
                voice['userdictKansai'] = record('js', 'assets/user-kansai.bin')
                files += [(DICT, 'assets/dict.bin', '辞書'), (USER, f'assets/user-image{suffix}.bin', 'ユーザー辞書')]
                if (ROOT / f'assets/ref-{name}.wav').exists():
                    voice['reference'] = record('js', f'assets/ref-{name}.wav')
                    voice['irodori'] = {**record('js', f'assets/irodori-{name}.wav'), 'text': IRODORI_TEXT}
            else:
                files.append((DICT, 'assets/en-dict.bin', '英語の辞書'))
            voice.update(gain=1.0, f0sd=0.0)
            voices.append(voice)
            kansai = {'kansaiUserdict': {'address': USER, 'label': '関西弁のユーザー辞書', **record('esp32', 'assets/user-image-kansai.bin')}} if lang == 'ja' else {}
            flash[vid] = {'label': voice['label'], 'lang': lang, 'files': [
                {'address': address, 'label': label, **record('esp32', path)} for address, path, label in files], **kansai}
    dicts = {'ja': {**dictionary('dict'), 'entries': 135000}, 'en': dictionary('en-dict')}
    write('js/voices.json', {'version': 2, 'dicts': dicts, 'voices': voices})
    write('esp32/firmware.json', {'version': VERSION, 'chip': 'ESP32-S3', 'flashBytes': 8388608, 'deviceName': 'nonkitts-v5', 'voices': flash})
    app = record('esp32', 'esp32/firmware/app/nonkitts_m5.bin')
    write('release.json', {
        'version': VERSION, 'engine': 'nonkiTTS v5 / pf / decoder head 256',
        'voices': [{'id': v['id'], 'lang': v['lang'], 'run': v['run'], 'modelSha256': v['model']['sha256']} for v in voices],
        'dictionaries': {k: {'bytes': d['raw_bytes'], 'sha256': d['raw_sha256']} for k, d in dicts.items()},
        'userDictionaries': {n: {k: record('js', f'assets/{n}.bin')[k] for k in ('bytes', 'sha256')} for n in ('user', 'user-man4', 'user-kansai')},
        'toolchains': {'emscripten': '6.0.9', 'esp-idf': '5.5', 'm5unified': '0.2.25', 'm5gfx': '0.2.32'},
        'esp32': {'board': 'AtomS3R + Atomic Echo Base', 'flashBytes': 8388608, 'arenaBytes': 174080, 'volume': 60,
                  'bluetoothName': 'nonkitts-v5', 'bluetoothService': 'b7a60000-8e0d-4d87-a3b5-50ad1562c12f',
                  'flashOffsets': {'app': hex(APP), 'model': hex(MODEL), 'dictionary': hex(DICT), 'userDictionary': hex(USER)}},
        'wasmSha256': record('js', 'js/nonki_web5.wasm')['sha256'],
        'firmware': {'bytes': app['bytes'], 'sha256': app['sha256']}})
    print(f'OK catalog: {VERSION}, {len(voices)} voices')


if __name__ == '__main__':
    main()
