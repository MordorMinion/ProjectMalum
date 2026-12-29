#!/bin/bash
# Rockchip's MPP (Apache-2.0, in part also MIT) for macOS, only its decoders for H.264, HEVC and VP9 on the RK3588's VDPU381
# and for AV1 on its VDPU981:
#
#   MACOS_SDK=<MacOSX.sdk> ./build_mpp.sh WORK        # WORK/libmpp.a
#
# mpp_malum.c takes the place of MPP's files for Linux: memory, device, platform. The rest is compiled as it is but for
# mpp-macos.patch.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
: "${MACOS_SDK:?set MACOS_SDK}"
mkdir -p "${1:?work directory}"
WORK=$(cd "$1" && pwd)
COMMIT=9b56348cc61393c84662e6d6dd78feae67773a36
SRC=$WORK/mpp
if [ "$(cat "$WORK/prepared" 2> /dev/null)" != "$COMMIT $(sha256sum < "$HERE/mpp-macos.patch")" ]; then
    [ -d "$SRC/.git" ] || git init -q "$SRC"
    git -C "$SRC" fetch -q --depth 1 https://github.com/rockchip-linux/mpp.git "$COMMIT"
    git -C "$SRC" checkout -q -f FETCH_HEAD
    git -C "$SRC" clean -q -f -d
    patch -s -d "$SRC" -p1 < "$HERE/mpp-macos.patch"
    echo "$COMMIT $(sha256sum < "$HERE/mpp-macos.patch")" > "$WORK/prepared"
fi
rm -rf "$WORK/obj" && mkdir "$WORK/obj" # no object of a file that is not on the list any more
cd "$SRC"
mapfile -t FILES < <(
    ls osal/*.c osal/linux/*.c kmpp/base/kmpp_{obj,meta}.c osal/allocator/allocator_std.c osal/driver/mpp_device.c mpp/*.c mpp/base/*.c mpp/codec/mpp_*.c \
        mpp/codec/dec/{common,h264,h265,vp9,av1}/*.c mpp/hal/{hal_task,mpp_hal}.c mpp/hal/common/*.c mpp/hal/common/{h265,av1}/*.c \
        mpp/hal/rkdec/common/*.c mpp/hal/rkdec/{h264d,h265d,vp9d}/*_{com,vdpu34x}.c mpp/hal/vpu/av1d/*.c mpp/vproc/mpp_dec_vproc.c \
        2> /dev/null | grep -vE '/(mpp_(dmabuf|eventfd|platform|runtime|sys\.)|mpp_enc_|mpp_rc|mpp_info)[a-z0-9_]*\.?c$|_enc[a-z_]*\.c$'
)
INC=() # directories without what is left out would do, but MPP includes across them
while read -r dir; do INC+=(-I "$dir"); done < <(find inc osal/inc osal osal/driver/inc osal/allocator mpp/inc mpp/base/inc mpp/common \
    mpp/codec/inc mpp/codec/dec mpp/hal/inc mpp/hal/common mpp/hal/rkdec mpp/hal/vpu/av1d mpp/vproc/inc mpp/codec/rc mpp/vproc kmpp -type d -not -name test)
CLANG=${CLANG:-clang}
compile() {
    local extra=()
    case $1 in osal/linux/*) extra=(-Dlinux) ;; esac
    "$CLANG" -target arm64-apple-macos15.0 -isysroot "$MACOS_SDK" -O2 -mcpu=cortex-a76 -fPIC -fvisibility=hidden -w -std=gnu11 -DHAVE_H264D=1 -DHAVE_H265D=1 -DHAVE_VP9D=1 -DHAVE_AV1D=1 \
        -I "$HERE/shim" -include "$HERE/shim/shim.h" -I "$HERE" \
        -Wno-incompatible-function-pointer-types -Wno-int-conversion "${INC[@]}" "${extra[@]}" -I "$HERE/../malum-kext" -MD -MF "${2%.o}.d" -c "$1" -o "$2"
}
failed=0
for f in "${FILES[@]}" "$HERE/mpp_malum.c"; do
    while [ "$(jobs -rp | wc -l)" -ge "$(nproc)" ]; do wait -n || failed=1; done
    o=$WORK/obj/$(echo "${f#"$HERE/"}" | tr / _).o
    compile "$f" "$o" &
done
while [ -n "$(jobs -rp)" ]; do wait -n || failed=1; done
[ $failed = 0 ]
rm -f "$WORK/libmpp.a"
"${LLVM_AR:-llvm-ar}" --format=darwin rcs "$WORK/libmpp.a" "$WORK"/obj/*.o
ls -l "$WORK/libmpp.a"
