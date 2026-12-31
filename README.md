# nonkiTTS

日本語 | [English](README.en.md)

ブラウザと ESP32 で動く小型の音声合成です。漢字かな交じりの文や英文から、端末の中で音声を作ります。次の 17 声を収録しています。

| 言語 | 男声 | 女声 |
| --- | --- | --- |
| 日本語（9 声） | `man2` `man3` `man4` `man5` `man6` | `female2` `female3` `female4` `female5` |
| 英語（8 声） | `man2-en` `man3-en` `man4-en` `man5-en` `man6-en` | `female2-en` `female3-en` `female4-en` |

英語の声は英文だけを読みます。日本語の声は、標準語と関西弁の抑揚を切り替えられます（文は書いたとおりに読みます）。ブラウザ版では、選んだ声の歌も聞けます（日本語 3 曲・英語 3 曲）。

生成速度の目安は、1 秒の音声につき、パソコンのブラウザ（Ryzen 5 4600H、Chrome）で約 0.02 秒、ESP32（AtomS3R）で約 0.42 秒です。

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

WASM・モデル・辞書は対応する組合せを固定しています。別の sanoTTS-jp のモデルや辞書をそのまま差し替えることはできません。変更後に配布物を更新する際は、動作確認の後で `python3 scripts/catalog.py`（声の一覧 `js/voices.json`・`esp32/firmware.json`・`release.json` の作り直し）と `python3 scripts/distribution.py freeze` を実行し、`manifest.json` の変更を確認してコミットします。Pages の workflow は manifest の照合に通った静的ファイルだけを配信します。

## ライセンスと帰属

コード・配布する 17 声のモデルは MIT。標準語と関西弁のユーザー辞書は、どちらも全体が CC BY-SA 4.0 です。ただし、英単語の元にした CEFR-J Wordlist の語の集合には、元の条件（研究・商用とも無償、適切に引用すること）が適用されます。出典は [NOTICE.md](NOTICE.md) の 6 と [NOTICE-kansai.txt](js/NOTICE-kansai.txt) にあります。辞書、Open JTalk、音声素材等の条件は [NOTICE.md](NOTICE.md) と [js/ の各 NOTICE](js/NOTICE.txt) を確認してください。sanoTTS-jp（ayutaz）を参考に、nonkiTTS 用のモデル構成・辞書・再生処理を組み合わせています。

他人の声への無断のなりすましや、人を誤解させる・誤情報を広める目的で利用しないでください。詳しい条件は NOTICE に記載しています。

## ブラウザからの書き込みと Bluetooth 操作

ESP32 配布ページで声を選び、ファームウェアを準備してから Web Serial で USB 接続します。上書き確認ダイアログを承認すると、ブートローダー・アプリ・区画表・声・辞書・ユーザー辞書を一式で書き込みます。キャンセル時は書き込みません。

v5.1 以前では、書き込み後の最初の起動などで、起動中に 1 回自動で再起動することがありました。v5.1.1 でこの不具合を直しました。v5.1 以前を書き込んだ端末は自動では直らないので、v5.1.1 を書き込み直してください。直ったことを確かめた端末は AtomS3R 1 台です。v5.1.1 でも再起動を繰り返すときや起動しないときは、別の問題の可能性があります。

書き込み後は USB を切断し、Bluetooth で nonkitts-v5 に接続すると、文の発話テストと音量調整ができます。Bluetooth の発話は UTF-8 126 バイトまで。音量は再起動まで有効で、初期値は 60/255 です。PC の Chrome / Edge と HTTPS を使用してください。試聴ページと配布ページは相互にリンクしています。
