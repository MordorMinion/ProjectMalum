/* Clean-room Raspberry Pi 5 (BCM2712) hardware bundle entry point for macOS 27.2.1 (vma2).
 *
 * Hooked at bsd_init's call to _IOFindBSDRoot:
 *   - No-op on non-Pi5 platforms (QEMU/virtual): requires explicit boot-arg `malum_pi5=1`.
 *   - On Raspberry Pi 5:
 *       1. VideoCore Property Mailbox (clocks, thermal watchdog, board rev)
 *       2. BCM2712 SDHCI v3.0 microSD block storage (`MalumPi5SDHCI` -> disk0/APFS)
 *       3. Broadcom VideoCore VII V3D 7.1.7 GPU + MMU + TFU/CSD self-tests +
 *          `MalumV3DAccelerator` / `IOAccelV3DUserClient`
 *   - Built with MALUM_NVME_ONLY (build_malum_kext.py --nvme-only), it only starts the NVMe, RTL8125,
 *     USB and RK3588 display drivers, on controllers that the bootloader configured, at the boot-args `malum_nvme_bar=`,
 *     `malum_eth_bar=`, `malum_xhci_bar=` and `malum_vop=`.
 *   - Proceeds straight into _IOFindBSDRoot() so APFS mounts the root volume cleanly!
 */

#include "apple_usb.hpp"
#include "bluetooth_cyw43455.hpp"
#include "boot_device.hpp"
#include "display_bcm2712.hpp"
#include "display_rk3588.hpp"
#include "eth_rp1_macb.hpp"
#include "eth_rtl8125.hpp"
#include "hdmi_audio_bcm2712.hpp"
#include "wifi_bcm43455.hpp"
#include "wifi_native.hpp"
#include "xhci_rp1.hpp"
#include "mali_rk3588.hpp"
#include "malum_v3d_service.hpp"
#include "nvme_bcm2712.hpp"
#include "header_rp1.hpp"
#include "pwrbtn_bcm2712.hpp"
#include "rtc_bcm2712.hpp"
#include "rtc_boot.hpp"
#include "sdhci_bcm2712.hpp"
#include "smc_pi5.hpp"
#include "status_bcm2712.hpp"
#include "sysinfo_pi5.hpp"
#include "usb_storage_rp1.hpp"
#include "v3d71_hw.hpp"
#include "vc_mailbox.hpp"
#include "led_bcm2712.hpp"
#include "vma2_kpi.hpp"

/* -mstrict-align (build_malum_kext.py) makes clang call these for struct copies and initializers it
 * cannot prove aligned. Volatile byte access keeps clang from turning the loops back into calls. */
extern "C" void *memcpy(void *dst, const void *src, size_t n) {
    auto *d = static_cast<volatile uint8_t *>(dst);
    const auto *s = static_cast<const volatile uint8_t *>(src);
    for (size_t i = 0; i < n; ++i)
        d[i] = s[i];
    return dst;
}

extern "C" void *memset(void *dst, int c, size_t n) {
    auto *d = static_cast<volatile uint8_t *>(dst);
    for (size_t i = 0; i < n; ++i)
        d[i] = static_cast<uint8_t>(c);
    return dst;
}

/* Darwin ARM64 variadic ABI trampoline:
 *   x0 = fmt, x1 = const uint64_t *args, x2 = count
 * Places args[0..count-1] sequentially at [sp + 0..], 16-byte aligned, then calls kpi_IOLog. */
__asm__(".text\n"
        ".balign 4\n"
        ".global malum_darwin_iolog_tramp\n"
        "malum_darwin_iolog_tramp:\n"
        "  stp x29, x30, [sp, #-16]!\n"
        "  mov x29, sp\n"
        "  cbz x2, 2f\n"
        "  lsl x3, x2, #3\n"
        "  add x3, x3, #15\n"
        "  and x3, x3, #~15\n"
        "  sub sp, sp, x3\n"
        "  mov x4, #0\n"
        "1:\n"
        "  ldr x5, [x1, x4, lsl #3]\n"
        "  str x5, [sp, x4, lsl #3]\n"
        "  add x4, x4, #1\n"
        "  cmp x4, x2\n"
        "  b.lo 1b\n"
        "2:\n"
        "  bl kpi_IOLog\n"
        "  mov sp, x29\n"
        "  ldp x29, x30, [sp], #16\n"
        "  ret\n");

#ifndef MALUM_NVME_ONLY
/* The platform device already exists at bsd_init. Replace only the public
 * OSString. The device tree and the platform UUID keep their original values. */
static void publish_board_serial() noexcept {
    char serial[17];
    if (!malum::mbox::get_board_serial(serial)) {
        malum::klog("[MALUM-ID] board serial unavailable\n");
        return;
    }
    auto *match = kpi_IOService_serviceMatching("IOPlatformExpertDevice", nullptr);
    auto *dev = match ? kpi_IOService_copyMatchingService(match) : nullptr;
    if (match) kpi_OSObject_release(reinterpret_cast<malum::OSObject *>(match));
    const bool ok = dev && kpi_IORegistryEntry_setPropStr(dev, "IOPlatformSerialNumber", serial);
    if (dev) kpi_OSObject_release(reinterpret_cast<malum::OSObject *>(dev));
    malum::klog("[MALUM-ID] Pi serial=%s IOPlatformSerialNumber=%s\n", serial, ok ? "published" : "failed");
}
#endif

extern "C" int malum_pi5_before_find_bsd_root(char *rootName, unsigned int rootNameSize, uint32_t *rootDev,
                                              uint32_t *flags) {
    static bool s_initialized = false;
#ifndef MALUM_NVME_ONLY
    static bool s_pi5_active = false;
#endif
    if (!s_initialized) {
        s_initialized = true;
#ifdef MALUM_NVME_ONLY
        uint64_t epoch = 0;
        if (kpi_PE_parse_boot_argn("malum_epoch", &epoch, sizeof(epoch)) && epoch != 0u)
            (void)malum::rtc::register_boot_clock(epoch);
        uint64_t nvme_bar = 0;
        if (kpi_PE_parse_boot_argn("malum_nvme_bar", &nvme_bar, sizeof(nvme_bar)) && nvme_bar != 0u) {
            /* Boards whose bootloader leaves the NVMe controller configured (RK3588). */
            if (malum::nvme::register_nvme_at(nvme_bar)) malum::udelay(300000u);
        }
        static constexpr const char *kEthBars[] = {"malum_eth_bar", "malum_eth_bar2"};
        for (uint32_t unit = 0; unit < 2u; ++unit) {
            uint64_t eth_bar = 0;
            if (kpi_PE_parse_boot_argn(kEthBars[unit], &eth_bar, sizeof(eth_bar)) && eth_bar != 0u)
                (void)malum::rtl8125::register_ethernet_at(eth_bar, unit);
        }
        uint64_t usb_bar[2] = {};
        (void)kpi_PE_parse_boot_argn("malum_xhci_bar", &usb_bar[0], sizeof(usb_bar[0]));
        (void)kpi_PE_parse_boot_argn("malum_xhci_bar2", &usb_bar[1], sizeof(usb_bar[1]));
        uint64_t usb_dma = 0u;
        (void)kpi_PE_parse_boot_argn("malum_usb_dma", &usb_dma, sizeof(usb_dma));
        if (usb_bar[0] != 0u || usb_bar[1] != 0u)
            (void)malum::xhci::register_usb_at(usb_bar[0], usb_bar[1], usb_dma);
        uint64_t vop = 0u, vop_fb = 0u;
        (void)kpi_PE_parse_boot_argn("malum_vop_fb", &vop_fb, sizeof(vop_fb));
        if (kpi_PE_parse_boot_argn("malum_vop", &vop, sizeof(vop)) && vop != 0u)
            (void)malum::display::register_rk3588_display(vop, vop_fb);
        uint64_t mali_mem = 0u, mali_pool = 0u, mali_pool_size = 0u;
        uint32_t mali_mhz = 198u;
        (void)kpi_PE_parse_boot_argn("malum_mali_mhz", &mali_mhz, sizeof(mali_mhz));
        (void)kpi_PE_parse_boot_argn("malum_mali_pool", &mali_pool, sizeof(mali_pool));
        (void)kpi_PE_parse_boot_argn("malum_mali_pool_size", &mali_pool_size, sizeof(mali_pool_size));
        if (kpi_PE_parse_boot_argn("malum_mali_mem", &mali_mem, sizeof(mali_mem)) && mali_mem != 0u)
            (void)(malum::mali::start(mali_mem, mali_pool, mali_pool_size, mali_mhz) &&
                   malum::mali::register_service());
        uint32_t cpu_gfx = 0u;
        if (kpi_PE_parse_boot_argn("malum_cpu_gfx", &cpu_gfx, sizeof(cpu_gfx)) && cpu_gfx == 1u)
            (void)malum::v3d_svc::register_service(true);
#else
        int is_pi5 = 0;
        if (kpi_PE_parse_boot_argn("malum_pi5", &is_pi5, sizeof(is_pi5)) && is_pi5 == 1) {
            s_pi5_active = true;
            malum::klog("[MALUM-PI5] macOS 27.2.1 BCM2712 native driver suite starting...\n");
            malum::bootdev::init();
            malum::klog("[MALUM-PI5] Stage 1: VideoCore Property Mailbox...\n");
            malum::status::Stages stages{};
            stages.mailbox = malum::mbox::init();
            if (stages.mailbox) {
                publish_board_serial();
                malum::sysinfo::publish();
            }
            malum::klog("[MALUM-PI5] Stage 1b: DA9091 PMIC Hardware RTC (IORTC)...\n");
            stages.rtc = malum::rtc::register_rtc();
            malum::klog("[MALUM-PI5] Stage 2: BCM2712 SDHCI microSD...\n");
            stages.sd = malum::sdhci::register_service();
            stages.led = malum::led::init();
            malum::klog("[MALUM-PI5] Stage 2b: BCM2712 PCIe1 NVMe 1.4+...\n");
            stages.nvme = malum::nvme::register_nvme();
            malum::klog("[MALUM-PI5] Stage 3: Broadcom VideoCore VII V3D 7.1.7...\n");
            stages.v3d = malum::v3d::init();
            if (stages.v3d) stages.accelerator = malum::v3d_svc::register_service();
            malum::klog("[MALUM-PI5] Stage 4: BCM2712 HDMI Display (IOBootFramebuffer)...\n");
            stages.display = malum::display::register_display();

            malum::klog("[MALUM-PI5] Stage 5: RP1 Cadence GEM Gigabit Ethernet (en0)...\n");
            stages.ethernet = malum::eth::register_ethernet();
            malum::klog("[MALUM-PI5] Stage 5b: Pi 5 fan (RP1 PWM1)...\n");
            stages.fan = malum::fan::init();

            stages.apple_usb = malum::apple_usb::selected();
            if (stages.apple_usb) {
                malum::klog("[MALUM-PI5] Stage 6: RP1 USB left to AppleUSBXHCIPCI (malum_usb=apple)\n");
            } else {
                malum::klog("[MALUM-PI5] Stage 6: RP1 USB 3.0 xHCI Host & Native HID...\n");
                stages.usb = malum::xhci::register_usb();
            }

            if (malum::wifi_native::selected()) {
                malum::klog(
                    "[MALUM-PI5] Stage 7: BCM2712 SDIO2 + CYW43455 Native Wi-Fi (malum_wifi=native)...\n");
                stages.wifi = malum::wifi_native::register_wifi();
            } else {
                malum::klog("[MALUM-PI5] Stage 7: BCM2712 SDIO2 + CYW43455 Wi-Fi (en1)...\n");
                stages.wifi = malum::wifi::register_wifi();
            }
            if (malum::bt::enabled()) {
                malum::klog("[MALUM-PI5] Stage 7b: BCM2712 CYW43455 Bluetooth H4 UART (malum_bt=1)...\n");
                stages.bluetooth = malum::bt::register_bluetooth();
            }
            malum::klog("[MALUM-PI5] Stage 8: Pi 5 power button (HID Consumer Power)...\n");
            stages.power_button = malum::pwrbtn::register_power_button();
            malum::klog("[MALUM-PI5] Stage 8b: AppleSMC + HID thermal sensors...\n");
            stages.smc = malum::smc::start();
            malum::klog("[MALUM-PI5] Stage 8c: RP1 40-pin header (GPIO/I2C/SPI/UART)...\n");
            stages.header = malum::header::start();
            if (malum::hdmi_audio::enabled()) {
                malum::klog("[MALUM-PI5] Stage 8d: BCM2712 HDMI Audio (IOAudioFamily)...\n");
                stages.hdmi_audio = malum::hdmi_audio::register_device();
            }
            if (!malum::status::publish(stages)) malum::klog("[MALUM-STATUS] publish failed\n");
            if (stages.sd || stages.nvme) {
                malum::udelay(300000u);
            }
            malum::klog("[MALUM-PI5] BCM2712 hardware bring-up complete -> entering IOFindBSDRoot\n");
        }
#endif
    }
    const int status = kpi_IOFindBSDRoot(rootName, rootNameSize, rootDev, flags);
#ifndef MALUM_NVME_ONLY
    if (s_pi5_active) {
        if (rootName && rootNameSize) {
            const uint64_t root_id = malum::bootdev::root_resolved(rootName);
            if (status == 0) malum::bootdev::publish_boot_uuid(root_id);
        }
        malum::usb_stor::root_device_resolved();
        malum::sdhci::root_device_resolved();
        malum::nvme::root_device_resolved();
    }
#endif
    return status;
}
