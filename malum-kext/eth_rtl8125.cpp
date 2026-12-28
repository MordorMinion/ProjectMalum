/* Realtek RTL8125 Ethernet (en0, en1) for boards whose bootloader leaves the PCIe link, the BARs and the PHY
 * configured (RK3588: U-Boot after `pci enum`), at the boot-args malum_eth_bar= and malum_eth_bar2=.
 *
 * The interrupt of the port's PCIe controller (nodes malum-eth0 and malum-eth1 of rk3588_boot_data.py) wakes a thread that
 * empties the receive ring; without it, or when it gets lost, the thread looks by itself. PCIe DMA is not coherent on the
 * RK3588, so the descriptor rings are uncached, and every frame is copied between an mbuf and a fixed DMA buffer: the chip
 * wants 8-byte aligned buffers, XNU a 4-byte aligned IP header. The chip does the checksums.
 *
 * Registers, descriptors and the order of the chip's start: U-Boot's rtl8169.c, Linux v6.18, r8169_main.c and
 * pcie-dw-rockchip.c (GPL-2.0; docs/rk3588/licensing.md). */

#include "eth_rtl8125.hpp"
#include "eth_checksum.hpp"
#include "eth_registry.hpp"
#include "eth_rp1_macb.hpp"
#include "irq_kernel.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum::rtl8125 {
namespace {

using platform::ScopedIoLock;

inline constexpr uint32_t kMaxPorts = 2u;
inline constexpr uint32_t kRxRingSize = 256u;
/* There is no queue above the ring: a full one drops frames. 1024 is the chip's limit. */
inline constexpr uint32_t kTxRingSize = 1024u;
inline constexpr uint32_t kBufSize = 2048u;
inline constexpr uint32_t kRxBatchMax = 64u;
inline constexpr uint32_t kMinFrame = 60u;
inline constexpr uint32_t kMaxFrame = 1518u; /* 1500 + Ethernet header + VLAN tag, without the CRC */
inline constexpr uint32_t kHdrLen = 14u;
inline constexpr uint32_t kCrcLen = 4u;

/* Registers (BAR2) */
inline constexpr uint32_t kRegMac = 0x00u;
inline constexpr uint32_t kRegMulticast = 0x08u;
inline constexpr uint32_t kRegTxRing = 0x20u;
inline constexpr uint32_t kRegIntrConfig0 = 0x34u; /* 8 bits */
inline constexpr uint32_t kRegCmd = 0x37u;         /* 8 bits */
inline constexpr uint32_t kRegIntrMask = 0x38u;
inline constexpr uint32_t kRegIntrStatus = 0x3Cu;
inline constexpr uint32_t kRegTxConfig = 0x40u;
inline constexpr uint32_t kRegRxConfig = 0x44u;
inline constexpr uint32_t kRegLock = 0x50u;        /* 8 bits */
inline constexpr uint32_t kRegPhyStatus = 0x6Cu;   /* 16 bits */
inline constexpr uint32_t kRegIntrConfig1 = 0x7Au; /* 16 bits */
inline constexpr uint32_t kRegTxPoll = 0x90u;      /* 16 bits */
inline constexpr uint32_t kRegPhyAccess = 0xB8u;
inline constexpr uint32_t kRegConfigData = 0x64u, kRegConfigAccess = 0x68u;
inline constexpr uint32_t kConfigFlag = 1u << 31, kConfigBytes = 0xf000u;
inline constexpr uint32_t kDeviceControl = 0x78u, kRelaxedOrdering = 1u << 4, kNoSnoop = 1u << 11;
inline constexpr uint32_t kRegRxMaxSize = 0xDAu; /* 16 bits */
inline constexpr uint32_t kRegCommand2 = 0xE0u;  /* 16 bits */
inline constexpr uint32_t kRegRxRing = 0xE4u;
inline constexpr uint32_t kRegTxThreshold = 0xECu; /* 8 bits */

inline constexpr uint8_t kCmdTxEnable = 0x04u;
inline constexpr uint8_t kCmdRxEnable = 0x08u;
inline constexpr uint8_t kCmdReset = 0x10u;
inline constexpr uint8_t kUnlock = 0xC0u;
inline constexpr uint32_t kIntrSystemError = 0x8000u;
inline constexpr uint32_t kIntrWanted =
    0x0033u | kIntrSystemError; /* received, bad frame, no descriptor, link */
inline constexpr uint16_t kRxChecksum = 1u << 5;

inline constexpr uint32_t kRxAcceptAll = 0x01u;
inline constexpr uint32_t kRxAcceptMine = 0x02u;
inline constexpr uint32_t kRxAcceptMulticast = 0x04u;
inline constexpr uint32_t kRxAcceptBroadcast = 0x08u;
inline constexpr uint32_t kRxModeMask = 0x3Fu;
inline constexpr uint32_t kRxDmaBurst1024 = 6u << 8;
inline constexpr uint32_t kRxDmaBurstMask = 7u << 8;
inline constexpr uint32_t kTxDmaBurst1024 = 6u << 8;
inline constexpr uint32_t kTxInterframeGap = 3u << 24;
inline constexpr uint8_t kNoEarlyTx = 0x3Fu;

inline constexpr uint16_t kPhyFullDuplex = 0x0001u;
inline constexpr uint16_t kPhyLink = 0x0002u;
inline constexpr uint16_t kPhy100 = 0x0008u;
inline constexpr uint16_t kPhy1000 = 0x0010u;
inline constexpr uint16_t kPhy2500 = 0x0400u;

/* PHY registers, addressed through kRegPhyAccess: the standard MII ones are at 0xA400 + 2 * number. */
inline constexpr uint32_t kPhyAccessFlag = 1u << 31;
inline constexpr uint32_t kPhyBmcr = 0xA400u;
inline constexpr uint32_t kPhyGigabitControl = 0xA412u;
inline constexpr uint32_t kPhyMultiGigControl = 0xA5D4u;
inline constexpr uint16_t kBmcrRestartNegotiation = 0x1200u;
inline constexpr uint16_t kAdvertise1000Full = 0x0200u;
inline constexpr uint16_t kAdvertise2500Full = 0x0080u;

/* Descriptor: status, VLAN/checksum, 64-bit buffer address. */
struct alignas(16) Desc {
    uint32_t status;
    uint32_t vlan;
    uint32_t addr_lo;
    uint32_t addr_hi;
};
static_assert(sizeof(Desc) == 16u);

inline constexpr uint32_t kDescOwn = 1u << 31; /* the chip owns the descriptor */
inline constexpr uint32_t kDescRingEnd = 1u << 30;
inline constexpr uint32_t kDescFirst = 1u << 29;
inline constexpr uint32_t kDescLast = 1u << 28;
inline constexpr uint32_t kRxError = 1u << 21;
inline constexpr uint32_t kRxLenMask = 0x3FFFu;

/* TXID in TxConfig: only the RTL8125B is known to work with this setup. */
inline constexpr uint32_t kChipIdMask = 0x7CF00000u;
inline constexpr uint32_t kChipIdRtl8125b = 0x64100000u;

/* BSD networking constants, as in eth_rp1_macb.cpp. */
inline constexpr uint32_t kIftEther = 6u;
inline constexpr uint32_t kIfnetFamilyEther = 2u;
inline constexpr uint32_t kDltEn10mb = 1u;
inline constexpr uint8_t kAfLink = 18u;
inline constexpr uint16_t kIffUp = 0x0001u;
inline constexpr uint16_t kIffBroadcast = 0x0002u;
inline constexpr uint16_t kIffRunning = 0x0040u;
inline constexpr uint16_t kIffPromisc = 0x0100u;
inline constexpr uint16_t kIffSimplex = 0x0800u;
inline constexpr uint16_t kIffMulticast = 0x8000u;
inline constexpr uint32_t kMbufDontWait = 1u;
inline constexpr uint32_t kIfnetVlanMtu = 0x00020000u;
inline constexpr uint32_t kFamilyIpv4 = 2u, kFamilyIpv6 = 30u;
inline constexpr errno_t kEinval = 22;
inline constexpr errno_t kEnobufs = 55;

inline constexpr unsigned long kSiocSifFlags = 0x80206910UL;
inline constexpr unsigned long kSiocAddMulti = 0x80206931UL;
inline constexpr unsigned long kSiocDelMulti = 0x80206932UL;
inline constexpr unsigned long kSiocSifMtu = 0x80206934UL;
inline constexpr unsigned long kSiocSifMedia = 0xC0206937UL;
inline constexpr unsigned long kSiocGifMedia64 = 0xC0306938UL;
inline constexpr unsigned long kSiocGifMedia32 = 0xC0286938UL;
inline constexpr unsigned long kSiocGifXMedia64 = 0xC0306948UL;

inline constexpr int kIfmEther = 0x20;
inline constexpr int kIfm10T = 3;
inline constexpr int kIfm100Tx = 6;
inline constexpr int kIfm1000T = 16;
inline constexpr int kIfm2500T = 22;
inline constexpr int kIfmFullDuplex = 0x00100000;
inline constexpr int kIfmHalfDuplex = 0x00200000;
inline constexpr int kIfmValid = 1;
inline constexpr int kIfmActive = 2;

struct IfMediaReq {
    char name[16];
    int current;
    int mask;
    int status;
    int active;
    int count;
};

struct IfReqMtu {
    char name[16];
    int mtu;
};

struct Port {
    MmioRegion mmio;
    IOLock *lock; /* transmit ring, chip configuration */
    ifnet_t ifp;
    uint32_t unit;
    uint8_t mac[6];

    platform::UncachedDmaRegion rx_ring;
    platform::UncachedDmaRegion tx_ring;
    uint8_t *rx_buf;
    uint8_t *tx_buf;
    uint64_t rx_buf_pa;
    uint64_t tx_buf_pa;
    uint32_t rx_next; /* free-running; slot = counter % ring size */
    uint32_t tx_head;
    volatile uint32_t tx_tail;

    volatile bool running;
    bool promisc;
    uint32_t mtu;
    uint16_t phy;
    uint32_t restarts;
    volatile uint64_t last_activity_us;

    DeviceInterrupt interrupt;
    uint32_t naps_too_long; /* in a row: the interrupt did not come */
};

/* The PCIe controller of each port: which INTx lines it passes on is up to a register of its own. */
struct PcieController {
    uint64_t bar, registers;
    const char *node;
};
inline constexpr PcieController kControllers[] = {{0xf4300000u, 0xfe190000u, "/arm-io/malum-eth0"},
                                                  {0xf3300000u, 0xfe180000u, "/arm-io/malum-eth1"}};
inline constexpr uint32_t kPcieMaskLegacy = 0x1cu;

Port *g_ports[kMaxPorts];

uint8_t rd8(const Port &p, uint32_t off) noexcept {
    return p.mmio.raw()[off];
}

void wr8(const Port &p, uint32_t off, uint8_t v) noexcept {
    platform::dsb_st();
    p.mmio.raw()[off] = v;
    platform::dsb_sy();
}

bool phy_read(const Port &p, uint32_t reg, uint16_t &value) noexcept {
    p.mmio.wr32(kRegPhyAccess, reg << 15);
    uint32_t v = 0u;
    if (!platform::wait_us_until(1000u, 10u, [&]() noexcept {
            v = p.mmio.rd32(kRegPhyAccess);
            return (v & kPhyAccessFlag) != 0u;
        }))
        return false;
    value = static_cast<uint16_t>(v);
    return true;
}

bool phy_write(const Port &p, uint32_t reg, uint16_t value) noexcept {
    p.mmio.wr32(kRegPhyAccess, kPhyAccessFlag | (reg << 15) | value);
    return platform::wait_us_until(
        1000u, 10u, [&]() noexcept { return (p.mmio.rd32(kRegPhyAccess) & kPhyAccessFlag) == 0u; });
}

/* The chip's own PCI configuration space, through its registers. */
bool config_read(const Port &p, uint32_t at, uint32_t &value) noexcept {
    p.mmio.wr32(kRegConfigAccess, kConfigBytes | at);
    if (!platform::wait_us_until(
            1000u, 10u, [&]() noexcept { return (p.mmio.rd32(kRegConfigAccess) & kConfigFlag) != 0u; }))
        return false;
    value = p.mmio.rd32(kRegConfigData);
    return true;
}
bool config_write(const Port &p, uint32_t at, uint32_t value) noexcept {
    p.mmio.wr32(kRegConfigData, value);
    p.mmio.wr32(kRegConfigAccess, kConfigFlag | kConfigBytes | at);
    return platform::wait_us_until(
        1000u, 10u, [&]() noexcept { return (p.mmio.rd32(kRegConfigAccess) & kConfigFlag) == 0u; });
}

/* After a reset PCI Express devices may let their writes overtake each other. The chip then says that a frame is there
 * before its last bytes are in memory, and the CPU reads what the buffer had before: some places in a gigabyte, which no
 * checksum finds, as the chip has checked the frame and not the memory. */
void keep_writes_in_order(const Port &p) noexcept {
    uint32_t before = 0u, after = 0u;
    if (!config_read(p, kDeviceControl, before) ||
        !config_write(p, kDeviceControl, before & 0xffffu & ~(kRelaxedOrdering | kNoSnoop)) ||
        !config_read(p, kDeviceControl, after) || (after & (kRelaxedOrdering | kNoSnoop)) != 0u)
        klog("[MALUM-ETH] en%u: writes may overtake each other (0x%x)\n", p.unit, after);
    else
        klog("[MALUM-ETH] en%u: writes in order (device control 0x%x, was 0x%x)\n", p.unit, after & 0xffffu,
             before & 0xffffu);
}

/* U-Boot leaves the PHY offering only 10 and 100 Mbit/s: offer 1000 and 2500 too. */
void advertise_all_speeds(const Port &p) noexcept {
    uint16_t gigabit = 0u, multi_gig = 0u;
    if (!phy_read(p, kPhyGigabitControl, gigabit) || !phy_read(p, kPhyMultiGigControl, multi_gig) ||
        !phy_write(p, kPhyGigabitControl, gigabit | kAdvertise1000Full) ||
        !phy_write(p, kPhyMultiGigControl, multi_gig | kAdvertise2500Full) ||
        !phy_write(p, kPhyBmcr, kBmcrRestartNegotiation))
        klog("[MALUM-ETH] en%u: the PHY does not answer; link speed unchanged\n", p.unit);
}

uint32_t speed_mbps(uint16_t phy) noexcept {
    if ((phy & kPhyLink) == 0u) return 0u;
    if ((phy & kPhy2500) != 0u) return 2500u;
    if ((phy & kPhy1000) != 0u) return 1000u;
    return (phy & kPhy100) != 0u ? 100u : 10u;
}

/* Copies whole 16-byte blocks: both buffers must have room for `len` rounded up to 16. */
void copy_blocks(void *dst, const void *src, size_t len) noexcept {
    const size_t blocks = (len + 15u) / 16u;
    uint64_t a = 0u, b = 0u;
    for (size_t i = 0; i < blocks; ++i) {
        __asm__ volatile("ldp %0, %1, [%2], #16\n\tstp %0, %1, [%3], #16"
                         : "=&r"(a), "=&r"(b), "+r"(src), "+r"(dst)::"memory");
    }
}

/* Cached, physically contiguous frame buffers. They live as long as the interface: never freed. */
uint8_t *alloc_buffers(uint32_t count, uint64_t &pa_out) noexcept {
    const size_t bytes = static_cast<size_t>(count) * kBufSize;
    auto *buf = kpi_IOBufferMemoryDescriptor_withOptions(
        kIODirectionInOut | 0x00000010u /* kIOMemoryPhysicallyContiguous */, bytes, kHostPageSize);
    if (!buf) return nullptr;
    auto *md = reinterpret_cast<IOMemoryDescriptor *>(buf);
    if (kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) == kIOReturnSuccess) {
        uint64_t seg_len = 0u;
        const uint64_t pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(md, 0u, &seg_len, 0u);
        auto *va = static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(buf));
        if (pa != 0u && seg_len >= bytes && va) {
            mem_zero(va, bytes);
            cpu_cache_clean_inv(va, bytes);
            pa_out = pa;
            return va;
        }
        kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(buf));
    return nullptr;
}

uint32_t ring_end(uint32_t slot, uint32_t ring_size) noexcept {
    return slot == ring_size - 1u ? kDescRingEnd : 0u;
}

void set_rx_mode(Port &p) noexcept {
    uint32_t v = p.mmio.rd32(kRegRxConfig) & ~(kRxModeMask | kRxDmaBurstMask);
    v |= kRxDmaBurst1024 | kRxAcceptBroadcast | kRxAcceptMulticast | kRxAcceptMine;
    if (p.promisc) v |= kRxAcceptAll;
    p.mmio.wr32(kRegRxConfig, v);
    /* Accept every multicast group; the network stack filters. */
    p.mmio.wr32(kRegMulticast, 0xFFFFFFFFu);
    p.mmio.wr32(kRegMulticast + 4u, 0xFFFFFFFFu);
}

/* Resets the chip and starts it with empty rings. Caller: holds p.lock, or is the only user. */
bool start_chip(Port &p) noexcept {
    p.mmio.wr32(kRegIntrMask, 0u);
    wr8(p, kRegCmd, 0u);
    wr8(p, kRegCmd, kCmdReset);
    if (!platform::wait_us_until(100000u, 10u,
                                 [&]() noexcept { return (rd8(p, kRegCmd) & kCmdReset) == 0u; })) {
        klog("[MALUM-ETH] en%u: the chip does not leave reset\n", p.unit);
        return false;
    }

    auto *rx = p.rx_ring.as<volatile Desc>();
    auto *tx = p.tx_ring.as<volatile Desc>();
    cpu_cache_clean_inv(p.rx_buf, static_cast<size_t>(kRxRingSize) * kBufSize);
    for (uint32_t i = 0; i < kRxRingSize; ++i) {
        const uint64_t pa = p.rx_buf_pa + static_cast<uint64_t>(i) * kBufSize;
        rx[i].vlan = 0u;
        rx[i].addr_lo = static_cast<uint32_t>(pa);
        rx[i].addr_hi = static_cast<uint32_t>(pa >> 32);
        rx[i].status = kDescOwn | ring_end(i, kRxRingSize) | kBufSize;
    }
    for (uint32_t i = 0; i < kTxRingSize; ++i)
        tx[i].status = ring_end(i, kTxRingSize);
    p.rx_next = 0u;
    p.tx_head = 0u;
    p.tx_tail = 0u;
    platform::dsb_sy();

    wr8(p, kRegLock, kUnlock);
    /* The reset can restore the address in the chip's EEPROM: write back the one that U-Boot used. */
    p.mmio.wr32(kRegMac + 4u, static_cast<uint32_t>(p.mac[4]) | (static_cast<uint32_t>(p.mac[5]) << 8));
    p.mmio.wr32(kRegMac, static_cast<uint32_t>(p.mac[0]) | (static_cast<uint32_t>(p.mac[1]) << 8) |
                             (static_cast<uint32_t>(p.mac[2]) << 16) |
                             (static_cast<uint32_t>(p.mac[3]) << 24));
    wr8(p, kRegTxThreshold, kNoEarlyTx);
    p.mmio.wr16(kRegRxMaxSize, static_cast<uint16_t>(kMaxFrame + kCrcLen + 1u));
    p.mmio.wr32(kRegTxConfig, kTxDmaBurst1024 | kTxInterframeGap);
    /* High half first: the chip takes the address when the low half is written. */
    p.mmio.wr32(kRegTxRing + 4u, static_cast<uint32_t>(p.tx_ring.phys >> 32));
    p.mmio.wr32(kRegTxRing, static_cast<uint32_t>(p.tx_ring.phys));
    p.mmio.wr32(kRegRxRing + 4u, static_cast<uint32_t>(p.rx_ring.phys >> 32));
    p.mmio.wr32(kRegRxRing, static_cast<uint32_t>(p.rx_ring.phys));
    /* An interrupt at once for each event: the thread decides how long it waits. */
    wr8(p, kRegIntrConfig0, 0u);
    p.mmio.wr16(kRegIntrConfig1, 0u);
    for (uint32_t i = 0xa00u; i < 0xa80u; i += 4u)
        p.mmio.wr32(i, 0u);
    p.mmio.wr16(kRegCommand2, static_cast<uint16_t>(p.mmio.rd16(kRegCommand2) | kRxChecksum));
    wr8(p, kRegCmd, kCmdTxEnable | kCmdRxEnable);
    wr8(p, kRegLock, 0u);
    set_rx_mode(p);
    p.mmio.wr32(kRegIntrStatus, 0xFFFFFFFFu);
    keep_writes_in_order(p);
    return true;
}

/* Frees the descriptors of sent frames. Caller holds p.lock. */
void reclaim_tx(Port &p) noexcept {
    auto *tx = p.tx_ring.as<volatile Desc>();
    while (p.tx_tail != p.tx_head && (tx[p.tx_tail % kTxRingSize].status & kDescOwn) == 0u) {
        p.tx_tail = p.tx_tail + 1u;
    }
}

errno_t output(ifnet_t ifp, mbuf_t m) noexcept {
    if (!m) return 0;
    auto &p = *static_cast<Port *>(kpi_ifnet_softc(ifp));
    const size_t len = kpi_mbuf_pkthdr_len(m);
    if (!p.running || len < kHdrLen || len > kMaxFrame) {
        kpi_mbuf_freem(m);
        kpi_ifnet_stat_increment_out(ifp, 0u, 0u, 1u);
        return 0;
    }
    kpi_bpf_tap_out(ifp, kDltEn10mb, m, nullptr, 0u);

    uint32_t requested = 0u, unused = 0u;
    if (kpi_mbuf_get_csum_requested(m, &requested, &unused) != 0) requested = 0u;
    uint32_t checksum = 0u;
    if ((requested &= kCsumAll) != 0u) {
        uint8_t head[kTxShortest];
        if (len >= kTxShortest && kpi_mbuf_copydata(m, 0u, sizeof(head), head) == 0)
            checksum = tx_checksum(head, static_cast<uint32_t>(len), requested);
        if (checksum == 0u)
            kpi_mbuf_outbound_finalize(
                m, (requested & (kCsumTcp6 | kCsumUdp6)) != 0u ? kFamilyIpv6 : kFamilyIpv4, kHdrLen);
    }

    bool sent = false;
    {
        ScopedIoLock guard(p.lock);
        if (p.tx_head - p.tx_tail >= kTxRingSize) reclaim_tx(p);
        if (p.running && p.tx_head - p.tx_tail < kTxRingSize) {
            const uint32_t slot = p.tx_head % kTxRingSize;
            uint8_t *buf = p.tx_buf + static_cast<size_t>(slot) * kBufSize;
            if (kpi_mbuf_copydata(m, 0u, len, buf) == 0) {
                const uint32_t wire = len < kMinFrame ? kMinFrame : static_cast<uint32_t>(len);
                if (wire > len) mem_zero(buf + len, wire - len);
                cpu_cache_clean_inv(buf, wire);
                volatile Desc &d = p.tx_ring.as<volatile Desc>()[slot];
                const uint64_t pa = p.tx_buf_pa + static_cast<uint64_t>(slot) * kBufSize;
                d.vlan = checksum;
                d.addr_lo = static_cast<uint32_t>(pa);
                d.addr_hi = static_cast<uint32_t>(pa >> 32);
                platform::dsb_st(); /* the chip may read the descriptor as soon as it owns it */
                d.status = kDescOwn | ring_end(slot, kTxRingSize) | kDescFirst | kDescLast | wire;
                p.tx_head = p.tx_head + 1u;
                p.mmio.wr16(kRegTxPoll, 1u);
                p.last_activity_us = now_usec();
                sent = true;
            }
        }
    }
    kpi_mbuf_freem(m);
    kpi_ifnet_stat_increment_out(ifp, sent ? 1u : 0u, sent ? static_cast<uint32_t>(len) : 0u, sent ? 0u : 1u);
    return sent ? 0 : kEnobufs;
}

/* One received frame as an mbuf (data after the Ethernet header, as ether_demux() expects), or nullptr. */
mbuf_t rx_frame(Port &p, const uint8_t *buf, uint32_t len, uint32_t checksums) noexcept {
    mbuf_t m = nullptr;
    unsigned int one_chunk = 1u;
    if (kpi_mbuf_allocpacket(kMbufDontWait, kBufSize, &one_chunk, &m) != 0 || !m) return nullptr;
    auto *raw = static_cast<uint8_t *>(kpi_mbuf_data(m));
    if (!raw) {
        kpi_mbuf_freem(m);
        return nullptr;
    }
    uint8_t *hdr = raw + 2u; /* so that the IP header is 4-byte aligned */
    copy_blocks(hdr, buf, len);
    kpi_mbuf_pkthdr_setheader(m, hdr);
    kpi_mbuf_setdata(m, hdr + kHdrLen, len - kHdrLen);
    kpi_mbuf_pkthdr_setlen(m, len - kHdrLen);
    kpi_mbuf_pkthdr_setrcvif(m, p.ifp);
    kpi_mbuf_setnextpkt(m, nullptr);
    if (checksums != 0u) kpi_mbuf_set_csum_performed(m, checksums, 0xffffu);
    kpi_bpf_tap_in(p.ifp, kDltEn10mb, m, hdr, kHdrLen);
    return m;
}

uint32_t poll_rx(Port &p) noexcept {
    auto *rx = p.rx_ring.as<volatile Desc>();
    mbuf_t head = nullptr;
    mbuf_t tail = nullptr;
    ifnet_stat_increment_param stats{};
    uint32_t n = 0u, ready = 0u;
    while (ready < kRxBatchMax && (rx[(p.rx_next + ready) % kRxRingSize].status & kDescOwn) == 0u)
        ++ready;
    if (ready == 0u) return 0u;
    /* A status can be there before the last bytes of its frame, which are still on their way through the SoC. The answer to
     * a read of the chip comes after all that it had written before. */
    platform::dsb_sy();
    (void)p.mmio.rd32(kRegIntrStatus);
    platform::dsb_sy();
    for (; n < ready; ++n) {
        const uint32_t slot = p.rx_next % kRxRingSize;
        const uint32_t status = rx[slot].status;
        uint8_t *buf = p.rx_buf + static_cast<size_t>(slot) * kBufSize;
        const uint32_t with_crc = status & kRxLenMask;
        const bool whole = (status & (kDescFirst | kDescLast)) == (kDescFirst | kDescLast);
        if (!whole || (status & kRxError) != 0u || with_crc < kHdrLen + kCrcLen ||
            with_crc > kMaxFrame + kCrcLen) {
            stats.errors_in++;
        } else {
            const uint32_t len = with_crc - kCrcLen;
            cpu_cache_clean_inv(buf, len); /* lines the CPU fetched before the chip wrote the frame */
            if (mbuf_t m = rx_frame(p, buf, len, rx_checksum(status))) {
                if (tail) {
                    kpi_mbuf_setnextpkt(tail, m);
                } else {
                    head = m;
                }
                tail = m;
                stats.packets_in++;
                stats.bytes_in += len;
            } else {
                stats.dropped++;
            }
        }
        /* The CPU never writes these buffers, so no dirty line can land on the next frame. */
        rx[slot].vlan = 0u;
        platform::dsb_st();
        rx[slot].status = kDescOwn | ring_end(slot, kRxRingSize) | kBufSize;
        p.rx_next = p.rx_next + 1u;
    }
    if (head) kpi_ifnet_input_extended(p.ifp, head, tail, &stats);
    return n;
}

void poll_link(Port &p) noexcept {
    const uint16_t phy = p.mmio.rd16(kRegPhyStatus);
    if (phy == 0xFFFFu || phy == p.phy) return;
    p.phy = phy;
    const uint32_t mbps = speed_mbps(phy);
    kpi_ifnet_set_baudrate(p.ifp, static_cast<uint64_t>(mbps) * 1000000u);
    eth::update_ethernet_stub_link(mbps != 0u, mbps, p.unit);
    klog("[MALUM-ETH] en%u: link %s, %u Mbit/s %s duplex\n", p.unit, mbps ? "up" : "down", mbps,
         (phy & kPhyFullDuplex) != 0u ? "full" : "half");
}

/* In interrupt context. The chip is silent then until the thread has looked. */
void on_interrupt(OSObject *, void *context, IOService *, int) {
    auto &p = *static_cast<Port *>(context);
    p.mmio.wr32(kRegIntrMask, 0u);
    (void)p.mmio.rd32(kRegIntrMask); /* so that it has arrived before the line is looked at again */
    p.interrupt.signal();
}

bool take_line(Port &p, uint64_t bar) noexcept {
    for (const PcieController &c : kControllers) {
        MmioRegion controller;
        if (c.bar != bar || !p.interrupt.enable()) continue;
        if (!take_interrupt(c.node, 0, on_interrupt, &p) || !controller.map(c.registers, 0x1000u)) break;
        controller.wr32(kPcieMaskLegacy,
                        0xfu << 16); /* bits 3:0, INTA to INTD, are to be changed: not masked */
        return true;
    }
    p.interrupt.disable();
    return false;
}

/* Sleeps until something comes, or for a while. */
void wait_for_frames(Port &p) noexcept {
    constexpr uint32_t kLongestNap = 100000u, kLateAfter = 3u;
    const uint32_t ticket = p.interrupt.ticket();
    p.mmio.wr32(kRegIntrStatus, kIntrWanted & ~kIntrSystemError);
    p.mmio.wr32(kRegIntrMask, kIntrWanted);
    /* What came before the status was cleared does not interrupt any more. */
    const auto next = [&]() noexcept {
        return (p.rx_ring.as<volatile Desc>()[p.rx_next % kRxRingSize].status & kDescOwn) == 0u;
    };
    if (p.running && next()) return;
    if (p.interrupt.sleep(ticket, kLongestNap)) {
        p.naps_too_long = 0u;
    } else if (p.running && next() && ++p.naps_too_long >= kLateAfter) {
        p.interrupt.disable();
        klog("[MALUM-ETH] en%u: no interrupts come, polling instead\n", p.unit);
    }
}

void worker(void *arg) {
    auto &p = *static_cast<Port *>(arg);
    (void)make_current_thread_realtime(2000u, 500u);
    uint64_t last_check_us = now_usec();
    for (;;) {
        const uint32_t received = p.running ? poll_rx(p) : 0u;
        const uint64_t now = now_usec();
        if (received > 0u) p.last_activity_us = now;
        if (received == kRxBatchMax) continue;

        if (now - last_check_us >= 1000000u) {
            last_check_us = now;
            poll_link(p);
            ScopedIoLock guard(p.lock);
            const uint32_t status = p.mmio.rd32(kRegIntrStatus);
            p.mmio.wr32(kRegIntrStatus, status);
            reclaim_tx(p);
            if (p.running && status != 0xFFFFFFFFu && (status & kIntrSystemError) != 0u) {
                ++p.restarts;
                klog("[MALUM-ETH] en%u: PCIe error reported (status %#x), restart %u\n", p.unit, status,
                     p.restarts);
                p.running = start_chip(p);
            } else if (p.running && p.tx_tail != p.tx_head) {
                p.mmio.wr16(kRegTxPoll, 1u); /* a frame is waiting: in case the chip missed the request */
            }
        }

        if (p.interrupt.enabled()) {
            /* Many frames: more will come. The ring has room for 1 ms at 2.5 Gbit/s. */
            constexpr uint32_t kMany = 4u, kShortNap = 100u;
            if (received >= kMany)
                (void)p.interrupt.sleep(p.interrupt.ticket(), kShortNap);
            else if (received == 0u)
                wait_for_frames(p);
            continue;
        }
        /* Fast while there is traffic, 1 ms naps when idle (as eth_rp1_macb.cpp). */
        const uint64_t idle_us = now - p.last_activity_us;
        if (idle_us < 500u) {
            __asm__ volatile("yield");
        } else if (idle_us < 10000u) {
            udelay(5u);
        } else {
            kpi_IOSleep(1u);
        }
    }
}

errno_t set_flags(Port &p) noexcept {
    const uint16_t flags = kpi_ifnet_flags(p.ifp);
    const bool up = (flags & kIffUp) != 0u;
    ScopedIoLock guard(p.lock);
    const bool promisc = (flags & kIffPromisc) != 0u;
    if (promisc != p.promisc) {
        p.promisc = promisc;
        set_rx_mode(p);
    }
    p.running = up; /* the chip stays on; frames are left in or kept out of the rings */
    kpi_ifnet_set_flags(p.ifp, up ? kIffRunning : 0u, kIffRunning);
    return 0;
}

errno_t ioctl(ifnet_t ifp, unsigned long cmd, void *data) noexcept {
    auto &p = *static_cast<Port *>(kpi_ifnet_softc(ifp));
    switch (cmd) {
    case kSiocSifFlags:
        return set_flags(p);
    case kSiocAddMulti:
    case kSiocDelMulti:
    case kSiocSifMedia:
        return 0;
    case kSiocSifMtu: {
        if (!data) return kEinval;
        const int mtu = static_cast<const IfReqMtu *>(data)->mtu;
        if (mtu < 68 || mtu > 1500) return kEinval;
        p.mtu = static_cast<uint32_t>(mtu);
        return kpi_ifnet_set_mtu(ifp, p.mtu);
    }
    case kSiocGifMedia64:
    case kSiocGifMedia32:
    case kSiocGifXMedia64: {
        if (!data) return kEinval;
        auto *req = static_cast<IfMediaReq *>(data);
        const uint32_t mbps = speed_mbps(p.phy);
        req->current = kIfmEther;
        req->mask = 0;
        req->status = kIfmValid | (mbps ? kIfmActive : 0);
        req->active = kIfmEther;
        req->count = 0;
        if (mbps) {
            req->active |= mbps == 2500u   ? kIfm2500T
                           : mbps == 1000u ? kIfm1000T
                           : mbps == 100u  ? kIfm100Tx
                                           : kIfm10T;
            req->active |= (p.phy & kPhyFullDuplex) != 0u ? kIfmFullDuplex : kIfmHalfDuplex;
        }
        return 0;
    }
    default:
        return kpi_ether_ioctl(ifp, static_cast<uint32_t>(cmd), data);
    }
}

bool attach_interface(Port &p) noexcept {
    static constexpr uint8_t kBroadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    ifnet_init_params init{};
    init.uniqueid = p.mac;
    init.uniqueid_len = 6u;
    init.name = "en";
    init.unit = p.unit;
    init.family = kIfnetFamilyEther;
    init.type = kIftEther;
    init.output = output;
    init.demux = kpi_ether_demux;
    init.add_proto = kpi_ether_add_proto;
    init.del_proto = kpi_ether_del_proto;
    init.check_multi = kpi_ether_check_multi;
    init.framer = kpi_ether_frameout;
    init.softc = &p;
    init.ioctl = ioctl;
    init.broadcast_addr = kBroadcast;
    init.broadcast_len = 6u;
    errno_t err = kpi_ifnet_allocate(&init, &p.ifp);
    if (err != 0 || !p.ifp) {
        klog("[MALUM-ETH] en%u: ifnet_allocate: %d\n", p.unit, err);
        return false;
    }
    kpi_ifnet_set_mtu(p.ifp, p.mtu);
    kpi_ifnet_set_addrlen(p.ifp, 6u);
    kpi_ifnet_set_hdrlen(p.ifp, kHdrLen);
    kpi_ifnet_set_flags(p.ifp, kIffBroadcast | kIffSimplex | kIffMulticast | kIffRunning, 0xFFFFu);
    kpi_ifnet_set_offload(p.ifp, kIfnetVlanMtu | kCsumAll);

    sockaddr_dl sdl{};
    sdl.sdl_len = sizeof(sockaddr_dl);
    sdl.sdl_family = kAfLink;
    sdl.sdl_type = kIftEther;
    sdl.sdl_alen = 6u;
    mem_copy(sdl.sdl_data, p.mac, 6u);
    err = kpi_ifnet_attach(p.ifp, &sdl);
    if (err != 0) {
        klog("[MALUM-ETH] en%u: ifnet_attach: %d\n", p.unit, err);
        return false;
    }
    kpi_bpfattach(p.ifp, kDltEn10mb, kHdrLen);
    return true;
}

} // namespace

bool register_ethernet_at(uint64_t bar, uint32_t unit) noexcept {
    if (unit >= kMaxPorts || g_ports[unit] || (bar & (kHostPageSize - 1u)) != 0u) return false;
    auto *p = static_cast<Port *>(kpi_IOMallocData(sizeof(Port)));
    if (!p) return false;
    mem_zero(p, sizeof(Port));
    p->unit = unit;
    p->mtu = 1500u;
    if (!p->mmio.map(bar, 0x1000u)) return false;

    const uint32_t id = p->mmio.rd32(kRegTxConfig);
    if ((id & kChipIdMask) != kChipIdRtl8125b) {
        klog("[MALUM-ETH] no RTL8125B at %#llx (TxConfig %#010x)\n", static_cast<unsigned long long>(bar),
             id);
        return false;
    }
    for (uint32_t i = 0; i < 6u; ++i)
        p->mac[i] = rd8(*p, kRegMac + i);
    if ((p->mac[0] & 1u) != 0u ||
        (p->mac[0] | p->mac[1] | p->mac[2] | p->mac[3] | p->mac[4] | p->mac[5]) == 0u) {
        klog("[MALUM-ETH] en%u: the bootloader left no valid MAC address\n", unit);
        return false;
    }

    p->lock = kpi_IOLockAlloc();
    p->rx_buf = alloc_buffers(kRxRingSize, p->rx_buf_pa);
    p->tx_buf = alloc_buffers(kTxRingSize, p->tx_buf_pa);
    if (!p->lock || !p->rx_buf || !p->tx_buf || !p->rx_ring.alloc(kRxRingSize * sizeof(Desc)) ||
        !p->tx_ring.alloc(kTxRingSize * sizeof(Desc))) {
        klog("[MALUM-ETH] en%u: no memory for the rings\n", unit);
        return false;
    }
    if (!start_chip(*p) || !attach_interface(*p)) return false;
    advertise_all_speeds(*p);

    g_ports[unit] = p;
    p->last_activity_us = now_usec();
    p->running = true;
    static constexpr eth::Card kCards[kMaxPorts] = {
        {"pci10ec,8125", "2", "Realtek RTL8125B", "2500Base-T", 2500000000ULL},
        {"pci10ec,8125", "3", "Realtek RTL8125B", "2500Base-T", 2500000000ULL}};
    static constexpr eth::IfnetFn kIfnet[kMaxPorts] = {[]() noexcept -> void * { return g_ports[0]->ifp; },
                                                       []() noexcept -> void * { return g_ports[1]->ifp; }};
    eth::register_interface(unit, p->mac, kIfnet[unit], &kCards[unit]);
    poll_link(*p);
    const bool woken = take_line(*p, bar);
    kpi_IOCreateThread(worker, p);
    klog("[MALUM-ETH] en%u: RTL8125B at %#llx online, %s\n", unit, static_cast<unsigned long long>(bar),
         woken ? "with interrupts" : "polled");
    return true;
}

} // namespace malum::rtl8125
