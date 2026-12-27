/* Starts malum-uboot2.img from UEFI, for boards whose firmware is a UEFI in the SPI flash (edk2-rk3588): the EFI partition of the
 * SSD then has all that is needed and there is no SD card. build.sh makes BOOTAA64.EFI of it.
 *
 * The file lies in the directory above everything of the partition that this program came from. It is started as Linux's boot
 * protocol says: at EL2, MMU and caches off, their contents written back.
 *
 * SPDX-License-Identifier: MIT */
#include <stddef.h>
#include <stdint.h>

/* Of the UEFI specification 2.10, only what is used. Members that are not are counted, not named. */
typedef uint64_t Status;
typedef void *Handle;
typedef struct {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
} Guid;
typedef struct Text {
    void *reset;
    Status (*output)(struct Text *, const uint16_t *);
} Text;
typedef struct {
    uint8_t header[24];
    void *raise_tpl, *restore_tpl;
    Status (*allocate_pages)(int type, int memory, uint64_t pages, uint64_t *address);
    Status (*free_pages)(uint64_t address, uint64_t pages);
    Status (*memory_map)(uint64_t *size, void *map, uint64_t *key, uint64_t *each, uint32_t *version);
    void *pool[2], *events[6], *protocols[3];
    Status (*handle_protocol)(Handle, const Guid *, void **);
    void *more[9];
    Status (*exit_boot_services)(Handle, uint64_t key);
    void *count;
    Status (*stall)(uint64_t microseconds);
} BootServices;
typedef struct {
    uint8_t header[24];
    uint16_t *vendor;
    uint32_t revision;
    Handle in_handle;
    void *in;
    Handle out_handle;
    Text *out;
    Handle error_handle;
    Text *error;
    void *runtime;
    BootServices *boot;
} SystemTable;
typedef struct {
    uint32_t revision;
    Handle parent;
    SystemTable *system;
    Handle device;
} LoadedImage;
typedef struct File {
    uint64_t revision;
    Status (*open)(struct File *, struct File **, const uint16_t *name, uint64_t mode, uint64_t attributes);
    Status (*close)(struct File *);
    void *delete;
    Status (*read)(struct File *, uint64_t *size, void *);
} File;
typedef struct FileSystem {
    uint64_t revision;
    Status (*open_volume)(struct FileSystem *, File **);
} FileSystem;

static const Guid kLoadedImage = {0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const Guid kFileSystem = {0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

enum { ANY_PAGES = 0, LOADER_CODE = 1, READ = 1, PAGE = 4096 };
#define MOST (8u << 20)          /* of the file */
#define UBOOT 0x00800000u        /* the image copies itself to here (image.S), ... */
#define UBOOT_END (UBOOT + MOST) /* ... so it must not lie there itself */
static uint8_t map[64 << 10] __attribute__((aligned(8)));

/* All levels up to the point of coherency by set and way, then MMU and caches off, and there. The other cores are off. */
__attribute__((naked, noreturn)) static void leave(uint64_t image) {
    __asm__("msr daifset, #0xf\n"
            "mov x20, x0\n"
            "mrs x0, clidr_el1\n"
            "ubfx x3, x0, #24, #3\n" /* the level of coherency */
            "mov x10, #0\n"
            "1: cmp x10, x3\n"
            "b.hs 5f\n"
            "add x2, x10, x10, lsl #1\n"
            "lsr x1, x0, x2\n"
            "and x1, x1, #7\n"
            "cmp x1, #2\n" /* no data cache at this level */
            "b.lo 4f\n"
            "lsl x11, x10, #1\n"
            "msr csselr_el1, x11\n"
            "isb\n"
            "mrs x1, ccsidr_el1\n"
            "and x2, x1, #7\n"
            "add x2, x2, #4\n" /* log2 of the line's bytes */
            "mrs x4, id_aa64mmfr2_el1\n"
            "ubfx x4, x4, #20, #4\n" /* CCIDX: another layout of ccsidr_el1 */
            "cbnz x4, 6f\n"
            "ubfx x5, x1, #3, #10\n"
            "ubfx x6, x1, #13, #15\n"
            "b 7f\n"
            "6: ubfx x5, x1, #3, #21\n"
            "ubfx x6, x1, #32, #24\n"
            "7: clz w7, w5\n" /* where the way is in the operand; w7 is 32 for one way */
            "2: mov x8, x5\n"
            "3: lsl x9, x8, x7\n"
            "cmp x5, #0\n"
            "csel x9, xzr, x9, eq\n"
            "orr x9, x9, x11\n"
            "lsl x12, x6, x2\n"
            "orr x9, x9, x12\n"
            "dc cisw, x9\n"
            "subs x8, x8, #1\n"
            "b.ge 3b\n"
            "subs x6, x6, #1\n"
            "b.ge 2b\n"
            "4: add x10, x10, #1\n"
            "b 1b\n"
            "5: dsb sy\n"
            "msr csselr_el1, xzr\n"
            "mrs x0, sctlr_el2\n"
            "mov x1, #0x1005\n" /* I, C, M */
            "bic x0, x0, x1\n"
            "msr sctlr_el2, x0\n"
            "isb\n"
            "tlbi alle2\n"
            "ic iallu\n"
            "dsb sy\n"
            "isb\n"
            "mov x0, xzr\n"
            "mov x1, xzr\n"
            "mov x2, xzr\n"
            "mov x3, xzr\n"
            "br x20\n");
}

/* Written back to memory: `leave` switches the caches off, and its own code is read past them then. */
static void clean(uint64_t from, uint64_t size) {
    for (uint64_t at = from & ~63ull; at < from + size; at += 64)
        __asm__ volatile("dc civac, %0" : : "r"(at));
    __asm__ volatile("dsb sy");
}

static Status failed(SystemTable *system, const uint16_t *what) {
    system->out->output(system->out, u"Malum: ");
    system->out->output(system->out, what);
    system->out->output(system->out, u"\r\n");
    system->boot->stall(5000000);
    return 1ull << 63 | 14; /* EFI_NOT_FOUND: the firmware tries the next one */
}

Status efi_main(Handle self, SystemTable *system) {
    BootServices *boot = system->boot;
    LoadedImage *loaded;
    FileSystem *files;
    File *root, *file;
    uint64_t image = 0, size = MOST, level;

    __asm__("mrs %0, currentel" : "=r"(level));
    if (level != 8) return failed(system, u"the firmware does not run at EL2");
    if (boot->handle_protocol(self, &kLoadedImage, (void **)&loaded) ||
        boot->handle_protocol(loaded->device, &kFileSystem, (void **)&files) ||
        files->open_volume(files, &root))
        return failed(system, u"no file system");
    if (root->open(root, &file, u"\\malum-uboot2.img", READ, 0))
        return failed(system, u"no malum-uboot2.img");
    if (boot->allocate_pages(ANY_PAGES, LOADER_CODE, MOST / PAGE, &image))
        return failed(system, u"no memory");
    if (file->read(file, &size, (void *)image) || size < 64 || size == MOST ||
        *(uint32_t *)(image + 56) != 0x644d5241)
        return failed(system, u"malum-uboot2.img is not an arm64 image");
    if (image < UBOOT_END && image + MOST > UBOOT) return failed(system, u"the memory of U-Boot is in use");
    system->out->output(system->out, u"Malum: starting U-Boot\r\n");
    for (int tries = 0;; tries++) { /* the map may change while it is asked for */
        uint64_t bytes = sizeof map, key, each;
        uint32_t version;
        if (boot->memory_map(&bytes, map, &key, &each, &version)) return failed(system, u"no memory map");
        if (!boot->exit_boot_services(self, key)) break;
        if (tries == 8) return failed(system, u"the firmware does not let go");
    }
    clean(image, MOST);
    clean((uint64_t)leave, PAGE);
    leave(image);
}
