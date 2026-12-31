#!/usr/bin/env bash
# 构建示例 Xtensa ELF32 模块：默认注入 .act.meta/.act.icon 打包版 hello.elf；--bare 输出裸 ELF。
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT_DIR="${OUT_DIR:-$ROOT/.pio/elf-examples}"
HERE="$(cd "$(dirname "$0")" && pwd)"
BARE=0
if [[ "${1:-}" == "--bare" ]]; then BARE=1; fi
mkdir -p "$OUT_DIR"

GCC=""
if [[ -n "${XTENSA_GCC:-}" ]]; then
  GCC="$(command -v "$XTENSA_GCC" || true)"
  if [[ -z "$GCC" ]]; then
    echo "无法通过 command -v 找到 XTENSA_GCC=$XTENSA_GCC" >&2
    exit 1
  fi
  BIN_DIR="$(cd "$(dirname "$GCC")" && pwd)"
  GCC="$BIN_DIR/$(basename "$GCC")"
elif [[ -n "${XTENSA_TOOLCHAIN_DIR:-}" ]]; then
  BIN_DIR="$XTENSA_TOOLCHAIN_DIR"
elif [[ -d /opt/xtensa-esp/bin ]]; then
  BIN_DIR=/opt/xtensa-esp/bin
else
  GCC_PATH="$(command -v xtensa-esp32s3-elf-gcc || command -v xtensa-esp32-elf-gcc || true)"
  if [[ -z "$GCC_PATH" ]]; then
    echo "未找到 Xtensa 工具链，请设置 XTENSA_TOOLCHAIN_DIR 或 XTENSA_GCC" >&2
    exit 1
  fi
  BIN_DIR="$(dirname "$GCC_PATH")"
fi

if [[ -z "$GCC" ]]; then
  for p in xtensa-esp32s3-elf-gcc xtensa-esp32-elf-gcc xtensa-esp-elf-gcc; do
    if [[ -x "$BIN_DIR/$p" ]]; then GCC="$BIN_DIR/$p"; break; fi
  done
fi
if [[ -z "$GCC" || ! -x "$GCC" ]]; then
  echo "未在 $BIN_DIR 找到可执行 xtensa gcc" >&2
  exit 1
fi
PREFIX="$(basename "$GCC")"
PREFIX="${PREFIX%gcc}"
STRIP="$BIN_DIR/${PREFIX}strip"
READELF="$BIN_DIR/${PREFIX}readelf"

"$GCC" -nostdlib -nostartfiles -fPIC -fno-builtin -fno-stack-protector \
  -fno-tree-loop-distribute-patterns -O2 -fdata-sections -ffunction-sections \
  -I"$ROOT/include" \
  -shared -Wl,--gc-sections -Wl,-e,act_module_entry -Wl,--export-dynamic \
  "$HERE/hello.c" -o "$OUT_DIR/hello.elf" -lgcc

"$STRIP" --strip-debug --remove-section=.comment "$OUT_DIR/hello.elf"

if [[ "$BARE" -eq 0 ]]; then
  ICON_BIN="$OUT_DIR/icon.bin"
  python3 - "$HERE/icon.hex" "$ICON_BIN" <<'PY'
import re, sys
from pathlib import Path
raw = re.sub(r"\s+", "", Path(sys.argv[1]).read_text(encoding="utf-8"))
assert len(raw) == 400
Path(sys.argv[2]).write_bytes(bytes.fromhex(raw))
PY
  TMP_OUT="$OUT_DIR/hello.packaged.tmp.elf"
  python3 "$ROOT/tools/build_store.py" --inject "$OUT_DIR/hello.elf" \
    --meta "$HERE/meta.json" --icon "$ICON_BIN" -o "$TMP_OUT"
  mv -f "$TMP_OUT" "$OUT_DIR/hello.elf"
fi

echo "示例模块已生成：$OUT_DIR/hello.elf（bare=$BARE）"
"$READELF" -h -r -d -S "$OUT_DIR/hello.elf"
