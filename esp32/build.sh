#!/usr/bin/env bash
# AtomS3R + Atomic Echo Base, ESP-IDF v5.5.
set -euo pipefail
ROOT="$(cd -- "$(dirname -- "$0")/.." && pwd)"
VOICE="${1:-man2}"
case "$VOICE" in man2|female2) ;; *) echo 'voice: man2 / female2' >&2; exit 2;; esac
if ! command -v idf.py >/dev/null; then
  : "${IDF_PATH:?Set IDF_PATH and source its export.sh first}"
  . "$IDF_PATH/export.sh" >/dev/null
fi
BUILD="$ROOT/esp32/.build/$VOICE"
mkdir -p "$BUILD"
python3 - "$ROOT" "$BUILD" <<'PY'
import gzip, pathlib, sys
root, build = map(pathlib.Path, sys.argv[1:])
(build / 'dict.bin').write_bytes(gzip.decompress((root / 'assets/dict.bin.gz').read_bytes()))
PY
cd "$ROOT/esp32/boards/m5unified"
idf.py -B "$BUILD" -DSDKCONFIG="$BUILD/sdkconfig" \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.atoms3r;sdkconfig.atoms3r_kanji;sdkconfig.atoms3r_kanji_ud512k;sdkconfig.ble" \
  -DNONKI_ATOMS3R_NONKI_CYCLE=ON -DNONKI_MESSAGES_HEADER="$PWD/v5_messages" \
  -DNONKI_KANJI=1 -DNONKI_MODEL_RODATA=1 -DNONKI_DEC_HEAD=512 \
  -DNONKI_DUALCORE=1 -DNONKI_ENABLE_PIE=1 -DNONKI_M5_ATOMIC_ECHO=1 \
  -DNONKI_BOOT_SPEAK=0 -DNONKI_SPK_VOLUME=30 -DNONKI_S_V=1.04f -DCCACHE_ENABLE=0 \
  -DNONKI_ARENA_BYTES=174080 -DNONKI_MODEL_PSRAM=1 -DNONKI_MODEL_PSRAM_SWAP=1 \
  -DNONKI_MEM_HEAD_PF=8 -DNONKI_HEAD_EXT=1 -DNONKI_DEC_OC=1 -DNONKI_DEC_DWOC=1 \
  -DNONKI_OC_QPAR=1 -DNONKI_TAIL_PAUSE=0 -DNONKI_OJ_PSRAM=0 -DNONKI_G_EXCITE=1 \
  -DNONKI_FFT_TAB_RAM=1 -DNONKI_EXC_TAB_RAM=1 \
  -DNONKI_DICT_BLOB="$BUILD/dict.bin" -DNONKI_MODEL_BLOB="$ROOT/assets/model-$VOICE.bin" build
