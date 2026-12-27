#!/bin/bash
# Project Malum: Metal for programs on a Mali GPU: MalumMaliMetal (the driver Metal gets its device from) and
# libmalum-rwa.dylib (Mesa and the shader reader), arm64. ../rwa/build_gpud_metal.py --programs OUT adds arm64e and puts
# both into the plug-in's bundle.
#
#   MESA_SRC=<as for ../rwa/build_rwa_software.sh> WORK=<its build dir> MACOS_SDK=<MacOSX.sdk> OUT=<dir> ./build_programs.sh
#
# Run build_rwa_software.sh with MALI_TOOLS first: the library is made of what that built. The driver is DarwinTV's
# tools/gpu/metal (APSL-2.0), fetched at the commit ../air/build_air_host.sh names and changed by dtv-metal.patch; set
# DTV_SRC to a directory that has it to build without the network.
#
# Tools: clang, ld64.lld, llvm-as (or CLANG=, LD64=, LLVM_AS=, of LLVM 15 or later). An ld64.lld that stops at the target
# arm64e.x1 in the SDK's .tbd files needs a copy of the SDK without that name.
# With TESTS=1 the programs of tests/ are built into OUT/tests too.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
: "${MESA_SRC:?set MESA_SRC}" "${WORK:?set WORK}" "${MACOS_SDK:?set MACOS_SDK}" "${OUT:?set OUT}"
CLANG=${CLANG:-clang} LD64=${LD64:-ld64.lld} LLVM_AS=${LLVM_AS:-llvm-as}
DTV_COMMIT=$(sed -n 's/^DTV_COMMIT=//p' "$HERE/../air/build_air_host.sh")
[ -f "$WORK/obj/malum_drm_mali.o" ] || { echo "$WORK has no Mali build (see the top of this script)" >&2; exit 1; }
mkdir -p "$OUT/obj"
SRC=$(mktemp -d "$OUT/src.XXXXXX")
trap 'rm -rf "$SRC"' EXIT
for f in DtvMetalDevice.m drawable.m drawable.h air_metal.h; do
    if [ -n "${DTV_SRC:-}" ]; then
        cp "$DTV_SRC/$f" "$SRC/$f"
    else
        curl -fsS "https://raw.githubusercontent.com/elkir0/darwintv/$DTV_COMMIT/tools/gpu/metal/$f" -o "$SRC/$f"
    fi
done
patch -s -d "$SRC" -p1 < "$HERE/dtv-metal.patch"
# the library's own header, not the older copy beside the driver
cp "$MESA_SRC/src/compiler/air/air_metal.h" "$SRC/air_metal.h"
cp "$HERE"/{heap,indirect,mesh,accel,opengl,reflection,gldrawable,present}.[mh] "$HERE"/accel_tree.[ch] "$SRC/"
# the driver's own fragment shaders, as arrays in the header that it includes
for f in rw_null rw_depth_only; do
    "$LLVM_AS" "$HERE/$f.ll" -o "$SRC/$f.air"
    echo "static const unsigned char ${f}_air[] = {"
    od -An -v -tu1 "$SRC/$f.air" | sed 's/[0-9][0-9]*/&,/g'
    echo '};'
    echo "static const unsigned ${f}_air_len = sizeof(${f}_air);"
done > "$SRC/rw_null_air.h"

T=(--target=arm64-apple-macos15.0 -isysroot "$MACOS_SDK" -fobjc-runtime=macosx-15.0 -fblocks)
L=(-arch arm64 -platform_version macos 15.0 15.0 -syslibroot "$MACOS_SDK" -fixup_chains -adhoc_codesign)
for f in DtvMetalDevice.m drawable.m heap.m indirect.m mesh.m accel.m opengl.m reflection.m gldrawable.m present.m accel_tree.c; do
    "$CLANG" "${T[@]}" -O2 -mcpu=cortex-a76 -w -c "$SRC/$f" -o "$OUT/obj/${f%.*}.o"
done
# -undefined: classes of Metal that the SDK does not list
"$LD64" "${L[@]}" -bundle -undefined dynamic_lookup "$OUT/obj/"{DtvMetalDevice,drawable,heap,indirect,mesh,accel,opengl,reflection,gldrawable,present,accel_tree}.o -lSystem -lobjc \
    -framework Foundation -framework CoreFoundation -framework IOKit -framework IOSurface -framework Metal \
    -o "$OUT/MalumMaliMetal"

B=$WORK/mesa
mapfile -t PAN < <(ninja -C "$B" -t targets all | sed -n 's/^\(src[^:]*panfrost[^:]*\.a\):.*/\1/p')
LIBS=("${PAN[@]}" src/util/libmesa_util_simd.a src/compiler/air/libair.a src/gallium/drivers/softpipe/libsoftpipe.a
      src/gallium/winsys/sw/null/libws_null.a src/gallium/auxiliary/libgallium.a src/compiler/nir/libnir.a
      src/compiler/libcompiler.a src/util/libmesa_util.a src/util/libxmlconfig.a src/util/blake3/libblake3.a
      src/c11/impl/libmesa_util_c11.a)
# what Core Image asks the device's compiler
"$CLANG" "${T[@]}" -O2 -mcpu=cortex-a76 -std=gnu11 -Wall -I"$HERE" -I"$MESA_SRC/src/compiler/air" -I"$MESA_SRC/src" -I"$MESA_SRC/include" \
    -c "$HERE/stitching.c" -o "$OUT/obj/stitching.o"
{
    grep -o '\brwa_[a-z_0-9]*(' "$SRC/air_metal.h" | tr -d '('
    echo mf_air_stitching_reflection
} | sort -u | sed 's/^/_/' > "$OUT/obj/exports"
"$LD64" "${L[@]}" -dylib -dead_strip -install_name @rpath/libmalum-rwa.dylib -exported_symbols_list "$OUT/obj/exports" \
    "$WORK/obj/air_metal.o" "$WORK/obj/malum_drm_mali.o" "$OUT/obj/stitching.o" "${LIBS[@]/#/$B/}" -lSystem -lc++ -lz -framework IOKit \
    -o "$OUT/libmalum-rwa.dylib"

if [ -n "${TESTS:-}" ]; then
    mkdir -p "$OUT/tests"
    for f in "$HERE"/tests/*.m; do
        n=$(basename "$f" .m)
        "$CLANG" "${T[@]}" -fobjc-arc -O1 -Wall -Wno-deprecated-declarations -c "$f" -o "$OUT/obj/$n.o"
        "$LD64" "${L[@]}" "$OUT/obj/$n.o" -lSystem -lobjc -framework Foundation -framework CoreFoundation -framework Metal \
            -framework IOSurface -framework CoreImage -framework CoreGraphics -framework CoreText -framework QuartzCore -framework OpenGL \
            -framework AppKit -framework IOKit -o "$OUT/tests/$n"
    done
fi
echo "built $OUT/MalumMaliMetal and $OUT/libmalum-rwa.dylib"
