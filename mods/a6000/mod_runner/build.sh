#!/bin/bash
# Build the a6000 standalone SMOD v2 loader proof of concept: the runner (static ARM Linux ELF)
# plus a hookless test mod packed with the existing, body-agnostic pack_mod_v2.py.
# Usage: build.sh OUTPUT_DIR
set -euo pipefail
cd "$(dirname "$0")/../../.."
OUT=${1:?usage: build.sh OUTPUT_DIR}
mkdir -p "$OUT"
HERE=mods/a6000/mod_runner
D=tools/native_camera/mlv2
CC=arm-linux-gnueabi-gcc

# Freestanding: no libc (see runner.c's header comment on why -- a6kshell.py's UART channel
# cannot reliably push a glibc-static (~620 KB) binary).
"$CC" -static -O2 -Wall -Wextra -Werror -march=armv7-a -mfloat-abi=softfp \
    -ffreestanding -fno-builtin -nostdlib -fno-stack-protector \
    -Wl,-e,_start,--build-id=none \
    "$HERE/runner.c" -o "$OUT/runner"

common=(-mthumb -mcpu=cortex-a5 -mfloat-abi=softfp -Os -ffreestanding -fno-builtin -nostdlib
        -nostartfiles -fno-stack-protector -fomit-frame-pointer -Wall -Wextra -Werror
        -Wno-unused-parameter)
"$CC" "${common[@]}" -fpie -fvisibility=hidden -c "$HERE/hello_mod_a6000.c" -o "$OUT/hello_mod_a6000.o"
arm-linux-gnueabi-ld --build-id=none -T "$D/mod_v2.ld" "$OUT/hello_mod_a6000.o" -o "$OUT/hello_mod_a6000.elf"

python3 -m tools.research.pack_mod_v2 --elf "$OUT/hello_mod_a6000.elf" --name "Hello A6000" \
    --on hello_life --off hello_life --out "$OUT/HelloA6000.mod"

echo "built: $OUT/runner $OUT/HelloA6000.mod"
