# ESP32 版

対象は **M5Stack AtomS3R（ESP32-S3、8 MB flash / 8 MB PSRAM）+ Atomic Echo Base（ES8311）** です。別ボードや別の音声出力基板向けの書き込みイメージではありません。

日本語 9 声（`man2`〜`man6`・`female2`〜`female5`）と英語 8 声（`man2-en`〜`man6-en`・`female2-en`〜`female4-en`）から 1 声を選んで書き込みます。ファームウェアは全声共通で、モデルと辞書はブラウザ版と同じものです。英語の声は英文だけを読みます。

## ビルド済みファームウェアを書き込む

リポジトリを取得した後、ルートで実行します。`--port` は実際のシリアルポートへ替えてください。

```sh
python3 -m venv .venv
source .venv/bin/activate
python -m pip install 'esptool==4.12.0'
python scripts/distribution.py check
python esp32/flash.py --voice man2 --port /dev/ttyACM0 --dry-run
python esp32/flash.py --voice man2 --port /dev/ttyACM0
```

別の声は `--voice female2` や `--voice man2-en` のように指定します。日本語の声に `--dialect kansai` を足すと、関西弁の抑揚になります（文は書いたとおりに読みます）。bootloader・partition table・app・声・辞書・ユーザー辞書（日本語の声だけ）をまとめて書き込むので、以前のファームウェアと区画構成を置き換えます。必要な旧ファームウェアはあらかじめ手元に保存してください。

v5.1 以前では、書き込み後の最初の起動などで、起動中に 1 回自動で再起動することがありました。v5.1.1 でこの不具合を直しました。v5.1 以前を書き込んだ端末は自動では直らないので、v5.1.1 を書き込み直してください。直ったことを確かめた端末は AtomS3R 1 台です。v5.1.1 でも再起動を繰り返すときや起動しないときは、別の問題の可能性があります。

起動後に BtnA を押すと、声の言語と話し方に合わせた 3 文を順に発話します。日本語の文の例は [v5_messages/nonki_messages.h](boards/m5unified/v5_messages/nonki_messages.h) を参照してください。USB シリアルコンソール（115200 bps）へ漢字かな交じりの文（英語の声では英文）を送っても発話できます。ビルド時の音量は 60、合成 arena は 174,080 B です。

## ソースからビルド

ESP-IDF **v5.5** をインストールし、その環境を有効にしてから実行します。初回は Component Registry から M5Unified **0.2.25** と M5GFX **0.2.32** を取得するため、ネットワーク接続が必要です。

```sh
export IDF_PATH=/path/to/esp-idf
source "$IDF_PATH/export.sh"
bash esp32/build.sh
python esp32/flash.py --voice man2 --port /dev/ttyACM0 --built
```

出力は `esp32/.build/` です。ビルドは全声共通で、声は `flash.py` が別の区画に書き込みます。開発リポジトリの学習成果物や LAN のサーバーへのアクセスは不要です。

サンプル文を変えるには [nonki_messages.h](boards/m5unified/v5_messages/nonki_messages.h) を編集して再ビルドします。重みを変更せず、読みや合成の処理を改造する場合は `csrc/` と `esp32/main/` が入口です。

## 区画

| 用途 | offset | サイズ |
| --- | --- | --- |
| app | `0x10000` | `0x1c0000` |
| 声 | `0x1d0000` | `0x140000` |
| 辞書（日本語または英語） | `0x310000` | `0x2e0000` |
| ユーザー辞書（日本語の声だけ） | `0x5f0000` | `0x80000` |

ユーザー辞書は先頭 64 B の `SUD1` ヘッダー（長さと SHA-256）付きで書き込みます。`flash.py` は、ヘッダーを付けた `assets/user-image*.bin` を書き込みます。裸の `user.bin` をそのまま `0x5f0000` へ書き込まないでください。

`manifest.json` は配布するバイナリの hash を保持します。自分でビルドしたファームウェアは `--built` で選択します。コード、モデル、辞書と必要な NOTICE は対応する一式で使用してください。

## ブラウザから書き込む

https://kabayan.github.io/nonkiTTS/esp32/ を PC の Chrome / Edge で開きます。声を選び「ファームウェアを準備」で取得・照合し、USB で端末に接続して「書き込みへ進む」を押します。現在のファームウェアと区画表・声・辞書を置き換える旨のダイアログが出ます。確認して「上書きして書き込む」を押すまで書き込みは始まりません。キャンセルすると中止します。

## Bluetooth の発話・音量

書き込み後の端末名は nonkitts-v5 です。USB の書き込み接続を切断して端末が起動した後、同じページの「Bluetooth で接続」で選択します。UTF-8 126 バイトまでの文を送り、端末で発話できます。音量は ES8311 側で調整し、再起動まで有効です。初期値は 60/255（スライダーでは約 24%）。

サービス UUID は b7a60000-8e0d-4d87-a3b5-50ad1562c12f。b7a60001-8e0d-4d87-a3b5-50ad1562c12f の特性に文の UTF-8 を書き込み、0002 で実行状態を読み取り・通知、0003 に音量 0〜255 の 1 バイトを読み書きします。モデル・辞書の flash 更新は Bluetooth では行いません。
