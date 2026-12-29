// SPDX-License-Identifier: MIT
//
// The sound's part of HDMI TX0 of the RK3588. The picture is somebody else's, and stays as it is.
//
// Sources: [R1], [R2] Rockchip RK3588 TRM Part 1 and Part 2, V1.0. The pages are those printed at the foot of the page.
// [S] is given by the task. Q<n> is a point of QUESTIONS.md: the manual leaves it open.
#pragma once

#include <stdint.h>

namespace malum::hdmi_sound {

namespace detail {

constexpr uint32_t vo1_con3 = 0x00c; /* of VO1_GRF, [R1] p. 789 */

constexpr uint32_t part_reset = 0x040;     /* GLOBAL_SWRESET_REQUEST, [R2] pp. 2652-2655 */
constexpr uint32_t part_off = 0x044;       /* GLOBAL_SWDISABLE, [R2] pp. 2655-2657 */
constexpr uint32_t input_config = 0x820;   /* AUDIO_INTERFACE_CONFIG0, [R2] pp. 2676-2678 */
constexpr uint32_t input_control = 0x82c;  /* AUDIO_INTERFACE_CONTROL0, [R2] p. 2679 */
constexpr uint32_t packet_order = 0xa9c;   /* PKTSCHED_PKT_CONFIG1, [R2] pp. 2709-2710 */
constexpr uint32_t packet_once = 0xaa4;    /* PKTSCHED_PKT_CONFIG3, [R2] pp. 2713-2715 */
constexpr uint32_t packet_on = 0xaa8;      /* PKTSCHED_PKT_EN, [R2] pp. 2715-2718 */
constexpr uint32_t infoframe = 0xc20;      /* PKT_AUDI_CONTENTS0 to 7, [R2] pp. 2733-2734 */
constexpr uint32_t sample_control = 0xe20; /* AUDPKT_CONTROL0, [R2] pp. 2752-2753 */
constexpr uint32_t clock_n = 0xe40;        /* AUDPKT_ACR_CONTROL0, [R2] p. 2754 */
constexpr uint32_t clock_cts = 0xe44;      /* AUDPKT_ACR_CONTROL1, [R2] pp. 2754-2755 */
constexpr uint32_t clock_status = 0xe4c;   /* AUDPKT_ACR_STATUS0, [R2] p. 2755 */
constexpr uint32_t stream_status = 0xe60;  /* AUDPKT_CHSTATUS_OVR0 to 8, [R2] pp. 2755-2756 */
constexpr uint32_t validity = 0xf24;       /* AUDPKT_VBIT_OVR0, [R2] p. 2628 */

constexpr uint32_t sound_path =
    1u << 10; /* AVP_DATAPATH_PACKET_AUDIO in both registers: [R2] p. 2653 and p. 2656 */

/* Bits of PKTSCHED_PKT_EN */
constexpr uint32_t clock_packets = 1u << 1;      /* ACR, [R2] p. 2717 */
constexpr uint32_t sample_packets = 1u << 2;     /* AUDS, [R2] p. 2717 */
constexpr uint32_t metadata_packets = 1u << 8;   /* AMD, [R2] p. 2717 */
constexpr uint32_t infoframe_packets = 1u << 15; /* AUDI, [R2] p. 2716 */

struct Rate {
    uint32_t n;    /* [S] */
    uint32_t code; /* the rate in the channel's status, IEC 60958-3, byte 3, bits 3:0 */
};
/* n is 0 for a rate that we cannot do */
constexpr Rate rate_for(uint32_t hz) {
    switch (hz) {
    case 32000:
        return {4096, 0x3};
    case 44100:
        return {6272, 0x0};
    case 48000:
        return {6144, 0x2};
    default:
        return {0, 0};
    }
}

/* Changes only these bits. It reads the register, so not for one with bits that are WO: 0x040 and 0x82C here. A read of 0x82C
 * was a bus error on the board. */
template <class Registers>
void change(Registers &regs, uint32_t offset, uint32_t bits, uint32_t value) noexcept {
    regs.wr32(offset, (regs.rd32(offset) & ~bits) | value);
}

/* The Audio InfoFrame, CTA-861 [S]: type 0x84, version 1, length 10. Of its ten bytes only the first says anything: bits 2:0,
 * the channels less one. All others are 0, "see the stream", and the fourth is 0 for front left and front right. */
constexpr uint32_t infoframe_type = 0x84, infoframe_version = 1, infoframe_length = 10,
                   infoframe_channels = 2 - 1;
/* All bytes together, with the type and this one, give 0 */
constexpr uint32_t infoframe_sum =
    (0x100 - (infoframe_type + infoframe_version + infoframe_length + infoframe_channels)) & 0xff;

template <class Registers> void write_infoframe(Registers &hdmi) noexcept {
    /* Bits 7:0 are reserved: the transmitter puts the type there itself. [R2] p. 2733 */
    change(hdmi, infoframe, 0x00ffff00, infoframe_length << 16 | infoframe_version << 8);
    hdmi.wr32(infoframe + 4, infoframe_channels << 8 |
                                 infoframe_sum); /* {PB3, PB2, PB1, PB0}, PB0 is the sum: [R2] p. 2733 */
    for (uint32_t at = 8; at < 0x20; at += 4)    /* PB4 to PB27: [R2] pp. 2733-2734 */
        hdmi.wr32(infoframe + at, 0);
}

/* The channel's status, IEC 60958-3 for consumers [S]. */
template <class Registers> void write_stream_status(Registers &hdmi, uint32_t rate_code) noexcept {
    constexpr uint32_t byte_0 = 1u << 2;           /* for consumers, linear PCM, no copyright claimed */
    constexpr uint32_t byte_4 = 1u << 0 | 5u << 1; /* up to 24 bits, and all 24 of them */
    change(hdmi, stream_status, 0xffff, byte_0);   /* bytes 0 and 1: [R2] p. 2755 */
    hdmi.wr32(stream_status + 0x04, rate_code | byte_4 << 8); /* bytes 3 to 6: [R2] p. 2755 */
    for (uint32_t at = 0x08; at <= 0x14; at += 4)             /* bytes 7 to 22: [R2] pp. 2755-2756 */
        hdmi.wr32(stream_status + at, 0);
    change(hdmi, stream_status + 0x18, 0xff, 0); /* byte 23: [R2] p. 2756 */
    /* Byte 2 of channels 1 to 4 and 5 to 8: the channel's number, 1 is left and 2 is right, in the upper four bits as
     * in the standard. [R2] p. 2756; Q9 */
    hdmi.wr32(stream_status + 0x1c, 0x10 | 0x20 << 8);
    hdmi.wr32(stream_status + 0x20, 0);
}

} // namespace detail

/* The transmitter takes what I2S5 sends, for this rate and samples of 24 bits, and tells the monitor. The picture goes on
 * undisturbed. Null, or what is wrong. `vo1_grf` begins at 0xFD5A8000.
 * I2S5 has its clock already (`prepare`), and does not send yet: the sources are off in step 1 of [R2] p. 2927 and come on in
 * step 9, which is `run` of the sound controller. */
template <class Registers, class Env>
const char *on(Registers &hdmi, Registers &vo1_grf, uint32_t rate_hz, Env &env) noexcept {
    using namespace detail;
    const Rate rate = rate_for(rate_hz);
    if (!rate.n) return "HDMI sound: only 32, 44.1 and 48 kHz";

    /* I2S5 is led to HDMI TX0; the upper half says which bit changes: [R1] p. 789, p. 1547 */
    vo1_grf.wr32(vo1_con3, 1u << (13 + 16) | 1u << 13);

    /* From here on the numbers are the steps of [R2] pp. 2927-2928. */
    change(hdmi, input_config, 0xfu << 4, 0); /* 1: no line of I2S comes in, [R2] p. 2678 */
    change(hdmi, part_off, sound_path, 0);    /* 2: [R2] p. 2656 */
    hdmi.wr32(part_reset,
              sound_path); /* 3: goes back to 0 by itself; no other part is touched, [R2] p. 2653 */
    env.delay(50);         /* the manual gives no time and no sign that it is over: Q10 */
    change(hdmi, packet_on, sample_packets | clock_packets | infoframe_packets | metadata_packets, 0); /* 4 */

    /* 5: the input, [R2] pp. 2677-2678 and p. 2926 */
    change(hdmi, input_config,
           1u << 27 | 7u << 24       /* the format is ordinary samples: [R2] p. 2677 */
               | 1u << 13 | 1u << 12 /* I2S5 sends samples and no B, P, C, U, V bits: [R2] pp. 2677-2678 */
               | 0xfu << 4 | 1u << 2 | 3u << 0,
           1u << 4         /* line 0 of I2S, two channels: [R2] p. 2678, p. 2926 */
               | 1u << 2   /* the FIFO begins anew if it overflows: [R2] p. 2678, p. 2927 */
               | 1u << 0); /* I2S: [R2] p. 2678 */
    /* The FIFO is empty: [R2] p. 2679, p. 2927. Only written: the bit is WO, and the board answers a read with a bus error. */
    hdmi.wr32(input_control, 1u << 0);

    /* 6: N; CTS is worked out by the transmitter and always sent: [R2] pp. 2754-2755 */
    change(hdmi, clock_n, 1u << 25 | 1u << 24 | 0xfffff, rate.n);
    change(hdmi, clock_cts, ~(3u << 2), 0); /* no offset, no CTS of ours */
    write_stream_status(hdmi, rate.code);
    hdmi.wr32(
        validity,
        0); /* the samples are good: 0 in IEC 60958. The register is only in the list, [R2] p. 2628: Q11 */
    change(hdmi, sample_control,
           1u << 20 | 1u << 16 | 1u << 12 | 1u << 9 | 1u << 5 | 1u << 3 | 1u << 1 | 1u << 0,
           1u << 12        /* the transmitter works out the parity, which I2S does not bring: [R2] p. 2752 */
               | 1u << 3   /* validity and ... */
               | 1u << 0); /* ... status from the registers, which have to be written before: [R2] p. 2753 */
    write_infoframe(hdmi);
    change(hdmi, packet_once, 1u << 15, 0); /* the InfoFrame again and again: [R2] p. 2714 */
    /* The InfoFrame goes before the first sample, and does not wait for the next picture. No Audio Metadata is sent, so the
     * samples must not wait for it: [R2] p. 2710; Q12 */
    change(hdmi, packet_order, 1u << 11 | 1u << 10 | 1u << 9, 1u << 11 | 1u << 9);

    if ((hdmi.rd32(clock_n) & 0xfffff) != rate.n)
        return "HDMI sound: the transmitter does not keep what is written to it";

    change(hdmi, packet_on, 0, clock_packets | infoframe_packets); /* 7 */
    change(hdmi, packet_on, 0, sample_packets);                    /* 8 */
    return nullptr;
}

/* No more samples; the clock's packets go on, so that the monitor need not find it again */
template <class Registers> void mute(Registers &hdmi) noexcept {
    detail::change(hdmi, detail::packet_on, detail::sample_packets, 0); /* [R2] p. 2717 */
}

/* The number CTS that the transmitter has worked out from what arrives. It is right only if the sound's clock is. */
template <class Registers> uint32_t measured_cts(Registers &hdmi) noexcept {
    return hdmi.rd32(detail::clock_status) & 0xfffff; /* [R2] p. 2755 */
}

} // namespace malum::hdmi_sound
