#!/bin/bash

set -e

TARGET="${1:-all}"

case "$TARGET" in
    iso|disk|all) ;;
    *)
        echo "usage: $0 [iso|disk|all]" >&2
        exit 1
        ;;
esac

BUILD_ISO=false
BUILD_DISK=false
[ "$TARGET" = "iso" ]  && BUILD_ISO=true
[ "$TARGET" = "disk" ] && BUILD_DISK=true
[ "$TARGET" = "all" ]  && { BUILD_ISO=true; BUILD_DISK=true; }

NEED_DISK_IMG=false
$BUILD_ISO  && NEED_DISK_IMG=true
$BUILD_DISK && NEED_DISK_IMG=true

# Configuration
CROSS=""
CC="${CROSS}g++"
AS="${CROSS}gcc -m32 -c -x assembler"
LD="${CROSS}ld"

BUILD_DIR="build"
ISO_DIR="isodir"
KERNEL_ELF="$BUILD_DIR/kernel.elf"
ISO_FILE="Terminus_OS.iso"

BOOT_DIR="./src/bootloader"
DISK_IMG="disk.img"
STAGE1_BIN="$BUILD_DIR/stage1.bin"
STAGE2_BIN="$BUILD_DIR/stage2.bin"
KERN_LBA=66
STAGE2_SECTS=65
INC_FLAGS=$(find src -type d | sed 's/^/-I/')
CFLAGS="-m32 -ffreestanding -O2 -std=gnu++17 -fno-exceptions -fno-rtti $INC_FLAGS"
LDFLAGS="-m elf_i386 -T src/linker.ld -nostdlib --no-warn-execstack --no-warn-rwx-segments"
VERSION_H="./src/kernel/version.h"
HASH_FILE=".last_build_hash"

NUM_JOBS=$(nproc 2>/dev/null || echo 4)

now_ms() {
    date +%s%3N
}

format_ms() {
    local ms=$1
    local secs=$((ms / 1000))
    local rem=$((ms % 1000))
    printf "%d.%03ds" "$secs" "$rem"
}

BUILD_START_MS=$(now_ms)

# Skip build if sources haven't changed (version.h excluded)
CURRENT_HASH=$(
    find src boot -type f \
        ! -name "version.h" \
        ! -name "*.o" \
        ! -name "terminus.h" \
        -print0 2>/dev/null \
    | sort -z \
    | xargs -0 sha256sum 2>/dev/null \
    | sha256sum \
    | awk '{print $1}'
)

if [ -f "$HASH_FILE" ] && [ "$(cat "$HASH_FILE")" = "$CURRENT_HASH" ]; then
    echo "no changes detected, build skipped."
    exit 0
fi

# Bump build number
NEW_BUILD=$(awk '/^#define BUILD_NUMBER[ \t]+/{print $3+1}' "$VERSION_H")
sed -i -E "s/^#define BUILD_NUMBER[ \t]+[0-9]+/#define BUILD_NUMBER   ${NEW_BUILD}/" "$VERSION_H"

echo "target: $TARGET | build: #$NEW_BUILD | jobs: $NUM_JOBS"

[ -f "$ISO_FILE" ] && rm -f "$ISO_FILE"

# Stage 1: Kernel compilation
STAGE1_START_MS=$(now_ms)
mkdir -p "$BUILD_DIR"/{kernel,lib,fs,shell,drivers/commands}

{
    echo "#pragma once"
    find src -name "*.h" -type f \
        ! -name "terminus.h" \
        | sort | while read -r f; do
            echo "#include \"$(basename "$f")\""
        done
} > "src/terminus.h"

mapfile -t ASM_FILES < <(find src -name "*.s" -type f | sort)
mapfile -t CPP_FILES < <(find src -name "*.cpp" -type f | sort)

ALL_FILES=("${ASM_FILES[@]}" "${CPP_FILES[@]}")
TOTAL_FILES=${#ALL_FILES[@]}
OBJ_LIST=()

echo "[1/3] compiling $TOTAL_FILES files (${#ASM_FILES[@]} asm, ${#CPP_FILES[@]} cpp)"

# Slot tracking for in-place status lines
declare -a SLOT_PID=()
declare -a SLOT_FILE=()
declare -a SLOT_START=()
declare -a SLOT_DONE_MS=()

# Reserve NUM_JOBS lines on screen
for ((i = 0; i < NUM_JOBS; i++)); do
    SLOT_PID[$i]=""
    SLOT_FILE[$i]="idle"
    SLOT_START[$i]=0
    SLOT_DONE_MS[$i]=0
    printf "  [%02d] idle\n" "$((i + 1))"
done

draw_slots() {
    local i now elapsed
    now=$(now_ms)
    printf "\033[%dA" "$NUM_JOBS"
    for ((i = 0; i < NUM_JOBS; i++)); do
        if [ -n "${SLOT_PID[$i]}" ]; then
            elapsed=$((now - SLOT_START[$i]))
            printf "\r\033[2K  [%02d] %-45s %6d ms\n" "$((i + 1))" "${SLOT_FILE[$i]}" "$elapsed"
        elif [ "${SLOT_DONE_MS[$i]}" -gt 0 ]; then
            printf "\r\033[2K  [%02d] %-45s %6d ms (done)\n" "$((i + 1))" "${SLOT_FILE[$i]}" "${SLOT_DONE_MS[$i]}"
        else
            printf "\r\033[2K  [%02d] idle\n" "$((i + 1))"
        fi
    done
}

reap_finished() {
    local i now pid
    now=$(now_ms)
    for ((i = 0; i < NUM_JOBS; i++)); do
        pid="${SLOT_PID[$i]}"
        if [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null; then
            if ! wait "$pid"; then
                echo ""
                echo "error: failed to compile ${SLOT_FILE[$i]}" >&2
                echo "clear build garbage"
                rm -rf "$BUILD_DIR"
                exit 1
            fi
            SLOT_DONE_MS[$i]=$((now - SLOT_START[$i]))
            SLOT_PID[$i]=""
        fi
    done
}

find_free_slot() {
    local i
    for ((i = 0; i < NUM_JOBS; i++)); do
        if [ -z "${SLOT_PID[$i]}" ]; then
            echo "$i"
            return
        fi
    done
    echo "-1"
}

for SRC_FILE in "${ALL_FILES[@]}"; do
    if [[ "$SRC_FILE" == *.s ]]; then
        OBJ_FILE=$(echo "$SRC_FILE" | sed "s|^src/|$BUILD_DIR/|;s|\.s$|\.o|")
        CMD=($AS "$SRC_FILE" "-o" "$OBJ_FILE")
    else
        OBJ_FILE=$(echo "$SRC_FILE" | sed "s|^src/|$BUILD_DIR/|;s|\.cpp$|\.o|")
        CMD=($CC $CFLAGS "-c" "$SRC_FILE" "-o" "$OBJ_FILE")
    fi
    mkdir -p "$(dirname "$OBJ_FILE")"
    OBJ_LIST+=("$OBJ_FILE")

    slot=$(find_free_slot)
    while [ "$slot" -eq -1 ]; do
        sleep 0.02
        reap_finished
        draw_slots
        slot=$(find_free_slot)
    done

    "${CMD[@]}" &
    SLOT_PID[$slot]=$!
    SLOT_FILE[$slot]="$SRC_FILE"
    SLOT_START[$slot]=$(now_ms)
    SLOT_DONE_MS[$slot]=0
    draw_slots
done

# Wait for remaining jobs
while true; do
    active=0
    for ((i = 0; i < NUM_JOBS; i++)); do
        if [ -n "${SLOT_PID[$i]}" ]; then
            active=1
        fi
    done
    if [ "$active" -eq 0 ]; then
        break
    fi
    sleep 0.02
    reap_finished
    draw_slots
done

# Link kernel
$LD $LDFLAGS "${OBJ_LIST[@]}" -o "$KERNEL_ELF"
STAGE1_MS=$(( $(now_ms) - STAGE1_START_MS ))
echo "      kernel linked: $KERNEL_ELF ($(format_ms "$STAGE1_MS"))"

# Stage 2: Disk image
STAGE2_MS=0
if $NEED_DISK_IMG; then
    STAGE2_START_MS=$(now_ms)
    echo "[2/3] assembling disk image"

    if ! command -v nasm &>/dev/null; then
        echo "error: nasm not found" >&2
        exit 1
    fi
    if [ ! -f "$BOOT_DIR/stage1.asm" ] || [ ! -f "$BOOT_DIR/stage2.asm" ]; then
        echo "error: missing $BOOT_DIR/stage1.asm or stage2.asm" >&2
        exit 1
    fi

    KERN_SIZE=$(stat -c%s "$KERNEL_ELF")
    KERN_SECTS=$(( (KERN_SIZE + 511) / 512 ))

    nasm -f bin "$BOOT_DIR/stage1.asm" -o "$STAGE1_BIN"
    S1_SIZE=$(stat -c%s "$STAGE1_BIN")
    if [ "$S1_SIZE" -ne 512 ]; then
        echo "error: stage1.bin must be 512 bytes (got $S1_SIZE)" >&2
        exit 1
    fi

    nasm -f bin -D KERNEL_SECTORS=$KERN_SECTS "$BOOT_DIR/stage2.asm" -o "$STAGE2_BIN"
    S2_SIZE=$(stat -c%s "$STAGE2_BIN")
    S2_SECTS=$(( (S2_SIZE + 511) / 512 ))
    if [ "$S2_SECTS" -gt "$STAGE2_SECTS" ]; then
        echo "error: stage2.bin exceeds limit ($S2_SIZE > $((STAGE2_SECTS * 512)))" >&2
        exit 1
    fi

    TOTAL_SECTS=$(( 1 + STAGE2_SECTS + KERN_SECTS + 32 ))
    dd if=/dev/zero of="$DISK_IMG" bs=512 count=$TOTAL_SECTS status=none
    dd if="$STAGE1_BIN" of="$DISK_IMG" bs=512 count=1 conv=notrunc status=none
    dd if="$STAGE2_BIN" of="$DISK_IMG" bs=512 seek=1 conv=notrunc status=none
    dd if="$KERNEL_ELF" of="$DISK_IMG" bs=512 seek=$KERN_LBA conv=notrunc status=none

    STAGE2_MS=$(( $(now_ms) - STAGE2_START_MS ))
    echo "      disk.img ready: $KERN_SECTS kernel sectors ($(format_ms "$STAGE2_MS"))"
fi

# Stage 3: ISO image (El Torito no-emulation)
STAGE3_MS=0
if $BUILD_ISO; then
    STAGE3_START_MS=$(now_ms)
    echo "[3/3] building iso"

    if ! command -v xorriso &>/dev/null; then
        echo "error: xorriso not found" >&2
        exit 1
    fi

    DISK_SECTS=$(( $(stat -c%s "$DISK_IMG") / 512 ))
    if [ "$DISK_SECTS" -gt 65535 ]; then
        echo "error: disk.img exceeds -boot-load-size limit (65535 sectors)" >&2
        exit 1
    fi

    rm -rf "$ISO_DIR"
    mkdir -p "$ISO_DIR/boot"
    cp "$DISK_IMG" "$ISO_DIR/boot/disk.img"

    xorriso -as mkisofs \
        -R -J \
        -isohybrid-mbr "$STAGE1_BIN" \
        -b boot/disk.img \
        -no-emul-boot \
        -boot-load-size "$DISK_SECTS" \
        -partition_offset 16 \
        -o "$ISO_FILE" \
        "$ISO_DIR" 2>/dev/null

    STAGE3_MS=$(( $(now_ms) - STAGE3_START_MS ))
    echo "      iso ready: $ISO_FILE ($(format_ms "$STAGE3_MS"))"
fi

# Cleanup & summary
BUILD_TOTAL_MS=$(( $(now_ms) - BUILD_START_MS ))
KERNEL_SIZE=$(du -h "$KERNEL_ELF" | cut -f1)

rm -rf "$BUILD_DIR" "$ISO_DIR"
$BUILD_DISK || rm -f "$DISK_IMG"

echo "$CURRENT_HASH" > "$HASH_FILE"

echo "--------------------------------------------"
echo "build #$NEW_BUILD | files: $TOTAL_FILES | kernel: $KERNEL_SIZE | total: $(format_ms "$BUILD_TOTAL_MS")"
$BUILD_DISK && echo "disk: $(du -h "$DISK_IMG" | cut -f1) ($DISK_IMG)"
$BUILD_ISO  && echo "iso:  $(du -h "$ISO_FILE" | cut -f1) ($ISO_FILE)"
echo "time: stage1=$(format_ms "$STAGE1_MS") stage2=$(format_ms "$STAGE2_MS") stage3=$(format_ms "$STAGE3_MS")"