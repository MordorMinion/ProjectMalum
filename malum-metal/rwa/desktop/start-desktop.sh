#!/bin/sh
# Project Malum: start the graphics daemon and then WindowServer, for boards without the V3D driver (see ../../README.md).
# Installed as /usr/local/malum/start-desktop.sh and run once at boot by org.malum.desktop.plist. WindowServer is
# disabled in launchd so that it does not start by itself: draws sent before the daemon is ready are lost.
D=/usr/local/malum
WS=/System/Library/LaunchDaemons/com.apple.WindowServer.plist
LOG=/tmp/gpud.log
launchctl print system/com.apple.WindowServer >/dev/null 2>&1 && { echo "WindowServer already runs"; exit 0; }
for v in GENERIC_SHADERS BACKDROP_COMPUTE COMPUTE_BLUR COMPUTE_CLASSIC_VAR_BLUR COMPUTE_COPY_BASE_MIP \
    COMPUTE_DOWNSAMPLE_BLUR LUMA_COMPUTE; do
    launchctl setenv "CA_DISABLE_$v" 1
done
GPUD=$D/gpud.plist
# The service is there if the bootloader has loaded the GPU's firmware; otherwise the CPU draws.
[ -f $D/gpud-mali.plist ] && ioreg -rc MalumMali | grep -q MalumMali && GPUD=$D/gpud-mali.plist
# WindowServer sends the daemon its textures through a named pipe, which macOS builds from local sockets with 8 KiB of
# buffer: both sides then wait for each other most of the time. The buffers are made with the pipe.
sysctl net.local.stream.sendspace=262144 net.local.stream.recvspace=262144
rm -f $LOG
launchctl bootstrap system $GPUD || exit 1
i=0
until grep -q '^warmed ' $LOG 2>/dev/null; do
    i=$((i + 1))
    [ $i -gt 1500 ] && { echo "the graphics daemon is not ready after 5 minutes; no desktop"; exit 1; }
    sleep 0.2
done
launchctl enable system/com.apple.WindowServer
launchctl bootstrap system $WS
r=$?
launchctl disable system/com.apple.WindowServer
echo "WindowServer started after $i s: $r"
exit $r
