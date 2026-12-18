/* hout を 2 コアで割る実装（DLS-205）。`-DNONKI_DUALCORE=1` のときだけビルドされる。
 *
 * 方式: 合成タスク（コア 0）が hout の前半 [o0, o_mid) を自分で計算し、後半 [o_mid, o1) を
 * 作業タスク（コア 1。固定）に任せる。合流は 2 本のバイナリセマフォ（go / done）。
 *   par:     job を書く → give(go) → 前半を計算 → take(done)
 *   worker:  take(go) → job を読む → 後半を計算 → give(done)
 * 範囲どうしは書き込みも読み込みも重ならない（csrc/nonkitts_internal.h の契約。
 * ホストでは csrc/oc_split_test.c の G-OC2 が被覆を見ている）。
 *
 * ⚠️ PIE（ee.*）を作業タスクで使う根拠:
 *    - コプロセッサ状態は**タスクごと**の保存領域（TCB の CPSA）と**コアごと**の所有者表
 *      （_xt_coproc_owner_sa[core][cp]）で管理される（components/xtensa/xtensa_vectors.S:947-1066）。
 *    - 初めて ee.* を実行したタスクは Coprocessor-disabled 例外を起こし、_frxt_coproc_exc_hook が
 *      **そのタスクを例外を起こしたコアに固定する**（FreeRTOS-Kernel/portable/xtensa/portasm.S の「CP operations are incompatible
 *      with unpinned tasks. Thus we pin the task to the current running core」）。
 *      だから両タスクを最初から固定しておく（既定の未固定のままでも固定されるが、どちらのコアに
 *      なるかが実行時任せになる）。
 *    - 2 つのタスクが別コアで同時に PIE を使うとき、それぞれのコアの q レジスタ / ACCX は
 *      そのコア自身のもの。保存・復元はタスクの切り替え時にそのコアで行われる。
 *    ⚠️ 上はソースを読んだ根拠で、実機で同時に走らせた結果ではない。bit 一致は QEMU（TCG）で確かめる。 */
#include "nonki_dualcore.h"

#include <stdint.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "nonkitts_internal.h"

static const char *TAG = "nonki_dc";

/* 作業タスクのスタック。呼ぶのは nonki_conv1d_*（i8a_core は 256 B 程度）だけなので小さくてよいが、
 * PIE の保存領域（CPSA）もここから取られるので余裕を見る */
#define NONKI_DC_STACK 4096
#define NONKI_DC_WORKER_CORE 1

static SemaphoreHandle_t s_go;
static SemaphoreHandle_t s_done;
/* job。give(go) の前に書き、take(go) の後に読む（セマフォが順序を作る） */
static nonki_oc_fn s_fn;
static void *s_ctx;
static int s_o0, s_o1;

static void worker(void *arg) {
    (void)arg;
    int first = 1;
    for (;;) {
        xSemaphoreTake(s_go, portMAX_DELAY);
        if (first) {   /* 作業タスクが実際にどのコアで走っているかの証拠（1 回だけ） */
            ESP_LOGI(TAG, "作業タスクの初回: core %d / 範囲 [%d, %d)", (int)xPortGetCoreID(), s_o0, s_o1);
            first = 0;
        }
#ifdef NONKI_DC_TEST_SKIP_WORKER
        /* 陽性対照（QEMU 専用）: 後半を計算しない → PCM の checksum が変わるはず */
#else
        s_fn(s_ctx, s_o0, s_o1);
#endif
        xSemaphoreGive(s_done);
    }
}

static void par(nonki_oc_fn fn, void *ctx, int o0, int o_mid, int o1) {
    s_fn = fn;
    s_ctx = ctx;
    s_o0 = o_mid;
    s_o1 = o1;
    xSemaphoreGive(s_go);
    fn(ctx, o0, o_mid);
    xSemaphoreTake(s_done, portMAX_DELAY);
}

#if defined(NONKI_SPEC_ASYNC) && NONKI_SPEC_ASYNC
/* スペクトル側の後回し（`-DNONKI_SPEC_ASYNC=1`。nonkitts_stream.c の spec_job）。コア 1 で hout の作業タスクより 1 つ低い優先度で走り、
 * 作業タスクが go を受けるとその場で横取りされる（作業タスクの PIE 積和は横取りされない）。
 * 使うのは FPU だけ（FFT・励起は C の float）。post と wait は合成タスクだけが 1 対 1 で呼ぶ。
 * ⚠️ NONKI_SPEC_ASYNC は、コア（nonkiTTS の nonkitts_core）とこのファイルの両方に同じ値で渡すこと */
#define NONKI_SPEC_STACK 6144
static SemaphoreHandle_t s_bg_go;
static SemaphoreHandle_t s_bg_done;
static nonki_job_fn s_bg_fn;
static void *s_bg_ctx;

static void spec_worker(void *arg) {
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_bg_go, portMAX_DELAY);
        s_bg_fn(s_bg_ctx);
        xSemaphoreGive(s_bg_done);
    }
}

static void bg_post(nonki_job_fn fn, void *ctx) {
    s_bg_fn = fn;
    s_bg_ctx = ctx;
    xSemaphoreGive(s_bg_go);
}

static void bg_wait(void) {
    xSemaphoreTake(s_bg_done, portMAX_DELAY);
}

static bool spec_start(UBaseType_t worker_priority) {
    /* ⚠️ 作業タスクより**厳密に**低くする。同じ優先度だと go を受けた作業タスクがスペクトル側の終わり（か次の tick）まで
     *    待たされ、合成タスクの par が止まる（診断で、両方が優先度 1 のとき定常が 74 ms のまま縮まなかった） */
    configASSERT(worker_priority >= 2);
    const UBaseType_t prio = worker_priority - 1;
    s_bg_go = xSemaphoreCreateBinary();
    s_bg_done = xSemaphoreCreateBinary();
    if (!s_bg_go || !s_bg_done ||
        xTaskCreatePinnedToCore(spec_worker, "nonki_spec", NONKI_SPEC_STACK, NULL, prio,
                                NULL, NONKI_DC_WORKER_CORE) != pdPASS) {
        if (s_bg_go) vSemaphoreDelete(s_bg_go);
        if (s_bg_done) vSemaphoreDelete(s_bg_done);
        s_bg_go = s_bg_done = NULL;
        return false;
    }
    nonki_set_bg(bg_post, bg_wait);
    ESP_LOGI(TAG, "スペクトル側をコア %d（優先度 %u）で次のチャンクと重ねる", NONKI_DC_WORKER_CORE, (unsigned)prio);
    return true;
}
#endif

bool nonki_dualcore_start(void) {
    if (xPortGetCoreID() != 0) {
        ESP_LOGE(TAG, "合成タスクがコア 0 にいない（core %d）。固定して作ること", (int)xPortGetCoreID());
        return false;
    }
    s_go = xSemaphoreCreateBinary();
    s_done = xSemaphoreCreateBinary();
    if (!s_go || !s_done) { ESP_LOGE(TAG, "セマフォを作れない"); return false; }
    /* スペクトル側を重ねるときは、作業タスクを呼び出し元より 1 つ上げ、その下にスペクトル側を置く */
#if defined(NONKI_SPEC_ASYNC) && NONKI_SPEC_ASYNC
    const UBaseType_t worker_prio = uxTaskPriorityGet(NULL) + 1;
#else
    const UBaseType_t worker_prio = uxTaskPriorityGet(NULL);
#endif
    if (xTaskCreatePinnedToCore(worker, "nonki_hout", NONKI_DC_STACK, NULL, worker_prio,
                                NULL, NONKI_DC_WORKER_CORE) != pdPASS) {
        ESP_LOGE(TAG, "作業タスクを作れない");
        return false;
    }
#if defined(NONKI_SPEC_ASYNC) && NONKI_SPEC_ASYNC
    /* 作れなくても合成は止めない: 実行者を差し込まなければ spec_job はその場で走る（PCM は同じ、重ならないだけ） */
    if (!spec_start(worker_prio)) ESP_LOGW(TAG, "スペクトル側のタスクを作れない。合成タスクの中で順に走らせる");
#endif
    nonki_set_oc_par(par);
    ESP_LOGI(TAG, "hout を 2 コアで計算する（前半: コア 0 / 後半: コア %d）", NONKI_DC_WORKER_CORE);
    return true;
}
