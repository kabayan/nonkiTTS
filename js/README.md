# JavaScript / WASM 版

[ブラウザデモ](https://kabayan.github.io/nonkiTTS/js/) を開き、声を選んで文を入力し「合成して再生」を押します。日本語 9 声と英語 8 声があり、選んだ声のモデルと、その言語の辞書だけを初回に読み込みます。音声合成はブラウザ内で行い、入力文を外部サーバーへ送信しません。画面は日本語と英語を切り替えられます（初回はブラウザの言語。URL に `?lang=en` を付けると英語）。「歌を聞く」では、選んだ声がその言語の曲を歌います。音量スライダーで合成音と参考音声の音量を調節できます。

## 自分のページへ組み込む

最小の例は iframe です。[embed.html](embed.html) を参照してください。

```html
<iframe
  src="https://kabayan.github.io/nonkiTTS/js/"
  title="nonkiTTS 音声合成"
  style="width:100%;height:60rem;border:0">
</iframe>
```

JavaScript から PCM を受け取る例は [example.html](example.html) と [embedding.js](embedding.js) にあります。モデル・辞書の URL は `voices.json` に従います。

```js
import { createSynthesizer } from './js/embedding.js';
const synth = await createSynthesizer({ voice: 'man2' });
const { pcm, sampleRate } = synth.synthesize('今日は良い天気ですね。');
// pcm は Float32Array。Web Audio API の AudioBuffer へコピーして再生します。
```

`voice` には `voices.json` の id を渡します。英語の声は `man2-en` のように `-en` が付き、英文だけを読みます。日本語の声は `dialect: 'kansai'` を足すと関西弁の抑揚になります（`engine.load('man2', 'kansai')` も同じ）。声を切り替えながら使う場合は、辞書を使い回せる [engine.js](engine.js) を直接使います。

```js
import { createEngine, loadCatalog } from './js/engine.js';
const engine = await createEngine(await loadCatalog());
const voice = await engine.load('female4-en');
const { pcm, sampleRate } = engine.run(voice, 'Would you like a cup of tea?');
```

歌わせるときは `engine.sing(声の id, 曲の id)` を使います。曲の id は `voices.json` の `songs` にあり、声と曲の言語が同じ組だけ歌えます。譜は [songs/](songs/) にあり、書式は [nk_sing.h](../csrc/nk_sing.h) の冒頭に書いています。

```js
const song = await engine.sing('female2', 'donguri-korokoro');
// song.pcm / song.sampleRate は run と同じ形
```

自分のサーバーで配信する場合は、`js/` と `assets/` の相対位置を維持してください。`file://` で HTML を直接開かず、HTTP サーバーで配信します。辞書は gzip で保存し、ブラウザの `DecompressionStream` で展開します。

## WASM の再ビルド

Emscripten SDK（emsdk）6.0.9 を使用します。SDK の環境を有効にしてから、リポジトリのルートで実行します。

```sh
source /path/to/emsdk/emsdk_env.sh
bash js/build.sh
```

`js/nonki_web5.mjs` と `js/nonki_web5.wasm` を生成します。C コアは `../csrc/`、読みの入口・PCM の後処理は `../esp32/main/` を直接参照します。再ビルドには両方のソースが必要ですが、ESP-IDF は不要です。

## 確認環境

Google Chrome で声の切り替えと日本語・英語の合成を確認しています。17 声の合成結果は、同じ C のソースをネイティブでビルドした結果と照合しています。音声再生にはユーザー操作が必要です。モバイル端末と Safari での動作・速度は、この版の検証対象に含めていません。表示される xRT は使用中のブラウザでの測定値です。
