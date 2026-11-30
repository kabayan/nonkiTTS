# v5（AtomS3R の firmware）と同じ構成の -D 一式。build.sh（wasm）と check_web_v5.sh（ネイティブの比較先）が
# 同じ定義を読む。= 2 か所に書かない。
# 出典: scripts/build_v5_atoms3r.sh のうち csrc / esp32/main/nonki_*.c に効くもの。
# ESP 専用（PSRAM / DUALCORE / PIE / M5 / I2S）は外してある。
# ⚠️ NONKI_HEAD_EXT=1 は firmware と同じ（o1539 を arena の外に置く）。呼び出し側が set_head_ext で渡すこと。
V5_DEFS="-DNONKI_DEC_HEAD=512 -DNONKI_G_EXCITE=1 -DNONKI_S_V=1.04f -DNONKI_ARENA_BYTES=174080 \
-DNONKI_HEAD_EXT=1 -DNONKI_DEC_OC=1 -DNONKI_DEC_DWOC=1 -DNONKI_OC_QPAR=1 -DNONKI_MEM_HEAD_PF=8 \
-DNONKI_FFT_TAB_RAM=1 -DNONKI_EXC_TAB_RAM=1 -DNONKI_TAIL_PAUSE=0 \
-DNONKI_INT8_ACT=1 -DNONKI_KANJI=1"
