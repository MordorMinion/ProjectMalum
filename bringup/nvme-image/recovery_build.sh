# Runs in macOS recovery under QEMU (build_image.py): builds the volumes on the target disk.
# stdout ends with "MALUM-IMAGE OK" only if every step worked.
set -e
W=/mnt1
FS=/System/Library/Filesystems/apfs.fs/Contents/Resources
log() { echo "[image] $*"; }
trap 'echo "MALUM-IMAGE FAILED at: $STEP"' EXIT
step() { STEP=$1; log "$1"; }
named() { # volume name -> /dev/diskNsM
    for d in /dev/disk*s*; do
        if [ "$($FS/apfs.util -p $d 2>/dev/null)" = "$1" ]; then echo $d; return; fi
    done
    return 1
}
newest() { # the APFS disk that newfs_apfs just added: $1 = the disks before
    for d in /dev/disk*; do
        case " $1 " in *" $d "*) ;; *) case $d in *s[0-9]*) ;; *) echo $d ;; esac ;; esac
    done
}

step "find the disks"
SYS=$(named "Macintosh HD"); C=${SYS%s1}
for d in /dev/disk*s3; do ISC=$d; done
STORE=${ISC%s3}s2
log "system $SYS, store $STORE, iSC $ISC"

step "resize the container"
$W/apfs_grow resize ${STORE#/dev/} $(cat $W/apfs_bytes)
step "add Data, Preboot and VM"
newfs_apfs -A -v Data -R d $C
newfs_apfs -A -v Preboot -R b $C
newfs_apfs -A -v VM -R v $C
DATA=$(named Data); PRE=$(named Preboot)
step "group System and Data"
$W/apfs_grow getrole ${SYS#/dev/} 0 | grep "old_role=1 "
$W/apfs_grow getrole ${SYS#/dev/} 1 | grep "old_role=64 "
$W/apfs_grow vgadd ${SYS#/dev/} 0 1

step "make the iSC container"
BEFORE=$(echo /dev/disk*)
newfs_apfs -v iSCPreboot -R b $ISC
sleep 3
ISCC=$(newest "$BEFORE"); log "iSC container $ISCC"
newfs_apfs -A -v xART $ISCC
newfs_apfs -A -v Hardware -R h $ISCC
$W/apfs_grow_xart setrole ${ISCC#/dev/}s1 1 256
$W/apfs_grow getrole ${ISCC#/dev/}s1 1 | grep "old_role=256 "

mkdir $W/s $W/d $W/p $W/c
step "copy the Data template"
mount_apfs $SYS $W/s
mount_apfs $DATA $W/d
cp -a $W/s/System/Library/Templates/Data/. $W/d/
step "add the settings"
while read -r mode path; do
    mkdir -p "$W/d/${path%/*}"
    cp "$W/data/$path" "$W/d/$path"
    chown 0:0 "$W/d/$path"
    chmod $mode "$W/d/$path"
done < $W/data.list
if [ -d $W/d/private/var/root/.ssh ]; then
    chown 0:0 $W/d/private/var/root/.ssh; chmod 700 $W/d/private/var/root/.ssh
fi
step "change the System volume"
mv $W/s/usr/libexec/cc_fips_test $W/s/usr/libexec/cc_fips_test.orig
cp $W/s/usr/bin/true $W/s/usr/libexec/cc_fips_test
cp $W/apfs_grow $W/apfs_grow_xart $W/s/usr/libexec/
chmod 755 $W/s/usr/libexec/cc_fips_test $W/s/usr/libexec/apfs_grow $W/s/usr/libexec/apfs_grow_xart

step "copy the cryptexes"
mount_apfs $PRE $W/p
mkdir -p $W/p/Cryptexes/OS $W/p/Cryptexes/App
mount_apfs -o ro $(named "$(cat $W/os_cryptex)") $W/c
cp -a $W/c/. $W/p/Cryptexes/OS/
umount $W/c
mount_apfs -o ro $(named "$(cat $W/app_cryptex)") $W/c
cp -a $W/c/. $W/p/Cryptexes/App/
umount $W/c

step "check the result"
df -h $W/s $W/d $W/p
ls -l $W/s/usr/libexec/cc_fips_test* $W/p/Cryptexes
umount $W/p; umount $W/d; umount $W/s
fsck_apfs -n $STORE
fsck_apfs -n $ISC
trap - EXIT
echo "MALUM-IMAGE OK"
