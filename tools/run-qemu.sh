#!/bin/sh
# Boot the Kestrel disk image in QEMU with OVMF (UEFI firmware).
# usage: tools/run-qemu.sh [image]      env: OVMF_CODE, OVMF_VARS, QEMU_EXTRA
# The terminal you launch this from is wired to the guest's serial port (COM1), so you can
# type shell commands there too - handy when the QEMU window does not have keyboard focus.
set -eu
IMG=${1:-build/kestrel.img}
CODE=${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}
VARS_SRC=${OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd}
[ -f "$CODE" ] || { echo "OVMF firmware not found at $CODE (set OVMF_CODE/OVMF_VARS, e.g. apt install ovmf)"; exit 1; }
VARS=$(mktemp)
trap 'rm -f "$VARS"' EXIT
cp "$VARS_SRC" "$VARS"
# shellcheck disable=SC2086
qemu-system-x86_64 -machine q35 -m 512M -vga std \
    -drive if=pflash,format=raw,readonly=on,file="$CODE" \
    -drive if=pflash,format=raw,file="$VARS" \
    -drive file="$IMG",format=raw \
    -serial stdio ${QEMU_EXTRA:-}
