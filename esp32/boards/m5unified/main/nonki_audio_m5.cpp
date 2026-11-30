/* nonki_audio.h の M5Unified 実装 — M5.Speaker（CoreS3: AW88298 / Core2: NS4168 / Basic: 内蔵 DAC）。
 *
 * 出所: nnn112358/SanoTTS-jp-M5StackCoreS3（MIT, Copyright (c) 2026 nnn112358）の
 *       main/nonki_speaker.cpp を、本リポジトリの nonki_audio.h の名前に合わせて取り込んだ。
 *       float → int16 と checksum は **nonki_pcm.c（唯一の実装）**を呼ぶように変え、
 *       元の逐語コピーは削った（2 か所に持たない）。
 *
 * ⚠️ **`playRaw` はデータをコピーしない。** Speaker_Class.cpp の `_play_raw` は
 *    `info.data = data;` とポインタを持つだけ。**再生が終わるまでバッファを
 *    書き換えてはいけない。** チャンクを 1 枚のバッファで使い回すと、
 *    **音は出るが前のチャンクの尾が次の内容で上書きされる**（無音にならないので
 *    「鳴った」で見落とす種類の壊れ方）。→ NONKI_SPK_NBUF 枚で回す。
 *
 * ⚠️ **キューは 1 チャンネルあたり 2 枚**（`wav_info_t wavinfo[2]`）。
 *    `_set_next_wav` は満杯のときセマフォ待ちで**ブロックする**ので、
 *    合成ループの流量制御はこれに任せる。
 *    生きているポインタは最大 2 本なので、**3 枚あれば書き込み先は必ず空き**。
 *
 * ⚠️ **サンプルレートはコアと同じ 22,050 Hz で I2S を回す**（NONKI_SPK_OUT_RATE）。
 *    `playRaw(..., 22050)` と speaker_config_t.sample_rate が一致するので M5 側の
 *    リサンプルは通らない。AW88298 は 22.05 kHz を対応レートとして持つ（レジスタ 0x06 I2SSR）。
 *    ⚠️ ESP32-S3 に APLL が無い件は変わらない。**実サンプルレートの誤差は未測定。**
 */
#include <M5Unified.h>

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "nonki_audio.h"
#include "nonki_pcm.h"

static const char *TAG = "nonki_spk";

/* M5.Speaker が実際に出す I2S のサンプルレート。**コアと同じ 22,050 Hz** にして
 * M5 側のリサンプルを通さない。 */
#ifndef NONKI_SPK_OUT_RATE
#define NONKI_SPK_OUT_RATE 22050
#endif

/* 既定音量（0-255）。⚠️ **聴取で決めること。** 大きすぎると int16 の
 * クリップではなくアンプ側で歪む（nonki_pcm のクリップカウンタには出ない）。 */
#ifndef NONKI_SPK_VOLUME
#define NONKI_SPK_VOLUME 128
#endif

/* 回すバッファの枚数。**3 未満にしないこと**（上の ⚠️ を読むこと）。 */
#ifndef NONKI_SPK_NBUF
#define NONKI_SPK_NBUF 3
#endif
#if NONKI_SPK_NBUF < 3
#error "NONKI_SPK_NBUF は 3 以上。playRaw はポインタを持つだけで、キューは 2 枚ある"
#endif

#define NONKI_SPK_MAXBUF 2048   /* 1 チャンク = 2,048 sample = 92.88 ms */

/* ⚠️ **ヒープから一度だけ確保し、二度と解放しない。** `playRaw` が持っている
 *    ポインタの生存期間はプログラムと同じでなければならない。
 *    合わせて 12,288 B。PSRAM があればそちら、無ければ内部 DRAM（spk_alloc）。
 * ⚠️ **スタックには置けない**（nonki_irfft_1024 の自動変数 4,128 B と衝突する）。 */
static int16_t *s_ring[NONKI_SPK_NBUF];
static size_t   s_ring_idx;
static int16_t *s_preroll;
static size_t   s_preroll_cap;   /* begin_utterance で取った量（sample） */
static size_t   s_preroll_fill;
static bool     s_ready;

/* --- バッファ確保 ---------------------------------------------------------
 *
 * まず PSRAM、無ければ内部 DRAM から取る。
 * ⚠️ **DMA から読まれるバッファではない。** M5.Speaker はここを **CPU で**読んで
 *    自前の DMA バッファへミックスするので、PSRAM でも動く。
 * ⚠️ **どちらから取れたかを必ずログに出す。** 黙って内部に落ちると、
 *    DRAM が減った理由が分からなくなる。 */
static int16_t *spk_alloc(size_t n_samples, const char *what) {
    const size_t nb = n_samples * sizeof(int16_t);

    void *p = heap_caps_malloc(nb, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p != NULL) {
        ESP_LOGI(TAG, "%s (%u B) を PSRAM に確保", what, (unsigned)nb);
        return (int16_t *)p;
    }

    p = heap_caps_malloc(nb, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p == NULL) {
        ESP_LOGE(TAG, "%s (%u B) を確保できない（PSRAM も内部 DRAM も）",
                 what, (unsigned)nb);
        return NULL;
    }
    ESP_LOGW(TAG, "%s (%u B) を**内部 DRAM**から確保した（PSRAM が無い構成）",
             what, (unsigned)nb);
    return (int16_t *)p;
}

/* --- M5 への送出 ---------------------------------------------------------- */

static bool spk_play(const int16_t *p, size_t n) {
    /* repeat=1 / channel=0 / stop_current=false。
     * ⚠️ キューが満杯なら _set_next_wav がブロックして戻ってくる。
     *    false が返るのは「もう片方のスロットが無限ループ再生」のときだけで、
     *    ここでは起こらないが、**握りつぶさずに落とす**。 */
    if (!M5.Speaker.playRaw(p, n, NONKI_SPK_OUT_RATE, false, 1, 0, false)) {
        ESP_LOGE(TAG, "M5.Speaker.playRaw が false を返した (%u sample)", (unsigned)n);
        return false;
    }
    return true;
}

extern "C" {

void nonki_audio_set_volume(uint8_t volume) {
#if NONKI_M5_ATOMIC_ECHO
    /* Atomic Echo Base (ES8311) は M5Unified がレジスタ 0x32 (DAC volume) を 0xFF (+32 dB) に
     * 固定した上で、M5.Speaker.setVolume() がソフトウェア乗算だけで減衰させるため、低音量でビット落ち
     * による量子化ノイズが目立つ。ソフトウェア減衰を 255 (等倍) にして ES8311 側 0x32 (0.5 dB/step)
     * で等価な音量へ下げる。 */
    uint8_t es8311_reg32 = 0xFF;
    if ((int)volume <= 0) {
        es8311_reg32 = 0x00;
    } else if ((int)volume < 255) {
        /* M5Unified Speaker_Class は _master_volume^2 に比例した減衰を行うため 40*log10(v/255) dB と等価 */
        double db = 40.0 * log10((double)volume / 255.0);
        int v = (int)lround(255.0 + db / 0.5);
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        es8311_reg32 = (uint8_t)v;
    }
    bool hw_vol_ok = false;
    {
        m5gfx::i2c::i2c_temporary_switcher_t backup_i2c_setting(1, GPIO_NUM_38, GPIO_NUM_39);
        hw_vol_ok = M5.In_I2C.writeRegister8(0x18, 0x32, es8311_reg32, 100000);
    }
    if (hw_vol_ok) {
        M5.Speaker.setVolume(255);
        ESP_LOGI(TAG, "ES8311 DAC volume 0x32=0x%02x (volume %d 相当, SW setVolume=255)",
                 (unsigned)es8311_reg32, (int)volume);
    } else {
        M5.Speaker.setVolume(volume);
        ESP_LOGW(TAG, "ES8311 0x32 書き込み失敗。SW setVolume(%d) にフォールバック",
                 (int)volume);
    }
#else
    M5.Speaker.setVolume(volume);
#endif

    if (!volume) M5.Speaker.setVolume(0);
}

bool nonki_audio_setup(uint32_t sample_rate) {
    if (sample_rate != 22050u) {
        ESP_LOGE(TAG, "想定外のサンプルレート %u（コアは 22,050 Hz 固定）",
                 (unsigned)sample_rate);
        return false;
    }

    /* ⚠️ **M5.begin() より先に取る。** 失敗したら M5 を初期化しないで戻る。 */
    if (s_ring[0] == NULL) {
        for (int i = 0; i < NONKI_SPK_NBUF; ++i) {
            s_ring[i] = spk_alloc(NONKI_SPK_MAXBUF, "リングバッファ");
            if (s_ring[i] == NULL) return false;
        }
    }

    auto cfg = M5.config();
    /* ⚠️ **ディスプレイは clear しない。** 起動ログを消してしまうと
     *    実機で最初に見たい情報が消える。 */
    cfg.clear_display = false;
    cfg.internal_mic  = false;   /* 使わない。マイクとスピーカーは排他の板もある */
    cfg.internal_spk  = true;
#if NONKI_M5_ATOMIC_ECHO
    /* AtomS3R + Atomic Voice Base（ES8311）。-DNONKI_M5_ATOMIC_ECHO=1 のときだけ。
     * M5Unified が I2C で ES8311(0x18) / PI4IOE(0x43) を設定し、I2S は BCK=8 / WS=6 / DOUT=5 にする。
     * ⚠️ begin() の前に立てる必要がある（板の判別は begin の中）。他の板では無視される。 */
    cfg.external_speaker.atomic_echo = true;
#endif
    M5.begin(cfg);

    auto scfg = M5.Speaker.config();
    scfg.sample_rate = NONKI_SPK_OUT_RATE;
    scfg.stereo      = false;
    /* dma_buf_len/count は既定（256 × 8）のまま。
     * ⚠️ 減らすとアンダーランしやすくなる。**実機で測るまで触らない。** */
    M5.Speaker.config(scfg);

    if (!(M5.Speaker.begin() && M5.Speaker.isEnabled())) {
        /* ⚠️ **スピーカーを持たない板がある**（M5AtomS3 / M5StampS3 など）。
         *    ここで落とさないと「無音だが正常終了」になり原因が分からない。 */
        ESP_LOGE(TAG, "M5.Speaker が使えない（begin/isEnabled が false）。"
                      "スピーカー付きの板か、外付け I2S の設定が要る");
        return false;
    }
    nonki_audio_set_volume(NONKI_SPK_VOLUME);

    ESP_LOGI(TAG, "M5.Speaker: board %d / 出力 %d Hz / 音源 22,050 Hz%s"
                  " / volume %d / バッファ %d 枚 × %d sample",
             (int)M5.getBoard(), (int)NONKI_SPK_OUT_RATE,
             NONKI_SPK_OUT_RATE == 22050 ? "（リサンプル無し）" : "（M5 側でリサンプル）",
             (int)NONKI_SPK_VOLUME, (int)NONKI_SPK_NBUF, (int)NONKI_SPK_MAXBUF);
    ESP_LOGW(TAG, "⚠️ 実サンプルレートの誤差は**未測定**");

    s_ring_idx = 0;
    s_ready = true;
    return true;
}

bool nonki_audio_begin_utterance(size_t n_samples) {
    if (n_samples == 0) { ESP_LOGE(TAG, "0 sample の発話"); return false; }
    if (s_preroll != NULL) {
        /* stop() を呼ばずに次の発話に来た。前の再生が終わっているとは限らない。 */
        ESP_LOGW(TAG, "前の発話のバッファが残っている。再生完了を待って解放する");
        nonki_audio_stop();
    }
    s_preroll = spk_alloc(n_samples, "発話バッファ");
    if (s_preroll == NULL) return false;
    s_preroll_cap  = n_samples;
    s_preroll_fill = 0;
    return true;
}

bool nonki_audio_preroll_push(const float *pcm, size_t n_samples) {
    if (s_preroll == NULL) {
        ESP_LOGE(TAG, "nonki_audio_begin_utterance が済んでいない");
        return false;
    }
    if (s_preroll_fill + n_samples > s_preroll_cap) return false;
    for (size_t i = 0; i < n_samples; ++i)
        s_preroll[s_preroll_fill + i] = nonki_f32_to_i16(pcm[i]);
    s_preroll_fill += n_samples;
    return true;
}

bool nonki_audio_start(void) {
    if (!s_ready) { ESP_LOGE(TAG, "nonki_audio_setup が済んでいない"); return false; }
    if (s_preroll_fill > 0) {
        ESP_LOGI(TAG, "貯めた %u sample (%.3f s) を送出", (unsigned)s_preroll_fill,
                 (double)s_preroll_fill / 22050.0);
        /* ⚠️ s_preroll は stop() が再生完了を待ってから解放する。playRaw が
         *    ポインタを持っている間は生きている。 */
        if (!spk_play(s_preroll, s_preroll_fill)) return false;
        s_preroll_fill = 0;
    }
    return true;
}

bool nonki_audio_write_f32(const float *pcm, size_t n_samples) {
    if (n_samples > (size_t)NONKI_SPK_MAXBUF) {
        ESP_LOGE(TAG, "チャンクが大きすぎる %u > %d sample",
                 (unsigned)n_samples, (int)NONKI_SPK_MAXBUF);
        return false;
    }
    /* ⚠️ **変換してから playRaw する。** 生きているポインタは最大 2 本
     *    （current + next）で、3 枚回しなので今から書く s_ring[s_ring_idx] は
     *    2 回前に queue したもの = 既に再生済み。 */
    int16_t *dst = s_ring[s_ring_idx];
    for (size_t i = 0; i < n_samples; ++i) dst[i] = nonki_f32_to_i16(pcm[i]);
    s_ring_idx = (s_ring_idx + 1) % NONKI_SPK_NBUF;

    return spk_play(dst, n_samples);
}

bool nonki_audio_play_prefix(const int16_t *pcm, size_t n_samples) {
    if (!s_ready) { ESP_LOGE(TAG, "nonki_audio_setup が済んでいない"); return false; }
    if (pcm == NULL || n_samples == 0) return false;
    /* 発話の前に鳴らすフィラー。playRaw は待ち行列（1 チャンネル 2 枚 + 再生中の 1 枚）に積むだけで、
     * 空きがあれば待たずに戻る。nonki_audio_stop() が前の発話の再生完了まで待つので、ここに来る時点で
     * 待ち行列は空で、ブロックしない。
     * ⚠️ pcm は再生が終わるまで生きている必要がある（playRaw はポインタを持つだけ）。呼び出し側は
     *    .rodata の const 配列を渡す（フラッシュ上。M5.Speaker が CPU で読む）。
     * ⚠️ 積んだ順に鳴る。このあとの nonki_audio_start（プリロール）と write_f32 がこの後ろに続く。 */
    return spk_play(pcm, n_samples);
}

void nonki_audio_stop(void) {
    /* ⚠️ **鳴らし終わるまで待つ。** ここで戻ると、対話モードで次の発話の
     *    変換がバッファを上書きして**前の発話の尾が化ける**。
     *    M5.Speaker.end() は呼ばない（次の発話でまた begin する意味が無い）。 */
    while (M5.Speaker.isPlaying()) {
        vTaskDelay(1);
    }
    /* ⚠️ **再生が終わってから解放する。** playRaw はポインタを持つだけなので、
     *    先に free すると解放済みメモリを鳴らす（音は出るので気づけない）。 */
    if (s_preroll != NULL) {
        heap_caps_free(s_preroll);
        s_preroll = NULL;
        s_preroll_cap = 0;
        s_preroll_fill = 0;
    }
}

} /* extern "C" */
