nonkiTTS v5.1.1 — 帰属と注意（js/NOTICE.txt）

1. nonkiTTS v5.1.1 は sanoTTS-jp（https://github.com/ayutaz/sanoTTS-jp 、MIT、Copyright (c) 2026 ayutaz）を参考に、
   声を作るパイプラインを大きく作り直したもの。
   このデモの再生部分（nonki_web5.wasm / nonki_web5.mjs）には sanoTTS-jp のコード（csrc/ の C99 推論コア・G2P・辞書リーダ・
   アクセント規則、esp32/main/ の漢字経路と PCM の後処理）が含まれる。その中には Open JTalk 由来の部分がある（NOTICE-openjtalk.txt）。

   この声の重みは sanoTTS-jp のエンジンや辞書（v1.x の firmware・Web デモ・Arduino ライブラリ、配布している辞書）では動作しない。
   v5 の構成のエンジン（このデモの wasm、AtomS3R の firmware）と、同梱の辞書・ユーザー辞書が必要。

2. 声の重み（model-*.bin）と再生用のコード（js/）: MIT（LICENSE.txt）。
   sanoTTS-jp の v1.x の重みとその LICENSE-MODEL.md は、このデモの重みには当たらない。

   日本語の 9 声（man2〜man6・female2〜female5）:
   - man2・female2 は、CC0 / Public Domain / Unlicense のコーパス（rohan・coeiroink・ita・aica）の文を Irodori-TTS で読ませた音声だけから学習した。
     つくよみちゃんコーパス由来の教師・ラベル・重みは使っていない。
   - ほかの 7 声も、同じ 4 つのコーパスを読み込む仕組みで選んだ文を Irodori-TTS で読ませた音声から学習した。コーパスごとの内訳は確かめていない。
     man3・man5・female4 は、教師に使った Irodori-TTS の版を確かめていない。man4・man6 は v4.1-Small-MF と記録されている。
   - man6 の話者データを Irodori-TTS で作ったことは、作者の申告による。
   - man2〜man5・female3〜female5 の参照音声に、元の録音があったかどうかは分かっていない。

   英語の 8 声（man2〜man6・female2〜female4。id は -en 付き）:
   - 本文は Common Voice の sentence-collector の英文（CC0）から選んだもの。
   - 教師の音声は、同じ名前の日本語の声の参照から英語の参照音声を合成し、その参照を使って Qwen3-TTS（Apache-2.0）で本文を読ませたもの。
     英語の参照の合成は、man6 が Qwen3-TTS 1.7B Base、ほかの 7 声が Chatterbox（MIT）。man2・female2 は resemble-enhance（MIT）で整音した。
     man4 は、教師に使った Qwen3-TTS の版を確かめていない。
   - Chatterbox の出力には聞こえない透かし（Perth）が入る。この重みが出す音に残るかどうかは確かめていない。

3. 学習素材の音声: Irodori-TTS
   日本語の声は、Irodori-TTS で生成した音声を学習素材にして作った（版は上の 2）。英語の声の参照も、その日本語の声から作った。
     Aratako/Irodori-TTS-v4.1-Small  https://huggingface.co/Aratako/Irodori-TTS-v4.1-Small
     作者: Chihiro Arata / ライセンス: MIT（本文は model card にリンクのみ: https://choosealicense.com/licenses/mit/ ）
   同 model card (License & Ethical Restrictions) の Ethical Restrictions（原文のまま引用。取得 2026-11-20）:

     1.  No Impersonation: Do not use this model to clone or impersonate the voice of any individual (e.g., voice actors, celebrities, public figures) without their explicit consent.
     2.  No Misinformation: Do not use this model to generate deepfakes or synthetic speech intended to mislead others or spread misinformation.
     3.  Voice Generation Disclaimer: When generating speech purely from text or captions without using reference audio, it is possible that the generated voice may coincidentally resemble that of a real person. This is strictly a probabilistic artifact within the latent space. The model was not trained with the intent of reproducing specific individuals.
     4.  Liability Disclaimer: The developers assume no liability for any misuse of this model. Users are solely responsible for ensuring their use of the generated content complies with applicable laws and regulations in their jurisdiction.

   このデモの利用者にも、日本語・英語のどの声についても同じ制限を求める: 他人の声へのなりすまし（本人の明示的な同意がない場合）、
   および人を誤解させる・誤情報を広める目的での音声の利用はしないこと。

4. 日本語の辞書: NAIST-JDIC 由来（dict.bin.gz。学習の ids と同じ 135,000 エントリに枝刈り）。ライセンス全文は NOTICE-dictionary.txt。
   英語の辞書と読みの推定（en-dict.bin）: The CMU Pronouncing Dictionary（BSD 型）と g2p_en（Apache-2.0）。全文は NOTICE-english.txt。

5. Open JTalk（NJD / JPCommon 系）: 修正 BSD。全文は NOTICE-openjtalk.txt。

6. ユーザー辞書（user.bin。man3 は user-man3.bin、female2 は user-female2.bin。日本語の声で使う）: 端末の誤読を直す語表と英単語の語表。本辞書とは別に引く。
   ライセンス: MIT ではなく、辞書全体を CC BY-SA 4.0 で提供する（CEFR-J の語の集合を除く。下の項）。https://creativecommons.org/licenses/by-sa/4.0/
   英単語の語の集合: CEFR-J Wordlist Version 1.5。この語の集合には、CC BY-SA 4.0 ではなく、次の元の条件が適用される。
     条件: 研究・商用とも無償で使える。データセットを適切に引用すること。著作権は東京外国語大学 投野由紀夫研究室にある。
     原文: "CEFR-J vocabulary and grammar profile datasets can be used for research and commercial purposes with no charge, provided that you cite the dataset properly. The copyright belongs to Tono Laboratory at TUFS (Tokyo University of Foreign Studies). Neither CEFR-J nor Open Language Profiles is responsible or liable for any inaccuracies in the dataset or any damage resulting from using the dataset."
     引用: The CEFR-J Wordlist Version 1.5. Compiled by Yukio Tono, Tokyo University of Foreign Studies. Retrieved from http://www.cefr-j.org/download.html on 1/20/2020.
     入手元: https://github.com/openlanguageprofiles/olp-en-cefrj（上の原文と引用もここの表記）。英単語の見出しだけを使い、CEFR-J の級は辞書に入れていない。
   誤読を直す行の一部は、JSUT コーパス（basic5000）の読みのラベル jsut-label と端末の読みを比べ、違った語から作った（約 170 行）。
   ほかの行の一部も、選ぶときと確かめるときに jsut-label を使った。コーパスの音声・ラベルのファイル・文の全文は、この辞書に含まない。
     JSUT（東京大学 猿渡研究室。Ryosuke Sonobe, Shinnosuke Takamichi, Hiroshi Saruwatari）https://sites.google.com/site/shinnosuketakamichi/publication/jsut
     jsut-label（Tomoki Koriyama, Shinnosuke Takamichi）https://github.com/sarulab-speech/jsut-label
     basic5000 の文の条件（jsut-label の LICENCE.txt による）: Wikipedia 日本語版 CC BY-SA 3.0、TANAKA corpus CC BY 2.0、JSUT CC BY-SA 4.0
   語を選ぶときに読みを試した文: Wikinews 日本語版、RealPersonaChat（https://github.com/nu-dialogue/real-persona-chat 、CC BY-SA 4.0）。文はこの辞書に含まない。
   読みの案: kanalizer（VOICEVOX、MIT。https://github.com/VOICEVOX/kanalizer）。見直して直した。
   型（アクセント）の強勢: The CMU Pronouncing Dictionary（Copyright (C) 1993-2015 Carnegie Mellon University、BSD 型。https://github.com/cmusphinx/cmudict 。全文は NOTICE-english.txt）
   品詞・接続・型の値の一部: NAIST-JDIC の項目から写した。ライセンス全文は NOTICE-dictionary.txt。
   関西弁のユーザー辞書（user-kansai.bin）も MIT ではなく、辞書全体が CC BY-SA 4.0（CEFR-J の語の集合を除く）。関西弁の高低の出典（Wikibooks「京阪式アクセント（基礎）」と Wikipedia「近畿方言」「京阪式アクセント」、CC BY-SA 4.0）は NOTICE-kansai.txt（js/ の中）。

7. 歌のデモの曲（js/songs/）
   - ジングルベル: 旋律 James Lord Pierpont（1857、パブリックドメイン）。日本語の歌詞はこのプロジェクトのオリジナル（MIT）
   - どんぐりころころ: 作詞 青木存義（1879–1935）、作曲 梁田貞（1885–1959）。日本での保護期間は満了
   - 春よ来い: 作詞 相馬御風（1883–1950）、作曲 弘田龍太郎（1892–1952）。日本での保護期間は満了
   - Jingle Bells: James Lord Pierpont（1857、パブリックドメイン）
   - Twinkle Twinkle Little Star: 詞 Jane Taylor（1806）、旋律 フランスの古謡（パブリックドメイン）
   - Mary Had a Little Lamb: 詞 Sarah Josepha Hale（1830）、旋律 Lowell Mason の編曲で広まった童謡（パブリックドメイン）

8. 既知の制約: 聴取は 1 名・対照なし。モバイルと Safari は未測定。xRT はこの端末のブラウザでの値で実機の値ではない。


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
