# Serial console over the network

For a board whose USB serial adapter is on another PC. `com_forward.py` runs on that PC (Python 3 and
`pip install pyserial`; Windows or Linux) and connects out to `serial_host.py` on the build machine.

```bash
# build machine: KEY is a file with a random key of at least 16 characters, mode 600
python3 bringup/serial-bridge/serial_host.py listen --key-file KEY --log build/serial/console.log --bind ADDRESS
printf 'version\r' | python3 bringup/serial-bridge/serial_host.py send
# in the macOS shell: --slow, lines under 60 characters, and compare the echo (input can still be lost)
# PC with the adapter; asks for the key
python com_forward.py --port COM5 --host ADDRESS
```

The default speed is 1,500,000 baud (RK3588 UART2). The key authenticates the forwarder only: traffic is
neither encrypted nor authenticated afterwards, so use it on a trusted LAN. `tests/test_serial_bridge.py` runs
both ends over a Linux pseudo-terminal; it does not cover Windows or a real adapter.
