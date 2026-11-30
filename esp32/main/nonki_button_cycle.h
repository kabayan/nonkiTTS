#ifndef NONKI_BUTTON_CYCLE_H
#define NONKI_BUTTON_CYCLE_H

#include <stdbool.h>
#include <stdint.h>
#include <limits.h>

/* 巡回の長さ。既定は 3（メッセージ 3 文）。2 話者版（DLS-246）は 6 を渡す。 */
#ifndef NONKI_BUTTON_CYCLE_COUNT
#define NONKI_BUTTON_CYCLE_COUNT 3u
#endif
#ifndef NONKI_BUTTON_CYCLE_PENDING_MAX
#define NONKI_BUTTON_CYCLE_PENDING_MAX UINT32_MAX
#endif
#define NONKI_BUTTON_CYCLE_DEBOUNCE_SAMPLES 3u

typedef struct {
    uint32_t pending;
    uint8_t next_index;
    uint8_t stable_samples;
    bool overflow;
    bool raw_pressed;
    bool stable_pressed;
    bool armed;
} nonki_button_cycle_state;

static inline void nonki_button_cycle_init(nonki_button_cycle_state *state) {
    state->pending = 0;
    state->next_index = 0;
    state->stable_samples = 0;
    state->overflow = false;
    state->raw_pressed = false;
    state->stable_pressed = false;
    state->armed = false;
}

/* Three consecutive 10 ms samples accept a state transition. The first stable
 * release arms the button, so a button held during boot does not trigger. */
static inline bool nonki_button_cycle_debounce(nonki_button_cycle_state *state,
                                               bool pressed) {
    if (state->stable_samples == 0 || state->raw_pressed != pressed) {
        state->raw_pressed = pressed;
        state->stable_samples = 1;
    } else if (state->stable_samples < NONKI_BUTTON_CYCLE_DEBOUNCE_SAMPLES) {
        ++state->stable_samples;
    }

    if (state->stable_samples < NONKI_BUTTON_CYCLE_DEBOUNCE_SAMPLES) return false;
    if (state->stable_pressed == state->raw_pressed) {
        if (!state->raw_pressed) state->armed = true;
        return false;
    }

    state->stable_pressed = state->raw_pressed;
    if (!state->stable_pressed) {
        state->armed = true;
        return false;
    }
    if (!state->armed) return false;
    state->armed = false;
    return true;
}

/* Called while the caller holds its cross-core lock. A full queue rejects only
 * the new event; previously accepted events remain available to drain. */
static inline bool nonki_button_cycle_enqueue(nonki_button_cycle_state *state) {
    if (state->pending == NONKI_BUTTON_CYCLE_PENDING_MAX) {
        state->overflow = true;
        return false;
    }
    ++state->pending;
    return true;
}

/* Called while the caller holds its cross-core lock. */
static inline bool nonki_button_cycle_take(nonki_button_cycle_state *state,
                                           uint8_t *index, uint8_t *next_index) {
    if (state->pending == 0) return false;
    *index = state->next_index;
    state->next_index = (uint8_t)((state->next_index + 1u) % NONKI_BUTTON_CYCLE_COUNT);
    *next_index = (uint8_t)(state->next_index + 1u);
    --state->pending;
    return true;
}

/* Clear the overflow notice only after every accepted event has been consumed. */
static inline bool nonki_button_cycle_ack_overflow(nonki_button_cycle_state *state) {
    if (!state->overflow || state->pending != 0) return false;
    state->overflow = false;
    return true;
}

/* --- 2 話者版（DLS-246）-------------------------------------------------------
 * 巡回の長さ NONKI_BUTTON_CYCLE_COUNT = 2 × メッセージ数（6）。押下ごとの順は
 *   female1 ① → man1 ① → female1 ② → man1 ② → female1 ③ → man1 ③ → 先頭へ。
 * index（nonki_button_cycle_take が返す 0 始まりの番号）から話者とメッセージを決める。
 * ボタン連打時のキュー・上限・デバウンスは上の関数がそのまま担う（話者を意識しない）。 */
#define NONKI_TWO_VOICE_FEMALE1 0u
#define NONKI_TWO_VOICE_MAN1 1u
#define NONKI_TWO_VOICE_MESSAGES 3u

static inline void nonki_two_voice_slot(uint8_t index, uint8_t *voice, uint8_t *message) {
    *voice = (uint8_t)(index % 2u);
    *message = (uint8_t)(index / 2u);
}

#endif
