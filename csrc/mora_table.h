/* 自動生成 — 手で編集しない。
 *
 *   uv run --no-project python scripts/gen_mora_table.py
 *
 * 出典: src/nonkitts/vocab.py の TOKENS_FY（語彙 58。末尾 57 = fy）と、案 c の参照実装
 *       （m0lib.py の VOW / STAND / MARK と `_` のスキップ、moralib.QMARK）。**手で書き写さない**。
 * ⚠️ 語彙が変わったら再生成する。`scripts/gen_mora_table.py --check` が手元の .h との食い違いを見る。
 */
#ifndef NONKI_MORA_TABLE_H
#define NONKI_MORA_TABLE_H

#include <stdint.h>

#define NONKI_MORA_VOCAB   58
#define NONKI_MORA_C       0   /* 子音など: 次のモーラの先頭になる */
#define NONKI_MORA_VOW     1   /* 母音: モーラの終点 */
#define NONKI_MORA_STAND   2   /* 撥音・促音: 単独 1 モーラ */
#define NONKI_MORA_MARK    3   /* 記号: どのモーラにも入らない */
#define NONKI_MORA_PAD     4   /* `_`: 飛ばす */
#define NONKI_MORA_QMARK   5   /* 「？」系の記号: モーラ表では MARK と同じ。フレームの区間（mora.qext、DLS-527）でだけ区別 */

static const uint8_t kNonkiMoraCls[NONKI_MORA_VOCAB] = {
    4,  /*  0 _ (PAD) */
    3,  /*  1 ^ (MARK) */
    3,  /*  2 $ (MARK) */
    5,  /*  3 ? (QMARK) */
    5,  /*  4 ?! (QMARK) */
    5,  /*  5 ?. (QMARK) */
    5,  /*  6 ?~ (QMARK) */
    3,  /*  7 # (MARK) */
    3,  /*  8 [ (MARK) */
    3,  /*  9 ] (MARK) */
    1,  /* 10 a (VOW) */
    1,  /* 11 i (VOW) */
    1,  /* 12 u (VOW) */
    1,  /* 13 e (VOW) */
    1,  /* 14 o (VOW) */
    1,  /* 15 A (VOW) */
    1,  /* 16 I (VOW) */
    1,  /* 17 U (VOW) */
    1,  /* 18 E (VOW) */
    1,  /* 19 O (VOW) */
    2,  /* 20 N_m (STAND) */
    2,  /* 21 N_n (STAND) */
    2,  /* 22 N_ng (STAND) */
    2,  /* 23 N_uvular (STAND) */
    2,  /* 24 cl (STAND) */
    0,  /* 25 k (C) */
    0,  /* 26 ky (C) */
    0,  /* 27 kw (C) */
    0,  /* 28 g (C) */
    0,  /* 29 gy (C) */
    0,  /* 30 gw (C) */
    0,  /* 31 t (C) */
    0,  /* 32 ty (C) */
    0,  /* 33 d (C) */
    0,  /* 34 dy (C) */
    0,  /* 35 p (C) */
    0,  /* 36 py (C) */
    0,  /* 37 b (C) */
    0,  /* 38 by (C) */
    0,  /* 39 ch (C) */
    0,  /* 40 ts (C) */
    0,  /* 41 s (C) */
    0,  /* 42 sh (C) */
    0,  /* 43 z (C) */
    0,  /* 44 j (C) */
    0,  /* 45 f (C) */
    0,  /* 46 h (C) */
    0,  /* 47 hy (C) */
    0,  /* 48 v (C) */
    0,  /* 49 n (C) */
    0,  /* 50 ny (C) */
    0,  /* 51 m (C) */
    0,  /* 52 my (C) */
    0,  /* 53 r (C) */
    0,  /* 54 ry (C) */
    0,  /* 55 w (C) */
    0,  /* 56 y (C) */
    0,  /* 57 fy (C) */
};

#endif
