#!/bin/bash
# Installs the video decoder's plug-in on a board that runs macOS, over ssh:
#
#   install.sh root@BOARD WORK      # WORK: of build_plugin.sh
#
# Then start the kernel image that was packed with WORK/trust.args and malum_vdec=1. "rm -r" of the bundle undoes it.
#
# It goes to the System volume: in /Library/Video/Plug-Ins macOS takes only what Apple has signed.
set -euo pipefail
BOARD=${1:?root@BOARD} WORK=${2:?work directory of build_plugin.sh}
[ -f "$WORK/MalumVideoDecoder.bundle/Contents/MacOS/MalumVideoDecoder" ] || { echo "no $WORK/MalumVideoDecoder.bundle" >&2; exit 1; }
tar -C "$WORK" -czf - MalumVideoDecoder.bundle | ssh "$BOARD" '
set -e
D=/System/Library/Video/Plug-Ins T=/usr/local/malum/new-video
mount -uw /
rm -rf $T
mkdir -p $T
tar -C $T -xzf - 2> /dev/null
chown -R root:wheel $T
chmod -R go-w,a+rX $T
rm -rf $D/MalumVideoDecoder.bundle
mv $T/MalumVideoDecoder.bundle $D/
rmdir $T
pkill -x VTDecoderXPCService || :     # macOS starts it again with the new one
sync
echo "installed; now restart with the kernel image that trusts it"'
