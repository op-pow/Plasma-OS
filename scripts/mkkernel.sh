#!/usr/bin/env bash
# Build the freestanding kernel: clang -> ELF -> flat binary -> embedded C array.
set -euo pipefail
cd "$(dirname "$0")/.."

BUILD=build
mkdir -p "$BUILD"

KCFLAGS="--target=x86_64-unknown-elf -std=c11 -O2 -ffreestanding -fno-builtin \
 -fno-stack-protector -fpie -mno-red-zone -mno-sse -mno-sse2 \
 -mno-mmx -Wall -Wextra -Wno-unused-parameter -Iinclude"

echo "  kernel: clang -> $BUILD/kernel.o"
clang $KCFLAGS -c kernel/kernel.c -o "$BUILD/kernel.o"

# The AP trampoline is position dependent (it runs at 0x8000 before paging is
# on), so it is linked on its own at that base and embedded as a blob.
echo "  kernel: ap trampoline -> $BUILD/ap.bin"
clang $KCFLAGS -c kernel/ap.S -o "$BUILD/ap.o"
ld.lld -Ttext=0x8000 --image-base=0x8000 -o "$BUILD/ap.elf" "$BUILD/ap.o" 2>/dev/null
objcopy -O binary "$BUILD/ap.elf" "$BUILD/ap.bin"
python3 - "$BUILD/ap.bin" "$BUILD/ap_blob.c" <<'PYEOF'
import sys
data = open(sys.argv[1], "rb").read()
with open(sys.argv[2], "w") as f:
    f.write("const unsigned char plasma_ap_blob[] = {")
    f.write(",".join(str(b) for b in data))
    f.write("};\n")
    f.write("const unsigned long plasma_ap_blob_size = %d;\n" % len(data))
PYEOF
clang $KCFLAGS -c "$BUILD/ap_blob.c" -o "$BUILD/ap_blob.o"

echo "  kernel: ld.lld -> $BUILD/kernel.elf"
ld.lld -T kernel/link.ld -o "$BUILD/kernel.elf" "$BUILD/kernel.o" "$BUILD/ap_blob.o"

objcopy -O binary "$BUILD/kernel.elf" "$BUILD/kernel.bin"

# A position-independent image must not carry absolute relocations; if it does,
# loading it anywhere but its link address would be wrong. Fail loudly instead.
if readelf -r "$BUILD/kernel.elf" | grep -q 'R_X86_64_'; then
    echo "kernel has absolute relocations - it is not position independent:" >&2
    readelf -r "$BUILD/kernel.elf" | grep 'R_X86_64_' | head >&2
    exit 1
fi

START=$(nm "$BUILD/kernel.elf" | awk '$3 == "_kernel_start" { print "0x" $1 }')
END=$(nm "$BUILD/kernel.elf" | awk '$3 == "_kernel_end" { print "0x" $1 }')
[ -n "$START" ] && [ -n "$END" ] || { echo "kernel symbols missing" >&2; exit 1; }

python3 scripts/embed.py "$BUILD/kernel.bin" "$BUILD/kernel_blob.c" "$START" "$END"
echo "  kernel: $BUILD/kernel.bin ($(stat -c%s "$BUILD/kernel.bin") bytes)"
readelf -h "$BUILD/kernel.elf" | awk '/Entry point address/ { print "  entry: " $4 }'
