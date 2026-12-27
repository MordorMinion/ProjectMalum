#!/bin/bash
# OUT/BOOTAA64.EFI of efi_start.c:  ./efi_start.sh OUT      (clang and lld, CLANG and LLD_LINK for others)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?output directory}
WORK=$(mktemp -d)
trap 'rm -r "$WORK"' EXIT
"${CLANG:-clang}" -target aarch64-unknown-windows -ffreestanding -fshort-wchar -O2 -Wall -Wextra -Werror \
    -c "$HERE/efi_start.c" -o "$WORK/efi_start.obj"
"${LLD_LINK:-lld-link}" /nologo /subsystem:efi_application /entry:efi_main /nodefaultlib /timestamp:0 \
    "/out:$OUT/BOOTAA64.EFI" "$WORK/efi_start.obj"
