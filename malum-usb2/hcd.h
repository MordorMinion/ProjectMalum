/* A USB 2 host controller, driven by a program that has its registers and some memory that the controller reaches. EHCI
 * (ehci.c) has the devices with 480 Mbit/s, and slower ones behind a hub; OHCI (ohci.c), its companion, has slower ones that
 * are plugged into the port itself (port.c). Nothing here knows macOS: malum_usb2d.m does, tests/ runs it on QEMU's
 * controllers.
 *
 * Everything runs on one thread. A pipe has one transfer at a time. The data goes through a buffer of the pipe, as programs'
 * memory is out of the controllers' reach.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MALUM_USB2_HCD_H
#define MALUM_USB2_HCD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Memory for the controller, uncached or write-combined: where it is here, and where the controller sees it */
struct hcd_memory {
    uint8_t *va;
    uint32_t pa, size;
    uint32_t used[1024]; /* a bit for each 256 bytes of 8 MiB */
};
#define HCD_UNIT 256u
bool hcd_memory_init(struct hcd_memory *memory, void *va, uint32_t pa, uint32_t size);
/* Cleared, and aligned to its size, 4 KiB at most; null: none left */
void *hcd_alloc(struct hcd_memory *memory, uint32_t size);
void hcd_free(struct hcd_memory *memory, void *va, uint32_t size);
static inline uint32_t hcd_pa(const struct hcd_memory *memory, const volatile void *va) {
    return memory->pa + (uint32_t)((const volatile uint8_t *)va - memory->va);
}
/* What was written before is in the controller's reach before what is written after. */
static inline void hcd_barrier(void) {
#ifdef __aarch64__
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
}

enum hcd_speed { HCD_FULL, HCD_LOW, HCD_HIGH };                          /* as EHCI numbers them */
enum hcd_type { HCD_CONTROL, HCD_ISOCHRONOUS, HCD_BULK, HCD_INTERRUPT }; /* as descriptors number them */
enum hcd_stage { HCD_SETUP, HCD_OUT, HCD_IN, HCD_STATUS_OUT, HCD_STATUS_IN };
enum hcd_status { HCD_OK, HCD_STALL, HCD_ERROR, HCD_BABBLE };

struct hcd_config {
    uint8_t address, endpoint, type, speed;
    bool in;
    uint16_t max_packet;   /* without the bits for more of them in a microframe */
    uint8_t mult;          /* those: 1 to 3 */
    uint8_t interval;      /* bInterval */
    uint8_t hub, hub_port; /* of the high speed hub that a slower device is behind, else 0 */
};

struct hcd;
struct hcd_pipe;
typedef void (*hcd_done)(void *context, enum hcd_status status, uint32_t length);

struct hcd_ops {
    bool (*open)(struct hcd_pipe *pipe);
    void (*close)(struct hcd_pipe *pipe);
    /* The next `size` bytes of the pipe's buffer */
    void (*start)(struct hcd_pipe *pipe, enum hcd_stage stage, uint32_t size);
    /* Take what was started back. Returns how much of it was done. */
    uint32_t (*stop)(struct hcd_pipe *pipe);
    /* Is it done? */
    bool (*poll)(struct hcd_pipe *pipe, enum hcd_status *status, uint32_t *length);
    void (*clear)(struct hcd_pipe *pipe, bool toggle); /* after a halt */
    void (*update)(struct hcd_pipe *pipe);             /* its config has changed */
    void (*finish)(struct hcd *hcd);                   /* before pipes are polled; may be null */
    uint32_t (*frame)(struct hcd *hcd);                /* its counter: 11 bits or more */
};

struct hcd_pipe {
    struct hcd *hcd;
    struct hcd_pipe *next;
    struct hcd_config config;
    /* the transfer */
    bool active;
    enum hcd_stage stage;
    uint8_t *data;
    uint32_t length, done, chunk;
    hcd_done call;
    void *context;
    /* the controller's part */
    uint8_t *buffer;
    uint32_t buffer_pa, buffer_size;
    void *head, *item[17];
    uint32_t items, first, level, phase, chunk_items;
    bool linked;
};

struct hcd {
    const struct hcd_ops *ops;
    volatile uint8_t *regs;
    volatile uint32_t *op; /* EHCI: the operational registers */
    struct hcd_memory *memory;
    struct hcd_pipe *pipes;
    void *periodic; /* the table of frames */
    void *node[63]; /* its tree: 32 lists for each 32nd frame, 16 for each 16th, ... one for all */
    void *async, *control_list, *bulk_list, *inactive;
    uint64_t frame;
    uint8_t load[32]; /* pipes by frame */
};

/* Both start a controller whose clocks and PHY are on, with no transfers. */
bool ehci_start(struct hcd *hcd, volatile uint8_t *regs, struct hcd_memory *memory);
bool ohci_start(struct hcd *hcd, volatile uint8_t *regs, struct hcd_memory *memory);

struct hcd_pipe *hcd_open(struct hcd *hcd, const struct hcd_config *config);
void hcd_close(struct hcd_pipe *pipe);
/* `data` stays the caller's until `call`. For OUT it is read, for IN written before that. */
void hcd_submit(struct hcd_pipe *pipe, enum hcd_stage stage, void *data, uint32_t length, hcd_done call,
                void *context);
/* Without a call. Returns the length that was done. */
uint32_t hcd_cancel(struct hcd_pipe *pipe);
void hcd_clear(struct hcd_pipe *pipe, bool toggle);
void hcd_update(struct hcd_pipe *pipe, const struct hcd_config *config);
/* Looks after all transfers. Returns how many are under way. */
unsigned hcd_poll(struct hcd *hcd);
/* Milliseconds since the start; call it at least once a second */
uint64_t hcd_frame(struct hcd *hcd);

/* What ehci.c and ohci.c share: where in the tree of 63 lists a pipe belongs that is due every `frames`. The least busy phase. */
void hcd_place(struct hcd *hcd, struct hcd_pipe *pipe, uint32_t frames);
static inline uint32_t hcd_node(uint32_t level,
                                uint32_t phase) { /* level 5: every 32nd frame ... 0: every frame */
    return (1u << level) - 1u + phase;
}
void hcd_delay_us(uint32_t us); /* the caller's program has it */

#endif
