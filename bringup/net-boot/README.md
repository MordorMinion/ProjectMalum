# Loading images over Ethernet

`tftp_server.py` serves the files of one directory to one board, read-only, for U-Boot's `tftpboot`. This replaces
swapping cards while testing kernels: 435 MiB took 50 s on the Orange Pi 5 Plus.

    python3 bringup/net-boot/tftp_server.py --root build/tftp --client BOARD_ADDRESS --bind SERVER_ADDRESS

In U-Boot (`pci enum` first). `ethact` is the port that has the cable, and is set before every network command: both
ports have the same driver name, which U-Boot puts into `ethact` after each command, and which then means the first one.

    setenv autoload no; setenv ethact eth1; dhcp
    setenv serverip SERVER_ADDRESS; setenv tftpblocksize 1468; setenv tftpwindowsize 32
    setenv ethact eth1; tftpboot 0x2000000 test.img
    crc32 0x2000000 ${filesize}

Compare the CRC-32 with the file's before `booti 0x2000000 - ${fdtcontroladdr}`. For a kernel built with
`build_malum_kext.py --nvme-only`, run `nvme scan` before `booti` too.

TFTP has no authentication or encryption. Run it on a trusted LAN, only while loading. Images contain Apple's files:
do not serve them to anyone else.
