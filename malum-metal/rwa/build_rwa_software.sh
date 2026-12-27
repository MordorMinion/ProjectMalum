#!/bin/bash
# Project Malum: build malum_gpud for arm64 macOS with one of Mesa's CPU rasterizers, or with its driver for Mali GPUs. No
# macOS SDK is needed: Zig brings the macOS headers and libraries.
#
#   MESA_SRC=<Mesa checkout, prepared as below>  WORK=<build dir>  ./build_rwa_software.sh
#
# With LLVM_CONFIG=<build_llvm_macos.sh's llvm-config> it uses llvmpipe, else softpipe, which is far slower and draws
# parts of the login window wrongly.
#
# With MALI_TOOLS=<dir> it uses panfrost on top of ../drm-mali and malum-kext's MalumMali service, and also builds
# its tests $WORK/mali_selftest and $WORK/mali_tri. The directory has mesa_clc, vtn_bindgen2 and panfrost_compile for the build machine, from the same
# MESA_SRC: meson setup -Dtools=panfrost -Dpanfrost-rust=false -Dllvm=enabled -Dmesa-clc=enabled
# -Dinstall-mesa-clc=true -Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true -Dgallium-drivers= -Dvulkan-drivers= -Dplatforms= -Dglx=disabled
#
# Tools: ninja, llvm-as (or LLVM_AS=, LLVM 15 to 19), and in PATH or a venv: meson, mako, pyyaml, packaging,
# ziglang 0.17.1 (pip).
# MESA_SRC is Mesa dba445e0f6bb2e3c8b271dbe20f0bb782d1b920c with DarwinTV's tools/gpu/mesa-patches 0004 and 0006
# applied and its tools/gpu/air copied to src/compiler/air (elkir0/darwintv, commit in ../air/build_air_host.sh; MIT)
# with patches/0002-*.patch to patches/0010-*.patch applied to that, in this order, and for Mali those in
# ../drm-mali/mesa-patches.
# Result: $WORK/malum_gpud. Run it with RWA_SOFTWARE=1 unless it is for a Mali.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
: "${MESA_SRC:?set MESA_SRC}" "${WORK:?set WORK}"
DRIVERS=softpipe LLVM_OPT=disabled LLVM_LIBS=() RASTER_DEF=(-DGALLIUM_SOFTPIPE) RASTER_LIB=()
if [ -n "${LLVM_CONFIG:-}" ]; then
    DRIVERS=softpipe,llvmpipe LLVM_OPT=enabled RASTER_DEF+=(-DGALLIUM_LLVMPIPE)
    RASTER_LIB=(src/gallium/drivers/llvmpipe/libllvmpipe.a)
    read -ra LLVM_LIBS <<< "$("$LLVM_CONFIG" --ldflags) $("$LLVM_CONFIG" --libs engine bitwriter mcdisassembler core \
        executionengine scalaropts transformutils instcombine coroutines mcjit orcjit native | tr '\n' ' ')"
fi
CLC=()
if [ -n "${MALI_TOOLS:-}" ]; then
    MALI=$(cd "$HERE/../drm-mali" && pwd)
    DRIVERS=softpipe,panfrost RASTER_DEF+=(-DGALLIUM_PANFROST)
    CLC=(-Dmesa-clc=system -Dprecomp-compiler=system -Dpanfrost-rust=false)
    PATH=$(cd "$MALI_TOOLS" && pwd):$PATH
fi
MESA_SRC=$(cd "$MESA_SRC" && pwd)
AIR=$MESA_SRC/src/compiler/air
[ -f "$AIR/air_metal.c" ] || { echo "MESA_SRC has no src/compiler/air (see the top of this script)" >&2; exit 1; }
mkdir -p "$WORK/bin" "$WORK/pc" "$WORK/obj" "$WORK/lib"
WORK=$(cd "$WORK" && pwd)
PY=$(command -v python3)
for tool in cc c++ ar ranlib; do
    target=
    case $tool in cc | c++) target='-target aarch64-macos.15.0 -mcpu=cortex_a76' ;; esac # for macOS zig means an M1: STLUR would trap
    printf '#!/bin/sh\nexec %q -m ziglang %s %s "$@"\n' "$PY" "$tool" "$target" > "$WORK/bin/z$tool"
    chmod +x "$WORK/bin/z$tool"
done
# Zig has zlib's header but no stub for the system library. Mesa compresses its shader cache with it.
cat > "$WORK/lib/libz.tbd" <<'TBD'
--- !tapi-tbd
tbd-version: 4
targets: [ arm64-macos ]
install-name: '/usr/lib/libz.1.dylib'
exports:
  - targets: [ arm64-macos ]
    symbols: [ _crc32, _deflate, _deflateEnd, _deflateInit_, _deflateBound, _compressBound, _inflate, _inflateEnd, _inflateInit_,
               _gzopen, _gzwrite, _gzflush, _gzclose ]
...
TBD
printf 'Name: zlib\nDescription: the system libz\nVersion: 1.2.12\nLibs:\nCflags:\n' > "$WORK/pc/zlib.pc"
if [ -n "${MALI_TOOLS:-}" ]; then
    printf 'Name: libdrm\nDescription: %s\nVersion: 2.4.133\nCflags: -I%s/include -I%s/include -I%s/include/drm-uapi\nLibs:\n' \
        "the MalumMali service" "$MALI" "$MESA_SRC" "$MESA_SRC" > "$WORK/pc/libdrm.pc"
fi
cat > "$WORK/cross.ini" <<INI
[binaries]
c = '$WORK/bin/zcc'
cpp = '$WORK/bin/zc++'
objc = '$WORK/bin/zcc'
ar = '$WORK/bin/zar'
ranlib = '$WORK/bin/zranlib'
pkg-config = 'pkg-config'
${LLVM_CONFIG:+llvm-config = '$LLVM_CONFIG'}
[properties]
pkg_config_libdir = '$WORK/pc'
needs_exe_wrapper = true
[host_machine]
system = 'darwin'
subsystem = 'macos'
kernel = 'xnu'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'
INI
B=$WORK/mesa
[ -f "$B/build.ninja" ] || PKG_CONFIG_LIBDIR="$WORK/pc" meson setup "$B" "$MESA_SRC" --cross-file "$WORK/cross.ini" \
    -Dgallium-drivers=$DRIVERS -Dvulkan-drivers= -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled \
    -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dllvm=$LLVM_OPT -Dshared-llvm=disabled -Dvideo-codecs= -Dzstd=disabled \
    -Dexpat=disabled -Dshader-cache=enabled -Dvalgrind=disabled -Dlibunwind=disabled -Dbuildtype=release "${CLC[@]}"
if [ -n "${MALI_TOOLS:-}" ]; then
    mapfile -t RASTER_LIB < <(ninja -C "$B" -t targets all | sed -n 's/^\(src[^:]*panfrost[^:]*\.a\):.*/\1/p')
    RASTER_LIB+=(src/util/libmesa_util_simd.a)
fi
LIBS=("${RASTER_LIB[@]}" src/compiler/air/libair.a src/gallium/drivers/softpipe/libsoftpipe.a src/gallium/winsys/sw/null/libws_null.a
      src/gallium/auxiliary/libgallium.a src/compiler/nir/libnir.a src/compiler/libcompiler.a src/util/libmesa_util.a
      src/util/libxmlconfig.a src/util/blake3/libblake3.a src/c11/impl/libmesa_util_c11.a)
ninja -C "$B" "${LIBS[@]}"

INC=(-I"$HERE/.." -I"$AIR" -I"$MESA_SRC/include" -I"$MESA_SRC/src" -I"$MESA_SRC/src/gallium/include"
     -I"$MESA_SRC/src/gallium/auxiliary" -I"$MESA_SRC/src/gallium/winsys/sw" -I"$MESA_SRC/src/gallium/winsys"
     -I"$MESA_SRC/src/gallium/drivers" -I"$MESA_SRC/src/compiler" -I"$MESA_SRC/src/compiler/nir" -I"$B/src"
     -I"$B/src/util" -I"$B/src/compiler" -I"$B/src/compiler/nir" -I"$B/src/gallium/auxiliary")
[ -z "${MALI_TOOLS:-}" ] || INC+=(-I"$MALI" -I"$MALI/include" -I"$HERE/../../malum-kext" -I"$MESA_SRC/include/drm-uapi")
# Mesa's own -D set: struct layouts in nir.h depend on it.
mapfile -t DEFS < <(ninja -C "$B" -t commands src/gallium/drivers/softpipe/libsoftpipe.a |
    grep -m1 'sp_context.c.o' | tr ' ' '\n' | grep -E '^-D' | grep -v PACKAGE_VERSION | sort -u)
CF=(-O2 -std=gnu11 -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -fno-math-errno
    -fno-trapping-math "${RASTER_DEF[@]}" "${DEFS[@]}" "${INC[@]}")
"$WORK/bin/zcc" "${CF[@]}" -c "$AIR/air_metal.c" -o "$WORK/obj/air_metal.o"
"${LLVM_AS:-llvm-as}" "$HERE/ycbcr_frag.ll" -o "$WORK/obj/ycbcr_frag.air"
"$WORK/bin/zcc" "${CF[@]}" --embed-dir="$WORK/obj" -Wno-c23-extensions -c "$HERE/malum_gpud.c" -o "$WORK/obj/malum_gpud.o"
LINK=("${LIBS[@]/#/$B/}" "${LLVM_LIBS[@]}" -L"$WORK/lib" -lz)
if [ -n "${MALI_TOOLS:-}" ]; then
    "$WORK/bin/zcc" "${CF[@]}" -c "$MALI/malum_drm_mali.c" -o "$WORK/obj/malum_drm_mali.o"
    LINK=("$WORK/obj/malum_drm_mali.o" "${LINK[@]}" -L"$MALI" -lIOKit)
fi
"$WORK/bin/zc++" "$WORK/obj/malum_gpud.o" "$WORK/obj/air_metal.o" "${LINK[@]}" -o "$WORK/malum_gpud"
if [ -n "${MALI_TOOLS:-}" ]; then
    "$WORK/bin/zcc" "${CF[@]}" -c "$HERE/../drm-xnu/gallium_tri.c" -o "$WORK/obj/gallium_tri.o"
    "$WORK/bin/zc++" "$WORK/obj/gallium_tri.o" "${LINK[@]}" -o "$WORK/mali_tri"
    "$WORK/bin/zcc" -O2 -std=gnu11 -Wall -Wextra -I"$MALI" -I"$HERE/../../malum-kext" "$MALI/mali_selftest.c" -L"$MALI" \
        -lIOKit -o "$WORK/mali_selftest"
fi
echo "built $WORK/malum_gpud"
