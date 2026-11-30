nonkiTTS v5 — 帰属と注意（js/NOTICE.txt）

1. nonkiTTS v5 は sanoTTS-jp（https://github.com/ayutaz/sanoTTS-jp 、MIT、Copyright (c) 2026 ayutaz）を参考に、
   声を作るパイプラインを大きく作り直したもの。
   このデモの再生部分（nonki_web5.wasm / nonki_web5.mjs）には sanoTTS-jp のコード（csrc/ の C99 推論コア・G2P・辞書リーダ・
   アクセント規則、esp32/main/ の漢字経路と PCM の後処理）が含まれる。その中には Open JTalk 由来の部分がある（NOTICE-openjtalk.txt）。

   この声の重みは sanoTTS-jp のエンジンや辞書（v1.x の firmware・Web デモ・Arduino ライブラリ、配布している辞書）では動作しない。
   v5 の構成のエンジン（このデモの wasm、AtomS3R の firmware）と、同梱の辞書・ユーザー辞書が必要。

2. 声の重み（model-*.bin）と再生用のコード（js/）: MIT（LICENSE.txt）。
   声は CC0 / Public Domain / Unlicense のコーパス（rohan・coeiroink・ita・aica）の文を Irodori-TTS で読ませた音声だけから学習した。
   つくよみちゃんコーパス由来の教師・ラベル・重みは使っていない（sanoTTS-jp の v1.x の重みとその LICENSE-MODEL.md は、このデモの重みには当たらない）。

3. 学習素材の音声: Irodori-TTS v4.1 Small
   このデモの声は、Irodori-TTS v4.1 Small で生成した音声を学習素材にして作った。
     Aratako/Irodori-TTS-v4.1-Small  https://huggingface.co/Aratako/Irodori-TTS-v4.1-Small
     作者: Chihiro Arata / ライセンス: MIT（本文は model card にリンクのみ: https://choosealicense.com/licenses/mit/ ）
   同 model card (License & Ethical Restrictions) の Ethical Restrictions（原文のまま引用。取得 2026-11-20）:

     1.  No Impersonation: Do not use this model to clone or impersonate the voice of any individual (e.g., voice actors, celebrities, public figures) without their explicit consent.
     2.  No Misinformation: Do not use this model to generate deepfakes or synthetic speech intended to mislead others or spread misinformation.
     3.  Voice Generation Disclaimer: When generating speech purely from text or captions without using reference audio, it is possible that the generated voice may coincidentally resemble that of a real person. This is strictly a probabilistic artifact within the latent space. The model was not trained with the intent of reproducing specific individuals.
     4.  Liability Disclaimer: The developers assume no liability for any misuse of this model. Users are solely responsible for ensuring their use of the generated content complies with applicable laws and regulations in their jurisdiction.

   このデモの利用者にも同じ制限を求める: 他人の声へのなりすまし（本人の明示的な同意がない場合）、
   および人を誤解させる・誤情報を広める目的での音声の利用はしないこと。

4. 辞書: NAIST-JDIC 由来（dict.bin.gz。学習の ids と同じ 135,000 エントリに枝刈り）。ライセンス全文は NOTICE-dictionary.txt。

5. Open JTalk（NJD / JPCommon 系）: 修正 BSD。全文は NOTICE-openjtalk.txt。

6. ユーザー辞書（user-*.bin）: 端末の誤読を直す語表と英単語の語表。本辞書とは別に引く。
   英単語の語の集合: CEFR-J Wordlist Version 1.5. 東京外国語大学 投野由紀夫研究室.（https://github.com/openlanguageprofiles/olp-en-cefrj。研究・商用とも無償、出典の明記が必要）
   読みの案: kanalizer（VOICEVOX、MIT。https://github.com/VOICEVOX/kanalizer）。見直して直した。
   型（アクセント）の強勢: The CMU Pronouncing Dictionary（Copyright (C) 1993-2015 Carnegie Mellon University、BSD 型。https://github.com/cmusphinx/cmudict）

7. 既知の制約: 聴取は 1 名・対照なし。モバイルと Safari は未測定。xRT はこの端末のブラウザでの値で実機の値ではない。


## ESP32 のファームウェアと第三者コンポーネント

- M5Stack 移植の 3 ファイル（音声出力、UI、blob_to_header.py）: Copyright (c) 2026 nnn112358、MIT。出所は https://github.com/nnn112358/SanoTTS-jp-M5StackCoreS3 。既存の出所表示をソースに保持しています。
- ESP-IDF v5.5: Apache-2.0。全文は esp32/licenses/LICENSE-APACHE-2.0.txt。
- M5Unified 0.2.25: Copyright (c) 2021 M5Stack、MIT。全文は esp32/licenses/M5Unified-LICENSE.txt。
- M5GFX 0.2.32: MIT。LovyanGFX 由来の部分は FreeBSD ライセンス。M5GFX の配布物の表示は esp32/licenses/M5GFX-LICENSE.txt。
- firmware が使用する IPA 由来の日本語フォント: IPA フォントライセンス v1.0。全文は esp32/licenses/IPA-Font-LICENSE.txt。GFXFF のフォントに関する表示は esp32/licenses/GFXFF-Font-LICENSE.txt。

これらを含むファームウェアを再配布するときは、対応するライセンスと著作権表示も同梱してください。

- ESP32 の Bluetooth 制御は ESP-IDF の NimBLE を使用。Apache-2.0、対応する全文と NOTICE は esp32/licenses/NimBLE-*。
- ブラウザ書き込みは esptool-js 0.5.5（Apache-2.0）。同梱 bundle の pako は MIT / Zlib、atob-lite は MIT、tslib は 0BSD。対応するライセンスは esp32/licenses/。
- 書き込み後の MD5 照合には spark-md5 3.0.2 の MIT オプションを使用。全文は esp32/licenses/spark-md5-LICENSE.txt。
