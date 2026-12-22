# macOS disk image without a Mac

`build_image.py` makes the same volumes as `malum-xlate/build_nvme_image.py`, on Linux. macOS's own recovery
environment, running in QEMU, does the APFS work (`newfs_apfs`, `mount_apfs`, `cp`, `fsck_apfs`).

```bash
python3 malum-xlate/extract_ipsw.py UniversalMac_27.2.1_26B131_Restore.ipsw --ramdisk --images --decrypt
sudo python3 bringup/nvme-image/build_image.py --root-ssh-key ~/.ssh/id_ed25519.pub --hostname malum
sudo python3 bringup/nvme-image/boot_image.py --ssh-port 5522     # writes are discarded unless --keep
ssh -p 5522 root@127.0.0.1                                        # 3 to 4 minutes after the start
```

Needs QEMU, `sfdisk`, clang and lld, the aarch64 cross compiler, and the translated kernel from
`malum_xlate.py` and `inject_el1_shim.py`. Building takes about 25 minutes, most of it copying files. The result,
`build/work/malum-nvme.img`, is 48 GiB sparse (22 GB used). It contains Apple's files: do not distribute it.

## How it works

1. Linux writes the GPT (EFI 512 MiB, APFS, iSC 2 GiB) and copies the OS image's APFS container into it.
2. Linux builds `apfs_grow` with ld64.lld. `apfs_grow_xart` gets an ad hoc signature with the xART
   entitlement from `macho_adhoc.py`. Both code hashes go into the trust cache.
3. QEMU boots recovery from the ramdisk with the image, both cryptexes and a tar of tools and settings as virtio
   PCIe disks. The root volume is matched by UUID, because the attached disks change the disk numbers.
4. `recovery_build.sh` resizes the container, adds Data, Preboot and VM, groups System with Data, makes the iSC
   volumes, copies the Data template, settings and cryptexes, and runs `fsck_apfs -n` on both containers.
   `build_image.py` renames the image from `.part` only after its `MALUM-IMAGE OK` line.

## Differences from the Mac script

- The xART volume's role is set during the build, so the single-user first boot is not needed.
- `cp -a` replaces `ditto`. The cryptexes take 7.2 GB in Preboot (their images are 2.9 GB).
- `--serial-shell` adds a root shell without a password on the serial console, for boards without a working network.
  Like every item in `/Library/LaunchDaemons` (also the one that sets the hostname) it starts only after macOS has
  built its application database: on the first boot in QEMU that takes more than 7 minutes.
- `--dhcp` requests an address for `en0` at every start, about 2 minutes after the kernel on the Orange Pi 5 Plus.
  The RK3588 needs it: `malum-kext/eth_rtl8125.cpp` is a plain BSD interface that System Settings does not list.
- There is no `--ip` test yet; the option is passed through unchanged.
