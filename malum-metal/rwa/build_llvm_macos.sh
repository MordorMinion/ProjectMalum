#!/bin/bash
# Project Malum: cross-build the LLVM libraries llvmpipe needs for arm64 macOS, for build_rwa_software.sh.
#
#   LLVM_SRC=<llvm-project 19.1.7 source>  LLVM_WORK=<build dir>  ./build_llvm_macos.sh
#
# Source: llvm-project-19.1.7.src.tar.xz from the LLVM GitHub release llvmorg-19.1.7 (Apache-2.0 WITH LLVM-exception),
# sha256 82401fea7b79d0078043f7598b835284d6650a75b93e64b6f761ea7b63097501; llvm/, cmake/ and third-party/ suffice.
# Tools: cmake, ninja, ziglang 0.17.1 (pip), and LLVM 19.1.7 for this machine (NATIVE, default /usr/lib/llvm-19): its
# llvm-tblgen generates the sources and its llvm-config answers for ours. JOBS limits the parallel compilers.
# Result: $LLVM_WORK/llvm-config, to pass as LLVM_CONFIG. Takes about 7 GB; zig's cache goes there too.
set -euo pipefail
: "${LLVM_SRC:?set LLVM_SRC}" "${LLVM_WORK:?set LLVM_WORK}"
NATIVE=${NATIVE:-/usr/lib/llvm-19}
LLVM_SRC=$(cd "$LLVM_SRC" && pwd)
mkdir -p "$LLVM_WORK/bin"
LLVM_WORK=$(cd "$LLVM_WORK" && pwd)
[ "$("$NATIVE/bin/llvm-config" --version)" = 19.1.7 ] || { echo "$NATIVE is not LLVM 19.1.7" >&2; exit 1; }
PY=$(command -v python3)
for tool in cc c++ ar ranlib; do
    target=
    case $tool in cc | c++) target='-target aarch64-macos.15.0' ;; esac
    printf '#!/bin/sh\nexport ZIG_GLOBAL_CACHE_DIR=%q ZIG_LOCAL_CACHE_DIR=%q\nexec %q -m ziglang %s %s "$@"\n' \
        "$LLVM_WORK/zig-cache" "$LLVM_WORK/zig-cache" "$PY" "$tool" "$target" > "$LLVM_WORK/bin/z$tool"
    chmod +x "$LLVM_WORK/bin/z$tool"
done
cat > "$LLVM_WORK/toolchain.cmake" <<CMAKE
set(CMAKE_SYSTEM_NAME Darwin)
set(CMAKE_SYSTEM_VERSION 24.0)
set(CMAKE_SYSTEM_PROCESSOR arm64)
set(CMAKE_C_COMPILER $LLVM_WORK/bin/zcc)
set(CMAKE_CXX_COMPILER $LLVM_WORK/bin/zc++)
set(CMAKE_AR $LLVM_WORK/bin/zar CACHE FILEPATH "")
set(CMAKE_RANLIB $LLVM_WORK/bin/zranlib CACHE FILEPATH "")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_OSX_SYSROOT "")
set(CMAKE_OSX_DEPLOYMENT_TARGET "")
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
CMAKE
B=$LLVM_WORK/build
TRIPLE=arm64-apple-darwin24.0.0
[ -f "$B/build.ninja" ] || cmake -G Ninja -S "$LLVM_SRC/llvm" -B "$B" \
    -DCMAKE_TOOLCHAIN_FILE="$LLVM_WORK/toolchain.cmake" -DCMAKE_BUILD_TYPE=Release -DLLVM_TARGETS_TO_BUILD=AArch64 \
    -DLLVM_HOST_TRIPLE=$TRIPLE -DLLVM_DEFAULT_TARGET_TRIPLE=$TRIPLE -DLLVM_TABLEGEN="$NATIVE/bin/llvm-tblgen" \
    -DLLVM_NATIVE_TOOL_DIR="$NATIVE/bin" -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF \
    -DLLVM_ENABLE_LIBEDIT=OFF -DLLVM_ENABLE_RTTI=ON -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF \
    -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_DOCS=OFF -DLLVM_INCLUDE_UTILS=OFF -DLLVM_BUILD_TOOLS=OFF \
    -DLLVM_ENABLE_BINDINGS=OFF
# The llvm-config built here is a macOS program. The native one knows the same version's component graph.
cat > "$LLVM_WORK/llvm-config" <<CONFIG
#!/bin/bash
args=()
for a in "\$@"; do
    case \$a in
    --cppflags | --cflags | --cxxflags | --includedir)
        echo "-I$LLVM_SRC/llvm/include -I$B/include -D__STDC_CONSTANT_MACROS -D__STDC_FORMAT_MACROS -D__STDC_LIMIT_MACROS"
        exit ;;
    --ldflags) echo "-L$B/lib"; exit ;;
    --libdir) echo "$B/lib"; exit ;;
    --system-libs) exit ;;
    --shared-mode) echo static; exit ;;
    --has-rtti) echo YES; exit ;;
    --link-shared) exit 1 ;;
    native) args+=(aarch64) ;;
    *) args+=("\$a") ;;
    esac
done
"$NATIVE/bin/llvm-config" --link-static "\${args[@]}"
CONFIG
chmod +x "$LLVM_WORK/llvm-config"
mapfile -t LIBS < <("$LLVM_WORK/llvm-config" --libs engine bitwriter mcdisassembler core executionengine scalaropts \
    transformutils instcombine coroutines mcjit orcjit native | tr ' ' '\n' | sed -n 's/^-l\(LLVM.*\)/lib\/lib\1.a/p' |
    sort -u)
ninja -C "$B" ${JOBS:+-j"$JOBS"} "${LIBS[@]}"
echo "built $LLVM_WORK/llvm-config"
