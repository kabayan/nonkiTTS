# nonkiTTS

ブラウザと ESP32 で動く日本語の小型音声合成です。漢字かな交じりの入力から、端末の中で音声を作ります。男声 `man2` と女声 `female2` の 2 声を収録しています。

- [ブラウザで試す](https://kabayan.github.io/nonkiTTS/js/)
- [JavaScript / WASM の利用・組み込み・再ビルド](js/README.md)
- [ブラウザから ESP32 に書き込む](https://kabayan.github.io/nonkiTTS/esp32/)
- [ESP32 の導入・書き込み・再ビルド](esp32/README.md)
- [モデル・辞書の版](release.json) / [配布ファイルの SHA-256](manifest.json)

## 構成

| 場所 | 内容 |
| --- | --- |
| `js/` | ブラウザデモ、WASM、組み込み例、再ビルド入口 |
| `esp32/` | AtomS3R 用ソース、ビルド・書き込みスクリプト、ビルド済みファームウェア |
| `csrc/` | 両版で共有する C の音声合成・読み・アクセント処理 |
| `assets/` | 両版が使うモデル・辞書・公開済みの参考音声 |

このリポジトリには利用と改造に必要なファイルをまとめています。学習データ、学習・評価ツール、開発用サーバーは含めません。

## 取得と確認

```sh
git clone https://github.com/kabayan/nonkiTTS.git
cd nonkiTTS
python3 scripts/distribution.py check
```

静的なデモを手元で配信するには次を実行し、`http://localhost:8000/` を開きます。入力文を送る合成サーバーは不要です。

```sh
python3 scripts/distribution.py site
python3 -m http.server 8000 --directory dist
```

WASM・モデル・辞書は対応する組合せを固定しています。別の sanoTTS-jp のモデルや辞書をそのまま差し替えることはできません。変更後に配布物を更新する際は、動作確認の後で `python3 scripts/distribution.py freeze` を実行し、`manifest.json` の変更を確認してコミットします。Pages の workflow は manifest の照合に通った静的ファイルだけを配信します。

## ライセンスと帰属

コード・配布する 2 声のモデルは MIT。辞書、Open JTalk、音声素材等の条件は [NOTICE.md](NOTICE.md) と [js/ の各 NOTICE](js/NOTICE.txt) を確認してください。sanoTTS-jp（ayutaz）を参考に、nonkiTTS 用のモデル構成・辞書・再生処理を組み合わせています。

他人の声への無断のなりすましや、人を誤解させる・誤情報を広める目的で利用しないでください。詳しい条件は NOTICE に記載しています。

## ブラウザからの書き込みと Bluetooth 操作

ESP32 配布ページで声を選び、ファームウェアを準備してから Web Serial で USB 接続します。上書き確認ダイアログを承認すると、ブートローダー・アプリ・区画表・辞書・ユーザー辞書を一式で書き込みます。キャンセル時は書き込みません。

書き込み後は USB を切断し、Bluetooth で nonkitts-v5 に接続すると、文の発話テストと音量調整ができます。Bluetooth の発話は UTF-8 126 バイトまで。音量は再起動まで有効で、初期値は 30/255 です。PC の Chrome / Edge と HTTPS を使用してください。試聴ページと配布ページは相互にリンクしています。
