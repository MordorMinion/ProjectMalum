#!/bin/bash
# VideoToolbox's decoder of the RK3588, from the network to the bundle:
#
#   MACOS_SDK=<MacOSX.sdk> ./build_plugin.sh WORK
#
# Makes WORK/MalumVideoDecoder.bundle and WORK/trust.args, options for pack_rk3588.py: programs like Safari load the plug-in only when
# the kernel image names it. Install it with install.sh. Needs what build_mpp.sh needs, and lld.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
: "${MACOS_SDK:?set MACOS_SDK}"
mkdir -p "${1:?work directory}"
WORK=$(cd "$1" && pwd)
"$HERE/build_mpp.sh" "$WORK"
BUNDLE=$WORK/MalumVideoDecoder.bundle TRUST=$WORK/trust
rm -rf "$BUNDLE" "$TRUST"
mkdir -p "$BUNDLE/Contents/MacOS" "$BUNDLE/Contents/Resources" "$TRUST"
cp "$HERE/Info.plist" "$BUNDLE/Contents/"
python3 "$HERE/bundle_licenses.py" "$WORK/mpp" "$WORK/obj" > "$BUNDLE/Contents/Resources/Licenses.txt"
"${CLANG:-clang}" -target arm64-apple-macos15.0 -isysroot "$MACOS_SDK" -fuse-ld=lld -Wl,-dead_strip -bundle -O2 -mcpu=cortex-a76 -Wall -Wextra \
    -Wno-unknown-attributes -fvisibility=hidden -I "$WORK/mpp/inc" -I "$WORK/mpp/osal/inc" -I "$HERE" "$HERE/plugin.c" \
    -Wl,-force_load,"$WORK/libmpp.a" -framework IOKit -framework CoreFoundation -framework CoreMedia -framework CoreVideo \
    -framework VideoToolbox -framework IOSurface -o "$TRUST/MalumVideoDecoder.arm64"
# macOS's own programs are arm64e and load no other plug-ins
python3 - "$HERE/../malum-metal/rwa" "$TRUST/MalumVideoDecoder" "$BUNDLE/Contents/MacOS/MalumVideoDecoder" <<'PY'
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import build_gpud_metal
arm64, arm64e = Path(sys.argv[2] + ".arm64"), Path(sys.argv[2] + ".arm64e")
build_gpud_metal.convert_arm64_to_arm64e_chained(arm64, arm64e)
build_gpud_metal.make_universal(arm64, arm64e, Path(sys.argv[3]))
PY
printf -- '--trust-tool %s\n' "$TRUST"/* > "$WORK/trust.args"
cat "$WORK/trust.args"
