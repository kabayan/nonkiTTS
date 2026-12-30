/* nonkiTTS — ESP32-S3 のファーム（c'-4 + 対話入力）
 *
 * ⚠️⚠️ **実機では一度も動かしていない。速度は一度も測っていない。** ⚠️⚠️
 *    ビルドは通り（ESP-IDF v5.5 / M-54）、**QEMU で起動から合成完了まで
 *    通した**（M-62）。ただし QEMU は**サイクル精度ではない**ので速度は測れない。
 *    実機で未検証なのは: 実 SRAM / 実レイテンシ / I2S の実サンプルレート /
 *    D-cache と flash mmap の相互作用 / **UART からの対話入力**。
 *
 * 流れ:
 *   flash の model パーティションを mmap
 *     → **起動セルフテスト**: 組み込みのかな中間表現を nonki_g2p() に通し、
 *        demo_ids.h の錨と ids が完全一致するか（**表と実装のずれの検出**）
 *     → その 1 文を合成（ホスト / QEMU と checksum を突き合わせるための基準）
 *     → **対話ループ**: シリアルから 1 行読んで合成、を繰り返す。
 *        行が「かな中間表現」か「漢字かな交じり文」かは nonki_g2p_classify() が
 *        決める（K-B。`!` の前置は要らない）。判定は**かな G2P の
 *        トークナイザが行末まで通るか**そのもので、手書きの文字集合ではない。
 *
 * 1 発話の中身:
 *   静的 arena で nonki_stream_init
 *     → 数チャンク先に計算してプリロール（初回 pull だけ約 6 倍重いため）
 *     → nonki_audio_start → pull → int16 → nonki_audio_write_f32 を繰り返す
 *        （音声出力の実装は nonki_audio.h の後ろ。DevKit の I2S か M5.Speaker か）
 *
 * ⚠️ **「喋った = 実時間で喋れた」ではない。** M-43 の外挿では
 *    移植可能 C / fp32 は 2.47 × RT で、音声 92.88 ms を作るのに約 229 ms かかる。
 *    **アンダーランが出るのが期待どおり**。このファームの役目は
 *    「それを正しく観測してログに出すこと」。
 */
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "nonkitts.h"
#include "nonkitts_stream.h"
#include "nonki_prof.h"

#include "g2p.h"

#include "demo_ids.h"
#include "nonki_audio.h"
#include "nonki_ble.h"
#include "nonki_console.h"
#if NONKI_ENGLISH
#include "nonki_en.h"
#endif
#include "nonki_model.h"
#include "nonki_pcm.h"
#include "nonki_ui.h"
#ifndef NONKI_ATOMS3R_NONKI_CYCLE
#define NONKI_ATOMS3R_NONKI_CYCLE 0
#endif
#ifndef NONKI_ATOMS3R_TWO_VOICES
#define NONKI_ATOMS3R_TWO_VOICES 0
#endif
#if NONKI_ATOMS3R_TWO_VOICES
/* 2 話者版（DLS-246）: female1（1 本目）と man1（2 本目）を交互に鳴らす。巡回は 2 × 3 = 6 押下。 */
#if !NONKI_ATOMS3R_NONKI_CYCLE || !defined(NONKI_MODEL_BLOB2_ENABLED)
#error "NONKI_ATOMS3R_TWO_VOICES requires NONKI_ATOMS3R_NONKI_CYCLE and NONKI_MODEL_BLOB2"
#endif
#define NONKI_BUTTON_CYCLE_COUNT 6u
#endif
#if NONKI_ATOMS3R_NONKI_CYCLE
#include "driver/gpio.h"
#include "nonki_button_cycle.h"
#endif
#include "nonki_speed.h"
#include "nonki_voicectl.h"
#include "mora_f0.h"
/* --- GD の焼き込み版（DLS-249）-----------------------------------------------
 * `-DNONKI_BAKED_BF=1 -DNONKI_BAKED_BF_HEADER=<scripts/gd_bake_fixture.py が作った nonki_baked_bf.h のあるディレクトリ>`
 * で有効。既定ではコードもデータも入らない。端末では BERT が動かないので、決まった文の
 * 音素ごとの 48 次元ベクトル bup(bf) をホストで前もって計算して .rodata に埋め込んでおき、
 * **端末が作った ids が埋め込んだ ids と完全に一致した文にだけ**渡す（一致しなければ NULL = 加算しない）。 */
#ifndef NONKI_BAKED_BF
#define NONKI_BAKED_BF 0
#endif
#if NONKI_BAKED_BF
#include "nonki_baked_bf.h"
#endif
/* --- 発話前フィラー（DLS-249 の続き。原本 20261016_hearing_atoms3r-filler.md）-----------
 * `-DNONKI_FILLER_HEADER=<scripts/filler_make.py が作った nonki_filler_pcm.h のあるディレクトリ>`（CMake が
 * NONKI_FILLER=1 を渡す）で有効。既定ではコードもデータも入らない。「えとね」「えーと」「あのね」「うーんと」
 * 「うーんとね」の 5 語（各 0.70 s の int16）から 1 つを `esp_random()` で選び、**G2P と合成より先に**
 * 出力の待ち行列へ積む（nonki_audio_play_prefix。待たない）。合成した音はその後ろに続く。
 *   再生するかどうかは発話ごとのオプション: シリアルの行頭 `@filler `、C の入口は speak_* の bool 引数。
 *   ボタンの 3 文（と @next）は `NONKI_FILLER`（既定 = NONKI_FILLER。0 で鳴らさない）。
 * ⚠️ フィラーは nonki_pcm の checksum に入らない（float→int16 変換を通らない固定の int16）。
 * ⚠️ NONKI_BUFFERED=1 では意味が無い（1 発話ぶんを貯め終わるまで鳴らし始めないので、フィラーの後に無音が入る）。 */
#ifndef NONKI_FILLER
#define NONKI_FILLER 0
#endif
#if NONKI_FILLER
#include "esp_random.h"
#include "nonki_filler_pcm.h"
#endif
/* 2 話者版: man1 用の表（-DNONKI_FILLER2_HEADER=<scripts/filler_make.py --speaker man1 が作った nonki_filler_pcm2.h のあるディレクトリ>。
 * CMake が NONKI_FILLER2=1 を渡す）。無いビルドでは man1 の発話の前には何も鳴らさない（female1 のフィラーを流用しない）。 */
#ifndef NONKI_FILLER2
#define NONKI_FILLER2 0
#endif
#if NONKI_FILLER2
#if !NONKI_FILLER || !NONKI_ATOMS3R_TWO_VOICES
#error "NONKI_FILLER2 は NONKI_FILLER と 2 話者版（NONKI_MODEL_BLOB2）が前提"
#endif
#include "nonki_filler_pcm2.h"
#endif
#ifndef NONKI_FILLER
#define NONKI_FILLER NONKI_FILLER
#endif
#if NONKI_FILLER && !NONKI_FILLER
#error "NONKI_FILLER=1 には -DNONKI_FILLER_HEADER=<nonki_filler_pcm.h のあるディレクトリ> が要る"
#endif
#if NONKI_DUALCORE
#include "nonki_dualcore.h"
#endif

static const char *TAG = "nonkitts";

#ifndef NONKI_DUALCORE
#  define NONKI_DUALCORE 0   /* hout の2コア分割（DLS-205）。-DNONKI_DUALCORE=1 で有効 */
#endif

#if NONKI_KANJI
#include "nonki_dict.h"
#include "nonki_kanji.h"
/* ⚠️ **辞書は flash に mmap したまま使う。** RAM には読まない（12 MB ある）。 */
static jdict_t g_dict;
static bool g_dict_ok;
#if NONKI_ENGLISH
static bool g_lang_en;   /* 重みの語彙が英語（NONKI_VOCAB_EN）。dict 区画は英語の辞書 + G2P */
static bool g_en_ok;
#endif
/* DLS-308: ユーザー辞書（任意）。⚠️ **g_dict_ok とは別のフラグ**。開けなくても本辞書と漢字経路は生きる
 * （巡回モードの停止条件にも入れない）。false のとき nonki_kanji_to_ids_ex には NULL を渡す
 * = ユーザー辞書なしの旧経路と同じ。 */
static jdict_t g_udict;
static bool g_udict_ok;
/* ⚠️ **Viterbi は合成用の g_arena を borrow する。** G2P と合成は同時に
 *    走らないので、別に 192 KB 持つと DRAM が足りない（G19 で実測）。 */
#endif

/* --- 起動時に 1 文喋るか --------------------------------------------------
 *
 * **既定は「喋らない」。** 対話入力が入ったので、同じことは
 * `きょ][おわよ][いて][んきです°ね` と 1 行打てばできる。**しかも bit 単位で同じ列になる**
 * （M-63 の T1 で確認済み）。起動のたびに 1.2 秒の音声を作るのは、
 * 実機では 2.47 × RT の外挿でおよそ 3 秒の待ちになる。
 *
 * ⚠️ **ただし非対話ビルドでは唯一の出力経路。** ホスト stub
 * （`scripts/check_esp32_template.sh` のゲート 8）は `app_main()` を同期実行して
 * I2S に出た int16 を golden と突き合わせるので、ここで喋らないと比較対象が 0 sample になる。
 * **そのときゲートは「27136 sample vs 0 sample」で落ちる**（-DNONKI_BOOT_SPEAK=0 で実測）
 * ので空虚にはならないが、**ゲートが常に赤になって役に立たない**。
 * だから NONKI_INTERACTIVE=0 のときは既定で喋る。
 *
 * 実機でも「打たずに測りたい」ときは `-DNONKI_BOOT_SPEAK=1`
 * （コンソールに触れない環境・`idf.py qemu` をそのまま流す回帰確認など）。
 *
 * ⚠️ **錨との照合（`boot_selftest`）は喋るかどうかに関係なく必ず走る。**
 *    あれが「テーブルと実装がずれていない」唯一の機械的な証拠で、G2P だけで済む。 */
#ifndef NONKI_BOOT_SPEAK
#  if NONKI_INTERACTIVE
#    define NONKI_BOOT_SPEAK 0
#  else
#    define NONKI_BOOT_SPEAK 1
#  endif
#endif

/* --- 再生方式 -------------------------------------------------------------
 *
 *   0 = **ストリーミング**（既定）。プリロール後に計算しながら鳴らす。xRT が 1.0 を
 *       切らないと途切れる。**速度（xRT / アンダーラン）を測るのはこちら。**
 *   1 = 1 発話ぶんを全部計算して貯めてから鳴らす。**途切れない**が、発話開始までの
 *       待ちが合成時間そのもの（CoreS3 の報告値: 1.2 秒の文に約 2.7 秒）。
 *       貯め先は nonki_audio_begin_utterance() が確保する（PSRAM 優先。取れなければ止まる）。
 *
 *     idf.py -DNONKI_BUFFERED=1 build */
#ifndef NONKI_BUFFERED
#define NONKI_BUFFERED 0
#endif

/* --- arena ---------------------------------------------------------------
 *
 * ⚠️⚠️ **確保量を決めるのは `nonki_stream_arena_peak(n_ids)`** = max(duration フェーズ,
 *    streaming フェーズ)。**`nonki_stream_arena_used()` ではない**（[C-100](../../docs/decisions.md#c-100)）—
 *    あれは init 後の値で、`nonki_run_duration` が init の途中で取って返す
 *    3×[32][n_ids]（350 ids で 134,400 B）を含まない。
 *
 * ⚠️ **`nonki_stream_arena_needed()` も使わないこと。** 緩い上限（duration と streaming を
 *    和で足す）で、n_ids=350 に対し **256,720 B (250.7 KB)** を返す。実測の 1.87 倍。
 *
 * ⚠️ **高水位（`st.peak_used`）もそのまま確保量にしないこと。** init が通る最小 arena は
 *    ALIGN16 の切り上げと確保順の差で高水位をわずかに上回る。
 *
 * 根拠は実測（`make -C csrc arena` の 2 レーン。2026-09-18 = MEM-7 後）:
 *   |                                 | W8A32     | W8A8（実機） |
 *   | nonki_stream_arena_used(350)     | 114,128 B | 114,128 B |
 *   | **nonki_stream_arena_peak(350)** | **114,128 B** | **116,592 B** |
 *   （どちらもホストの sizeof。ターゲットは struct のポインタ幅で 1,168 B 小さい）
 *   履歴: 208 KB（D-031 / M-46）→ 176 KB（T2 / T4。M-89）→ 148 KB（MEM-5 / MEM-6 /
 *   漢字の配列を実寸に。M-140 / M-142）→ **かな 116 KB / 漢字 136 KB**（MEM-7。M-144）。
 *   ⚠️ **M-140 の 136 KB は 350 ids で落ちた**（C-100）。今の 136 KB は別の根拠（下の (a')）。
 *
 * ⚠️ 以前は漢字対応ビルドだけ 204 KB に落としていた（PSRAM 有効で IDF が DRAM を数 KB 余分に
 *    使い、208 KB では 3,776 B 溢れた）。**その分岐は消えている。**
 * ⚠️ 漢字経路（nonki_kanji.c）は G2P の間この arena を借りる。**`NONKI_KANJI_WORKBYTES` が
 *    収まること**を下の typedef で静的に検査する（計画 T4 / T10）。 */
/* ⚠️ **2026-09-18 に 148 KB → かな 116 KB / 漢字 136 KB にした**（[M-144](../../docs/measurements.md#m-144)）。
 *    効いたのは **MEM-7 = duration net の窓分割**で、**PCM は 1 bit も変わらない**
 *    （両レーンで `log_d` / `d_hat` / PCM checksum が一致。陽性対照 3 本つき = M-143）。
 *    それまでの履歴（どれも PCM 不変）: MEM-5 粒度 4 / MEM-6 ハローだけ /
 *    漢字の素性表 96 → 44 本 / K-7 のトークン表 640 → 256 本。
 *
 * ⚠️ **`-DNONKI_ARENA_BYTES=<B>` で上書きできる。** 下限は 4 つ:
 *      (a)  漢字経路の作業領域 `NONKI_KANJI_WORKBYTES`（121,856 B。**下の typedef が静的に検査**）
 *      (a') **漢字経路の Viterbi が `NONKI_KANJI_KEY_MAX` を受けられる量**
 *           = prefix + 64·(KEY_MAX+1) = **138,304 B** ← **漢字ビルドではこれが効く**（C-101）
 *      (b)  init の途中のピーク `nonki_stream_arena_peak(350)`。MEM-7 で
 *           **115,424 B（ターゲット / W8A8）まで下がった** ← **かなビルドではこれが効く**
 *      (c)  streaming のバッファ `nonki_stream_arena_used(350)` = 112,960 B（(b) に含まれる）
 *
 * ⚠️⚠️ **(b) を `nonki_stream_arena_used()` と間違えないこと**（C-100）。あれは **init 後**の値で、
 *    conv が上に取る activation 作業領域（W8A8 で 2,464 B）を**含まない**。
 *    ⚠️ **`arena_peak` 自体もそれを含んでいなかった**（[C-102](../../docs/decisions.md#c-102)）。
 *    MEM-7 の前は duration の一時領域が大きくて**偶然に安全側**だったので出なかった。
 * ⚠️ **関数なのでコンパイル時に検査できない。** `tts_task` の先頭で
 *    `nonki_stream_arena_peak(NONKI_MAX_IDS)` と突き合わせ、**足りなければ起動時に止める**。
 * ⚠️ **(a') を下げると「受け付ける入力」が変わる。** 120 KB にすると Viterbi の cap が
 *    1,568 になり、`key_n` が 784〜1024 の入力が `ERR_ANALYZE`（「経路が張れない」）になる
 *    = **今は通る入力が通らなくなる**。**辞書 blob が無いと再現できない**ので（枝刈りの
 *    頻度順位が第三者コーパス由来）、**下げない方を選んだ**。[C-101](../../docs/decisions.md#c-101) */
#ifndef NONKI_ARENA_BYTES
#  if NONKI_DEC_HEAD > 48
/* G87（幅512 の hdown/hout。`-DNONKI_DEC_HEAD=512`）。ホストの W8A8 で
 *   nonki_stream_arena_peak(53)=130,736 B / (350)=133,104 B（ターゲットは約 1.1 KB 小さい）。
 * 132 KiB = 135,168 B → ホスト値に対し余り 2,064 B。足りなければ下の起動時検査が止める。
 * ⚠️ 漢字ビルドは (a') 138,304 B が効くので 136 KiB のまま（幅512でも peak はそれより小さい）。 */
#    if NONKI_KANJI
#      define NONKI_ARENA_BYTES (136 * 1024)
#    else
#      define NONKI_ARENA_BYTES (132 * 1024)
#    endif
#  elif NONKI_KANJI
#    define NONKI_ARENA_BYTES (136 * 1024)   /* (a') 138,304 B に対し余り 960 B */
#  else
#    define NONKI_ARENA_BYTES (116 * 1024)   /* (b) 115,424 B に対し余り 3,360 B */
#  endif
#endif

/* ⚠️ **黙って確保に失敗したのを検出する二重防御**（init 後の `a.used` の検査）。
 *
 * `nonki_alloc` は失敗しても `used` を進めずに NULL を返す。かつて `nonki_stream_init` は
 * 25 回の確保のうち各グループの**最後の 1 個しか NULL 検査していなかった**ので、
 * 途中の大きい確保だけが落ちると **init が NONKI_OK を返したまま壊れた状態**になり、
 * その後 `nonki_stream_pull` の中で NULL 書き込みになった。
 * 手元では SEGV、ESP32 では StoreProhibited パニック = **ログも出ずに再起動**。
 * 今は nonki_arena の粘着フラグ `failed` と全確保の NULL 検査で「黙って失敗」は起きないが、
 * 保険として init 後の `a.used` を **コアが計算する期待値 `nonki_stream_arena_used(n_ids)`** と
 * 突き合わせる（下の run_utterance）。
 *
 * ⚠️ **以前はここに定数 `NONKI_ARENA_USED_FLOOR 192960u` があった**（ホストで測った
 *    「正しい a.used の最小 194,640 と黙って失敗した最大 191,280 の中点」）。T2 = S9 で作業領域が
 *    圧縮形になり a.used が 16,512 B 下がったので据え置けず、ホストで測り直した 180,064 B を
 *    置いたら **QEMU で「a.used が 179,296 B しかない」と拒否された**（2026-09-03）。
 *    差 768 B は `sizeof(struct nonki_stream_impl)` のポインタ幅（ホスト 64 bit / Xtensa 32 bit）。
 *    **ホストで測った定数はターゲットの a.used と一致しない**ので、定数をやめて各ターゲットが
 *    自分の sizeof から計算する関数にした。ホスト側は `make -C csrc arena` の §5 が
 *    「関数の値 == 実測 a.used」を陽性対照つきで守る。 */

#if NONKI_KANJI
/* T10 が arena へ移す予定の .bss（label_ids.c の tok[640][16] 10,240 B + nonki_kanji.c の
 * s_lab / s_tok / s_key 4,224 B）。計画 T4 のゲートは
 * `NONKI_ARENA_BYTES ≥ nonki_kanji_workbytes() + NONKI_KANJI_T10_BSS_BYTES`。
 * ⚠️ **第 2 項は下で `0u`** なので、実質 `≥ nonki_kanji_workbytes()` である
 * （「+ 14,464」と書いてあったのは T10(a) の前の形。足すと二重計上になる）。
 * C99 には _Static_assert が無いので配列の typedef で検査する（落ちると「負のサイズの配列」でコンパイルが止まる） */
/* ⚠️ **0 になった**（K-A / T10(a)）。k7 のトークン表 10,240 B と s_key / s_tok / s_lab 4,224 B は
 *    .bss から arena へ移り、NONKI_KANJI_WORKBYTES の中に入った。ここを 0 以外にすると二重計上になる。 */
#define NONKI_KANJI_T10_BSS_BYTES 0u
typedef char nonki_arena_holds_kanji_workbytes[
    (NONKI_ARENA_BYTES >= NONKI_KANJI_WORKBYTES + NONKI_KANJI_T10_BSS_BYTES) ? 1 : -1];

/* (a') ⚠️ **`NONKI_KANJI_WORKBYTES` に収まるだけでは足りない**（[C-101](../../docs/decisions.md#c-101)）。
 *
 * `jdict.c` の `analyze_impl` は `cap = arena_n / 32`（node 24 B + ends_head/next_at_end 各 4 B）
 * を取り、**`(key_n + 1) * 2 > cap` なら −1 を返す**。`NONKI_KANJI_VITERBI_N`（48 KB）は
 * cap 1,536 = `key_n` 767 までで、**`NONKI_KANJI_KEY_MAX`（1024）と整合していない。**
 * `layout()` が**余りを全部 Viterbi に渡す**ので実際には足りているだけで、
 * arena を `NONKI_KANJI_WORKBYTES` ぴったりに詰めると**長い入力が「経路が張れない」になる**。
 *
 * prefix = `NONKI_KANJI_WORKBYTES` − `NONKI_KANJI_VITERBI_N`（= 72,704 B）なので、
 * 要る arena は prefix + 64·(KEY_MAX+1) = **138,304 B**（ターゲット）。
 * ⚠️ **静的検査にはできない。** `NONKI_KANJI_WORKBYTES` は `sizeof(const char *)` を含むので
 *    ホスト（64 bit）とターゲット（32 bit）で 2,048 B 違い、`check_esp32_template.sh` §10 は
 *    **ホストで**この式をコンパイルする。**下の `tts_task` の起動時チェックで見る**
 *    （`nonki_kanji_vitbytes()` が実際に Viterbi へ渡る量を返すので、ターゲットの値で判定できる）。 */
#define NONKI_KANJI_VITERBI_PER_KEY  64u    /* 32 B/node × 2（analyze_impl の必要条件） */
#define NONKI_KANJI_VITERBI_NEEDED \
    ((size_t)NONKI_KANJI_VITERBI_PER_KEY * ((size_t)NONKI_KANJI_KEY_MAX + 1u))
#endif

/* 受け付ける ids の上限。**arena の限界ではなく学習分布の上限を採る。**
 *
 * ⚠️ **「入るか」と「まともに喋れるか」は別。** arena は 350 ids より先まで持つが、
 *    生徒が学習したのは D-017 の `max_spec_length=700`（= 350 ids 相当）までで、
 *    それを超える入力は**分布の外**になる。しかも clip[1,80] の上限に張り付くと
 *    350 ids で最大 28,000 frames = 325 秒の音声になりうる。
 *    **入力を拒否するほうが、分布外の音を黙って出すより良い。** */
#define NONKI_MAX_IDS 350

/* 既定は .bss に静的確保する。**malloc しない**（断片化させない・失敗しない）。
 * 16 バイト境界にそろえるのは PIE（SOC_SIMD_PREFERRED_DATA_ALIGNMENT = 16）のため。
 *
 * ⚠️ **ESP32（S3 でない）は dram0_0_seg が小さく、静的 208 KB が入らない**
 *    （M5Stack Core2 で 65,368 B 溢れた）。`-DNONKI_ARENA_HEAP=1` で起動時に
 *    heap_caps_malloc（PSRAM 優先 → 内部 DRAM）から取る。**PSRAM の arena は遅い**
 *    （未測定）ので、速度を測る構成では使わない。取れなければ起動時に止まる。 */
#ifndef NONKI_ARENA_HEAP
#define NONKI_ARENA_HEAP 0
#endif
#if NONKI_ARENA_HEAP
static uint8_t *g_arena;   /* tts_task の先頭で確保。16 B 境界は heap_caps_aligned_alloc が保証 */
#else
static __attribute__((aligned(16))) uint8_t g_arena[NONKI_ARENA_BYTES];
#endif

/* ⚠️ **`g_chunk` は消えた**（MEM-8。[M-145](../../docs/measurements.md#m-145)）。
 *
 * かつてここに `static float g_chunk[NONKI_CHUNK * NONKI_HOP]`（**8,192 B**）が在った。
 * あれは `nonki_stream_pull` が `obuf` から `memcpy` してくる先にしか使っておらず、
 * **`step_chunk` は引数を受け取るだけで一度も触っていなかった**（`(void)pcm;`）。
 * いまは `nonki_stream_pull_ptr` が `obuf` の中を指して返すので、**この 8,192 B は要らない**。
 *
 * ⚠️ **返ったポインタは次に pull を呼ぶまでだけ有効。** ここの消費者は 2 つとも
 *    即座に int16 へ変換してコピーするので問題ない
 *    （`nonki_audio_preroll_push` / `nonki_audio_write_f32`）。
 *    **保持するコードを足すならコピー版 `nonki_stream_pull` に戻すこと。**
 * ⚠️ スタックにも置かない（8,192 B は IDF の既定スタックに入らない）。
 *    arena の中なので、そもそもスタックは使わない。 */

/* --- 端末側 G2P ----------------------------------------------------------
 *
 * かな中間表現の側（D-010 / D-011）。表は csrc/g2p_table.h に 877 B
 * （⚠️ **951 B / 913 B と書いていたのは誤り** = C-042）。
 * 漢字かな交じり文は NONKI_KANJI ビルドの nonki_kanji_to_ids() が同じ g_ids に書く。
 *
 * ⚠️ **`nonki_g2p_capacity()` と同じ式を使う。** 上限は `2 * バイト数 + 3`。
 *    足りないと NONKI_G2P_ERR_OVERFLOW で**きれいに失敗する**（黙って切り詰めない）。
 * ⚠️ **デモ文ではなく入力バッファの最大長から決める。** 対話入力の方が長い。 */
/* ⚠️ **`nonki_g2p_capacity()` と同じ式にすること**（上限は `2 * バイト数 + 3`）。
 *    足りないと NONKI_G2P_ERR_OVERFLOW で**きれいに失敗する**（黙って切り詰めない）。
 * ⚠️ **デモ文ではなく入力バッファの最大長から決める。** 対話入力の方が長い。
 *
 * ⚠️⚠️ **`NONKI_MAX_IDS + 1`（351 本 = 1,404 B）に詰めたが、実機で戻した**
 *    （[C-108](../../docs/decisions.md#c-108)）。2,704 B 減るが、**受け付ける入力が狭まる**:
 *    `speak_line` の事前検査は `nonki_g2p_capacity(nbytes) > NONKI_G2P_IDS_CAP` で、
 *    **G2P を走らせる前**に入力バイト数だけで弾く。上限が 351 だと
 *    `2·nbytes + 3 > 351` → **174 B を超える行が全部拒否**される。
 *    実機で 264 B の行（**実 ids は 318 で上限 350 の内側**）が
 *    「入力 264 B は長すぎる」で落ちた。**「失敗の種類が変わるだけ」ではなかった。** */
#define NONKI_G2P_IDS_CAP (2 * NONKI_CONSOLE_LINE_MAX + 3)
static int32_t g_ids[NONKI_G2P_IDS_CAP];
/* DLS-474: 高さを予測する部分の入力に足す文の情報の列（csrc/pred_feats.h。g_ids と同じ並び、1 記号 5 B）。
 * 漢字経路が g_ids と一緒に書き、g_pf_n にその ids の数を残す（0 = 列なし。かな経路・列を使わない重み）。
 * 置き場は tts_task の先頭でヒープから取る（.bss を増やさない）。取れなければ NULL のまま = 列なしで喋る。 */
static uint8_t *g_pf;
static int32_t g_pf_n;
/* DLS-642: ユーザー辞書の行の 5 列目（拍の高低）を記号ごとの符号にした列（g_ids と同じ並び、1 記号 1 B）。漢字経路が書き、
 * g_pitch_n に ids の数を残す（0 = 列なし。かな経路・高低を持つ語の無い文）。置き場は g_pf と同じくヒープから取る */
static uint8_t *g_pitch;
static int32_t g_pitch_n;

/* C99 には _Static_assert が無いので配列サイズで潰す（IDF は gnu17 だが csrc に合わせる） */
typedef char nonki_g2p_cap_check[(NONKI_G2P_IDS_CAP >= NONKI_DEMO_N_IDS) ? 1 : -1];
typedef char nonki_max_ids_check[(NONKI_MAX_IDS <= NONKI_G2P_IDS_CAP) ? 1 : -1];

/* タッチで「もう一度」喋るために、最後に合成した列を覚えておく。
 * g_ids は speak_line のたびに上書きされるので、個数と元の文字列だけ別に持つ。
 * ⚠️ **G2P が失敗したら 0 にする。** そのとき g_ids は途中まで書かれた壊れた列で、
 *    前の個数のまま再生すると**それらしい音**が出てしまう（未知語が無音で消えるのと同じ壊れ方）。 */
static int32_t g_last_n_ids;
static char    g_last_text[NONKI_CONSOLE_LINE_MAX];

/* 合成タスクのスタック。nonki_irfft_1024 の 4 KB + 呼び出し段 + ログで、
 * IDF の小さい既定スタックでは足りない。**16 KB を明示する**。
 * ⚠️ 実機で `uxTaskGetStackHighWaterMark` を見て詰めること（QEMU では 11,180 B 残り）。 */
#define NONKI_TASK_STACK 16384
#define NONKI_TASK_PRIO  5

/* プリロールするチャンク数。1 チャンク = 2,048 sample = 92.88 ms */
#define NONKI_PREROLL_CHUNKS (NONKI_AUDIO_PREROLL_SAMPLES / (NONKI_CHUNK * NONKI_HOP))

/* シリアル入力を待つ単位。この間隔でタッチも見る（合成中は見ない） */
#define NONKI_POLL_MS 20

/* pull ごとの所要時間と n を控える上限。pull ごとの行は**実時間ループの中では出さず**、done: の後で
 * まとめて出す（UART 115200 の板では 1 行 ≈ 数 ms が pull と I2S write の間に入り、途切れの原因になる。
 * dt の外なので xRT には出ない = 審査 T1）。満チャンク pull の中央値もこの控えから出す。
 * 128 pull × 8 frames = 1,024 frames = 11.9 s の音声で、max_spec_length=700（8.13 s、88 pull）を
 * 超える。溢れたら以降は数えるだけ（行は出ない・中央値にも入らない。その旨を出す）。
 * ⚠️ 内部 DRAM の .bss を 128 × (4 + 1) = 640 B 食う。T1 の「メモリ 0」は arena（csrc）だけの話で、
 *    main.c はここで増える（審査 T1。以前は uint32_t × 256 = 1,024 B だった） */
#define NONKI_MAX_PULL_LOG 128
#if NONKI_CHUNK > 127
#error "pull_n は 7 bit（bit 7 は予算超過の印）。NONKI_CHUNK が 127 を超えるなら uint16_t にすること"
#endif

/* --- 段別プロファイラ（-DNONKI_PROFILE=1 のときだけ。csrc/nonki_prof.h）------------
 *
 * 時計は CCOUNT（CPU サイクル。240 MHz なら 1 サイクル = 4.17 ns）。
 * ⚠️ **QEMU ではサイクルではない**（仮想時間ベース。`-icount` なら命令数に比例）。
 *    実機の表と QEMU の表を混ぜて読まないこと。
 * ⚠️ **計測自体のコスト**: 区間の出入りで CCOUNT を読む関数を呼ぶ。`hout` は
 *    出力チャネル 1,539 本なので WCOPY / MAC の区間は 1 チャンクに約 3,000 回入る。
 *    細かい区間ほど過大に出る。速度の報告には NONKI_PROFILE=0 のビルドを使うこと。 */
#if NONKI_PROFILE
#include "esp_cpu.h"
uint32_t nonki_prof_now(void) { return esp_cpu_get_cycle_count(); }
/* 2 コア分割（DLS-205）: 作業タスクはコア 1 に固定、合成タスクはコア 0。実行者ごとにカウンタを分ける
 * （csrc/nonki_prof.h）。分割しないビルドは常に 0 */
uint32_t nonki_prof_slot(void) {
#if NONKI_DUALCORE
    return (uint32_t)(xPortGetCoreID() != 0);
#else
    return 0;
#endif
}

static void prof_report(void) {
    const uint32_t steps = nonki_prof_cnt[NONKI_PROF_STEP];
    if (steps == 0) return;
    const double step = (double)nonki_prof_acc[NONKI_PROF_STEP] / (double)steps;
    ESP_LOGI(TAG, "----- 段別プロファイル（step_chunk %u 回の平均。単位 = CCOUNT）-----", (unsigned)steps);
    ESP_LOGI(TAG, "%-8s %10s %12s %7s %12s %10s", "区間", "回数/step", "cyc/step", "%%STEP", "要素/step", "cyc/要素");
    for (int id = 0; id < NONKI_PROF_N; ++id) {
        if (id == NONKI_PROF_INIT || id == NONKI_PROF_LOOKUP) continue;   /* 発話側に出す（下） */
        const double cnt = (double)nonki_prof_cnt[id] / steps;
        const double acc = (double)nonki_prof_acc[id] / steps;
        const double n   = (double)nonki_prof_n[id] / steps;
        ESP_LOGI(TAG, "%-8s %10.2f %12.0f %6.1f%% %12.0f %10.2f", nonki_prof_name(id), cnt, acc,
                 step > 0 ? 100.0 * acc / step : 0.0, n,
                 nonki_prof_n[id] ? (double)nonki_prof_acc[id] / (double)nonki_prof_n[id] : 0.0);
    }
    /* ⚠️ DW 行には入れ子の QUANT（dw 入力の量子化 = nonki_quantize_act_i8p）が含まれる。
     *    カーネル行（QUANT / WCOPY / MAC / DW / GELU / LN / PIPE …）を単純に足すと
     *    その分が二重計上になる。 */
    ESP_LOGI(TAG, "  ⚠️ DW の cyc/step は入れ子の QUANT（dw 入力の量子化）を含む。カーネル行の合算は二重計上");
#if NONKI_DUALCORE
    /* 作業コア（core 1）の表（DLS-205）。hout の後半はここに入り、上の表（コア 0）の MAC 等には
     * 入らない。⚠️ 時間は上の表と**重なって走る**ので STEP / HEAD の壁時計に足さないこと。
     * 要素数は足してよい（主 + 作業 = 1 コア版の要素数）。 */
    ESP_LOGI(TAG, "----- 作業コア（core 1）。上の表と時間が重なる。%%STEP は上の STEP に対する比 -----");
    for (int id = 0; id < NONKI_PROF_N; ++id) {
        if (nonki_prof_cnt_w[id] == 0 && nonki_prof_n_w[id] == 0) continue;
        const double acc = (double)nonki_prof_acc_w[id] / steps;
        ESP_LOGI(TAG, "%-8s %10.2f %12.0f %6.1f%% %12.0f %10.2f", nonki_prof_name(id),
                 (double)nonki_prof_cnt_w[id] / steps, acc, step > 0 ? 100.0 * acc / step : 0.0,
                 (double)nonki_prof_n_w[id] / steps,
                 nonki_prof_n_w[id] ? (double)nonki_prof_acc_w[id] / (double)nonki_prof_n_w[id] : 0.0);
    }
    ESP_LOGI(TAG, "MAC 要素合計 = 主 %llu + 作業 %llu = %llu（1 コア版の MAC 要素数と一致するはず）",
             (unsigned long long)nonki_prof_n[NONKI_PROF_MAC], (unsigned long long)nonki_prof_n_w[NONKI_PROF_MAC],
             (unsigned long long)(nonki_prof_n[NONKI_PROF_MAC] + nonki_prof_n_w[NONKI_PROF_MAC]));
#endif
    /* ⚠️ LOOKUP は S1 で init 側に移した（pull の中では 0 回）。step で割ると
     *    「0.7%/step」のように見えて、pull の中で走っていると誤読する（PROF-1）。 */
    ESP_LOGI(TAG, "----- INIT 側（発話あたり。step で割らない）-----");
    ESP_LOGI(TAG, "INIT  : %.0f cyc / 回 (%u 回)", nonki_prof_cnt[NONKI_PROF_INIT]
             ? (double)nonki_prof_acc[NONKI_PROF_INIT] / nonki_prof_cnt[NONKI_PROF_INIT] : 0.0,
             (unsigned)nonki_prof_cnt[NONKI_PROF_INIT]);
    ESP_LOGI(TAG, "LOOKUP: %u 回 / %llu cyc（init の resolve_weights。pull の中では 0 回が期待値）",
             (unsigned)nonki_prof_cnt[NONKI_PROF_LOOKUP],
             (unsigned long long)nonki_prof_acc[NONKI_PROF_LOOKUP]);
    ESP_LOGI(TAG, "1 step = %.0f cyc（240 MHz なら %.2f ms）。⚠️ QEMU ではサイクルではない",
             step, step / 240000.0);
}
#endif

/* ⚠️ **空きだけでは足りない。** Open JTalk の一時ヒープ（1 文ピーク 97,325 B。M-71）は
 *    G2P の間だけ確保して直後に解放するので、発話の前後で free を見ても素通りする。
 *    PSRAM が無い板ではこれが**内部 DRAM に来る**ので、
 *    `minimum_free`（起動からの低水位）を併記しないと「載るか」を判断できない。 */
static void log_heap(const char *when) {
    ESP_LOGI(TAG, "%s: 内部 DRAM free %u B / 最大ブロック %u B / **低水位 %u B**", when,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

/* 話す速さ（DLS-217）。`@speed <数>` で変える。再起動で 1.0 に戻る */
static float g_speed = 1.0f;

/* --- 声の高さ・話速の切り替え（`###<話速><高さ>` 行。DLS-393）と声ごとの音量 ---------------------------------
 * 話速 F/N/S = x1.2/x1.0/x0.8（g_speed。`@speed` と同じ変数 = 後に打った方が効く）/ 高さ H/N/L = +3/0/−3 半音（g_pitch_semi）。
 * 高さは予測器の出力の F0 に一律で足す（csrc/mora_f0.h の nonki_mora_f0_set_shift。正規化値の 1 半音 = 1/(12·sd) なので、声ごとの sd が要る）。
 * 声ごとの値（ビルドで固定。vnoise と同じ渡し方。scripts/v5/voice_flags.py が run から作る）:
 *   `-DNONKI_VOICE_F0SD_V1=0.3543f`  その声のモーラ F0 予測の sd（work/moraf0/mora-f0.npz の sd）。V2 = 2 本目の声
 *   `-DNONKI_VOICE_GAIN_V1=1.12f`    その声の出力音量の倍率（nonki_pcm_set_gain。軟リミッタの前に掛かる）。V2 = 2 本目の声
 * 渡さない声は 高さ = 変えられない（H/L を指定しても 0 半音のまま警告）/ 倍率 = 1.0（掛けない）= **渡さなければ音は今と同じ**。
 * 設定は再起動まで保持。発話ごとに nonki_stream_init の**前**に voice_pre_apply する（予測器は init の中で走る）。 */
#ifndef NONKI_VOICE_F0SD_V1
#define NONKI_VOICE_F0SD_V1 0.0f
#endif
#ifndef NONKI_VOICE_GAIN_V1
#define NONKI_VOICE_GAIN_V1 1.0f
#endif
#ifndef NONKI_VOICE_F0SD_V2
#define NONKI_VOICE_F0SD_V2 0.0f
#endif
#ifndef NONKI_VOICE_GAIN_V2
#define NONKI_VOICE_GAIN_V2 1.0f
#endif
static float g_pitch_semi = 0.0f;
#if NONKI_ATOMS3R_TWO_VOICES
static const nonki_weights *g_vc_w2;               /* 2 本目の重み（tts_task が設定）。それ以外は声 1 */
#endif
static void voice_pre_apply(const nonki_weights *w) {
    float sd = (float)NONKI_VOICE_F0SD_V1, gain = (float)NONKI_VOICE_GAIN_V1;
#if NONKI_ATOMS3R_TWO_VOICES
    if (w == g_vc_w2) { sd = (float)NONKI_VOICE_F0SD_V2; gain = (float)NONKI_VOICE_GAIN_V2; }
#else
    (void)w;
#endif
    float shift = 0.0f;
    if (g_pitch_semi != 0.0f) {
        if (sd > 0.0f) shift = nonki_pitch_shift(g_pitch_semi, sd);
        else ESP_LOGW(TAG, "この声は F0 の sd が未設定（-DNONKI_VOICE_F0SD_V*）。高さは変えられない（0 半音で喋る）");
    }
    nonki_mora_f0_set_shift(shift);
    nonki_pcm_set_gain(gain);
}

/* --- 声の高さの整形（V4。C コアの nonki_stream_set_f0shape）-----------------------------------------------
 * `-DNONKI_F0_V1_K=1.5 -DNONKI_F0_V1_CENTER_HZ=402.6174 -DNONKI_F0_V1_LO_HZ=232.979 -DNONKI_F0_V1_HI_HZ=661.401`
 * （声が 2 つなら `NONKI_F0_V2_*` も。V1 = 1 本目 = NONKI_MODEL_BLOB / V2 = 2 本目 = NONKI_MODEL_BLOB2。時定数は
 *  `-DNONKI_F0_TAU_MS`、既定 75）で有効。**渡さなければコードも NVS も入らない**（既定のビルドは変わらない）。
 * k はビルド時の値が初期値で、`@f0 <声> <k>` で実行中に変え、NVS に保存して次の起動から使う。
 * 起動ログに声ごとの k・中心・範囲を必ず出す。整形は発話ごとに nonki_stream_init の直後に設定する（コアは init で既定に戻す）。 */
#if defined(NONKI_F0_V1_K) || defined(NONKI_F0_V1_CENTER_HZ)
#define NONKI_F0SHAPE 1
#else
#define NONKI_F0SHAPE 0
#endif
#if NONKI_F0SHAPE
#if !NONKI_G_EXCITE
#error "NONKI_F0_V1_* は倍音励起つきの G（-DNONKI_G_EXCITE=1）が前提"
#endif
#if !defined(NONKI_F0_V1_K) || !defined(NONKI_F0_V1_CENTER_HZ) || !defined(NONKI_F0_V1_LO_HZ) || !defined(NONKI_F0_V1_HI_HZ)
#error "NONKI_F0_V1_K / _CENTER_HZ / _LO_HZ / _HI_HZ は全部いっしょに渡すこと"
#endif
#ifndef NONKI_F0_TAU_MS
#define NONKI_F0_TAU_MS 75.0
#endif
#include "nonki_f0shape.h"
#include "nonki_f0store.h"
#if NONKI_ATOMS3R_TWO_VOICES
#if !defined(NONKI_F0_V2_K) || !defined(NONKI_F0_V2_CENTER_HZ) || !defined(NONKI_F0_V2_LO_HZ) || !defined(NONKI_F0_V2_HI_HZ)
#error "2 声ファームは NONKI_F0_V2_K / _CENTER_HZ / _LO_HZ / _HI_HZ も要る"
#endif
#define NONKI_F0_SLOTS 2
#else
#define NONKI_F0_SLOTS 1
#endif
/* ビルド時の値（k は初期値）。実行中の値は g_f0 */
static const nonki_f0shape g_f0_build[NONKI_F0_SLOTS] = {
    {NONKI_F0_V1_K, NONKI_F0_V1_CENTER_HZ, NONKI_F0_V1_LO_HZ, NONKI_F0_V1_HI_HZ, NONKI_F0_TAU_MS},
#if NONKI_ATOMS3R_TWO_VOICES
    {NONKI_F0_V2_K, NONKI_F0_V2_CENTER_HZ, NONKI_F0_V2_LO_HZ, NONKI_F0_V2_HI_HZ, NONKI_F0_TAU_MS},
#endif
};
static nonki_f0shape g_f0[NONKI_F0_SLOTS];
static bool g_f0_saved[NONKI_F0_SLOTS];            /* k が NVS から来た */
#if NONKI_ATOMS3R_TWO_VOICES
static const nonki_weights *g_f0_w2;               /* 2 本目の重み（tts_task が設定）。それ以外は声 1 */
#endif

static void f0_log_slot(int i, const char *when) {
    const nonki_f0shape *p = &g_f0[i];
    ESP_LOGI(TAG, "F0 整形 %s 声%d: k=%.3f%s（ビルド時 %.3f / %s）中心 %.4f Hz / 範囲 [%.4f, %.4f] Hz / τ %.1f ms",
             when, i + 1, p->k, p->k == 1.0 ? "（無効）" : "", g_f0_build[i].k, g_f0_saved[i] ? "NVS の保存値" : "ビルド時の値",
             p->center_hz, p->lo_hz, p->hi_hz, p->tau_ms);
}

static void f0_log_all(const char *when) {
    for (int i = 0; i < NONKI_F0_SLOTS; ++i) f0_log_slot(i, when);
}

/* 起動時に 1 回。NVS から k を読む（範囲外なら捨ててビルド時の値）。中心・範囲はビルド時の値のまま */
static void f0_boot(void) {
    const bool store = nonki_f0store_init();
    for (int i = 0; i < NONKI_F0_SLOTS; ++i) {
        g_f0[i] = g_f0_build[i];
        double k = 0.0;
        if (store && nonki_f0store_get(i, &k)) {
            if (k >= NONKI_F0CMD_K_MIN && k <= NONKI_F0CMD_K_MAX) { g_f0[i].k = k; g_f0_saved[i] = true; }
            else ESP_LOGW(TAG, "F0 整形 声%d: NVS の k=%.3f は範囲外（%.1f〜%.1f）。ビルド時の値を使う", i + 1, k,
                          NONKI_F0CMD_K_MIN, NONKI_F0CMD_K_MAX);
        }
    }
    f0_log_all("起動");
    ESP_LOGI(TAG, "F0 整形: シリアルで `@f0` = 表示 / `@f0 <声> <k>` = 変更して保存（k %.1f〜%.1f、1.0 = 無効）/ `@f0 <声> default` = ビルド時の値に戻す",
             NONKI_F0CMD_K_MIN, NONKI_F0CMD_K_MAX);
}

/* nonki_stream_init が OK を返した直後に呼ぶ。この発話に使う声の k などを設定する */
static void f0_apply(nonki_stream *st, const nonki_weights *w) {
    int slot = 0;
#if NONKI_ATOMS3R_TWO_VOICES
    if (w == g_f0_w2) slot = 1;
#else
    (void)w;
#endif
    const nonki_status r = nonki_stream_set_f0shape(st, &g_f0[slot]);
    if (r != NONKI_OK)
        ESP_LOGE(TAG, "F0 整形 声%d の設定に失敗: %s（整形なしで続ける）", slot + 1, nonki_strerror(r));
    else
        ESP_LOGI(TAG, "F0 整形 声%d: k=%.3f%s", slot + 1, g_f0[slot].k, g_f0[slot].k == 1.0 ? "（無効）" : "");
}

/* `@f0` の実行。呼ぶのはコンソールが idle のとき（発話中ではない）= NVS の書き込みで音が途切れない */
static void f0_command(int r, int slot, double k) {
    if (r == NONKI_F0CMD_SHOW) { f0_log_all("現在"); return; }
    if (r == NONKI_F0CMD_SET) {
        g_f0[slot].k = k;
        g_f0_saved[slot] = nonki_f0store_set(slot, k);
        if (!g_f0_saved[slot]) ESP_LOGW(TAG, "F0 整形 声%d: NVS に保存できなかった。この起動の間だけ有効", slot + 1);
        f0_log_slot(slot, "変更");
        return;
    }
    if (r == NONKI_F0CMD_DEFAULT) {
        g_f0[slot].k = g_f0_build[slot].k;
        const bool cleared = nonki_f0store_clear(slot);
        g_f0_saved[slot] = false;
        if (!cleared) ESP_LOGW(TAG, "F0 整形 声%d: NVS の保存を消せなかった。次の起動でまた保存値が使われうる", slot + 1);
        f0_log_slot(slot, "既定に戻した");
        return;
    }
    ESP_LOGE(TAG, "@f0 の書式: `@f0` / `@f0 %s<k>` / `@f0 %sdefault`（k は %.1f〜%.1f。声は 1〜%d）",
             NONKI_F0_SLOTS == 2 ? "<声> " : "", NONKI_F0_SLOTS == 2 ? "<声> " : "",
             NONKI_F0CMD_K_MIN, NONKI_F0CMD_K_MAX, (int)NONKI_F0_SLOTS);
}
#endif

/* --- 有声区間の雑音比を声ごとに変える（C コアの nonki_stream_set_vnoise。励起つきの G が学習した値）----------------
 * `-DNONKI_EXC_VNOISE_V1=0.3f`（声が 2 つなら `-DNONKI_EXC_VNOISE_V2=0.2f` も。V1 = 1 本目 = NONKI_MODEL_BLOB / V2 = 2 本目）。
 * **ビルド時に固定**（実行中に変える口は無い。声の G の学習時の値と合っていないと音が変わるので、利用者が触るものではない）。
 * 渡さない声は C コアの既定（NONKI_EXC_VNOISE = 0.03f）のまま = **渡さなければコードも音も今と同じ**。
 * 発話ごとに nonki_stream_init の直後・最初の pull の前に設定する（コアは init で既定に戻す）。 */
#if defined(NONKI_EXC_VNOISE_V1) || defined(NONKI_EXC_VNOISE_V2)
#define NONKI_VNOISE_BUILD 1
#else
#define NONKI_VNOISE_BUILD 0
#endif
#if NONKI_VNOISE_BUILD
#if !NONKI_G_EXCITE
#error "NONKI_EXC_VNOISE_V1 / _V2 は倍音励起つきの G（-DNONKI_G_EXCITE=1）が前提"
#endif
#ifndef NONKI_EXC_VNOISE_V1
#define NONKI_EXC_VNOISE_V1 0.0f            /* 0 = 設定しない（コアの既定のまま） */
#endif
#ifndef NONKI_EXC_VNOISE_V2
#define NONKI_EXC_VNOISE_V2 0.0f
#endif
#if NONKI_ATOMS3R_TWO_VOICES
static const nonki_weights *g_vn_w2;               /* 2 本目の重み（tts_task が設定）。それ以外は声 1 */
#endif
/* nonki_stream_init が OK を返した直後に呼ぶ */
static void vnoise_apply(nonki_stream *st, const nonki_weights *w) {
    int slot = 0;
    float v = (float)NONKI_EXC_VNOISE_V1;
#if NONKI_ATOMS3R_TWO_VOICES
    if (w == g_vn_w2) { slot = 1; v = (float)NONKI_EXC_VNOISE_V2; }
#else
    (void)w;
#endif
    if (v == 0.0f) return;
    const nonki_status r = nonki_stream_set_vnoise(st, v);
    if (r != NONKI_OK)
        ESP_LOGE(TAG, "有声区間の雑音比 声%d の設定に失敗: %s（既定のまま続ける）", slot + 1, nonki_strerror(r));
    else
        ESP_LOGI(TAG, "有声区間の雑音比 声%d: %.3f", slot + 1, v);
}
#endif

/* --- 疑問文の文末の上がり（C コアの nonki_stream_set_qrise。DLS-533〜537）------------------------------------
 * 文末に「？」系の記号がある文だけ、最後のモーラを文の中央値 + NONKI_VOICE_QRISE_V1 半音まで上げ（有声に固定、語尾で戻す）、
 * 文末を NONKI_VOICE_QBOOST_V1 dB 持ち上げる。値は利用者が試聴で採った +4 半音・+7 dB で、**倍音励起つきの G のビルドでは既定で有効**
 * （DLS-537。「？」の無い文の音は変わらない。文の途中の「？」は上げない）。
 * 声ごとに変えるなら `-DNONKI_VOICE_QRISE_V1=…f` / `_V2`、止めるなら `-DNONKI_VOICE_QRISE_V1=0.0f`。
 * 発話ごとに nonki_stream_init の直後・最初の pull の前に設定する（コアは init で無効に戻す）。 */
#define NONKI_QRISE_BUILD NONKI_G_EXCITE
#if NONKI_QRISE_BUILD
#ifndef NONKI_VOICE_QRISE_V1
#define NONKI_VOICE_QRISE_V1 4.0f           /* 0 = 上げない */
#endif
#ifndef NONKI_VOICE_QRISE_V2
#define NONKI_VOICE_QRISE_V2 4.0f
#endif
/* 文末の持ち上げ（dB、DLS-536）。生徒は文末を教師より弱めるので、上がりを掛ける声では既定で 7 dB 持ち上げる
 * （利用者が試聴 4 で選んだ値。声ごとに変えるなら -DNONKI_VOICE_QBOOST_V1=…f / _V2） */
#ifndef NONKI_VOICE_QBOOST_V1
#define NONKI_VOICE_QBOOST_V1 7.0f
#endif
#ifndef NONKI_VOICE_QBOOST_V2
#define NONKI_VOICE_QBOOST_V2 7.0f
#endif
#if NONKI_ATOMS3R_TWO_VOICES
static const nonki_weights *g_qr_w2;               /* 2 本目の重み（tts_task が設定）。それ以外は声 1 */
#endif
/* nonki_stream_init が OK を返した直後に呼ぶ */
static void qrise_apply(nonki_stream *st, const nonki_weights *w) {
    int slot = 0;
    float semi = (float)NONKI_VOICE_QRISE_V1, boost = (float)NONKI_VOICE_QBOOST_V1;
#if NONKI_ATOMS3R_TWO_VOICES
    if (w == g_qr_w2) { slot = 1; semi = (float)NONKI_VOICE_QRISE_V2; boost = (float)NONKI_VOICE_QBOOST_V2; }
#else
    (void)w;
#endif
    if (semi == 0.0f) return;
    const nonki_qrise q = {semi, 1, 1.0f, boost};
    const nonki_status r = nonki_stream_set_qrise(st, &q);
    if (r != NONKI_OK)
        ESP_LOGE(TAG, "疑問文の上がり 声%d の設定に失敗: %s（上げずに続ける）", slot + 1, nonki_strerror(r));
}
#endif

#if NONKI_ATOMS3R_NONKI_CYCLE
#define NONKI_MESSAGE_COUNT 3u
#ifdef NONKI_MESSAGES_CUSTOM
/* ビルド時に差し替える 3 文（-DNONKI_MESSAGES_HEADER=<nonki_messages.h のあるディレクトリ>）。
 * ヘッダは `static const char *const g_nonki_messages[NONKI_MESSAGE_COUNT] = {...};` を定義する。 */
#include "nonki_messages.h"
#else
static const char *const g_nonki_messages[NONKI_MESSAGE_COUNT] = {
    "私の名前はのんきちゃんです。生成エーアイ、なんでもバーにようこそ。のんびり楽しんでね。",
    "さるどらさん、やなぎさんにいっぱいお酒を飲ませましょう。いつもありがとね。",
    "この音声はアトムエススリーアールだけで生成しています。すまほとかにはつながっていませんよ。",
};
#endif
#if NONKI_ENGLISH
static const char *const g_nonki_messages_en[NONKI_MESSAGE_COUNT] = {
    "Hello! This voice is made entirely inside this little device.",
    "The weather is lovely today, so let's go for a walk.",
    "Would you like a cup of tea?",
};
#endif
static const char *const g_nonki_messages_kansai[NONKI_MESSAGE_COUNT] = {
    "今日はええ天気やなあ。",
    "この声は、ちっちゃい端末の中だけで作ってるんやで。",
    "ほんまにおおきに。",
};
/* 押下 index0（0 始まり）で鳴る文。画面に「次に押すと鳴る文」を出すために使う。
 * 2 話者版は nonki_two_voice_slot の message を引く（話者は文に影響しない）。 */
static const char *nonki_text_at(unsigned int index0) {
#if NONKI_ATOMS3R_TWO_VOICES
    uint8_t voice, message;
    nonki_two_voice_slot((uint8_t)index0, &voice, &message);
    return g_nonki_messages[message];
#else
#if NONKI_ENGLISH
    if (g_lang_en) return g_nonki_messages_en[index0 % NONKI_MESSAGE_COUNT];
#endif
    if (g_udict_ok && nonki_userdict_kansai()) return g_nonki_messages_kansai[index0 % NONKI_MESSAGE_COUNT];
    return g_nonki_messages[index0 % NONKI_MESSAGE_COUNT];
#endif
}
static nonki_button_cycle_state g_nonki_cycle;
static portMUX_TYPE g_nonki_cycle_mux = portMUX_INITIALIZER_UNLOCKED;
static bool g_nonki_overflow_notified;

static bool nonki_cycle_overflowed(void);

static void nonki_button_task(void *arg) {
    (void)arg;
    for (;;) {
        const bool pressed = gpio_get_level(GPIO_NUM_41) == 0;
        if (nonki_button_cycle_debounce(&g_nonki_cycle, pressed)) {
            portENTER_CRITICAL(&g_nonki_cycle_mux);
            (void)nonki_button_cycle_enqueue(&g_nonki_cycle);
            portEXIT_CRITICAL(&g_nonki_cycle_mux);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static bool nonki_cycle_start(void) {
    if (!nonki_ui_is_atom_s3r()) {
        ESP_LOGE(TAG, "NONKI_ATOMS3R_NONKI_CYCLE は AtomS3R 専用。検出ボードが異なるため停止");
        return false;
    }

    nonki_button_cycle_init(&g_nonki_cycle);
    const gpio_config_t button_cfg = {
        .pin_bit_mask = 1ULL << GPIO_NUM_41,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&button_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GPIO41 の入力設定に失敗: %s", esp_err_to_name(err));
        return false;
    }
    if (xTaskCreate(nonki_button_task, "nonki_button", 2048, NULL,
                    NONKI_TASK_PRIO + 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "AtomS3R ボタン入力タスクの起動に失敗");
        return false;
    }
    ESP_LOGI(TAG, "AtomS3R BtnA(GPIO41 active-low), 3-message cycle ready");
    return true;
}

static bool nonki_cycle_overflowed(void) {
    bool overflowed;
    portENTER_CRITICAL(&g_nonki_cycle_mux);
    overflowed = g_nonki_cycle.overflow;
    portEXIT_CRITICAL(&g_nonki_cycle_mux);
    return overflowed;
}

static bool nonki_cycle_ack_overflow(void) {
    bool acknowledged;
    portENTER_CRITICAL(&g_nonki_cycle_mux);
    acknowledged = nonki_button_cycle_ack_overflow(&g_nonki_cycle);
    portEXIT_CRITICAL(&g_nonki_cycle_mux);
    return acknowledged;
}

static void nonki_cycle_report_overflow(void) {
    if (!g_nonki_overflow_notified && nonki_cycle_overflowed()) {
        ESP_LOGE(TAG, "ボタン/シリアル入力キューの上限 %u に達し、新規入力を拒否しました。"
                      "受理済み入力は順に再生します",
                 (unsigned)NONKI_BUTTON_CYCLE_PENDING_MAX);
        g_nonki_overflow_notified = true;
    }
}

static bool nonki_cycle_take(uint8_t *index, uint8_t *next_index) {
    bool have_event;
    portENTER_CRITICAL(&g_nonki_cycle_mux);
    have_event = nonki_button_cycle_take(&g_nonki_cycle, index, next_index);
    portEXIT_CRITICAL(&g_nonki_cycle_mux);
    return have_event;
}

static void nonki_cycle_request(void) {
    portENTER_CRITICAL(&g_nonki_cycle_mux);
    (void)nonki_button_cycle_enqueue(&g_nonki_cycle);
    portEXIT_CRITICAL(&g_nonki_cycle_mux);
}
#endif

/* --- 1 発話 ---------------------------------------------------------------
 *
 * ⚠️ **arena も PCM 統計も発話ごとに巻き戻す。** 巻き戻さないと 2 発話目の
 *    checksum が「1 + 2 発話目」になり、しかも値は出るので気づけない。 */
#if NONKI_BAKED_BF
/* 2 話者版（DLS-246）と併用するときは、**GD を持つ blob（female1）にだけ**渡す（synth_once が nonki_has_gd(w) で切る）。
 * man1 は GD の無い普通の Acoustic なので bf は NULL = 加算しない。 */
/* 端末が作った ids が焼き込み表のどれかと完全一致したときだけ、その bf を返す。無ければ NULL（ログに出す）。
 * ⚠️ 長さだけ・ハッシュだけでは見ない。1 音素でも違えば別の文なので ids 全体を memcmp する。 */
static const float *baked_lookup(const int32_t *ids, int32_t n_ids) {
    int closest = -1;
    for (int i = 0; i < NONKI_BAKED_N; ++i) {
        const nonki_baked_t *b = &g_baked[i];
        if (b->n_ids != n_ids) continue;
        closest = i;
        if (memcmp(ids, b->ids, sizeof(int32_t) * (size_t)n_ids) == 0) {
            ESP_LOGI(TAG, "焼き込み: ids が表 %d と完全一致（%d ids）。bf を渡す", i, (int)n_ids);
            return b->bf;
        }
    }
    int first = -1;
    if (closest >= 0)
        for (int j = 0; j < n_ids; ++j)
            if (ids[j] != g_baked[closest].ids[j]) { first = j; break; }
    ESP_LOGW(TAG, "焼き込み: ids（%d 個）が表のどれとも一致しない。bf を渡さない（NULL）",
             (int)n_ids);
    if (closest >= 0)
        ESP_LOGW(TAG, "  同じ長さの表 %d と最初に違うのは ids[%d] = %d（表は %d）", closest, first,
                 (int)ids[first], (int)g_baked[closest].ids[first]);
    return NULL;
}
#endif

/* フィラーを 1 つ選んで出力の待ち行列に積む（want が false なら何もしない = ログも出さない）。
 * ⚠️ 呼ぶのは G2P の**直前**。ここで待たない（nonki_audio_play_prefix の ⚠️ を読むこと）。
 *    積んだあとで G2P が失敗するとフィラーだけが鳴る（取り消さない）。 */
/* 2 話者版: man1 の重み（tts_task が nonki_model_open2 のあとに設定）。フィラーの表は**発話に使う重みのポインタ**で選ぶ
 * （状態を別に持たない。ボタン経路でもシリアルの `@filler` でも、鳴らす声と同じ重みから決まる）。 */
#if NONKI_FILLER2
static const nonki_weights *g_man1_w;
#endif

static void filler_start(const nonki_weights *w, bool want) {
    if (!want) return;
#if !NONKI_FILLER2
    (void)w;
#endif
#if NONKI_FILLER
    const int16_t *const *pcm = g_filler_pcm;
    const size_t *len = g_filler_len;
    const char *const *name = g_filler_name;
    uint32_t count = NONKI_FILLER_COUNT;
    bool filler_is_man1 = false;
#if NONKI_FILLER2
    if (w == g_man1_w) {
        filler_is_man1 = true;
        pcm = g_filler2_pcm; len = g_filler2_len; name = g_filler2_name; count = NONKI_FILLER2_COUNT;
    }
#endif
    const uint32_t k = esp_random() % count;
    if (nonki_audio_play_prefix(pcm[k], len[k]))
        ESP_LOGI(TAG, "フィラー(%s): %s (%u sample)", filler_is_man1 ? "man1" : "female1", name[k], (unsigned)len[k]);
    else
        ESP_LOGW(TAG, "フィラー: %s を積めなかった（この出力は先積みに対応していない）。フィラー無しで続ける",
                 name[k]);
#else
    ESP_LOGW(TAG, "フィラー: このビルドには入っていない（-DNONKI_FILLER_HEADER=<dir> でビルドすること）。フィラー無しで続ける");
#endif
}

static bool synth_once(const nonki_weights *w, const int32_t *ids, int32_t n_ids) {
#if defined(NONKI_MODEL_PSRAM_SWAP) && NONKI_MODEL_PSRAM_SWAP
    nonki_model_activate(w);   /* 声が替わったら PSRAM の写しを入れ替える（nonki_model_rodata.c） */
#endif
    nonki_pcm_reset();
    voice_pre_apply(w);                /* 声の高さ・倍率。nonki_stream_init の前（予測器が init の中で走る） */
    /* DLS-474: 採る形の予測器には、漢字経路が作った列を渡す（init の中の予測器が 1 回使って外す）。
     * g_ids と一緒に作った列だけを渡す（かな経路・デモ文は g_pf_n = 0 で、全部 0 = 情報なしで走る） */
    if (g_pf && ids == g_ids && g_pf_n == n_ids && nonki_mora_f0_gru(w)) nonki_mora_f0_set_feats(g_pf, (int)n_ids);
    else nonki_mora_f0_set_feats(NULL, 0);
    /* DLS-642: 拍の高低の符号も g_ids と一緒に作った列だけを渡す（予測器の形によらない） */
    if (g_pitch && ids == g_ids && g_pitch_n == n_ids) nonki_mora_f0_set_pitch(g_pitch, (int)n_ids);
    else nonki_mora_f0_set_pitch(NULL, 0);
#if NONKI_PROFILE
    nonki_prof_reset();
#endif
    nonki_ui_status("合成中…");

    nonki_arena a;
    nonki_arena_init(&a, g_arena, NONKI_ARENA_BYTES);

    nonki_stream st;
    int64_t t_init = esp_timer_get_time();
#if NONKI_BAKED_BF
    nonki_status s = nonki_stream_init_bf(&st, w, &a, ids, n_ids,
                                        speedcmd_to_sv((float)NONKI_S_V, g_speed),
                                        nonki_has_gd(w) ? baked_lookup(ids, n_ids) : NULL);
#else
    nonki_status s = nonki_stream_init(&st, w, &a, ids, n_ids,
                                     speedcmd_to_sv((float)NONKI_S_V, g_speed));
#endif
    t_init = esp_timer_get_time() - t_init;
    if (s == NONKI_OK && nonki_mora_f0_state(w) == 3) {   /* 高さの予測の値の集計（ホストの C の値と突き合わせる。DLS-474） */
        const nonki_mora_f0_stat *ms = nonki_mora_f0_last_stat();
        ESP_LOGI(TAG, "高さの予測: モーラ %d / 無声 %d / Σv %.6f / Σ|v| %.6f", ms->n_mora, ms->n_unv, ms->sum, ms->sum_abs);
    }
    if (s != NONKI_OK) {
        ESP_LOGE(TAG, "nonki_stream_init: %s", nonki_strerror(s));
        return false;
    }
#if NONKI_F0SHAPE
    f0_apply(&st, w);                  /* 最初の pull の前（F0 ヘッドが出す前）に設定する */
#endif
#if NONKI_VNOISE_BUILD
    vnoise_apply(&st, w);              /* 同じく最初の pull の前 */
#endif
#if NONKI_QRISE_BUILD
    qrise_apply(&st, w);               /* 同じく最初の pull の前 */
#endif

    /* ⚠️ 上に書いた二重防御。init が OK でも黙って確保に失敗していることがある。
     *    期待値はコアが同じ確保一覧から計算する（ポインタ幅の差もターゲット側の sizeof で吸収） */
    {
        /* GD（acoustic.g.*）つきの blob は arena の式が違う → `_ex` + 構成ビット（GD 無しなら 0 で従来と同じ値） */
        const size_t used_expect = nonki_stream_arena_used_ex(n_ids, nonki_stream_gd_flags(w, NULL));
        if (a.used != used_expect) {
            ESP_LOGE(TAG, "nonki_stream_init は OK を返したが a.used が %u B（期待 %u B）。"
                          "**確保が黙って失敗しているか、コアの確保一覧と "
                          "nonki_stream_arena_used() がずれている** — "
                          "このまま pull すると NULL 書き込みで再起動しうる",
                     (unsigned)a.used, (unsigned)used_expect);
            ESP_LOGE(TAG, "csrc の確保を変えたなら nonki_stream_arena_used() も直し、"
                          "`make -C csrc arena` の §5 で突き合わせること");
            return false;
        }
    }

    const double audio_s = (double)st.n_frames * NONKI_HOP / NONKI_SR;
    ESP_LOGI(TAG, "init %.2f ms / %d ids / %d frames / %d sample / 音声 %.3f s",
             (double)t_init / 1000.0, (int)n_ids, (int)st.n_frames,
             (int)st.n_frames * NONKI_HOP, audio_s);
    /* ⚠️ **この `peak` は init 時点のもの**で、pull を 1 度も通っていないので
     *    conv が arena の上に取る activation 作業領域を含まない（[C-102](../../docs/decisions.md#c-102)）。
     *    **下限を知りたいなら「結果」ブロックの「arena 高水位（発話後）」を見ること。** */
    ESP_LOGI(TAG, "arena used %u B / peak %u B（⚠️ init 時点。pull 前なので act scratch を含まない）/ 確保 %u B",
             (unsigned)a.used, (unsigned)a.peak, (unsigned)NONKI_ARENA_BYTES);

    /* --- プリロール ------------------------------------------------------
     * ⚠️ **鳴らし始める前に数チャンク計算しておく。** 最初の pull だけ
     * 定常の約 6 倍かかる（ホスト実測 12.2 ms vs 2.04 ms）。受容野 38 フレームの
     * warmup で内部の step_chunk が複数回走るため。 */
#if NONKI_BUFFERED
    /* 発話の総サンプル数は init の時点で決まる。そのぶん貯めて全部計算してから鳴らす */
    if (!nonki_audio_begin_utterance((size_t)st.n_frames * NONKI_HOP)) return false;
    const int preroll_chunks = INT_MAX;   /* = 最後まで */
#else
    if (!nonki_audio_begin_utterance(NONKI_AUDIO_PREROLL_SAMPLES)) return false;
    const int preroll_chunks = NONKI_PREROLL_CHUNKS;
#endif
    const int64_t t_begin = esp_timer_get_time();
    int32_t n = 0;
    int chunks = 0;
    int64_t t_first = 0, t_rest = 0;
    int32_t total_frames = 0;
    int underruns = 0, short_pulls = 0;
    bool eos = false;
    bool ok = true;
    double t_ready_ms = 0.0;   /* goto done が下の代入を飛ばしても未初期化にならないよう先に宣言 */
    /* T1: pull ごとの dt と n を控え、done: の後で行を出す + 満チャンク pull（n == NONKI_CHUNK、
     * 初回を除く）の中央値 / 平均を出す。「定常 xRT」の定義はその中央値。
     * ⚠️ 末尾の端数 pull（n < NONKI_CHUNK）と初回 pull（warmup で step_chunk が複数回走る）は混ぜない。
     *    以前の `mean_rest`（2 回目以降の全 pull の平均）は末尾 pull を含んでいて、
     *    そこが 1 sample も出さない step を 3 回回していたため xRT が膨らんでいた。
     * ⚠️ **M-82 / M-84 の「定常 xRT」はその旧定義**で、この firmware の値とは直接比べられない
     *    （旧定義の行も T1 後は末尾 pull の step が消えているので M-82 の再現にはならない）。
     *    T1 をまたいで比べてよいのは、定義に依らない「合成合計 ms」（全 pull の dt の和）と
     *    `-DNONKI_PROFILE=1` の STEP 行（1 step のサイクル）だけ。
     * pull_n の bit 7 は「その pull が予算を超えた」印（定常ループだけ立てる） */
    static uint32_t pull_us[NONKI_MAX_PULL_LOG];
    static uint8_t  pull_n[NONKI_MAX_PULL_LOG];

    /* MEM-8: `obuf` の中を指す。**確保しない**（次の pull まで有効） */
    const float *chunk = NULL;

    for (int i = 0; i < preroll_chunks && !eos; ++i) {
        int64_t t0 = esp_timer_get_time();
        s = nonki_stream_pull_ptr(&st, &chunk, &n);
        int64_t dt = esp_timer_get_time() - t0;
        if (s != NONKI_OK) { ESP_LOGE(TAG, "pull: %s", nonki_strerror(s)); ok = false; goto done; }
        if (n <= 0) { eos = true; break; }
        if (chunks == 0) t_first = dt; else t_rest += dt;
        if (chunks < NONKI_MAX_PULL_LOG) { pull_us[chunks] = (uint32_t)dt; pull_n[chunks] = (uint8_t)n; }
        /* ⚠️ `n` は**フレーム数**。サンプル数は n * NONKI_HOP */
        if (!nonki_audio_preroll_push(chunk, (size_t)n * NONKI_HOP)) {
            ESP_LOGE(TAG, "プリロール容量の計算が合っていない。"
                          "NONKI_AUDIO_PREROLL_SAMPLES を見直すこと");
            ok = false; goto done;
        }
        total_frames += n; ++chunks;
        if (n < NONKI_CHUNK) ++short_pulls;
    }
    t_ready_ms = (double)(esp_timer_get_time() - t_begin) / 1000.0;
#if NONKI_BUFFERED
    ESP_LOGI(TAG, "全 %d チャンクを貯めた。発話開始まで %.0f ms（音声 %.3f s）",
             chunks, t_ready_ms, audio_s);
#else
    ESP_LOGI(TAG, "プリロール %d チャンク完了（初回 pull %.2f ms / 鳴らし始めまで %.0f ms）",
             chunks, (double)t_first / 1000.0, t_ready_ms);
#endif

    if (!nonki_audio_start()) { ok = false; goto done; }

    /* --- 定常ループ（ストリーミングのみ。貯める方式では eos 済みで入らない）------ */
    while (!eos) {
        int64_t t0 = esp_timer_get_time();
        s = nonki_stream_pull_ptr(&st, &chunk, &n);
        int64_t dt = esp_timer_get_time() - t0;
        if (s != NONKI_OK) { ESP_LOGE(TAG, "pull: %s", nonki_strerror(s)); ok = false; break; }
        if (n <= 0) break;

        /* ⚠️ **これが実機で最初に見るべき数値。** 1 チャンクの計算に、
         * そのチャンクが表す音声より長くかかったらアンダーラン。 */
        int64_t budget_us = (int64_t)n * NONKI_HOP * 1000000 / NONKI_SR;
        const bool over = dt > budget_us;
        if (over) ++underruns;
        /* ⚠️ ここでは ESP_LOGI しない（pull と I2S write の間に UART の時間が入る）。行は done: の後 */
        if (chunks == 0) t_first = dt; else t_rest += dt;
        if (chunks < NONKI_MAX_PULL_LOG) {
            pull_us[chunks] = (uint32_t)dt;
            pull_n[chunks] = (uint8_t)n | (over ? 0x80 : 0);
        }
        if (n < NONKI_CHUNK) ++short_pulls;
        total_frames += n; ++chunks;

        if (!nonki_audio_write_f32(chunk, (size_t)n * NONKI_HOP)) { ok = false; break; }
    }

done:
    nonki_audio_stop();
    {
        double total_audio = (double)total_frames * NONKI_HOP / NONKI_SR;
        double mean_rest = chunks > 1 ? (double)t_rest / (chunks - 1) / 1000.0 : 0.0;
        double chunk_ms = (double)NONKI_CHUNK * NONKI_HOP * 1000.0 / NONKI_SR;
        const int logged = chunks < NONKI_MAX_PULL_LOG ? chunks : NONKI_MAX_PULL_LOG;
        /* pull ごとの行（実時間ループの外で出す） */
        for (int i = 0; i < logged; ++i)
            ESP_LOGI(TAG, "pull %d: n=%d %.2f ms%s", i + 1, (int)(pull_n[i] & 0x7f),
                     (double)pull_us[i] / 1000.0, (pull_n[i] & 0x80) ? "  ← 予算超過" : "");
        if (chunks > logged)
            ESP_LOGW(TAG, "pull %d 回目以降の %d 回は控えていない（NONKI_MAX_PULL_LOG）。"
                          "中央値もそこまでの満チャンク pull だけ", logged + 1, chunks - logged);
        /* 定常 = 初回を除く満チャンク pull。控えの先頭に詰め直して中央値（挿入ソート）と平均 */
        uint32_t *full_us = pull_us;
        int n_full = 0;
        for (int i = 1; i < logged; ++i)
            if ((pull_n[i] & 0x7f) == NONKI_CHUNK) full_us[n_full++] = pull_us[i];
        double full_mean = 0.0, full_med = 0.0;
        if (n_full > 0) {
            uint64_t sum = 0;
            for (int i = 1; i < n_full; ++i) {
                uint32_t v = full_us[i]; int j = i - 1;
                while (j >= 0 && full_us[j] > v) { full_us[j + 1] = full_us[j]; --j; }
                full_us[j + 1] = v;
            }
            for (int i = 0; i < n_full; ++i) sum += full_us[i];
            full_mean = (double)sum / n_full / 1000.0;
            full_med = (n_full & 1) ? full_us[n_full / 2] / 1000.0
                                    : (full_us[n_full / 2 - 1] + full_us[n_full / 2]) / 2000.0;
        }
        /* ⚠️ 満チャンク pull が 0 回（n_frames ≤ NONKI_CHUNK の短い発話）なら xRT は**未測定**。
         *    0.000 と出すと「速い」に見えるので n/a にする（審査 T1） */
        const bool have_xrt = n_full > 0 && chunk_ms > 0;
        const double xrt = have_xrt ? full_med / chunk_ms : 0.0;
        char xrt_s[16];
        if (have_xrt) snprintf(xrt_s, sizeof xrt_s, "%.2f", xrt);
        else          snprintf(xrt_s, sizeof xrt_s, "n/a");
        const double total_ms = (double)(t_first + t_rest) / 1000.0;
        ESP_LOGI(TAG, "----- 結果 -----");
        ESP_LOGI(TAG, "pull %d 回 / %d frames / 音声 %.3f s（端数チャンク %d 回）",
                 chunks, (int)total_frames, total_audio, short_pulls);
        /* ⚠️ **発話が終わってから高水位を出す。** init の直後に出していた
         *    `peak` は **pull を 1 度も通っていない**ので、conv が arena の上に取る
         *    activation 作業領域（W8A8 で 2,464 B）を含まず、**下限を 2,464 B 小さく
         *    見せていた**（[C-102](../../docs/decisions.md#c-102)）。これが実機でも
         *    見えなかった理由である。ここが `nonki_stream_arena_peak(n_ids)` と一致する。 */
        ESP_LOGI(TAG, "arena 高水位（発話後）%u B / arena_peak(%d) の予測 %u B / 確保 %d B（余り %u B）",
                 (unsigned)a.peak, (int)n_ids,
                 (unsigned)nonki_stream_arena_peak_ex(n_ids, nonki_stream_gd_flags(w, NULL)),
                 (int)NONKI_ARENA_BYTES, (unsigned)((size_t)NONKI_ARENA_BYTES - a.peak));
        ESP_LOGI(TAG, "合成合計 %.2f ms（全 pull の dt の和。定義に依らない量 — T1 前後の比較はこれか "
                      "NONKI_PROFILE=1 の STEP 行で）/ 音声 %.3f s → 合成/音声 %.3f",
                 total_ms, total_audio, total_audio > 0 ? total_ms / 1000.0 / total_audio : 0.0);
        ESP_LOGI(TAG, "初回 pull %.2f ms / 2 回目以降 mean %.2f ms（⚠️ 末尾の端数 pull を含む。参考値）"
                      "(満チャンク 1 個 = %.2f ms の音声)",
                 (double)t_first / 1000.0, mean_rest, chunk_ms);
        ESP_LOGI(TAG, "満チャンク pull（n=%d、初回を除く %d 回）: 中央値 %.2f ms / 平均 %.2f ms",
                 (int)NONKI_CHUNK, n_full, full_med, full_mean);
        if (have_xrt)
            ESP_LOGI(TAG, "定常 xRT = %.3f（満チャンク pull の中央値 / %.2f ms。平均なら %.3f）"
                          "  ← **1.0 を超えたら実時間に間に合っていない** / 速さ x%.2f",
                     xrt, chunk_ms, full_mean / chunk_ms, (double)g_speed);
        else
            ESP_LOGW(TAG, "定常 xRT = n/a（満チャンク pull が 0 回。n_frames=%d ≤ %d の短い発話では測れない）",
                     (int)st.n_frames, (int)NONKI_CHUNK);
        ESP_LOGW(TAG, "⚠️ 「定常 xRT」の定義は T1 で変わった（旧: 2 回目以降の全 pull の平均 = 末尾 pull の"
                      "出力に寄与しない step 3 回込み）。M-82 / M-84 の値とは直接比べないこと。"
                      "上の「2 回目以降 mean」も T1 後は末尾の step が消えているので旧値の再現ではない");
#if NONKI_BUFFERED
        ESP_LOGI(TAG, "再生方式: 全部貯めてから再生（途切れ 0）/ 発話開始まで %.0f ms", t_ready_ms);
        nonki_ui_status("合成 %.1f s → 音声 %.1f s (xRT %s)",
                       t_ready_ms / 1000.0, total_audio, xrt_s);
#else
        /* ⚠️ 判定は pull ごとの `dt > その pull の音声長`。**末尾の端数 pull を含む**
         *    （端数 pull は音声長が短いので予算も短い）。実際に途切れたかは測っていない */
        ESP_LOGI(TAG, "アンダーラン %d / %d チャンク（判定は pull ごと。末尾の端数 pull を含む）",
                 underruns, chunks);
        nonki_ui_status("xRT %s  途切れ %d/%d", xrt_s, underruns, chunks);
        if (underruns > 0)
            ESP_LOGW(TAG, "途切れている。途切れない再生が要るなら -DNONKI_BUFFERED=1 "
                          "（1 発話ぶんを貯めてから鳴らす。待ちは合成時間）");
#endif
        ESP_LOGI(TAG, "int16 クリップ %u sample / 軟リミッタ %u sample",
                 (unsigned)nonki_pcm_clip_count(), (unsigned)nonki_pcm_limit_count());
        /* ⚠️ **移植が正しいことの唯一の機械的な証拠。** 「音が鳴った」ではなく
         *    この 2 つがホスト（esp32/host_stub）と一致するかで判定する。 */
        ESP_LOGI(TAG, "出力 PCM: %u sample / FNV-1a 0x%016llx",
                 (unsigned)nonki_pcm_samples(),
                 (unsigned long long)nonki_pcm_checksum());
        /* ⚠️ **checksum が違っても、ここが合っていれば丸め差。**
         *    ホストとターゲットで bit 一致は**期待できない**（float の丸めが違う）。
         *    bit 一致を主張してよいのは**同じターゲット上の 2 構成**を比べたときだけ。 */
        ESP_LOGI(TAG, "        |max| %d / Σx² %llu",
                 (int)nonki_pcm_absmax(),
                 (unsigned long long)nonki_pcm_sqsum());
        ESP_LOGI(TAG, "タスクスタック残り %u B（%d B 中）",
                 (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)),
                 (int)NONKI_TASK_STACK);
        if (underruns > 0)
            ESP_LOGW(TAG, "アンダーラン %d 回。実機の内訳は -DNONKI_PROFILE=1 で（M-82: CoreS3 / W8A8+PIE は "
                          "xRT 0.926 で 1 回残る）。途切れない再生が要るなら -DNONKI_BUFFERED=1", underruns);
#if NONKI_PROFILE
        prof_report();
#endif
    }
    return ok;
}

#if NONKI_KANJI
/* --- 漢字かな交じり文 1 行 → 合成 ----------------------------------------
 *
 * ⚠️ **ホスト（フル辞書）とは一致しない。** 枝刈りの分だけ食い違う
 *    （実測 17.79% の文。M-74 / C-050）。**既知の代償**であって欠陥ではない。
 * ⚠️ **音は一度も聞いていない。** */
static bool speak_kanji(const nonki_weights *w, const char *text, size_t nbytes, bool filler) {
    if (nbytes == 0) {
        ESP_LOGW(TAG, "空行。漢字かな交じり文を入力すること（例: 今日は良い天気ですね。）");
        return false;
    }
    if (!g_dict_ok) {
        ESP_LOGE(TAG, "辞書が開けていない。漢字モードは使えない");
        return false;
    }
    int32_t n_ids = 0;
    int n_tok = 0;
    filler_start(w, filler);   /* G2P より先に（待たずに積む）。失敗してもフィラーは鳴る */
    /* G28（K-8）: 漢字文 1 行の G2P レイテンシを実測で出す（Viterbi + NJD 4 段 + ラベル → ids） */
    const int64_t t_kg2p = esp_timer_get_time();
    /* DLS-347: 重みの語彙（埋め込みの行数）が 57 を超える案 c の重みだけ、fy を id 57 で出し、カタカナ語を 1 句・尾高にする。
     * 出荷の v4（57 行）は 0 = 今までと同じ ids。重みごとに決める（2 声のときも、鳴らす声の w で決まる）。 */
    const unsigned kj_opts = nonki_kanji_opts_for_vocab(nonki_weights_vocab(w));
    /* DLS-474: 採る形の予測器の重みなら、辞書の素性から文の情報の列も作る（語彙は重みの blob から引く） */
    nonki_pf_vocab pf_vocab;
    const int use_pf = g_pf != NULL && nonki_mora_f0_gru(w);
    int pf_ok = 0, pitch_ok = 0;
    if (use_pf) (void)nonki_mora_f0_vocab(w, &pf_vocab);
    g_pf_n = 0; g_pitch_n = 0;
    const int use_pitch = g_pitch != NULL;   /* DLS-642: 高低はユーザー辞書の行だけ。DLS-719: 短い間の印は辞書に関係なく付く */
    nonki_kanji_status ks = nonki_kanji_to_ids_pfp(&g_dict, g_udict_ok ? &g_udict : NULL, text, nbytes,
                                           g_arena, NONKI_ARENA_BYTES,
                                           g_ids, NONKI_G2P_IDS_CAP,
                                           &n_ids, &n_tok, kj_opts,
                                           use_pf ? &pf_vocab : NULL, use_pf ? g_pf : NULL, &pf_ok,
                                           use_pitch ? g_pitch : NULL, &pitch_ok);
    const double kg2p_ms = (double)(esp_timer_get_time() - t_kg2p) / 1000.0;
    if (ks != NONKI_KANJI_OK) {
        ESP_LOGE(TAG, "漢字 G2P 失敗: %s", nonki_kanji_strerror(ks));
        return false;
    }
    ESP_LOGI(TAG, "漢字 G2P: %u B -> 形態素 %d 個 / ids %d 個 / %.2f ms", (unsigned)nbytes, n_tok,
             (int)n_ids, kg2p_ms);
    if (use_pf) {
        g_pf_n = n_ids;
        uint32_t h = 2166136261u;                 /* 列の FNV-1a（ホストの bake_ids_tool --pf の列と突き合わせる） */
        for (int32_t i = 0; i < n_ids * NONKI_PF_NCOL; ++i) { h ^= g_pf[i]; h *= 16777619u; }
        ESP_LOGI(TAG, "文の情報の列: %s / FNV-1a 0x%08x", pf_ok ? "付いた" : "モーラの数が合わず全部 0", (unsigned)h);
    }
    if (use_pitch) g_pitch_n = n_ids;             /* DLS-719: 短い間の印があるので、高低を当てた語が無くても渡す */
    if (use_pitch && pitch_ok > 0) {
        uint32_t h = 2166136261u;                 /* 列の FNV-1a（ホストの bake_ids_tool --pitch の列と突き合わせる） */
        for (int32_t i = 0; i < n_ids; ++i) { h ^= g_pitch[i]; h *= 16777619u; }
        ESP_LOGI(TAG, "拍の高低: %d 語に当てる / FNV-1a 0x%08x", pitch_ok, (unsigned)h);
    } else if (use_pitch && pitch_ok < 0) {
        ESP_LOGW(TAG, "拍の高低: 高低を持つ語があるがモーラの数が合わず当てない（予測のまま）");
    }
    /* ⚠️ **合成の前に見る。** ここで見ないと Open JTalk の一時ヒープのピークが
     *    arena の使用と混ざる。PSRAM 無しの板ではこれが内部 DRAM に来る（Lane D）。 */
    log_heap("漢字 G2P 直後");
    {   /* 高水位（M-141）。⚠️ **見た入力での最大**で、上限の代わりではない。
         * `s_k4` は accent_node_t 524 B × NONKI_KANJI_MAX_TOK(96) = 50,304 B = 漢字側の最大項。 */
        const nonki_kanji_hwm_t *h = nonki_kanji_hwm();
        ESP_LOGI(TAG, "高水位 %d 発話: 形態素 %d / 素性 %d / **NJD ノード %d/%d** / ラベル %d/%d"
                      " / 最長 pos %d ctype %d cform %d orig %d pron %d read %d（枠 %d/%d）",
                 h->n_utt, h->nt, h->nf, h->nk, (int)NONKI_KANJI_MAX_TOK,
                 h->nl, (int)NONKI_KANJI_MAX_LABEL,
                 h->pos, h->ctype, h->cform, h->orig, h->pron, h->read,
                 (int)ACCENT_STR_MAX, (int)ACCENT_PRON_MAX);
    }
    if (n_ids > NONKI_MAX_IDS) {
        ESP_LOGE(TAG, "ids が %d 個で上限 %d を超えた。**喋らない**（短く区切ること）",
                 (int)n_ids, (int)NONKI_MAX_IDS);
        return false;
    }
    g_last_n_ids = n_ids;
    snprintf(g_last_text, sizeof g_last_text, "!%.*s", (int)nbytes, text);
    nonki_ui_show(NULL, g_last_text);
    return synth_once(w, g_ids, n_ids);
}
#endif

/* --- 拒否の理由を「どの文字か」まで出す -----------------------------------
 *
 * ⚠️ 未知語や記号は「黙って無音になる」のがこの入力仕様の一番危ない壊れ方なので、
 *    端末側では**必ずエラーにして位置を示す**（`err_byte`）。 */
static void log_reject(const char *text, size_t nbytes, int32_t err_byte) {
    if (err_byte < 0 || (size_t)err_byte >= nbytes) return;
    /* err_byte から先の 1 文字（最大 4 B）を見せる。**何を消せばよいか分かるように。** */
    char ch[8] = {0};
    size_t k = 0;
    for (size_t i = (size_t)err_byte; i < nbytes && k < 4; ++i, ++k) {
        ch[k] = text[i];
        if (k > 0 && ((unsigned char)text[i] & 0xC0u) != 0x80u) { ch[k] = '\0'; break; }
    }
    ESP_LOGE(TAG, "  受け付けない文字: \"%s\"（%d バイト目）", ch, (int)err_byte);
}

/* --- 入力 1 行 → 合成（かな経路）------------------------------------------ */
static bool speak_line(const nonki_weights *w, const char *text, size_t nbytes, bool filler) {
    g_last_n_ids = 0;   /* 失敗したら「もう一度」も無効にする（g_last_n_ids の ⚠️） */
    g_pf_n = 0;         /* かな経路は列を作らない（DLS-474） */
    g_pitch_n = 0;      /* 拍の高低も同じ（DLS-642） */
    if (nbytes == 0) {
        ESP_LOGW(TAG, "空行。かな中間表現を入力すること（例: きょ][おわよ][いて][んきです°ね）");
        return false;
    }
    if (nonki_g2p_capacity(nbytes) > NONKI_G2P_IDS_CAP) {
        ESP_LOGE(TAG, "入力 %u B は長すぎる（ids バッファ %d 分）",
                 (unsigned)nbytes, (int)NONKI_G2P_IDS_CAP);
        return false;
    }

    filler_start(w, filler);   /* G2P より先に（待たずに積む）。失敗してもフィラーは鳴る */
    int32_t n_ids = 0;
    nonki_g2p_info gi;
    int64_t t_g2p = esp_timer_get_time();
    nonki_g2p_status gs = nonki_g2p(text, nbytes, g_ids, NONKI_G2P_IDS_CAP, &n_ids, &gi);
    t_g2p = esp_timer_get_time() - t_g2p;

    if (gs != NONKI_G2P_OK) {
        /* ⚠️ **ここには来ないはず** — 呼び出す前に nonki_g2p_classify() が同じ
         *    トークナイザで「かな経路」と判定している。来たら 2 つがずれた印。 */
        ESP_LOGE(TAG, "G2P 失敗: %s（%d バイト目）", nonki_g2p_strerror(gs), (int)gi.err_byte);
        if (gs == NONKI_G2P_ERR_UNKNOWN) log_reject(text, nbytes, gi.err_byte);
        return false;
    }

    ESP_LOGI(TAG, "G2P: %u B -> %d ids / %.3f ms（音素 %d 個・うち PAD %d）",
             (unsigned)nbytes, (int)n_ids, (double)t_g2p / 1000.0,
             (int)gi.n_phonemes, (int)gi.n_pad_phonemes);

    /* ⚠️ **黙って落ちたものを必ず出す。** `ー`（直前に平母音が無い）と
     *    `°`（直前が平母音でない）は**例外を出さずに捨てられる**規約なので、
     *    件数を見せないと「打ったのに反映されない」に気づけない。 */
    if (gi.n_dropped_long > 0 || gi.n_dropped_devoice > 0)
        ESP_LOGW(TAG, "  ⚠️ 黙って落ちた: ー %d 個 / ° %d 個"
                      "（直前が平母音でないと効かない規約）",
                 (int)gi.n_dropped_long, (int)gi.n_dropped_devoice);

    if (n_ids > NONKI_MAX_IDS) {
        ESP_LOGE(TAG, "%d ids は上限 %d を超える。**短く区切って入力すること**",
                 (int)n_ids, (int)NONKI_MAX_IDS);
        ESP_LOGE(TAG, "  （arena は %d ids まで持つが、生徒が学習したのは "
                      "D-017 の max_spec_length=700 = %d ids 相当まで。"
                      "その外は分布外で品質を保証できない）", 520, (int)NONKI_MAX_IDS);
        return false;
    }

    /* ここまで来れば g_ids は完成した列。タッチで再生できるようにしてから喋る */
    g_last_n_ids = n_ids;
    memcpy(g_last_text, text, nbytes);
    g_last_text[nbytes] = '\0';
    nonki_ui_show(NULL, g_last_text);
    return synth_once(w, g_ids, n_ids);
}

/* --- 入力 1 行 → 経路を選んで合成（K-B / T11）------------------------------
 *
 * **`!` は要らない。** 1 本のプロンプトで「かな中間表現」と
 * 「漢字かな交じり文」の両方を受け、`nonki_g2p_classify()` が経路を決める。
 *
 * ⚠️ **経路を必ずログに出す。** どちらで読まれたかが分からないと、
 *    読み違いを見ても「辞書が悪いのか判定が悪いのか」を切り分けられない。
 * ⚠️ **拒否をそのまま残す**（`csrc/g2p.h` の `nonki_g2p_classify` を読むこと）。
 *    「中間表現 + `。`」を黙って辞書経路に回すと**それらしい音が出てしまう**。
 * ⚠️ **判定は手書きの文字集合ではない** — 凍結テーブルのトークナイザが
 *    行末まで通るかそのもの。ホスト側 `kana_g2p.classify_route()` と同じ規則で、
 *    一致は `uv run python scripts/k1/kb_route_parity.py` が測る。 */
#if NONKI_ENGLISH
static bool speak_en(const nonki_weights *w, const char *text, size_t nbytes) {
    g_last_n_ids = 0;
    g_pf_n = 0; g_pitch_n = 0;          /* 日本語の漢字経路の列は使わない */
    int32_t n_ids = 0;
    int n_g2p = 0;
    if (!g_en_ok) { ESP_LOGE(TAG, "英語の辞書が使えない（起動ログに理由がある）"); return false; }
    const int rc = nonki_en_to_ids(text, nbytes, g_ids, NONKI_G2P_IDS_CAP, &n_ids, &n_g2p);
    if (rc != 0) { ESP_LOGE(TAG, "英語の前処理に失敗: %d", rc); return false; }
    ESP_LOGI(TAG, "経路: 英語 / %d ids / 辞書に無い語 %d", (int)n_ids, n_g2p);
    if (n_ids <= 3) { ESP_LOGE(TAG, "読める英単語が無い。英語の声には英文を入力すること"); return false; }
    if (n_ids > NONKI_MAX_IDS) {
        ESP_LOGE(TAG, "ids が %d 個で上限 %d を超えた。短く区切ること", (int)n_ids, (int)NONKI_MAX_IDS);
        return false;
    }
    g_last_n_ids = n_ids;
    snprintf(g_last_text, sizeof g_last_text, "%.*s", (int)nbytes, text);
    nonki_ui_show(NULL, g_last_text);
    return synth_once(w, g_ids, n_ids);
}
#endif

static bool speak_auto(const nonki_weights *w, const char *text, size_t nbytes, bool filler) {
    if (nbytes == 0) {
        ESP_LOGW(TAG, "空行。かな中間表現か漢字かな交じり文を入力すること"
                      "（例: きょ][おわよ][いて][んきです°ね / 今日は良い天気ですね。）");
        g_last_n_ids = 0;
        return false;
    }
#if NONKI_ENGLISH
    if (g_lang_en) return speak_en(w, text, nbytes);
#endif

    nonki_g2p_status why = NONKI_G2P_OK;
    int32_t err_byte = -1;
    const nonki_g2p_route route = nonki_g2p_classify(text, nbytes, &why, &err_byte);
    ESP_LOGI(TAG, "経路: %s", nonki_g2p_route_name(route));

    if (route == NONKI_G2P_ROUTE_KANA) return speak_line(w, text, nbytes, filler);

    if (route == NONKI_G2P_ROUTE_DICT) {
#if NONKI_KANJI
        return speak_kanji(w, text, nbytes, filler);
#else
        /* ⚠️ **喋らずに理由を出す。** 辞書を持たないビルドでこの行を
         *    かな経路に無理やり通すと、読めない文字が黙って落ちる。 */
        g_last_n_ids = 0;
        ESP_LOGE(TAG, "この構成は辞書を持たないので、漢字・カタカナ・句読点は扱えない"
                      "（-DNONKI_KANJI=1 でビルドすると端末で読める）");
        log_reject(text, nbytes, err_byte);
        ESP_LOGE(TAG, "  漢字混じり文からの変換は**ホスト側**で: "
                      "uv run python scripts/to_intermediate.py \"文\"");
        return false;
#endif
    }

    /* 拒否 */
    g_last_n_ids = 0;
    if (why == NONKI_G2P_ERR_UTF8) {
        ESP_LOGE(TAG, "不正な UTF-8（%d バイト目）。端末は UTF-8 しか受けない",
                 (int)err_byte);
        return false;
    }
    ESP_LOGE(TAG, "かな中間表現として読めないのに、中間表現の記号"
                  "（[ ] # ° _ ^ $ ? ?! ?. ?~）が混じっている。**喋らない**");
    log_reject(text, nbytes, err_byte);
    ESP_LOGE(TAG, "  かな中間表現なら: **ひらがな** と [ ] # ° ー っ ん と ? ?! ?. ?~ だけ"
                  "（句読点 。、 は入れない）");
    ESP_LOGE(TAG, "  漢字かな交じり文なら: 中間表現の記号を消してから入力すること");
    return false;
}

/* --- 起動セルフテスト -----------------------------------------------------
 *
 * ⚠️ **kNonkiDemoIds は入力ではなく答え合わせの錨。** 合成に使うのは
 *    nonki_g2p() が今その場で作った g_ids の方。錨と食い違ったら**走らせない** —
 *    このファームの目的は「音が出た」ではなく「Python と同じ列になっている」ことの
 *    確認なので、ずれたまま**それらしい音**を出すのが一番悪い
 *    （未知語が無音で消えるのと同じ壊れ方）。 */
static bool boot_selftest(int32_t *n_ids_out) {
    /* ⚠️ **上の #define は nonki_g2p_capacity() の式を写したもの**（配列サイズには
     *    関数を書けない）。**2 か所にある式は必ずずれる**ので、実体と突き合わせる。 */
    if (NONKI_G2P_IDS_CAP < nonki_g2p_capacity(NONKI_DEMO_INTERMEDIATE_BYTES)) {
        ESP_LOGE(TAG, "NONKI_G2P_IDS_CAP (%d) が nonki_g2p_capacity() (%d) より小さい。"
                      "main.c の式が csrc/g2p.c とずれている",
                 (int)NONKI_G2P_IDS_CAP,
                 (int)nonki_g2p_capacity(NONKI_DEMO_INTERMEDIATE_BYTES));
        return false;
    }

    int32_t n_ids = 0;
    nonki_g2p_info gi;
    int64_t t_g2p = esp_timer_get_time();
    nonki_g2p_status gs = nonki_g2p(NONKI_DEMO_INTERMEDIATE, NONKI_DEMO_INTERMEDIATE_BYTES,
                                  g_ids, NONKI_G2P_IDS_CAP, &n_ids, &gi);
    t_g2p = esp_timer_get_time() - t_g2p;
    if (gs != NONKI_G2P_OK) {
        ESP_LOGE(TAG, "nonki_g2p: %s (err_byte=%d)", nonki_g2p_strerror(gs), (int)gi.err_byte);
        return false;
    }
    ESP_LOGI(TAG, "G2P セルフテスト: \"%s\" (%d B) -> %d ids / %.3f ms",
             NONKI_DEMO_INTERMEDIATE, (int)NONKI_DEMO_INTERMEDIATE_BYTES,
             (int)n_ids, (double)t_g2p / 1000.0);
    if (n_ids != NONKI_DEMO_N_IDS
        || memcmp(g_ids, kNonkiDemoIds, sizeof kNonkiDemoIds) != 0) {
        ESP_LOGE(TAG, "G2P の出力が demo_ids.h の錨と一致しない（%d ids / 期待 %d）。"
                      "**テーブルか実装がずれている** — "
                      "`make -C csrc g2p` と `uv run python scripts/gen_g2p_tables.py` を見ること",
                 (int)n_ids, (int)NONKI_DEMO_N_IDS);
        return false;
    }
    ESP_LOGI(TAG, "     OK  %d ids が demo_ids.h の錨と完全一致", (int)n_ids);
    /* ⚠️ **g_ids には「今その場で G2P した、錨と一致することを確認済みの列」が入っている。**
     *    起動時の 1 発話はこれをそのまま使う。個数を明示して返すのは、
     *    間に別のコードが入って g_ids が上書きされたときに気づけるようにするため。 */
    *n_ids_out = n_ids;
    return true;
}

#if NONKI_INTERACTIVE
static void print_usage(void) {
#if NONKI_ATOMS3R_NONKI_CYCLE
    ESP_LOGI(TAG, "AtomS3R: BtnA を押すと 3 つのメッセージを順番に再生");
    ESP_LOGI(TAG, "  シリアルからは @next で同じ順番に1件再生");
    ESP_LOGI(TAG, "  ###<話速F/N/S><高さH/N/L> で速さと高さを切り替え（例: ###FH 今日は。続きの文があればその設定で喋る。再起動まで保持）");
#else
    /* ⚠️ ESP_LOG ではなく素の行で出す。**貼り付けて使う手順書**なので、
     *    ログレベルで消えたりタイムスタンプが混ざったりすると読みにくい。 */
    ESP_LOGI(TAG, "==================== 対話モード ====================");
    ESP_LOGI(TAG, "1 行入力して Enter で喋る。**経路は自動で決まる**（`!` は要らない）。");
    ESP_LOGI(TAG, "  かな中間表現:  きょ][おわよ][いて][んきです°ね");
    ESP_LOGI(TAG, "  ひらがなだけ:  こんにちわ");
    ESP_LOGI(TAG, "記号:  [ 上昇 / ] 下降核 / # 句境界 / ° 無声化 / ? ?! ?. ?~ 疑問");
#if NONKI_KANJI
    /* ⚠️ **`#if NONKI_KANJI` だけでは足りない。** 辞書が開けていない
     *    （焼き損ね / 容量違い / SHA-256 不一致 = D-063）ときに
     *    「漢字をそのまま入力する」と案内すると、**打ってから拒否される**。
     *    案内は**実行時の状態**に合わせる。 */
    if (g_dict_ok) {
        ESP_LOGI(TAG, "**漢字対応ビルド**: 漢字・カタカナの文はそのまま入力する。");
        ESP_LOGI(TAG, "  例:  今日は良い天気ですね。");
        ESP_LOGI(TAG, "  （`!` を前置すると辞書経路に強制する。**試験用**）");
        /* ⚠️ **n を書く。** 同じ量が n=298 では 0.32%% に見える（C-059）。 */
        ESP_LOGI(TAG, "⚠️ 端末の辞書は枝刈りしてあるので、**ホストと 15.6%% の文で"
                      "読みが変わる**（音素では 0.63%%。n=1,495。M-99）。⚠️ 音は誰も聞いていない。");
    } else {
        ESP_LOGW(TAG, "⚠️ **漢字対応ビルドだが、辞書が使えない。**"
                      " 漢字・カタカナ・句読点は喋れない（上のログに理由がある）。");
        ESP_LOGW(TAG, "   受け付けるのは**かな中間表現とひらがなだけ**。");
        ESP_LOGW(TAG, "   辞書を焼き直すか、**その板の容量に合った**辞書を選ぶこと"
                      "（16 MB = k1-dict-438750.bin / 8 MB = k1-dict-228000-8mb.bin ほか）。");
    }
#else
    ESP_LOGI(TAG, "⚠️ **この構成は辞書を持たない**ので、漢字・カタカナ・句読点は喋れない。");
    ESP_LOGI(TAG, "   端末で読ませるなら -DNONKI_KANJI=1 でビルドする。");
    ESP_LOGI(TAG, "   そうでなければ**ホスト側**で中間表現に直す:");
    ESP_LOGI(TAG, "     uv run python scripts/to_intermediate.py \"今日は良い天気ですね。\"");
#endif
    ESP_LOGI(TAG, "⚠️ **中間表現の記号が混じったまま読めない行は拒否する**"
                  "（例: きょ][おわ…です°ね。）。黙って漢字経路に回さない。");
    ESP_LOGI(TAG, "⚠️ アクセント記号を省くと平板になる。**音は出るが正しい抑揚ではない。**");
    ESP_LOGI(TAG, "編集: BS/DEL 1 文字消す / Ctrl-U 行を消す / 上限 %d ids",
             (int)NONKI_MAX_IDS);
    ESP_LOGI(TAG, "画面があればタッチで直前の文をもう一度喋る（nonki_ui の実装次第）。");
    ESP_LOGI(TAG, "====================================================");
#endif
}
#endif

static void tts_task(void *arg) {
    (void)arg;
    log_heap("起動直後");
#if NONKI_DUALCORE
    if (!nonki_dualcore_start()) { vTaskDelete(NULL); return; }   /* 失敗は黙って1コアに落とさない */
#endif
#if NONKI_ARENA_HEAP
    g_arena = (uint8_t *)heap_caps_aligned_alloc(16, NONKI_ARENA_BYTES,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (g_arena) {
        ESP_LOGW(TAG, "arena %d B を **PSRAM** に確保 (%p)。合成は遅くなる（速度の測定には使わない）",
                 (int)NONKI_ARENA_BYTES, (void *)g_arena);
    } else {
        g_arena = (uint8_t *)heap_caps_aligned_alloc(16, NONKI_ARENA_BYTES,
                                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!g_arena) {
            ESP_LOGE(TAG, "arena %d B を確保できない（PSRAM も内部 DRAM も）", (int)NONKI_ARENA_BYTES);
            vTaskDelete(NULL); return;
        }
        ESP_LOGI(TAG, "arena %d B を内部 DRAM のヒープに確保 (%p)", (int)NONKI_ARENA_BYTES, (void *)g_arena);
    }
#else
    ESP_LOGI(TAG, "arena %d B を .bss に静的確保 (%p) / G2P の ids %d B",
             (int)NONKI_ARENA_BYTES, (void *)g_arena, (int)sizeof g_ids);
#endif

    /* DLS-474: 文の情報の列の置き場（PSRAM が在ればそこ、無ければ内部）。取れなければ列なしで喋る */
    g_pf = (uint8_t *)heap_caps_malloc((size_t)NONKI_G2P_IDS_CAP * NONKI_PF_NCOL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!g_pf) g_pf = (uint8_t *)heap_caps_malloc((size_t)NONKI_G2P_IDS_CAP * NONKI_PF_NCOL, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!g_pf) ESP_LOGW(TAG, "文の情報の列の置き場 %d B を確保できない。列なしで喋る", (int)(NONKI_G2P_IDS_CAP * NONKI_PF_NCOL));
    /* DLS-642: 拍の高低の符号の置き場（1 記号 1 B）。取れなければ高低なし（予測のまま）で喋る */
    g_pitch = (uint8_t *)heap_caps_malloc((size_t)NONKI_G2P_IDS_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!g_pitch) g_pitch = (uint8_t *)heap_caps_malloc((size_t)NONKI_G2P_IDS_CAP, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!g_pitch) ESP_LOGW(TAG, "拍の高低の置き場 %d B を確保できない。高低なしで喋る", (int)NONKI_G2P_IDS_CAP);
    {   /* DLS-477: 採る形の予測器の作業領域は PSRAM に置く（文の頭で 1 回使うだけ。合成の arena は内部 DRAM のまま大きくしない）。
         * PSRAM が無い・取れないときは渡さない = 予測器は arena から取り、下の起動時の arena の検査が足りるかを見る */
        const size_t pn = nonki_mora_f0_scratch_bytes(NONKI_MAX_IDS, 1);
        void *ps = heap_caps_aligned_alloc(16, pn, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (ps) { nonki_mora_f0_set_scratch(ps, pn); ESP_LOGI(TAG, "予測器の作業領域 %u B を PSRAM に確保 (%p)", (unsigned)pn, ps); }
        else ESP_LOGW(TAG, "予測器の作業領域 %u B を PSRAM に確保できない。arena から取る", (unsigned)pn);
    }

#if defined(NONKI_HEAD_EXT) && NONKI_HEAD_EXT
    /* hout の出力 o1539 を PSRAM に置く（csrc/nonkitts_stream.c の NONKI_HEAD_EXT）。arena からは取らない */
    {
        const size_t hb = nonki_stream_head_ext_bytes();
        float *hbuf = (float *)heap_caps_aligned_alloc(16, hb, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!hbuf) {
            ESP_LOGE(TAG, "hout の出力 %u B を PSRAM に確保できない", (unsigned)hb);
            vTaskDelete(NULL); return;
        }
        nonki_stream_set_head_ext(hbuf, hb);
        ESP_LOGI(TAG, "hout の出力 o1539 %u B を PSRAM (%p) に置く（arena の外）", (unsigned)hb, (void *)hbuf);
    }
#endif
    /* ⚠️ **arena が最長入力に足りるかを起動時に見る**（M-140）。
     *    `nonki_stream_arena_used()` は関数なのでコンパイル時に検査できず、
     *    `NONKI_ARENA_BYTES` と `NONKI_MEM_HEAD_PF` を別々に触ると
     *    **「短い文は喋れるが長い文だけ NONKI_ERR_ARENA」**という気づきにくい形になる。
     *    ここで落としておけば、組み合わせ間違いは**必ず起動時に**分かる。 */
    {
        const size_t need = nonki_stream_arena_peak(NONKI_MAX_IDS);   /* ⚠️ used ではない。C-100 */
        if (need > (size_t)NONKI_ARENA_BYTES) {
            ESP_LOGE(TAG, "arena %d B では最長入力（%d ids）に %u B 足りない。"
                          "-DNONKI_ARENA_BYTES を %u 以上にするか、-DNONKI_MEM_HEAD_PF を下げること",
                     (int)NONKI_ARENA_BYTES, (int)NONKI_MAX_IDS,
                     (unsigned)(need - (size_t)NONKI_ARENA_BYTES), (unsigned)need);
            vTaskDelete(NULL); return;
        }
        ESP_LOGI(TAG, "arena は最長入力（%d ids）に足りる: 要 %u B / 確保 %d B（余り %u B）",
                 (int)NONKI_MAX_IDS, (unsigned)need, (int)NONKI_ARENA_BYTES,
                 (unsigned)((size_t)NONKI_ARENA_BYTES - need));
    }
#if NONKI_KANJI
    /* (a') ⚠️ **Viterbi が `NONKI_KANJI_KEY_MAX` の鍵を受けられるか**（[C-101](../../docs/decisions.md#c-101)）。
     *
     * `NONKI_KANJI_WORKBYTES` に収まるだけでは足りない — `jdict_analyze` は
     * `(key_n + 1) * 2 > arena_n / 32` なら −1 を返し、`nonki_kanji_to_ids` が
     * `NONKI_KANJI_ERR_ANALYZE`（「経路が張れない」）になる。**長さの問題なのに
     * 辞書の問題だと言う**ので、ここで落として理由を出す。
     * ⚠️ **ホストの sizeof では判定できない**（`s_lab` のポインタ幅で 2,048 B 違う）。
     *    `nonki_kanji_vitbytes()` は実際に渡る量を返すので、この判定はターゲットの値で行える。 */
    {
        const size_t vit = nonki_kanji_vitbytes((size_t)NONKI_ARENA_BYTES);
        if (vit < NONKI_KANJI_VITERBI_NEEDED) {
            ESP_LOGE(TAG, "arena %d B では Viterbi に %u B しか渡らない（鍵 %u B を受けるには "
                          "%u B 要る）。-DNONKI_ARENA_BYTES を %u 以上にすること",
                     (int)NONKI_ARENA_BYTES, (unsigned)vit, (unsigned)NONKI_KANJI_KEY_MAX,
                     (unsigned)NONKI_KANJI_VITERBI_NEEDED,
                     (unsigned)(nonki_kanji_workbytes() - NONKI_KANJI_VITERBI_N
                                + NONKI_KANJI_VITERBI_NEEDED));
            vTaskDelete(NULL); return;
        }
        ESP_LOGI(TAG, "漢字 Viterbi: %u B 渡る / 鍵 %u B に要 %u B（余り %u B・cap %u node）",
                 (unsigned)vit, (unsigned)NONKI_KANJI_KEY_MAX,
                 (unsigned)NONKI_KANJI_VITERBI_NEEDED,
                 (unsigned)(vit - NONKI_KANJI_VITERBI_NEEDED), (unsigned)(vit / 32));
    }
#endif

    static nonki_weights w;
    if (!nonki_model_open(&w)) { vTaskDelete(NULL); return; }
#if NONKI_F0SHAPE
    f0_boot();                         /* 声ごとの k・中心・範囲を起動ログに出す */
#endif
#if NONKI_ATOMS3R_TWO_VOICES
    /* 2 本目（man1）。1 本目（female1）と同時に開いたままにする（nonki_weights は別々）。 */
    static nonki_weights w2;
    if (!nonki_model_open2(&w2)) { vTaskDelete(NULL); return; }
#if NONKI_F0SHAPE
    g_f0_w2 = &w2;
#endif
#if NONKI_VNOISE_BUILD
    g_vn_w2 = &w2;
#endif
#if NONKI_QRISE_BUILD
    g_qr_w2 = &w2;
#endif
    g_vc_w2 = &w2;
#if NONKI_FILLER2
    g_man1_w = &w2;
#endif
#endif

    /* GD（acoustic.g.*）つきの blob は arena のピークが大きい（`nonki_stream_arena_peak_ex`）。
     * 上の検査は blob を開く前なので GD 無しの量。ここで blob の構成ビットを使って測り直す。 */
    {
        size_t need = nonki_stream_arena_peak_ex(NONKI_MAX_IDS, nonki_stream_gd_flags(&w, NULL));
#if NONKI_ATOMS3R_TWO_VOICES
        {
            const size_t need2 = nonki_stream_arena_peak_ex(NONKI_MAX_IDS, nonki_stream_gd_flags(&w2, NULL));
            if (need2 > need) need = need2;
        }
#endif
        if (need > (size_t)NONKI_ARENA_BYTES) {
            ESP_LOGE(TAG, "GD つき blob: arena %d B では最長入力（%d ids）に %u B 足りない（要 %u B）。"
                          "-DNONKI_ARENA_BYTES を上げること",
                     (int)NONKI_ARENA_BYTES, (int)NONKI_MAX_IDS,
                     (unsigned)(need - (size_t)NONKI_ARENA_BYTES), (unsigned)need);
            vTaskDelete(NULL); return;
        }
        ESP_LOGI(TAG, "arena 検査（blob の構成 gd=%d）: 最長入力（%d ids）に要 %u B / 確保 %d B（余り %u B）",
                 nonki_stream_gd_flags(&w, NULL), (int)NONKI_MAX_IDS, (unsigned)need,
                 (int)NONKI_ARENA_BYTES, (unsigned)((size_t)NONKI_ARENA_BYTES - need));
    }

#if NONKI_INT8_ACT
    /* ⚠️ **W8A8/PIE を有効にしても、blob が fp32 なら 1 命令も効かない。**
     *    `nonki_conv1d_w` は `W.f32` があればそこで return するので、
     *    **速度が変わらないのに理由が分からない**という最悪の壊れ方をする。
     *    int8 blob だけが `<name>.scale` を持つ（fp32 blob は 0 個）ので、それで判る。 */
    {
        uint32_t dt = 0, d[4] = {0};
        uint64_t nb = 0;
        if (!nonki_tensor(&w, "duration.blocks.0.c1.weight.scale", &dt, d, &nb)) {
            ESP_LOGE(TAG, "W8A8/PIE 有効でビルドしたのに **fp32 blob** が焼かれている。"
                          "この構成では PIE は 1 命令も効かない。"
                          "int8 blob を焼くこと: -DNONKI_MODEL_BLOB=<...>/student_i8.bin");
            vTaskDelete(NULL); return;
        }
        ESP_LOGI(TAG, "W8A8 + PIE 有効 / int8 blob を確認");
#if NONKI_ATOMS3R_TWO_VOICES
        if (!nonki_tensor(&w2, "duration.blocks.0.c1.weight.scale", &dt, d, &nb)) {
            ESP_LOGE(TAG, "2 本目の blob が **fp32**。W8A8/PIE が効かない。int8 blob を渡すこと");
            vTaskDelete(NULL); return;
        }
        ESP_LOGI(TAG, "2 本目も int8 blob を確認");
#endif
    }
#endif

#if NONKI_KANJI
    /* ⚠️ **重みより後に開く。** MMU の窓は flash と PSRAM で共有なので、
     *    先に 13.5 MB を貼ると model の mmap が落ちることがある。 */
#if NONKI_ENGLISH
    g_lang_en = nonki_weights_vocab(&w) == NONKI_VOCAB_EN;
    if (g_lang_en) g_en_ok = nonki_en_open();
    else
#endif
    g_dict_ok = nonki_dict_open(&g_dict) && nonki_kanji_init();
#if NONKI_ENGLISH
    if (g_lang_en) ESP_LOGI(TAG, "英語の声。日本語の辞書は開かない");
    else
#endif
    if (!g_dict_ok)
        ESP_LOGW(TAG, "辞書を開けなかった（または作業領域を取れなかった）。"
                      "**かな入力だけ**で続ける");
    else {
        /* M-98: PSRAM の無い板ではここが効く。**起動ログに出して人が見られるようにする。** */
        ESP_LOGI(TAG, "漢字の入力上限 形態素 %d 個 → Open JTalk の一時ヒープ最大 %u B "
                      "（予算 %u B）。⚠️ PSRAM が無ければこれは内部 DRAM から来る",
                 (int)NONKI_KANJI_MAX_INPUT_TOK, (unsigned)NONKI_KANJI_OJ_MAX_BYTES,
                 (unsigned)NONKI_KANJI_OJ_BUDGET_BYTES);
        /* ⚠️ **2 つとも出す。** workbytes は「最低限これだけ要る」、
         *    Viterbi バイト数は「実際に渡る」。T10(a) で固定長の配列を
         *    arena へ移したぶん後者が減るので、減りすぎ（16 KB 未満で
         *    NONKI_KANJI_ERR_TOO_LONG）に気づけるようにしておく。 */
        ESP_LOGI(TAG, "漢字経路の作業領域 %u B（最低限）/ Viterbi に渡る %u B "
                      "（arena %d B のうち）",
                 (unsigned)nonki_kanji_workbytes(),
                 (unsigned)nonki_kanji_vitbytes(NONKI_ARENA_BYTES),
                 (int)NONKI_ARENA_BYTES);
        /* ⚠️ **静的検査だけに頼らない**（M-140）。`check_esp32_template.sh` §10 は
         *    **ホストの sizeof** で `NONKI_KANJI_WORKBYTES` を評価するので、
         *    ターゲット（32 bit ポインタ）より **小さく出る** = 甘い側に外れる
         *    （スクリプト自身がそう注記している）。ターゲットの実値で見るのはここだけ。
         *    ⚠️ 落とす理由: 足りないと `nonki_kanji_to_ids` が毎回
         *    `NONKI_KANJI_ERR_TOO_LONG` を返し、**「漢字だけ喋らない」**という
         *    原因の分かりにくい形になる。 */
        if (nonki_kanji_workbytes() > (size_t)NONKI_ARENA_BYTES) {
            ESP_LOGE(TAG, "arena %d B では漢字経路の作業領域 %u B に足りない（%u B 不足）",
                     (int)NONKI_ARENA_BYTES, (unsigned)nonki_kanji_workbytes(),
                     (unsigned)(nonki_kanji_workbytes() - (size_t)NONKI_ARENA_BYTES));
            vTaskDelete(NULL); return;
        }
        /* DLS-308: ユーザー辞書。本辞書が開けたときだけ。失敗は理由を出して使わないだけ。 */
        g_udict_ok = nonki_userdict_open(&g_udict, &g_dict);
    }
    log_heap("辞書 mmap 後");
#endif

    /* ⚠️ この順番。M5 実装では nonki_audio_setup() が M5.begin() を呼び、nonki_ui_init() はその後 */
    if (!nonki_audio_setup(NONKI_SR)) { vTaskDelete(NULL); return; }
    if (!nonki_ui_init()) { vTaskDelete(NULL); return; }
#if NONKI_ATOMS3R_NONKI_CYCLE && NONKI_KANJI
#if NONKI_ENGLISH
    if (!g_dict_ok && !g_en_ok) {
#else
    if (!g_dict_ok) {
#endif
        ESP_LOGE(TAG, "AtomS3R 3-message mode requires an opened kanji dictionary; refusing to start");
        nonki_ui_cycle_state(nonki_text_at(0));
        nonki_ui_cycle_error("辞書なし・停止");
        vTaskDelete(NULL); return;
    }
#endif
    int32_t demo_n_ids = 0;
    if (!boot_selftest(&demo_n_ids)) { vTaskDelete(NULL); return; }
#if NONKI_ATOMS3R_NONKI_CYCLE
    (void)demo_n_ids;
    ESP_LOGI(TAG, "ボタンを押すと 3 つのメッセージを順に再生。起動時は待機");
#else

#if NONKI_BOOT_SPEAK
    /* ⚠️ **ホスト / QEMU / 実機を突き合わせる基準はこの 1 文**（M-62 / M-63 の記録値）。
     *    対話入力は毎回違う列なので突き合わせに使えない。ただし**同じ中間表現を
     *    打てば同じ列になる**ことは確認済みなので、既定では喋らない（上の #define）。 */
    ESP_LOGI(TAG, "起動時の 1 発話: \"%s\"", NONKI_DEMO_TEXT);
    g_last_n_ids = demo_n_ids;
    strncpy(g_last_text, NONKI_DEMO_INTERMEDIATE, sizeof g_last_text - 1);
    nonki_ui_show(NONKI_DEMO_TEXT, NONKI_DEMO_INTERMEDIATE);
    (void)synth_once(&w, g_ids, demo_n_ids);
    log_heap("1 発話後");
#else
    (void)demo_n_ids;   /* 錨との照合だけして喋らない */
    nonki_ui_show(NONKI_DEMO_TEXT, NONKI_DEMO_INTERMEDIATE);
    nonki_ui_status("シリアルの かな> に 1 行入力");
    ESP_LOGI(TAG, "起動時は喋らない。突き合わせ用の 1 文を出すには "
                  "-DNONKI_BOOT_SPEAK=1（同じ中間表現を打っても同じ列になる）");
#endif
#endif

#if NONKI_INTERACTIVE
    if (!nonki_console_init()) {
        ESP_LOGE(TAG, "コンソールを開けなかった。対話入力は使えない");
        vTaskDelete(NULL); return;
    }
#if NONKI_ATOMS3R_NONKI_CYCLE
    if (!nonki_cycle_start()) { vTaskDelete(NULL); return; }
    nonki_ui_cycle_state(nonki_text_at(0));
#if defined(NONKI_TWO_VOICE_DEBUG_TOUR) && NONKI_TWO_VOICE_DEBUG_TOUR
    /* 試験用（DLS-246）: 起動時にボタン押下 6 回ぶんを積み、1 巡（6 発話）を流す。最終ビルドでは外す。 */
    ESP_LOGW(TAG, "NONKI_TWO_VOICE_DEBUG_TOUR: 押下 %u 回ぶんを自動で積む", (unsigned)NONKI_BUTTON_CYCLE_COUNT);
    for (unsigned k = 0; k < NONKI_BUTTON_CYCLE_COUNT; ++k) nonki_cycle_request();
#endif
#endif
    if (!nonki_ble_start()) ESP_LOGE(TAG, "Bluetooth controls could not start");
    print_usage();
    nonki_console_prompt();
    for (;;) {
        char ble_text[127]; int ble_volume;
        if (nonki_ble_take(ble_text, sizeof(ble_text), &ble_volume)) {
            if (ble_volume >= 0) {
                nonki_audio_set_volume((uint8_t)ble_volume);
                nonki_ble_volume_applied((unsigned)ble_volume);
            } else {
                nonki_ble_speaking();
                nonki_ble_complete(speak_auto(&w, ble_text, strlen(ble_text), false));
            }
        }

#if NONKI_ATOMS3R_NONKI_CYCLE
        nonki_cycle_report_overflow();
        uint8_t cycle_index, cycle_next;
        while (nonki_cycle_take(&cycle_index, &cycle_next)) {
            const unsigned int current = (unsigned int)cycle_index + 1u;
#if NONKI_ATOMS3R_TWO_VOICES
            uint8_t voice, message;
            nonki_two_voice_slot(cycle_index, &voice, &message);
            const char *text = g_nonki_messages[message];
            const nonki_weights *cur_w = voice == NONKI_TWO_VOICE_MAN1 ? &w2 : &w;
            ESP_LOGI(TAG, "話者 %s / メッセージ %u（押下 %u / %u）",
                     voice == NONKI_TWO_VOICE_MAN1 ? "man1" : "female1",
                     (unsigned)message + 1u, current, (unsigned)NONKI_BUTTON_CYCLE_COUNT);
#else
            const char *text = nonki_text_at(cycle_index);
            const nonki_weights *cur_w = &w;
#endif
            const size_t nbytes = strlen(text);
            nonki_ui_cycle_state(text);   /* 再生中は鳴っている文（2 話者版は同じ文が 2 回続くので、開始で次の文にすると音とずれる） */
            ESP_LOGI(TAG, "メッセージ %u を再生（次: %u）", current, cycle_next);
#if NONKI_ATOMS3R_TWO_VOICES
            /* フィラーは話者ごとの表（female1 = g_filler_*, man1 = g_filler2_*）。man1 の表が無いビルドでは man1 の前に何も鳴らさない
             * （female1 の声のフィラーを man1 の前に流さない）。 */
            const bool want_filler = (NONKI_FILLER != 0) && (voice == NONKI_TWO_VOICE_FEMALE1 || NONKI_FILLER2);
#else
            const bool want_filler = NONKI_FILLER != 0;
#endif
            const bool ok = speak_auto(cur_w, text, nbytes, want_filler);
            nonki_cycle_report_overflow();
            if (!ok) {
                ESP_LOGE(TAG, "メッセージ %u の合成または再生に失敗", current);
                nonki_ui_cycle_error("再生失敗");
            } else {
                nonki_ui_cycle_state(nonki_text_at((unsigned int)cycle_next - 1u));   /* 終わったら次に押すと鳴る文 */
            }
        }
        nonki_cycle_report_overflow();
        if (g_nonki_overflow_notified)
            nonki_ui_cycle_error("上限到達・新規拒否");
        if (nonki_cycle_ack_overflow()) g_nonki_overflow_notified = false;
#endif
        const char *line = NULL;
        int n = nonki_console_poll(&line, NONKI_POLL_MS);
        if (n == NONKI_CONSOLE_PENDING) {
#if !NONKI_ATOMS3R_NONKI_CYCLE
            /* 行が完成していない間はタッチを見る。**合成中はここに来ない**ので、
             * 合成中に何度触っても、戻ってきたときの 1 回ぶんにまとまる */
            if (nonki_ui_poll_touch() && g_last_n_ids > 0) {
                ESP_LOGI(TAG, "タッチ → もう一度: \"%s\" (%d ids)", g_last_text, (int)g_last_n_ids);
                (void)synth_once(&w, g_ids, g_last_n_ids);
                nonki_console_prompt();
            }
#endif
            continue;
        }
        if (n == NONKI_CONSOLE_ERROR) {
            ESP_LOGE(TAG, "コンソールの読み取りに失敗した");
            break;
        }
        if (n == NONKI_CONSOLE_TOO_LONG) {
            /* ⚠️ **切り詰めて喋らない。** 先頭だけ喋ると「端末とホストで同じ列」が崩れる */
            ESP_LOGE(TAG, "入力が %d B を超えた。**行ごと捨てた**（切り詰めていない）。"
                          "短く区切ること", (int)NONKI_CONSOLE_LINE_MAX - 1);
            nonki_console_prompt();
            continue;
        }
        /* 行頭の `@filler `（半角スペース 1 つまで含む）= この発話の前にフィラーを鳴らす。取り除いた残りが発話文字列。
         * `@next` / `@speed` など他の `@` コマンドとは先頭 7 文字が違うので衝突しない（`@filler` の直後が
         * 空白か行末のときだけ。`@fillerX` は普通の入力として扱う）。 */
        bool want_filler = false;
        if (n >= 7 && memcmp(line, "@filler", 7) == 0 && (n == 7 || line[7] == ' ')) {
            want_filler = true;
            const int skip = (n == 7) ? 7 : 8;
            line += skip;
            n -= skip;
        }
        /* 行頭の `###<話速><高さ>`（F/N/S × H/N/L）= 速さと声の高さを変える。続きの文があればその設定で喋る（`@filler` の後ろに置く）。
         * 設定は再起動まで保持。速さは `@speed` と同じ g_speed（後に打った方が効く）。不正なら何も変えずにエラー */
        {
            float vsp = g_speed, vse = g_pitch_semi; const char *vrest = NULL; size_t vrn = 0;
            const int vr = (n > 0) ? voicecmd_parse_line(line, (size_t)n, &vsp, &vse, &vrest, &vrn) : NONKI_VOICECTL_NOT_CMD;
            if (vr == NONKI_VOICECTL_BAD) {
                ESP_LOGE(TAG, "###<話速><高さ> の書式: 話速 F/N/S（x1.2/x1.0/x0.8）+ 高さ H/N/L（+3/0/-3 半音）。大文字（例: ###FH / ###NN）。"
                              "速さ x%.2f・高さ %+.0f 半音のまま", (double)g_speed, (double)g_pitch_semi);
                nonki_console_prompt();
                continue;
            }
            if (vr == NONKI_VOICECTL_OK) {
                g_speed = vsp; g_pitch_semi = vse;
                ESP_LOGI(TAG, "速さ x%.2f（s_v=%.3f）/ 高さ %+.0f 半音", (double)g_speed,
                         (double)speedcmd_to_sv((float)NONKI_S_V, g_speed), (double)g_pitch_semi);
                if (vrn == 0) { nonki_console_prompt(); continue; }
                line = vrest;
                n = (int)vrn;
            }
        }
        {
#if NONKI_ATOMS3R_NONKI_CYCLE
            if (n == 5 && memcmp(line, "@next", 5) == 0) {
                nonki_cycle_request();
                nonki_console_prompt();
                continue;
            }
#endif
#if NONKI_F0SHAPE
            {
                int f0slot = 0; double f0k = 0.0;
                const int f0r = (n > 0) ? f0cmd_parse_line(line, (size_t)n, NONKI_F0_SLOTS, &f0slot, &f0k) : NONKI_F0CMD_NOT_CMD;
                if (f0r != NONKI_F0CMD_NOT_CMD) {
                    f0_command(f0r, f0slot, f0k);
                    nonki_console_prompt();
                    continue;
                }
            }
#endif
            float sp = g_speed;
            int r = (n > 0) ? speedcmd_parse_line(line, (size_t)n, &sp) : NONKI_SPEED_NOT_CMD;
            if (r == NONKI_SPEED_OK) {
                g_speed = sp;
                ESP_LOGI(TAG, "速さ x%.2f（s_v=%.3f）", (double)g_speed,
                         (double)speedcmd_to_sv((float)NONKI_S_V, g_speed));
                nonki_console_prompt();
                continue;
            }
            if (r == NONKI_SPEED_BAD) {
                ESP_LOGE(TAG, "@speed は %.1f〜%.1f の数で指定すること（例: @speed 1.2）。速さは x%.2f のまま",
                         NONKI_SPEED_MIN, NONKI_SPEED_MAX, (double)g_speed);
                nonki_console_prompt();
                continue;
            }
        }
#if NONKI_KANJI
        /* ⚠️ **`!` は試験用の辞書強制だけに残してある**（K-B）。既定は
         *    speak_auto() が自動で決めるので、普段は前置しなくてよい。
         *    「同じ行を無理やり辞書経路に流したらどうなるか」を測るのに要る。 */
        if (n > 0 && line[0] == '!') {
            ESP_LOGI(TAG, "経路: 辞書（`!` による強制）");
            (void)speak_kanji(&w, line + 1, (size_t)n - 1, want_filler);
            nonki_console_prompt();
            continue;
        }
#endif
        (void)speak_auto(&w, line, (size_t)n, want_filler);
        nonki_console_prompt();
    }
#else
    /* ⚠️ **未使用警告よけに捨てるのではなく、コンパイル対象に残すために参照する。**
     *    ホスト stub のゲート（scripts/check_esp32_template.sh の 8）は
     *    -Werror で main.c を通すので、#if で囲うと speak_auto / speak_line だけ
     *    検査されなくなる。 */
    (void)&speak_auto;
    ESP_LOGI(TAG, "NONKI_INTERACTIVE=0 でビルドされている（ホスト stub）。対話ループには入らない");
#endif

    log_heap("終了時");
    vTaskDelete(NULL);
}

void app_main(void) {
    ESP_LOGI(TAG, "nonkiTTS ESP32-S3（**実機未検証** — esp32/README.md を読むこと）");
#if NONKI_DUALCORE
    /* コア 0 に固定（作業タスクはコア 1）。PIE を使うタスクは固定される（nonki_dualcore.c の根拠） */
    xTaskCreatePinnedToCore(tts_task, "nonki_tts", NONKI_TASK_STACK, NULL, NONKI_TASK_PRIO, NULL, 0);
#else
    xTaskCreate(tts_task, "nonki_tts", NONKI_TASK_STACK, NULL, NONKI_TASK_PRIO, NULL);
#endif
}
