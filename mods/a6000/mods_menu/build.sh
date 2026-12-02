#!/bin/bash
# Build the Mods-menu payload as a flat binary linked for one boot.
#   build.sh OUTDIR CAVE STATE VU2_BASE WS_SLOT LOOK_DATA TABLES PB_STATE   (hex)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
OUT=$1 CAVE=$2 STATE=$3 VU=$4 WS=$5 LOOK=$6 TABLES=$7 PB=$8
LLVM_BIN=${LLVM_BIN:-}                       # directory of llvm-nm/objcopy/objdump; empty = PATH
if [ -n "${CLANG:-}" ]; then read -r -a CC <<<"$CLANG"
elif [ "$(uname)" = Darwin ]; then CC=(xcrun clang); else CC=(clang); fi
LLD=${LD_LLD:-ld.lld}
t(){ echo "${LLVM_BIN:+$LLVM_BIN/}$1"; }
for x in llvm-nm llvm-objcopy llvm-objdump; do
  command -v "$(t $x)" >/dev/null || { echo "missing $x (set LLVM_BIN)" >&2; exit 1; }
done
command -v "$LLD" >/dev/null || { echo "missing ld.lld (set LD_LLD)" >&2; exit 1; }
mkdir -p "$OUT"
h(){ printf '0x%x' $(( VU + $1 )); }   # viewUnified2 base + offset (Thumb bit included in offset)
cflags=(--target=armv7a-none-eabi -mthumb -mcpu=cortex-a5 -mfloat-abi=soft
        -Os -ffreestanding -fno-builtin -nostdlib -fno-pic -fno-stack-protector
        -fomit-frame-pointer -fno-unwind-tables -fno-asynchronous-unwind-tables
        -mno-unaligned-access -Wall -Wextra -Werror)
"${CC[@]}" "${cflags[@]}" -I"$here" -c "$here/mods_menu.c" -o "$OUT/mods_menu.o"
"$LLD" --build-id=none -T "$here/payload.ld" \
  --defsym=mm_cave="$CAVE" --defsym=mm_state_addr="$STATE" --defsym=mm_ws_slot="$WS" --defsym=mm_look_addr="$LOOK" --defsym=mm_tables_addr="$TABLES" --defsym=mm_pb_addr="$PB" \
  --defsym=mm_orig_get="$(h 0x1b475b)" --defsym=mm_orig_gray="$(h 0x1b4697)" \
  --defsym=mm_orig_vgray="$(h 0x1b467f)" --defsym=mm_orig_inval="$(h 0x1b463f)" \
  --defsym=mm_orig_set="$(h 0x1b460f)" \
  "$OUT/mods_menu.o" -o "$OUT/payload.elf"
if "$(t llvm-nm)" "$OUT/payload.elf" | grep -E ' [Uu] |memcpy|memset|__aeabi'; then
  echo "unexpected undefined symbol or runtime helper" >&2; exit 1
fi
"$(t llvm-objcopy)" -O binary --only-section=.text "$OUT/payload.elf" "$OUT/payload.bin"
"$(t llvm-nm)" -n "$OUT/payload.elf" > "$OUT/payload.sym"
"$(t llvm-objdump)" -d --triple=thumbv7 "$OUT/payload.elf" > "$OUT/payload.dis"
if grep -E '\b(v[a-z]+\.(f32|f64|i32|32|64)|vpush|vpop|vldr|vstr|vmov)\b' "$OUT/payload.dis"; then
  echo "VFP instruction in payload" >&2; exit 1
fi
echo "payload $(wc -c < "$OUT/payload.bin" | tr -d ' ') bytes at $CAVE"
