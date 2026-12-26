#!/bin/bash
# Installs the Mali graphics driver on a board that runs macOS, over ssh:
#
#   install.sh root@BOARD WORK      # WORK: of ../build_mali.sh
#
# Then start the kernel image that was packed with WORK/trust.args: macOS refuses these files under any other.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
BOARD=${1:?root@BOARD} WORK=${2:?work directory of build_mali.sh}
BUNDLE=$HERE/../../../build/malum-metal
[ -d "$BUNDLE/MalumGpudMetal.bundle" ] || { echo "no $BUNDLE/MalumGpudMetal.bundle" >&2; exit 1; }
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
cp "$WORK/daemon/malum_gpud" "$STAGE/malum_gpud.mali"
cp "$WORK/daemon/mali_selftest" "$HERE"/{gpud.plist,gpud-mali.plist,start-desktop.sh,org.malum.desktop.plist} "$STAGE/"
cp -R "$BUNDLE/MalumGpudMetal.bundle" "$STAGE/"
tar -C "$STAGE" -czf - . | ssh "$BOARD" '
set -e
D=/usr/local/malum E=/System/Library/Extensions
mount -uw /
mkdir -p $D/cache $D/cache-mali
rm -rf $D/new
mkdir $D/new
tar -C $D/new -xzf - 2> /dev/null
chown -R root:wheel $D/new
chmod -R go-w,a+rX $D/new
chmod 755 $D/new/malum_gpud.mali $D/new/mali_selftest $D/new/start-desktop.sh
rm -rf $E/MalumGpudMetal.bundle
mv $D/new/MalumGpudMetal.bundle $E/
mv $D/new/org.malum.desktop.plist /Library/LaunchDaemons/
mv $D/new/* $D/
rmdir $D/new
[ -f $D/pipelines.txt ] || : > $D/pipelines.txt     # the daemon fills it as WindowServer asks for pipelines
launchctl disable system/com.apple.WindowServer     # start-desktop.sh starts it, after the daemon
launchctl disable system/com.apple.lskdd            # Safari plays no HLS streams with it (docs/DAEMON-DIET.md)
sync
echo "installed; now restart with the kernel image that trusts these files"'
