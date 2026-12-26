#!/bin/bash
# Project Malum: everything of the Mali graphics driver, from the network to the bundle: Mesa at the commit it needs with all
# patches, malum_gpud for WindowServer, the Metal driver for programs, and the plug-in's bundle with both in it.
#
#   MACOS_SDK=<MacOSX.sdk> ./build_mali.sh WORK
#
# WORK gets about 5 GB. The results are WORK/daemon/malum_gpud, WORK/daemon/mali_selftest, build/malum-metal/MalumGpudMetal.bundle
# and WORK/trust.args: options for pack_rk3588.py, since macOS runs these files only when the kernel image names them. The
# steps are those of build_rwa_software.sh and ../programs/build_programs.sh, which say what else they can do.
#
# Tools (Debian): git curl ninja-build clang-19 lld-19 llvm-19-dev libclang-19-dev libclang-cpp19-dev libclc-19-dev
# libllvmspirvlib-19-dev spirv-tools bison flex pkg-config, and in PATH or a venv: meson mako pyyaml packaging
# ziglang==0.17.1 (pip).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
: "${MACOS_SDK:?set MACOS_SDK}"
mkdir -p "${1:?work directory}"
WORK=$(cd "$1" && pwd)
MACOS_SDK=$(cd "$MACOS_SDK" && pwd)
export PATH=/usr/lib/llvm-19/bin:$PATH MACOS_SDK
MESA_COMMIT=$(grep -o 'Mesa [0-9a-f]\{40\}' "$HERE/build_rwa_software.sh" | cut -d' ' -f2)
DTV_COMMIT=$(sed -n 's/^DTV_COMMIT=//p' "$HERE/../air/build_air_host.sh")
SRC=$WORK/mesa-src DTV=$WORK/darwintv

fetch() { # DIR URL COMMIT
    [ -d "$1/.git" ] || git init -q "$1"
    git -C "$1" fetch -q --depth 1 "$2" "$3"
    git -C "$1" checkout -q -f FETCH_HEAD
    git -C "$1" clean -q -f -d
}
if [ "$(cat "$WORK/prepared" 2> /dev/null)" != "$(cat "$HERE"/patches/* "$HERE"/../drm-mali/mesa-patches/* | sha256sum)" ]; then
    fetch "$SRC" https://gitlab.freedesktop.org/mesa/mesa.git "$MESA_COMMIT"
    fetch "$DTV" https://github.com/elkir0/darwintv.git "$DTV_COMMIT"
    for p in "$DTV"/tools/gpu/mesa-patches/000[46]*.patch; do git -C "$SRC" apply "$p"; done
    mkdir -p "$SRC/src/compiler/air"
    cp -r "$DTV"/tools/gpu/air/* "$SRC/src/compiler/air/"
    # 0001 is a .txt: it changes V3D's driver only
    for p in "$HERE"/patches/*.patch "$HERE"/../drm-mali/mesa-patches/*.patch; do patch -s -f -d "$SRC" -p1 < "$p"; done
    cat "$HERE"/patches/* "$HERE"/../drm-mali/mesa-patches/* | sha256sum > "$WORK/prepared"
fi

# Mesa's compilers for its own OpenCL kernels, for this machine
T=$WORK/tools
[ -f "$T/build.ninja" ] || meson setup "$T" "$SRC" -Dtools=panfrost -Dpanfrost-rust=false -Dllvm=enabled \
    -Dmesa-clc=enabled -Dinstall-mesa-clc=true -Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true \
    -Dgallium-drivers= -Dvulkan-drivers= -Dplatforms= -Dglx=disabled \
    -Degl=disabled -Dgbm=disabled -Dbuildtype=release > "$WORK/tools.log"
mapfile -t TOOLS < <(ninja -C "$T" -t targets all | sed -n 's/^\(.*\/\(mesa_clc\|vtn_bindgen2\|panfrost_compile\)\): .*/\1/p')
ninja -C "$T" "${TOOLS[@]}" >> "$WORK/tools.log"
mkdir -p "$WORK/bin"
cp "${TOOLS[@]/#/$T/}" "$WORK/bin/"

DAEMON=$WORK/daemon PROGRAMS=$WORK/programs
env MESA_SRC="$SRC" WORK="$DAEMON" MALI_TOOLS="$WORK/bin" "$HERE/build_rwa_software.sh"
env MESA_SRC="$SRC" WORK="$DAEMON" DTV_SRC="$DTV/tools/gpu/metal" OUT="$PROGRAMS" "$HERE/../programs/build_programs.sh"
cd "$ROOT"
python3 "$HERE/build_gpud_metal.py" --programs "$PROGRAMS" | tee "$WORK/bundle.log"
# The kernel has to know both slices of each file. They are kept here, as the build above leaves them in /tmp.
TRUST=$WORK/trust
rm -rf "$TRUST" && mkdir "$TRUST"
SLICES=$(sed -n 's/^TRUST=\(.*\)\/MalumMaliMetal.arm64 .*/\1/p' "$WORK/bundle.log")
for name in MalumGpudMetal MalumMaliMetal libmalum-rwa.dylib; do
    cp "$SLICES/$name.arm64" "$SLICES/$name.arm64e" "$TRUST/"
done
cp "$DAEMON/malum_gpud" "$DAEMON/mali_selftest" "$TRUST/"
printf -- '--trust-tool %s\n' "$TRUST"/* > "$WORK/trust.args"
cat "$WORK/trust.args"
