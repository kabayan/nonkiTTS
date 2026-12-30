#!/usr/bin/env python3
"""Regenerate js/voices.json, esp32/firmware.json and release.json from the voice table and the files in assets/."""
import gzip
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VERSION = 'v5.1-20261230-02'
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
# 声だけの直しを持つ声。ほかの声は共通の user.bin
OWN_USERDICT = ('man3', 'female2')
# The app, the voice, the dictionary and the user dictionary (partitions_atoms3r_kanji_ud512k.csv)
BOOT, TABLE, APP, MODEL, DICT, USER = 0, 0x8000, 0x10000, 0x1d0000, 0x310000, 0x5f0000
IRODORI_TEXT = 'ミリェノヴィッチが企画した、街のどこからでもワイファイを使えるサービスが始まる。'

# 声ごとの歌い方の値（声の重みを測って決めた値。csrc/nk_sing.h の nk_sing_voice）: 高さの傾き, 切片, 音の中の位置を止めるフレーム, 移調
SING = {
    'man2': (6.327362, -32.983661, 2, -10),
    'man3': (3.16408, -16.845312, 3, -6),
    'man4': (3.282516, -16.742888, 2, -12),
    'man5': (3.825653, -19.301938, 3, -15),
    'man6': (3.679323, -18.614514, 4, -11),
    'female2': (3.959859, -23.690632, 3, 5),
    'female3': (3.583668, -20.875297, 3, 3),
    'female4': (3.980781, -22.061061, 3, -2),
    'female5': (4.62771, -24.649694, 4, -9),
    'man2-en': (6.249595, -32.705099, 5, -3),
    'man3-en': (2.92286, -15.485827, 4, -2),
    'man4-en': (2.475643, -12.559567, 5, -6),
    'man5-en': (2.976774, -15.353549, 7, -6),
    'man6-en': (2.71697, -13.948958, 5, -6),
    'female2-en': (4.000709, -23.193588, 5, 1),
    'female3-en': (3.526841, -19.901193, 4, 2),
    'female4-en': (3.458007, -18.933457, 5, -1),
}
# 歌のデモの曲。譜は js/songs/<id>.txt（権利の根拠も同じファイルの冒頭にある）
SONGS = [
    ('jingle-bells-ja', 'ja', 'ジングルベル', """粉雪が舞う夜の道 鈴の音が響いてる
星空の下をゆく さあ声を合わせて歌おうよ さあ
雪だ そりだ 風になれ 雪の野原こえて歌いながら
雪だ そりだ 風になれ 雪の野原こえてどこまでも"""),
    ('donguri-korokoro', 'ja', 'どんぐりころころ', """どんぐりころころ どんぶりこ
お池にはまって さあ大変
どじょうが出て来て 今日は
坊ちゃん一緒に遊びましょう"""),
    ('haru-yo-koi', 'ja', '春よ来い', """春よ来い 早く来い
あるきはじめた みいちゃんが
赤い鼻緒の じょじょはいて
おんもへ出たいと 待っている"""),
    ('jingle-bells-en', 'en', 'Jingle Bells', """Dashing through the snow, in a one horse open sleigh,
O'er the hills we go, laughing all the way;
Bells on bob tail ring, making spirits bright,
Oh what sport to ride and sing a sleighing song tonight.
Jingle bells, jingle bells, jingle all the way;
Oh! what joy it is to ride in a one horse open sleigh."""),
    ('twinkle-twinkle-en', 'en', 'Twinkle Twinkle Little Star', """Twinkle, twinkle, little star,
How I wonder what you are!
Up above the world so high,
Like a diamond in the sky.
Twinkle, twinkle, little star,
How I wonder what you are!"""),
    ('mary-had-a-little-lamb-en', 'en', 'Mary Had a Little Lamb', """Mary had a little lamb, little lamb, little lamb,
Mary had a little lamb, its fleece was white as snow.
And everywhere that Mary went, Mary went, Mary went,
Everywhere that Mary went the lamb was sure to go."""),
]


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
                suffix = f'-{name}' if name in OWN_USERDICT else ''
                voice['userdict'] = record('js', f'assets/user{suffix}.bin')
                voice['userdictKansai'] = record('js', 'assets/user-kansai.bin')
                files += [(DICT, 'assets/dict.bin', '辞書'), (USER, f'assets/user-image{suffix}.bin', 'ユーザー辞書')]
                if (ROOT / f'assets/ref-{name}.wav').exists():
                    voice['reference'] = record('js', f'assets/ref-{name}.wav')
                    voice['irodori'] = {**record('js', f'assets/irodori-{name}.wav'), 'text': IRODORI_TEXT}
            else:
                files.append((DICT, 'assets/en-dict.bin', '英語の辞書'))
            voice.update(gain=1.0, f0sd=0.0, sing=dict(zip(('slope', 'icpt', 'hold', 'key'), SING[vid])))
            voices.append(voice)
            kansai = {'kansaiUserdict': {'address': USER, 'label': '関西弁のユーザー辞書', **record('esp32', 'assets/user-image-kansai.bin')}} if lang == 'ja' else {}
            flash[vid] = {'label': voice['label'], 'lang': lang, 'files': [
                {'address': address, 'label': label, **record('esp32', path)} for address, path, label in files], **kansai}
    dicts = {'ja': {**dictionary('dict'), 'entries': 135000}, 'en': dictionary('en-dict')}
    songs = [{'id': i, 'lang': lang, 'title': title, **record('js', f'js/songs/{i}.txt'), 'lyrics': lyrics} for i, lang, title, lyrics in SONGS]
    write('js/voices.json', {'version': 2, 'dicts': dicts, 'voices': voices, 'songs': songs})
    write('esp32/firmware.json', {'version': VERSION, 'chip': 'ESP32-S3', 'flashBytes': 8388608, 'deviceName': 'nonkitts-v5', 'voices': flash})
    app = record('esp32', 'esp32/firmware/app/nonkitts_m5.bin')
    write('release.json', {
        'version': VERSION, 'engine': 'nonkiTTS v5.1 / pf / decoder head 256',
        'voices': [{'id': v['id'], 'lang': v['lang'], 'run': v['run'], 'modelSha256': v['model']['sha256']} for v in voices],
        'dictionaries': {k: {'bytes': d['raw_bytes'], 'sha256': d['raw_sha256']} for k, d in dicts.items()},
        'userDictionaries': {n: {k: record('js', f'assets/{n}.bin')[k] for k in ('bytes', 'sha256')} for n in ('user', *(f'user-{v}' for v in OWN_USERDICT), 'user-kansai')},
        'toolchains': {'emscripten': '6.0.9', 'esp-idf': '5.5', 'm5unified': '0.2.25', 'm5gfx': '0.2.32'},
        'esp32': {'board': 'AtomS3R + Atomic Echo Base', 'flashBytes': 8388608, 'arenaBytes': 174080, 'volume': 60,
                  'bluetoothName': 'nonkitts-v5', 'bluetoothService': 'b7a60000-8e0d-4d87-a3b5-50ad1562c12f',
                  'flashOffsets': {'app': hex(APP), 'model': hex(MODEL), 'dictionary': hex(DICT), 'userDictionary': hex(USER)}},
        'wasmSha256': record('js', 'js/nonki_web5.wasm')['sha256'],
        'firmware': {'bytes': app['bytes'], 'sha256': app['sha256']}})
    print(f'OK catalog: {VERSION}, {len(voices)} voices')


if __name__ == '__main__':
    main()
