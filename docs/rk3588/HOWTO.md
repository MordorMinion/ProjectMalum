# macOS on an Orange Pi 5 Plus, step by step

You build everything yourself: this repository has no Apple software and no finished images. It takes an afternoon, most of it
waiting, and some experience with Linux. If you get stuck, the serial console is where the reason stands.

Tested with this board only. Other RK3588 boards need other addresses, clocks and pins. For the ROCK 5B+ there is a [beginning](rock-5b-plus.md).

**What was tested:** all steps on 26 December 2026 from a fresh copy of the repository on Debian 13. The bootloader's settings, the
kernel image and the graphics driver ran on the board. Step 4's new disk was started in QEMU, where the account of step 7 was made
on it; the board has had its own disk, made the same way, since 22 December.

## You need

- An Orange Pi 5 Plus with **16 GB**. With less memory the layout of step 4 does not fit.
- A **heat sink and a fan**: the processor runs at the highest voltage of its data sheet.
- An NVMe SSD of 64 GB or more in the M.2 slot at the bottom. **It is erased.** Tested with one Intel drive of 256 GB.
- A microSD card, for the bootloader
- A 5 V / 4 A power supply, a network cable, a monitor that takes 1920x1080 at the HDMI output in the middle, a USB keyboard and
  mouse at the USB 3 ports
- A serial adapter for 3.3 V at the three debug pins, **1,500,000 baud** (not every adapter can do that). You can do without,
  but then a failed start only shows a black screen or the Apple logo.
- A PC with Debian or Ubuntu, 16 GB of memory and 150 GB of free disk space
- `UniversalMac_27.2.1_26B131_Restore.ipsw` from Apple. The version has to be exactly this one, as the kernel is changed at fixed
  places. Apple's licence allows macOS on Apple's computers only; whether you may do this where you live is for you to find out.
- The macOS SDK, for the graphics driver: the directory `MacOSX.sdk` of Xcode or of its Command Line Tools

Tools on the PC (Debian 13):

```bash
sudo apt install git curl build-essential gcc-aarch64-linux-gnu bison flex swig device-tree-compiler u-boot-tools gdisk \
    dosfstools fdisk python3-venv python3-dev python3-setuptools python3-pyelftools libssl-dev libgnutls28-dev libzstd-dev liblzfse1 \
    qemu-system-arm qemu-efi-aarch64 mtools clang lld llvm clang-19 lld-19 llvm-19-dev libclang-19-dev libclang-cpp19-dev libclc-19-dev \
    libllvmspirvlib-19-dev spirv-tools ninja-build pkg-config
git clone https://github.com/MordorMinion/ProjectMalum.git malum && cd malum     # all commands below run here
python3 -m venv ../venv && . ../venv/bin/activate
pip install meson mako pyyaml packaging ziglang==0.17.1
```

## 1. The bootloader

Two U-Boots: an unchanged one starts the board, and a changed one, loaded by it, sets clocks and voltages, shows the first
picture and loads the kernel. Build the first as in [hello-el2's README](../../bringup/hello-el2/README.md#u-boot-for-the-card),
which gives `u-boot-rockchip.bin`. Then the second, from a second, clean checkout:

```bash
git clone --depth 1 -b v2026.10 https://source.denx.de/u-boot/u-boot.git ../u-boot-malum
boards/rk3588-common/u-boot/build.sh ../u-boot-malum ../out        # ../out/malum-uboot2.img and BOOTAA64.EFI
```

It takes the four fast cores to 2.4 GHz at 1000 mV, the GPU to 1000 MHz at 850 mV and the L3 cache to 1.8 GHz at 950 mV, the
highest values in Linux' tables for this chip, after it has made the temperature sensors reset the board at 95 °C. For less,
change `CONFIG_BOOTCOMMAND` in [`orangepi-5-plus.config`](../../boards/rk3588-common/u-boot/orangepi-5-plus.config), and
`malum_mali_mhz` in step 4 with it.

## 2. Apple's kernel

```bash
python3 malum-xlate/extract_ipsw.py ~/UniversalMac_27.2.1_26B131_Restore.ipsw --ramdisk --images --decrypt   # 20 GB, needs the network
python3 malum-xlate/malum_xlate.py
python3 malum-xlate/inject_el1_shim.py
```

## 3. The graphics driver

```bash
MACOS_SDK=/path/to/MacOSX.sdk malum-metal/rwa/build_mali.sh ../mali
```

This fetches Mesa and the Metal code of DarwinTV, applies this project's patches and builds everything. If ld64.lld stops at
`arm64e.x1`, use a copy of the SDK in which that name is taken out of the `.tbd` files.

The GPU also needs Arm's firmware, which is not in this repository:

```bash
curl -fLo ../out/mali_csffw.bin \
    https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/arm/mali/arch10.8/mali_csffw.bin
```

## 4. The disk

An SSH key is the only way in at first. Make one with `ssh-keygen` if you have none.

```bash
sudo ../venv/bin/python bringup/nvme-image/build_image.py --root-ssh-key ~/.ssh/id_ed25519.pub --hostname malum --dhcp \
    --timezone America/Chicago
```

After 15 to 25 minutes `build/work/malum-nvme.img` is there. Put the SSD into the PC, with a USB adapter for example, find its name
with `lsblk`, look twice, and write the image. **Everything on that drive is lost.**

```bash
sudo dd if=build/work/malum-nvme.img of=/dev/sdX bs=16M conv=sparse,fsync status=progress
```

`conv=sparse` skips the empty parts, which is only right for a drive that was erased before (`sudo blkdiscard /dev/sdX`); leave
it out otherwise.

## 5. The kernel image

```bash
MACOS_SDK=<MacOSX.sdk> malum-video/build_plugin.sh ../video
boards/rk3588-common/orangepi_5_plus.sh ../out/malum-gpu.img $(cat ../mali/trust.args ../video/trust.args)
```

The image names every program of this project that macOS may run as its own. **Kernel image and graphics driver belong
together:** after you have built one again, build this again and install both.

## 6. The SD card

Find the card's name with `lsblk`. It is erased, too.

```bash
CARD=/dev/sdY
sudo sgdisk -Z -n 1:32768:+512M -t 1:0700 -A 1:set:2 $CARD
sudo dd if=../u-boot/u-boot-rockchip.bin of=$CARD seek=64 conv=notrunc,fsync    # the unchanged U-Boot of step 1
sudo mkfs.vfat -n MALUM ${CARD}1
cat > ../out/boot.cmd <<'E'
load ${devtype} ${devnum}:${distro_bootpart} 0x2000000 malum-uboot2.img && booti 0x2000000 - ${fdtcontroladdr}
E
mkimage -A arm64 -T script -d ../out/boot.cmd ../out/boot.scr
sudo mount ${CARD}1 /mnt
sudo cp ../out/{boot.scr,malum-uboot2.img,mali_csffw.bin,malum-gpu.img} /mnt/
sudo umount /mnt
```

The second U-Boot looks for `malum-gpu.img` and `mali_csffw.bin` on the first partition of the SSD, and then on the card. From the SSD
the start is some seconds faster. A `boot-logo.bmp` there (1920x1080 or smaller, 24 bits) is shown while macOS starts.

### Without a card

**Not tried yet without a card in the slot** ([what has been](bringup-log.md)). The RK3588 cannot start from the SSD by itself: its
first program comes from the SPI flash or a card. A UEFI in the SPI flash, such as
[edk2-rk3588](https://github.com/edk2-porting/edk2-rk3588), starts `EFI/BOOT/BOOTAA64.EFI` from the SSD's first partition, and that
starts the second U-Boot. In macOS:

```bash
mkdir -p /private/var/malum-ssd && diskutil mount -mountPoint /private/var/malum-ssd disk0s1
mkdir -p /private/var/malum-ssd/EFI/BOOT
cp BOOTAA64.EFI /private/var/malum-ssd/EFI/BOOT/ && cp malum-uboot2.img mali_csffw.bin malum-gpu.img /private/var/malum-ssd/
diskutil unmount disk0s1
```

With a card in the slot it goes on as before.

## 7. The first start

Card and SSD in, network cable in, power on. The first start takes several minutes and shows no desktop yet. Find the board's
address in your router, or on the serial console, and log in:

```bash
ssh root@BOARD
```

Make your account there, with a password of your own. The first command can take a minute after it has the password; let it
finish. The second tells macOS that its setup is done:

```bash
sysadminctl -addUser NAME -fullName "Your Name" -password - -admin
touch /var/db/.AppleSetupDone
diskutil info / | grep "Volume Group"        # needed below
```

Back on the PC, install the graphics driver, and build the kernel image once more with the disk's volume group, which the login window
wants to know:

```bash
malum-metal/rwa/desktop/install.sh root@BOARD ../mali
malum-video/install.sh root@BOARD ../video
boards/rk3588-common/orangepi_5_plus.sh ../out/malum-gpu.img $(cat ../mali/trust.args ../video/trust.args) --boot-uuid VOLUME-GROUP
ssh root@BOARD 'mkdir -p /private/var/malum-ssd && diskutil mount -mountPoint /private/var/malum-ssd disk0s1'
scp ../out/malum-gpu.img ../out/mali_csffw.bin root@BOARD:/private/var/malum-ssd/
ssh root@BOARD 'diskutil unmount disk0s1 && reboot'
```

The login window comes after about half a minute. The first login is slow, as every effect is translated for the GPU when it is
first drawn; the driver keeps the results. Give macOS two minutes after each login before you judge its speed.

## The rest of the drive

The disk image makes a macOS of 49 GB, whatever the drive holds. To let it have the rest, the small `iSC` partition behind it has to go to the end of the drive,
and the partition table has to know how long the drive is. Not from the running macOS, which uses both: put the drive into another computer with
Linux, or start Linux on the board without mounting anything of the drive. **Copy the whole drive first,** and compare the copy.

```bash
D=/dev/nvme0n1; sgdisk -p $D; sgdisk -i 3 $D     # partition 3: iSC, 2 GiB; note its first sector and its unique GUID
NEW=$(( ($(cat /sys/block/nvme0n1/size) - 33 - 4194304) / 2048 * 2048 ))
dd if=$D of=$D bs=1M skip=$((FIRST/2048)) seek=$((NEW/2048)) count=2048 conv=notrunc,fsync
sgdisk -e -k $(( $(cat /sys/block/nvme0n1/size) - 33 )) $D
sgdisk -d 3 -a 2048 -n 3:$NEW:$((NEW + 4194303)) -t 3:69646961-6700-11AA-AA11-00306543ECAC -c 3:iSC -u 3:GUID $D
```

`FIRST` and `GUID` are what `sgdisk -i 3` said; compare both places with `cmp` before the last line. Back in macOS: `diskutil apfs resizeContainer disk0s2 0`.
Done once so far, on a 256 GB drive.

## Services to turn off

Two of Apple's services cannot work here and get in the way. The first keeps Music and TV from opening; without it they say "An unknown error
occurred (-42408)", and after OK they play what is not protected ([Pectin](https://github.com/Cosmo/pectin) found that). The second asks Apple's servers for paid
features 20 times a minute, without end.

```bash
sudo launchctl disable system/com.apple.fairplayd
launchctl disable gui/$(id -u)/com.apple.FeatureAccessAgent
```

And one feature, which hands AirPods from one device to the next. At the login window it takes "nobody is logged in" for a crash and tries again, 5,000 times a
second: more than one core is busy until somebody logs in. There is no Bluetooth here yet, so nothing is lost. Delete the file to have it back.

```bash
F=/Library/Preferences/FeatureFlags/Domain/BluetoothFeatures.plist
sudo mkdir -p ${F%/*}
sudo plutil -create xml1 $F
sudo plutil -insert SmartRoutingMacOS -dictionary $F
sudo plutil -insert SmartRoutingMacOS.Enabled -bool NO $F
```

Then restart.

## Steam

The Steam that Valve's website offers (27 December 2026) starts with a program for Intel processors, which does not run here. Its successor for both
processors comes from Valve's own update server:

1. Fetch `https://client-update.steamstatic.com/steam_client_osx`, a list of files. In it, look under `appdmg_osx` for the file
   `appdmg_osx.zip.` with a long number behind it, and its `sha2`.
2. Fetch that file from the same server, compare `shasum -a 256` with the `sha2`, and unpack it: `SteamMacBootstrapper.tar.gz`.
3. On the board: `tar -xzf SteamMacBootstrapper.tar.gz`. `lipo -archs Steam.app/Contents/MacOS/steam_osx` must say `x86_64 arm64`, and
   `codesign -dv --verbose=2 Steam.app` Valve Corporation. Then move it to `/Applications`.

It fetches the rest itself, 300 MB. Games must have a version for Apple silicon.

## How fast is a game?

Metal's performance HUD tells it for each game that draws with Metal: pictures a second, the time between two of them, and what the GPU
needs for one.

- For all programs that start from now on: `defaults write -g MetalForceHudEnabled -bool YES`, and `defaults delete -g MetalForceHudEnabled`
  when done.
- For one program from a terminal: `MTL_HUD_ENABLED=1 program`. With `MTL_HUD_LOG_ENABLED=1` as well it writes a line each second that
  begins with `metal-HUD:`. After three numbers (the picture's number and two amounts of memory) come two for each picture, in milliseconds:
  the time since the one before and the GPU's time.

## When it does not work

| What you see | Look here |
|---|---|
| Nothing on the serial console | 1,500,000 baud? RX and TX swapped? |
| No Apple logo, U-Boot's text ends | The names of the files on the card; `malum-uboot2.img` from a clean U-Boot v2026.10? |
| The logo stays, the serial console says `Reboot into Recovery` | The kernel found no system on the SSD: written completely? The right IPSW? |
| The logo stays, but ssh works | `/var/log/malum-desktop.log` and `/tmp/gpud.log`. `killed` there means that image and driver are not from the same build. |
| A black screen | A monitor that takes 1920x1080 at 60 Hz, at the middle HDMI output |
| A kernel that hangs, and nobody at the board | `WATCHDOG=600 orangepi_5_plus.sh ...`: such an image resets the board after 10 minutes |

Do not install Apple's updates: they would replace the files this depends on. USB 2 ports need one more program,
[malum-usb2](../../malum-usb2/README.md). What each part does is in the [README of the boards](../../boards/rk3588-common/README.md), of
the [kernel's drivers](../../malum-kext/README.md) and of the [Metal driver](../../malum-metal/programs/README.md).
