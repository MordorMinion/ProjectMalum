/* The controllers' driver on QEMU's: usb-ehci with pci-ohci as its companion. Runs as the first program of a Linux guest that has
 * no USB drivers, and is what macOS is on the board: it finds the device at the port, gives it an address, looks for hubs and
 * disks behind it, and reads and writes. test_usb2_qemu.py starts it, once for each kind of device.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../port.h"

#define POOL_PA 0x70000000u /* "mem=768M" of 1 GiB leaves it alone */
#define POOL_SIZE (8u << 20)

static struct usb2_port port;
static struct hcd_memory memory;
static int failed;

void hcd_delay_us(uint32_t us) {
    struct timespec t = {us / 1000000u, us % 1000000u * 1000u};
    nanosleep(&t, NULL);
}
static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void check(bool ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    failed |= !ok;
}

struct result {
    bool called;
    enum hcd_status status;
    uint32_t length;
};
static void finished(void *context, enum hcd_status status, uint32_t length) {
    struct result *r = context;
    *r = (struct result){true, status, length};
}
/* -1: an error, -2: a stall, -3: nothing within the time */
static int transfer(struct hcd_pipe *pipe, enum hcd_stage stage, void *data, uint32_t length,
                    double timeout) {
    struct result r = {0};
    hcd_submit(pipe, stage, data, length, finished, &r);
    /* Looks only when the controller has reported something, as with interrupts */
    for (const double end = seconds() + timeout; !r.called;) {
        if (hcd_events(pipe->hcd) & HCD_DONE) hcd_poll(pipe->hcd);
        if (r.called) break;
        if (seconds() > end) {
            hcd_poll(pipe->hcd);
            if (r.called)
                failed = 1,
                printf("FAIL not reported: the end of a transfer in stage %d, status %d\n", stage, r.status);
            hcd_cancel(pipe);
            return -3;
        }
        hcd_delay_us(100);
    }
    return r.status == HCD_OK ? (int)r.length : r.status == HCD_STALL ? -2 : -1;
}
static int control(struct hcd_pipe *pipe, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                   void *data, uint16_t length) {
    uint8_t setup[8] = {type,          request,    value & 0xffu,  value >> 8,
                        index & 0xffu, index >> 8, length & 0xffu, length >> 8};
    int n = transfer(pipe, HCD_SETUP, setup, 8, 5), got = 0;
    if (n == -2) hcd_clear(pipe, false); /* QEMU's OHCI refuses right here */
    if (n != 8) return n < 0 ? n : -1;
    if (length) got = transfer(pipe, type & 0x80u ? HCD_IN : HCD_OUT, data, length, 5);
    if (got == -2) hcd_clear(pipe, false);
    if (got < 0) return got;
    n = transfer(pipe, type & 0x80u && length ? HCD_STATUS_OUT : HCD_STATUS_IN, NULL, 0, 5);
    if (n == -2) hcd_clear(pipe, false);
    return n < 0 ? n : got;
}

struct device {
    struct hcd *hcd;
    struct hcd_pipe *control;
    uint8_t address, speed, hub, hub_port;
};
static uint8_t addresses;

static struct hcd_pipe *open_pipe(const struct device *d, uint8_t endpoint, uint8_t type, uint16_t packet,
                                  uint8_t interval) {
    const struct hcd_config c = {.address = d->address,
                                 .endpoint = endpoint & 15u,
                                 .in = endpoint >> 7,
                                 .type = type,
                                 .speed = d->speed,
                                 .max_packet = packet & 0x7ffu,
                                 .mult = (uint8_t)(1u + (packet >> 11 & 3u)),
                                 .interval = interval,
                                 .hub = d->hub,
                                 .hub_port = d->hub_port};
    return hcd_open(d->hcd, &c);
}

static void look_at(struct device *d, int depth);

/* A SCSI READ(10) or WRITE(10) in the disk's envelope (bulk only transport). True: all of it is right. `slack`: the status is
 * asked for with that many bytes more than it has. */
static bool blocks(struct hcd_pipe *from, struct hcd_pipe *to, bool write, uint32_t at, uint32_t count,
                   uint8_t *data, uint32_t slack) {
    static uint32_t tag;
    static uint8_t csw[65536 + 13];
    const uint32_t length = count * 512u;
    const uint8_t cbw[31] = {'U',
                             'S',
                             'B',
                             'C',
                             (uint8_t)++tag,
                             0,
                             0,
                             0,
                             (uint8_t)length,
                             (uint8_t)(length >> 8),
                             (uint8_t)(length >> 16),
                             0,
                             write ? 0 : 0x80,
                             0,
                             10,
                             write ? 0x2a : 0x28,
                             0,
                             0,
                             (uint8_t)(at >> 16),
                             (uint8_t)(at >> 8),
                             (uint8_t)at,
                             0,
                             (uint8_t)(count >> 8),
                             (uint8_t)count};
    if (transfer(to, HCD_OUT, (void *)cbw, 31, 5) != 31) return false;
    const int n = write ? transfer(to, HCD_OUT, data, length, 30) : transfer(from, HCD_IN, data, length, 30);
    const int s = transfer(from, HCD_IN, csw, 13u + slack, 10);
    /* QEMU's OHCI does not say how short a packet was that ends a transfer before its last descriptor. */
    const bool untold = port.at_ohci && 13u + slack > 4096u && s == 0;
    const bool answered = s == 13 && !memcmp(csw, "USBS", 4) && csw[4] == (uint8_t)tag && !csw[12];
    if (n == (int)length && (answered || untold)) return true;
    printf("%s %u blocks: %d of %u bytes, status %d (%u)\n", write ? "write" : "read", count, n, length, s,
           csw[12]);
    return false;
}

static void disk(struct device *d, uint8_t in, uint8_t out, uint16_t packet) {
    struct hcd_pipe *from = open_pipe(d, in, HCD_BULK, packet, 0),
                    *to = open_pipe(d, out, HCD_BULK, packet, 0);
    static uint8_t data[(1u << 20) + 512], back[1u << 20], csw[13];
    check(from && to, "disk: pipes");
    if (!from || !to) return;
    for (uint32_t i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(i * 7u + (i >> 9) * 13u + (i >> 16));
    for (int i = 0; i < 3; i++) { /* TEST UNIT READY: the first answer is that it was switched on */
        uint8_t ready[31] = {'U', 'S', 'B', 'C', 0, [14] = 6};
        transfer(to, HCD_OUT, ready, 31, 5);
        transfer(from, HCD_IN, csw, 13, 5);
    }
    /* QEMU's OHCI gives up after 33 packets for a pipe in one frame (hcd-ohci.c, ED_LINK_LIMIT; a real one has time for 19),
     * so there each command writes no more than four blocks. Reading counts otherwise. */
    const bool slow = d->speed != HCD_HIGH;
    static const uint32_t sizes[] = {1, 2, 8, 9, 31, 128, 129, 1000, 2048};
    const uint32_t kinds = slow ? 6u : sizeof sizes / sizeof *sizes;
    bool right = true;
    double spent = 0, bytes = 0;
    for (uint32_t k = 0; k < kinds && right; k++) {
        const uint32_t count = sizes[k], at = k * 1700u, most = slow ? 4u : count;
        const double begin = seconds();
        for (uint32_t i = 0; i < count && right; i += most)
            right = blocks(from, to, true, at + i, count - i < most ? count - i : most,
                           data + i * 512u + k * 32u, 0);
        memset(back, 0, sizeof back);
        right = right && blocks(from, to, false, at, count, back, k * (slow ? 900u : 7000u)) &&
                !memcmp(data + k * 32u, back, count * 512u);
        spent += seconds() - begin;
        bytes += count * 1024.0;
    }
    check(right, "disk: written and read back, short answers to long questions");
    printf("     %.1f MB/s\n", bytes / spent / 1e6);
    /* a command that the disk refuses stalls the pipe; after that it goes on */
    uint8_t bad[31] = {'U', 'S', 'B',  'C', 99,   0,    0,    0,    0, 2, 0, 0, 0x80,
                       0,   10,  0x28, 0,   0x7f, 0xff, 0xff, 0xff, 0, 0, 1, 0};
    int n = transfer(to, HCD_OUT, bad, 31, 5);
    n = transfer(from, HCD_IN, back, 512, 5);
    if (n == -2) {
        control(d->control, 0x02, 1, 0, in, NULL, 0); /* CLEAR_FEATURE(ENDPOINT_HALT) */
        hcd_clear(from, true);
    }
    const int s = transfer(from, HCD_IN, csw, 13, 5);
    printf("     refused command: data %d, status %d/%u\n", n, s, csw[12]);
    check(s == 13 && csw[12] == 1, "disk: a refused command");
    hcd_close(from);
    hcd_close(to);
}

static void hub(struct device *d, uint8_t ports, int depth) {
    for (uint8_t p = 1; p <= ports; p++)
        control(d->control, 0x23, 3, 8, p, NULL, 0); /* power */
    hcd_delay_us(200000);
    for (uint8_t p = 1; p <= ports; p++) {
        uint8_t s[4] = {0};
        if (control(d->control, 0xa3, 0, 0, p, s, 4) != 4) {
            check(false, "hub: port status");
            return;
        }
        if (!(s[0] & 1u)) continue;
        control(d->control, 0x23, 3, 4, p, NULL, 0); /* reset */
        for (int t = 0; t < 50; t++) {
            hcd_delay_us(10000);
            control(d->control, 0xa3, 0, 0, p, s, 4);
            if (s[2] & 0x10u) break;
        }
        control(d->control, 0x23, 1, 20, p, NULL, 0);
        struct device below = {.hcd = d->hcd,
                               .speed = s[1] & 2u   ? HCD_LOW
                                        : s[1] & 4u ? HCD_HIGH
                                                    : HCD_FULL,
                               .hub = d->hub ? d->hub : d->address,
                               .hub_port = d->hub ? d->hub_port : p};
        if (below.speed == HCD_HIGH || d->speed != HCD_HIGH) below.hub = below.hub_port = 0;
        printf("     hub port %u: speed %u\n", p, below.speed);
        look_at(&below, depth + 1);
    }
}

static void keys(struct device *d, uint8_t endpoint, uint16_t packet, uint8_t interval) {
    struct hcd_pipe *pipe = open_pipe(d, endpoint, HCD_INTERRUPT, packet, interval);
    uint8_t report[64];
    check(pipe != NULL, "input device: pipe");
    if (!pipe) return;
    puts("READY"); /* the test sends a key or moves the pointer */
    int n = -3, sum = 0;
    for (int i = 0; i < 100 && !sum; i++) {
        memset(report, 0, sizeof report);
        n = transfer(pipe, HCD_IN, report, packet, 0.2);
        for (int k = 0; k < n; k++)
            sum += report[k];
    }
    printf("     report of %d bytes: %02x %02x %02x %02x\n", n, report[0], report[1], report[2], report[3]);
    check(n > 0 && sum, "input device: a report, after transfers that were taken back");
    hcd_close(pipe);
}

/* Four seconds for a loudspeaker with 48000 samples a second, left and right with 16 bits: a packet for each frame. The left side
 * counts up, the right side down, and QEMU writes what it hears into a file. */
enum { SOUND_PACKET = 192, SOUND_PACKETS = 4000, SOUND_QUEUE = 24 };
static struct sound {
    unsigned good, bad, missed;
} sound;
static void heard(void *context, enum hcd_status status, uint32_t length) {
    (void)context;
    if (status == HCD_OK && length == SOUND_PACKET)
        sound.good++;
    else if (status == HCD_MISSED)
        sound.missed++;
    else
        sound.bad++;
}
static void speaker(struct device *d, uint8_t interface, uint8_t endpoint, uint16_t packet) {
    uint8_t off = 0, volume[2] = {0x00, 0x10}; /* as much as there is */
    check(control(d->control, 0x01, 11, 1, interface, NULL, 0) == 0, "sound: alternate setting");
    check(control(d->control, 0x21, 1, 0x100, 0x200, &off, 1) == 1, "sound: not mute");
    for (uint16_t side = 1; side < 3; side++)
        control(d->control, 0x21, 1, (uint16_t)(0x200 | side), 0x200, volume, 2);
    struct hcd_pipe *pipe = open_pipe(d, endpoint, HCD_ISOCHRONOUS, packet, 1);
    check(pipe != NULL, "sound: pipe");
    if (!pipe) return;
    static int16_t samples[SOUND_QUEUE * 2][SOUND_PACKET / 2];
    uint64_t frame = hcd_frame(d->hcd) + 4;
    const double begin = seconds();
    for (unsigned n = 0; n < SOUND_PACKETS;) {
        while (n < SOUND_PACKETS && pipe->count < SOUND_QUEUE) {
            int16_t *to = samples[n % (SOUND_QUEUE * 2)];
            for (unsigned i = 0; i < SOUND_PACKET / 4u; i++)
                to[2 * i] = (int16_t)(n * 48u + i), to[2 * i + 1] = (int16_t)~(n * 48u + i);
            if (!hcd_packet(pipe, frame, 0, to, SOUND_PACKET, heard, NULL)) break;
            frame++, n++;
        }
        hcd_delay_us(1000);
        hcd_poll(d->hcd);
    }
    while (pipe->count)
        hcd_delay_us(1000), hcd_poll(d->hcd);
    printf("     %u packets in %.2f s: %u good, %u missed, %u bad\n", SOUND_PACKETS, seconds() - begin,
           sound.good, sound.missed, sound.bad);
    check(sound.good > SOUND_PACKETS * 9u / 10u && !sound.bad && sound.good + sound.missed == SOUND_PACKETS,
          "sound: packets");
    /* taken back in the middle, and once more */
    for (unsigned round = 0; round < 2; round++) {
        frame = hcd_frame(d->hcd) + 4;
        for (unsigned i = 0; i < 10; i++)
            hcd_packet(pipe, frame + i, 0, samples[0], SOUND_PACKET, heard, NULL);
        const unsigned before = sound.good + sound.missed;
        if (!round) hcd_cancel(pipe);
        for (unsigned t = 0; t < 40; t++)
            hcd_delay_us(1000), hcd_poll(d->hcd);
        check(sound.good + sound.missed - before == (round ? 10 : 0),
              round ? "sound: goes on after that" : "sound: taken back");
    }
    hcd_close(pipe);
}

static void look_at(struct device *d, int depth) {
    uint8_t b[256] = {0};
    d->address = 0;
    d->control = open_pipe(d, 0, HCD_CONTROL, d->speed == HCD_HIGH ? 64 : 8, 0);
    check(d->control != NULL, "control pipe");
    if (!d->control) return;
    int n = control(d->control, 0x80, 6, 0x100, 0, b, 8);
    if (n != 8) {
        printf("     %d\n", n);
        check(false, "first 8 bytes of the device descriptor");
        return;
    }
    const uint8_t packet = b[7], address = ++addresses;
    check(control(d->control, 0x00, 5, address, 0, NULL, 0) == 0, "address");
    hcd_delay_us(10000);
    hcd_close(d->control);
    d->address = address;
    d->control = open_pipe(d, 0, HCD_CONTROL, packet, 0);
    n = control(d->control, 0x80, 6, 0x100, 0, b, 18);
    check(n == 18, "device descriptor");
    printf("     device %04x:%04x class %u, address %u\n", b[8] | b[9] << 8, b[10] | b[11] << 8, b[4],
           address);
    /* more than there is: ends with a short packet */
    n = control(d->control, 0x80, 6, 0x200, 0, b, 255);
    check(n >= 9 && n == (b[2] | b[3] << 8), "configuration, a short answer");
    check(control(d->control, 0x80, 6, 0x9900, 0, b + 200, 4) == -2, "an unknown descriptor stalls");
    check(control(d->control, 0x00, 9, b[5], 0, NULL, 0) == 0, "configured, after the stall");
    uint8_t class = 0, in = 0, out = 0, interval = 0;
    uint16_t size = 0;
    uint8_t now = 0;
    for (int i = 0; i + 1 < n && b[i]; i += b[i]) {
        if (b[i + 1] == 4 && !class) class = b[i + 5];
        if (b[i + 1] == 4) now = b[i + 2];
        if (b[i + 1] == 5 && class == 1 && (b[i + 3] & 3u) == 1 && !(b[i + 2] & 0x80u)) {
            speaker(d, now, b[i + 2], (uint16_t)(b[i + 4] | b[i + 5] << 8));
            break;
        }
        if (b[i + 1] == 5) {
            if (b[i + 2] & 0x80u ? in : out) continue;
            *(b[i + 2] & 0x80u ? &in : &out) = b[i + 2];
            size = (uint16_t)(b[i + 4] | b[i + 5] << 8);
            interval = b[i + 6];
        }
    }
    if (class == 9) {
        uint8_t h[16] = {0};
        check(control(d->control, 0xa0, 6, 0x2900, 0, h, 16) >= 7, "hub descriptor");
        if (depth < 4) hub(d, h[2], depth);
    } else if (class == 8) {
        disk(d, in, out, size);
    } else if (class == 3) {
        keys(d, in, size, interval);
    }
    hcd_close(d->control);
}

static volatile uint8_t *bar(unsigned class) {
    char path[96];
    for (unsigned dev = 0; dev < 32u; dev++) {
        unsigned have = 0;
        snprintf(path, sizeof path, "/sys/bus/pci/devices/0000:00:%02x.0/class", dev);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (fscanf(f, "%x", &have) != 1) have = 0;
        fclose(f);
        if (have != class) continue;
        snprintf(path, sizeof path, "/sys/bus/pci/devices/0000:00:%02x.0/enable", dev);
        if ((f = fopen(path, "w"))) fputs("1", f), fclose(f);
        snprintf(path, sizeof path, "/sys/bus/pci/devices/0000:00:%02x.0/config", dev);
        const int c = open(path, O_RDWR);
        uint16_t command = 0;
        if (pread(c, &command, 2, 4) == 2) command |= 6u, (void)!pwrite(c, &command, 2, 4);
        close(c);
        snprintf(path, sizeof path, "/sys/bus/pci/devices/0000:00:%02x.0/resource0", dev);
        const int r = open(path, O_RDWR | O_SYNC);
        void *va = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, r, 0);
        return va == MAP_FAILED ? NULL : va;
    }
    return NULL;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/sys", 0755), mkdir("/dev", 0755);
    mount("none", "/sys", "sysfs", 0, NULL);
    mount("none", "/dev", "devtmpfs", 0, NULL);
    const int mem = open("/dev/mem", O_RDWR | O_SYNC);
    void *pool = mmap(NULL, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, mem, POOL_PA);
    volatile uint8_t *ehci = bar(0x0c0320), *ohci = bar(0x0c0310);
    check(pool != MAP_FAILED && ehci && ohci, "registers and memory");
    if (failed) goto end;
    check(hcd_memory_init(&memory, pool, POOL_PA, POOL_SIZE) && port_start(&port, ehci, ohci, 0, &memory),
          "both controllers run");
    const uint64_t f0 = hcd_frame(&port.ehci), g0 = hcd_frame(&port.ohci);
    hcd_delay_us(500000);
    const uint64_t f = hcd_frame(&port.ehci) - f0, g = hcd_frame(&port.ohci) - g0;
    printf("     in half a second %llu and %llu frames\n", (unsigned long long)f, (unsigned long long)g);
    check(f > 400 && f < 700 && g > 400 && g < 700, "frames are counted");
    for (int t = 0; t < 100 && !port.connected; t++)
        hcd_delay_us(10000), port_look(&port);
    check(port.connected, "a device at the port");
    if (port.connected && port_reset(&port)) {
        printf("     speed %u, at %s\n", port.speed, port.at_ohci ? "OHCI" : "EHCI");
        struct device d = {.hcd = port_hcd(&port), .speed = (uint8_t)port.speed};
        look_at(&d, 0);
    } else
        check(false, "reset of the port");
    unsigned left = 0;
    for (uint32_t i = 0; i < 1024u; i++)
        left += (unsigned)__builtin_popcount(memory.used[i]);
    printf("     %u of %u units of memory in use\n", left, POOL_SIZE / HCD_UNIT);
end:
    puts(failed ? "RESULT BAD" : "RESULT all good");
    sync();
    reboot(RB_POWER_OFF);
}
