/* VideoToolbox's decoder of the RK3588: a plug-in for /Library/Video/Plug-Ins, which macOS loads into VTDecoderXPCService and
 * prefers to its own decoders, as its rating in Info.plist is higher. H.264, HEVC, VP9 and AV1, 4:2:0, with 8 and 10 bits. What it
 * does not take goes to macOS's software.
 *
 * MPP gives the pictures in the order they come in (MPP_DEC_SET_IMMEDIATE_OUT), as VideoToolbox wants them. The decoder writes them
 * straight into the session's pixel buffers, and refers to them for later pictures while programs already show them. AV1 has a decoder of its
 * own, which writes 10 bits as macOS wants them. Those of the other, which have to be put into 16, and a layout that CoreVideo does not have, they are copied from MPP's buffers.
 *
 * SPDX-License-Identifier: MIT */
#include <IOSurface/IOSurfaceRef.h>
#include <arm_neon.h>
#include <os/log.h>
#include <pthread.h>
#include <string.h>

#include "mpp_log.h"
#include "mpp_malum.h"
#include "rk_mpi.h"
#include "vt_decoder_spi.h"

enum { WAITING = 16, AHEAD = 4 };  /* AHEAD: pictures that are decoded while the next are handed in */
enum { SURFACES = 40, SPARE = 3 }; /* H.264 and HEVC refer to 16 pictures at most; programs hold some more */

struct waiting {
    VTVideoDecoderFrame frame;
    uint64_t number; /* 0: free */
};
/* A surface of the session's pool that the decoder knows. It stays so when the pool uses it again. */
struct surface {
    IOSurfaceID id;
    int handle;               /* 0: free */
    uint32_t seed;            /* counts who has locked it for writing; as it was when the caches were clean */
    CVPixelBufferRef picture; /* while MPP may write to it or refer to it */
    uint64_t used;
};
struct decoder {
    VTVideoDecoderSession session;
    CMVideoCodecType codec;
    CMVideoDimensions size; /* in the format description */
    CVPixelBufferPoolRef
        other; /* for pictures of another size, `other_size`: VP9 and AV1 may have them on the way */
    CMVideoDimensions other_size;
    MppCtx ctx;
    MppApi *mpi;
    MppBufferGroup group;    /* MPP's own buffers */
    MppBufferGroup surfaces; /* the session's */
    struct surface surface[SURFACES];
    size_t stride, rows, bytes; /* a picture as the decoder writes it; bytes: what MPP asks for */
    uint64_t supplied;
    int direct;
    CFDataRef sets; /* parameter sets, with start codes */
    int wide;       /* the decoder writes 10 bits as 16 */
    int length_bytes, ten, full_range, attributes_set, sets_sent, stop, cannot_unpack;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    struct waiting waiting[WAITING];
    uint64_t number, handed_in, emitted;
};

static os_log_t logger(void) {
    static os_log_t log;
    if (!log) log = os_log_create("org.malum.video", "decoder");
    return log;
}
static struct decoder *of(VTVideoDecoderRef object) {
    return CMBaseObjectGetDerivedStorage((CMBaseObjectRef)object);
}

/* ---- from the container's form to Annex B ---- */

static const uint8_t kStart[4] = {0, 0, 0, 1};

static CFDataRef atom(CMVideoFormatDescriptionRef format, CFStringRef name) {
    CFDictionaryRef atoms = CMFormatDescriptionGetExtension(
        format, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    CFTypeRef data =
        atoms && CFGetTypeID(atoms) == CFDictionaryGetTypeID() ? CFDictionaryGetValue(atoms, name) : NULL;
    if (data && CFGetTypeID(data) == CFArrayGetTypeID() && CFArrayGetCount(data) > 0)
        data = CFArrayGetValueAtIndex(data, 0);
    return data && CFGetTypeID(data) == CFDataGetTypeID() ? data : NULL;
}

/* An unsigned Exp-Golomb number of H.264, from bit `*at` on; ~0u if it does not end before `bits` */
static unsigned golomb(const uint8_t *from, size_t bits, size_t *at) {
    unsigned zeros = 0, value = 0;
    while (*at < bits && !(from[*at / 8] >> (7 - *at % 8) & 1))
        (*at)++, zeros++;
    if (zeros > 16 || *at + zeros >= bits) return ~0u;
    for (unsigned i = 0; i <= zeros; i++, (*at)++)
        value = value << 1 | (from[*at / 8] >> (7 - *at % 8) & 1);
    return value - 1;
}

/* What an H.264 sequence parameter set says: 8 or 10 bits for 4:2:0, 0 for all that the decoder does not have */
static int bits_of_h264(const uint8_t *set, size_t size) {
    if (size < 5 || (set[0] & 31) != 7) return 0;
    const uint8_t profile = set[1];
    if (profile == 66 || profile == 77 || profile == 88) return 8;
    if (profile != 100 && profile != 110) return 0;
    size_t at = 32;
    (void)golomb(set, size * 8, &at); /* its number */
    const unsigned chroma = golomb(set, size * 8, &at), luma_bits = golomb(set, size * 8, &at),
                   chroma_bits = golomb(set, size * 8, &at);
    return chroma == 1 && luma_bits == chroma_bits && (luma_bits == 0 || luma_bits == 2) ? 8 + (int)luma_bits
                                                                                         : 0;
}

/* The parameter sets of avcC or hvcC, and how long the lengths are; false if it is not one of the formats the decoder has. */
static bool parameter_sets(struct decoder *d, CMVideoFormatDescriptionRef format) {
    size_t count = 0;
    int length = 0, bits = 0;
    CFMutableDataRef sets = CFDataCreateMutable(NULL, 0);
    const bool avc = d->codec == kCMVideoCodecType_H264;
    for (size_t i = 0; i == 0 || i < count; i++) {
        const uint8_t *set = NULL;
        size_t size = 0;
        const OSStatus got =
            avc ? CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, i, &set, &size, &count, &length)
                : CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(format, i, &set, &size, &count, &length);
        if (got || !set) break;
        if (avc && i == 0) bits = bits_of_h264(set, size);
        CFDataAppendBytes(sets, kStart, sizeof kStart);
        CFDataAppendBytes(sets, set, (CFIndex)size);
    }
    d->sets = sets;
    d->length_bytes = length;
    if (count == 0 || CFDataGetLength(sets) == 0) return false;
    if (avc) {
        d->ten = bits == 10;
        return bits != 0;
    }
    CFDataRef box = atom(format, CFSTR("hvcC"));
    if (!box || CFDataGetLength(box) < 23) return false;
    const uint8_t *b = CFDataGetBytePtr(box);
    const int chroma = b[16] & 3, luma_bits = 8 + (b[17] & 7), chroma_bits = 8 + (b[18] & 7);
    d->ten = luma_bits == 10;
    return chroma == 1 && luma_bits == chroma_bits && (luma_bits == 8 || luma_bits == 10);
}

/* av1C: what the stream is, and its first units (AV1 in ISO base media files, 2.3.3) */
static bool av1_header(struct decoder *d, CMVideoFormatDescriptionRef format) {
    enum { HEAD = 4 };
    CFDataRef box = atom(format, CFSTR("av1C"));
    const CFIndex size = box ? CFDataGetLength(box) : 0;
    const uint8_t *b = size >= HEAD ? CFDataGetBytePtr(box) : NULL;
    if (!b || b[0] != 0x81) return false;
    d->sets = CFDataCreate(NULL, b + HEAD, size - HEAD);
    d->ten = b[2] >> 6 & 1;
    d->wide = d->ten;
    /* profile 0; not 12 bits, not without colour, and half the chroma in both directions */
    return b[1] >> 5 == 0 && (b[2] & 0x3c) == 0x0c;
}

/* One picture with start codes in place of its lengths, behind the parameter sets if the decoder does not have them yet; NULL if the
 * lengths make no sense. For VP9 and AV1 it is what it is. */
static uint8_t *annex_b(struct decoder *d, CMSampleBufferRef sample, size_t *size) {
    CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
    const size_t in = block ? CMBlockBufferGetDataLength(block) : 0;
    const size_t head = d->sets && !d->sets_sent ? (size_t)CFDataGetLength(d->sets) : 0;
    const size_t room =
        head + in + (d->length_bytes && d->length_bytes < 4 ? in * (4 - (size_t)d->length_bytes) : 0);
    uint8_t *out = in ? malloc(room) : NULL;
    if (!out) return NULL;
    if (head) memcpy(out, CFDataGetBytePtr(d->sets), head);
    if (!d->length_bytes || d->length_bytes == 4) {
        if (CMBlockBufferCopyDataBytes(block, 0, in, out + head)) goto bad;
        for (size_t at = head; d->length_bytes && at < head + in;) {
            const size_t left = head + in - at;
            if (left < 4) goto bad;
            const size_t n =
                (size_t)out[at] << 24 | (size_t)out[at + 1] << 16 | (size_t)out[at + 2] << 8 | out[at + 3];
            if (n > left - 4) goto bad;
            memcpy(out + at, kStart, sizeof kStart);
            at += 4 + n;
        }
        *size = head + in;
        return out;
    }
    size_t to = head;
    for (size_t at = 0; at < in;) {
        uint8_t length[4];
        size_t n = 0;
        if (in - at < (size_t)d->length_bytes ||
            CMBlockBufferCopyDataBytes(block, at, (size_t)d->length_bytes, length))
            goto bad;
        for (int i = 0; i < d->length_bytes; i++)
            n = n << 8 | length[i];
        at += (size_t)d->length_bytes;
        if (n > in - at || to + 4 + n > room) goto bad;
        memcpy(out + to, kStart, sizeof kStart);
        if (n && CMBlockBufferCopyDataBytes(block, at, n, out + to + 4)) goto bad;
        at += n, to += 4 + n;
    }
    *size = to;
    return out;
bad:
    free(out);
    return NULL;
}

/* ---- the pictures ---- */

/* Ten bits each, one behind the other, to the upper ten of 16. `n` is even. */
static void unpack_ten(uint16_t *to, const uint8_t *from, size_t n) {
    static const uint8_t kPlace[16] = {0, 1, 1, 2, 2, 3, 3, 4, 5, 6, 6, 7, 7, 8, 8, 9};
    static const int16_t kShift[8] = {6, 4, 2, 0, 6, 4, 2, 0};
    const uint8x16_t place = vld1q_u8(kPlace);
    const int16x8_t shift = vld1q_s16(kShift);
    size_t i = 0;
    for (; i + 16 <= n; i += 8, from += 10) /* reads six bytes more than it uses: not at the end of a row */
        vst1q_u16(to + i, vandq_u16(vshlq_u16(vreinterpretq_u16_u8(vqtbl1q_u8(vld1q_u8(from), place)), shift),
                                    vdupq_n_u16(0xffc0)));
    for (size_t bit = 0; i < n; i++, bit += 10)
        to[i] = (uint16_t)((from[bit / 8] | from[bit / 8 + 1] << 8) >> bit % 8 << 6);
}

/* `from`: the memory of the frame's buffer */
static bool copy_picture(const struct decoder *d, MppFrame frame, const uint8_t *from, CVPixelBufferRef to) {
    const size_t stride = mpp_frame_get_hor_stride(frame), rows = mpp_frame_get_ver_stride(frame);
    const size_t x = mpp_frame_get_offset_x(frame), y = mpp_frame_get_offset_y(frame);
    const size_t w = MIN(mpp_frame_get_width(frame), CVPixelBufferGetWidth(to)),
                 h = MIN(mpp_frame_get_height(frame), CVPixelBufferGetHeight(to));
    const int ten = (mpp_frame_get_fmt(frame) & MPP_FRAME_FMT_MASK) == MPP_FMT_YUV420SP_10BIT;
    if ((!ten && (mpp_frame_get_fmt(frame) & MPP_FRAME_FMT_MASK) != MPP_FMT_YUV420SP) || ten != d->ten)
        return false;
    if (!from || CVPixelBufferLockBaseAddress(to, 0)) return false;
    for (size_t plane = 0; plane < 2; plane++) {
        const uint8_t *in = from + stride * (plane ? rows + y / 2 : y) +
                            (d->wide ? x * 2
                             : ten   ? x * 10 / 8
                                     : x);
        uint8_t *out = CVPixelBufferGetBaseAddressOfPlane(to, plane);
        const size_t step = CVPixelBufferGetBytesPerRowOfPlane(to, plane), n = (w + 1) & ~(size_t)1;
        for (size_t row = 0; row < (plane ? (h + 1) / 2 : h); row++, in += stride, out += step)
            if (d->wide)
                memcpy(out, in, n * 2);
            else if (ten)
                unpack_ten((uint16_t *)(void *)out, in, n);
            else
                memcpy(out, in, plane ? n : w);
    }
    CVPixelBufferUnlockBaseAddress(to, 0);
    return true;
}

/* What the pictures are to be like. `right`, `below`: room beside and below them */
static CFDictionaryRef copy_attributes(const struct decoder *d, CMVideoDimensions size, int32_t right,
                                       int32_t below) {
    enum { NUMBERS = 5 };
    const int32_t format = d->ten ? (d->full_range ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
                                                   : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
                                  : (d->full_range ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                                                   : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    const int32_t *const values_of[NUMBERS] = {&format, &size.width, &size.height, &right, &below};
    CFNumberRef numbers[NUMBERS];
    for (int i = 0; i < NUMBERS; i++)
        numbers[i] = CFNumberCreate(NULL, kCFNumberSInt32Type, values_of[i]);
    CFDictionaryRef none = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                              &kCFTypeDictionaryValueCallBacks);
    const void *keys[] = {kCVPixelBufferPixelFormatTypeKey,
                          kCVPixelBufferWidthKey,
                          kCVPixelBufferHeightKey,
                          kCVPixelBufferExtendedPixelsRightKey,
                          kCVPixelBufferExtendedPixelsBottomKey,
                          kCVPixelBufferIOSurfacePropertiesKey};
    const void *values[] = {numbers[0], numbers[1], numbers[2], numbers[3], numbers[4], none};
    CFDictionaryRef attributes = CFDictionaryCreate(
        NULL, keys, values, NUMBERS + 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFRelease(none);
    for (int i = 0; i < NUMBERS; i++)
        CFRelease(numbers[i]);
    return attributes;
}

static CVPixelBufferPoolRef pool_of(struct decoder *d) {
    if (!d->attributes_set) {
        /* The room makes CoreVideo's layout the decoder's (choose_layout()). */
        const int32_t right = d->direct ? (int32_t)(d->wide ? d->stride / 2 : d->stride) - d->size.width : 0;
        const int32_t below = d->direct ? (int32_t)d->rows - d->size.height : 0;
        CFDictionaryRef attributes = copy_attributes(d, d->size, right, below);
        const OSStatus set = VTDecoderSessionSetPixelBufferAttributes(d->session, attributes);
        CFRelease(attributes);
        if (set) os_log_error(logger(), "pixel buffer attributes: %d", (int)set);
        d->attributes_set = 1;
    }
    return VTDecoderSessionGetPixelBufferPool(d->session);
}

/* Has the stream changed its size on the way? */
static bool other_size(const struct decoder *d, MppFrame frame) {
    return (d->codec == kCMVideoCodecType_VP9 || d->codec == kCMVideoCodecType_AV1) &&
           (mpp_frame_get_width(frame) != (RK_U32)d->size.width ||
            mpp_frame_get_height(frame) != (RK_U32)d->size.height);
}

/* The session's pool stays as it is, as the decoder may write straight into its pictures. */
static CVPixelBufferPoolRef pool_for(struct decoder *d, MppFrame frame) {
    if (!other_size(d, frame)) return pool_of(d);
    const CMVideoDimensions size = {(int32_t)mpp_frame_get_width(frame),
                                    (int32_t)mpp_frame_get_height(frame)};
    if (!d->other || d->other_size.width != size.width || d->other_size.height != size.height) {
        if (d->other) CVPixelBufferPoolRelease(d->other);
        d->other = NULL;
        CFDictionaryRef attributes = copy_attributes(d, size, 0, 0);
        if (CVPixelBufferPoolCreate(NULL, NULL, attributes, &d->other)) d->other = NULL;
        CFRelease(attributes);
        d->other_size = size;
    }
    return d->other;
}

/* ---- straight into the session's pixel buffers ---- */

/* The decoder does not see the processor's caches, nor they its writes. The lock without "read-only" also counts the surface's seed up,
 * by which WindowServer knows a new picture. */
static bool clean_caches(CVPixelBufferRef picture, size_t bytes) {
    if (CVPixelBufferLockBaseAddress(picture, 0)) return false;
    const uintptr_t begin = (uintptr_t)CVPixelBufferGetBaseAddressOfPlane(picture, 0);
    for (uintptr_t line = begin & ~(uintptr_t)63; line < begin + bytes; line += 64)
        __asm__ volatile("dc civac, %0" : : "r"(line) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    CVPixelBufferUnlockBaseAddress(picture, 0);
    return true;
}

/* The luma's place in the surface, or -1: not as the decoder writes it, rows of `stride` bytes with the chroma right behind them */
static int64_t place_of(const struct decoder *d, CVPixelBufferRef picture) {
    IOSurfaceRef surface = CVPixelBufferGetIOSurface(picture);
    if (!surface || IOSurfaceGetPlaneCount(surface) != 2 ||
        IOSurfaceGetBytesPerRowOfPlane(surface, 0) != d->stride ||
        IOSurfaceGetBytesPerRowOfPlane(surface, 1) != d->stride)
        return -1;
    const uintptr_t base = (uintptr_t)IOSurfaceGetBaseAddress(surface);
    const uintptr_t luma = (uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface, 0);
    const uintptr_t chroma = (uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface, 1);
    const size_t end = luma - base + d->stride * d->rows * 3 / 2;
    return luma >= base && (luma - base) % 16 == 0 && chroma == luma + d->stride * d->rows &&
                   end <= IOSurfaceGetAllocSize(surface)
               ? (int64_t)(luma - base)
               : -1;
}

/* MPP has no reference to the picture any more: the pool may give it out again when no program has one either. */
static void given_up(void *arg) {
    struct surface *s = arg;
    CVPixelBufferRef picture = __atomic_exchange_n(&s->picture, NULL, __ATOMIC_ACQ_REL);
    if (picture) CFRelease(picture);
}

/* `picture` as a buffer of the decoder; takes over the caller's reference if it succeeds. */
static bool lend(struct decoder *d, CVPixelBufferRef picture) {
    const int64_t place = place_of(d, picture);
    if (place < 0) return false;
    IOSurfaceRef surface = CVPixelBufferGetIOSurface(picture);
    const IOSurfaceID id = IOSurfaceGetID(surface);
    struct surface *s = NULL;
    for (int i = 0; i < SURFACES; i++) {
        struct surface *const it = &d->surface[i];
        if (__atomic_load_n(&it->picture, __ATOMIC_ACQUIRE)) continue;
        if (it->handle && it->id == id) {
            s = it;
            break;
        }
        if (!s || it->used < s->used) s = it;
    }
    if (!s) return false;
    if (!s->handle || s->id != id) {
        if (s->handle) malum_video_release(s->handle);
        const int handle = malum_video_import(id, (uint32_t)place, d->stride * d->rows * 3 / 2, given_up, s);
        s->handle = handle > 0 ? handle : 0; /* the kernel has cleaned the caches */
        s->id = id;
        if (!s->handle) return false;
    } else if (IOSurfaceGetSeed(surface) != s->seed && !clean_caches(picture, d->stride * d->rows * 3 / 2)) {
        return false; /* A program has written to it: that must not land on the next picture. */
    }
    s->seed = IOSurfaceGetSeed(surface);
    s->used = ++d->supplied;
    __atomic_store_n(&s->picture, picture, __ATOMIC_RELEASE);
    /* MPP wants more than 4:2:0 takes, for formats that do not come here. If the decoder used it, its IOMMU would say so. */
    MppBufferInfo info = {.type = MPP_BUFFER_TYPE_EXT_DMA, .size = d->bytes, .fd = s->handle};
    if (mpp_buffer_commit(d->surfaces, &info) == MPP_OK) return true;
    s->picture = NULL;
    return false;
}

/* MPP always has some to write the next pictures to. */
static bool supply(struct decoder *d) {
    while (mpp_buffer_group_unused(d->surfaces) < SPARE) {
        CVPixelBufferPoolRef pool = pool_of(d);
        CVPixelBufferRef picture = NULL;
        if (!pool || CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &picture)) return false;
        if (!lend(d, picture)) {
            CFRelease(picture);
            return false;
        }
    }
    return true;
}

/* At the start of the stream, and when its size changes: MPP says how it wants its buffers, and waits for them. */
static void choose_layout(struct decoder *d, MppFrame frame) {
    const bool first = !d->stride;
    d->stride = mpp_frame_get_hor_stride(frame);
    d->rows = mpp_frame_get_ver_stride(frame);
    d->bytes = mpp_frame_get_buf_size(frame);
    if (d->codec == kCMVideoCodecType_AV1)
        d->full_range = mpp_frame_get_color_range(frame) == MPP_FRAME_RANGE_JPEG;
    d->direct = first && d->ten == d->wide &&
                (mpp_frame_get_fmt(frame) & MPP_FRAME_FMT_MASK) ==
                    (d->ten ? MPP_FMT_YUV420SP_10BIT : MPP_FMT_YUV420SP) &&
                mpp_frame_get_offset_x(frame) == 0 && mpp_frame_get_offset_y(frame) == 0 &&
                mpp_frame_get_width(frame) == (RK_U32)d->size.width &&
                mpp_frame_get_height(frame) == (RK_U32)d->size.height &&
                mpp_buffer_group_get_external(&d->surfaces, MPP_BUFFER_TYPE_EXT_DMA) == MPP_OK;
    if (d->direct && !supply(d)) d->direct = 0;
    d->mpi->control(d->ctx, MPP_DEC_SET_EXT_BUF_GROUP, d->direct ? d->surfaces : d->group);
    d->mpi->control(d->ctx, MPP_DEC_SET_INFO_CHANGE_READY, NULL);
    os_log(logger(), "rows of %zu bytes, %zu of them, %{public}s", d->stride, d->rows,
           d->direct ? "straight into macOS's pictures" : "copied");
}

/* Where the decoder wrote `buffer` to, if that is not one of MPP's own; its picture is still MPP's. */
static struct surface *lent(struct decoder *d, MppBuffer buffer) {
    const int handle = d->direct ? mpp_buffer_get_fd(buffer) : 0;
    for (int i = 0; handle > 0 && i < SURFACES; i++)
        if (d->surface[i].handle == handle) return d->surface[i].picture ? &d->surface[i] : NULL;
    return NULL;
}

/* The chip's 2D engine makes 16 bits out of the 10. False: copy_picture() has to, also if this has begun. */
static bool unpack_picture(struct decoder *d, MppFrame frame, CVPixelBufferRef to) {
    IOSurfaceRef surface = CVPixelBufferGetIOSurface(to);
    if (!d->ten || d->wide || d->cannot_unpack || !surface || IOSurfaceGetPlaneCount(surface) != 2 ||
        (mpp_frame_get_fmt(frame) & MPP_FRAME_FMT_MASK) != MPP_FMT_YUV420SP_10BIT ||
        mpp_frame_get_offset_x(frame) != 0 || mpp_frame_get_offset_y(frame) != 0 ||
        mpp_frame_get_width(frame) != (RK_U32)d->size.width ||
        mpp_frame_get_height(frame) != (RK_U32)d->size.height)
        return false;
    const uintptr_t base = (uintptr_t)IOSurfaceGetBaseAddress(surface);
    const size_t step = IOSurfaceGetBytesPerRowOfPlane(surface, 0), stride = mpp_frame_get_hor_stride(frame);
    const size_t w = ((size_t)d->size.width + 3) & ~(size_t)3, h = ((size_t)d->size.height + 1) & ~(size_t)1;
    if (step != IOSurfaceGetBytesPerRowOfPlane(surface, 1) || w * 2 > step || w / 4 * 5 > stride)
        return false;
    const IOSurfaceID id = IOSurfaceGetID(surface);
    struct surface *s = NULL;
    for (int i = 0; i < SURFACES; i++) {
        struct surface *const it = &d->surface[i];
        if (it->handle && it->id == id) {
            s = it;
            break;
        }
        if (!s || it->used < s->used) s = it;
    }
    if (!s->handle || s->id != id) {
        if (s->handle) malum_video_release(s->handle);
        const int handle = malum_video_import(id, 0, IOSurfaceGetAllocSize(surface), NULL, NULL);
        s->handle = handle > 0 ? handle : 0; /* the kernel has cleaned the caches */
        s->id = id;
        if (!s->handle) return false;
        s->seed = IOSurfaceGetSeed(surface);
    }
    s->used = ++d->supplied;
    const struct malum_picture out = {.handle = s->handle,
                                      .luma = (uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface, 0) - base,
                                      .chroma = (uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface, 1) - base,
                                      .stride = step};
    const struct malum_picture in = {.handle = mpp_buffer_get_fd(mpp_frame_get_buffer(frame)),
                                     .chroma = stride * mpp_frame_get_ver_stride(frame),
                                     .stride = stride};
    const size_t bytes = out.chroma > out.luma ? out.chroma - out.luma + step * (h / 2) : 0;
    /* A program that has written to it since: that must not land on the picture later. */
    if (!bytes || (IOSurfaceGetSeed(surface) != s->seed && !clean_caches(to, bytes))) return false;
    if (!malum_video_unpack(&in, &out, w, h)) {
        d->cannot_unpack = 1;
        os_log(logger(), "the processor unpacks the pictures");
        return false;
    }
    const bool clean = clean_caches(to, bytes);
    s->seed = IOSurfaceGetSeed(surface);
    return clean;
}

/* The picture for the program, with a reference */
static OSStatus finish(struct decoder *d, MppFrame frame, CVPixelBufferRef *out) {
    MppBuffer buffer = mpp_frame_get_buffer(frame);
    struct surface *const s = lent(d, buffer);
    CVPixelBufferRef there = s ? s->picture : NULL;
    if (there && !clean_caches(there, d->stride * d->rows * 3 / 2)) return kVTVideoDecoderMalfunctionErr;
    if (there) s->seed = IOSurfaceGetSeed(CVPixelBufferGetIOSurface(there));
    if (there && !other_size(d, frame) && mpp_frame_get_offset_x(frame) == 0 &&
        mpp_frame_get_offset_y(frame) == 0) {
        mpp_buffer_set_discard(buffer); /* the program has it from now on: not for MPP's next picture */
        *out = (CVPixelBufferRef)CFRetain(there);
        return noErr;
    }
    CVPixelBufferPoolRef pool = pool_for(d, frame);
    if (!pool || CVPixelBufferPoolCreatePixelBuffer(NULL, pool, out)) return kVTAllocationFailedErr;
    if (!there && unpack_picture(d, frame, *out)) return noErr;
    if (there)
        CVPixelBufferLockBaseAddress(there, kCVPixelBufferLock_ReadOnly);
    else
        mpp_buffer_sync_ro_begin(buffer);
    const bool done = copy_picture(
        d, frame, there ? CVPixelBufferGetBaseAddressOfPlane(there, 0) : mpp_buffer_get_ptr(buffer), *out);
    if (there) CVPixelBufferUnlockBaseAddress(there, kCVPixelBufferLock_ReadOnly);
    return done ? noErr : kVTVideoDecoderMalfunctionErr;
}

/* Those before `number` got no picture: they had errors, or refer to what came before the start. */
static void emit(struct decoder *d, uint64_t number, OSStatus status, CVPixelBufferRef picture) {
    for (uint64_t n = d->emitted + 1; n <= number; n++) {
        VTVideoDecoderFrame frame = NULL;
        pthread_mutex_lock(&d->lock);
        struct waiting *w = &d->waiting[n % WAITING];
        if (w->number == n) frame = w->frame;
        pthread_mutex_unlock(&d->lock);
        if (frame) {
            const bool it = n == number && picture;
            VTDecoderSessionEmitDecodedFrame(d->session, frame, n == number ? status : 0,
                                             it ? 0 : kVTDecodeInfo_FrameDropped, it ? picture : NULL);
        }
        pthread_mutex_lock(&d->lock);
        if (w->number == n) w->number = 0;
        d->emitted = n;
        pthread_cond_broadcast(&d->changed);
        pthread_mutex_unlock(&d->lock);
    }
}

static void take(struct decoder *d, MppFrame frame) {
    if (mpp_frame_get_info_change(frame)) {
        choose_layout(d, frame);
        return;
    }
    const uint64_t number = (uint64_t)mpp_frame_get_pts(frame);
    CVPixelBufferRef picture = NULL;
    if (number <= d->emitted || !mpp_frame_get_buffer(frame)) return;
    const OSStatus status = finish(d, frame, &picture);
    emit(d, number, status, status ? NULL : picture);
    if (picture) CFRelease(picture);
}

static void *output(void *arg) {
    struct decoder *d = arg;
    pthread_setname_np("malum video");
    while (!__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE)) {
        MppFrame frame = NULL;
        if (d->mpi->decode_get_frame(d->ctx, &frame) == MPP_OK && frame) {
            take(d, frame);
            mpp_frame_deinit(&frame);
        }
        if (d->direct && !supply(d)) os_log_error(logger(), "no more pixel buffers");
    }
    return NULL;
}

/* Until no more than `most` pictures are on their way; those that do not come in time were lost. */
static void wait_for(struct decoder *d, uint64_t most) {
    pthread_mutex_lock(&d->lock);
    while (d->handed_in - d->emitted > most) {
        const uint64_t before = d->emitted;
        const struct timespec soon = {.tv_nsec = 400000000};
        if (pthread_cond_timedwait_relative_np(&d->changed, &d->lock, &soon) == ETIMEDOUT &&
            d->emitted == before) {
            const uint64_t lost = d->handed_in - most;
            pthread_mutex_unlock(&d->lock);
            os_log_error(logger(), "no picture for %llu to %llu", before + 1, lost);
            emit(d, lost, noErr, NULL);
            pthread_mutex_lock(&d->lock);
        }
    }
    pthread_mutex_unlock(&d->lock);
}

/* ---- the plug-in ---- */

static OSStatus start(VTVideoDecoderRef object, VTVideoDecoderSession session,
                      CMVideoFormatDescriptionRef format) {
    struct decoder *d = of(object);
    d->session = session;
    d->size = CMVideoFormatDescriptionGetDimensions(format);
    CFTypeRef full = CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_FullRangeVideo);
    d->full_range = full && CFGetTypeID(full) == CFBooleanGetTypeID() && CFBooleanGetValue(full);
    MppCodingType coding = MPP_VIDEO_CodingVP9;
    if (d->codec == kCMVideoCodecType_VP9) {
        CFDataRef box = atom(format, CFSTR("vpcC"));
        const uint8_t *b = box && CFDataGetLength(box) >= 8 ? CFDataGetBytePtr(box) : NULL;
        /* bits, then the chroma: 0 and 1 are 4:2:0 */
        if (b && (((b[6] >> 4) != 8 && (b[6] >> 4) != 10) || (b[6] >> 1 & 7) > 1))
            return kVTVideoDecoderUnsupportedDataFormatErr;
        d->ten = b && (b[6] >> 4) == 10;
        if (b) d->full_range = b[6] & 1;
    } else if (d->codec == kCMVideoCodecType_AV1) {
        coding = MPP_VIDEO_CodingAV1;
        if (!av1_header(d, format)) return kVTVideoDecoderUnsupportedDataFormatErr;
    } else {
        coding = d->codec == kCMVideoCodecType_H264 ? MPP_VIDEO_CodingAVC : MPP_VIDEO_CodingHEVC;
        if (!parameter_sets(d, format)) return kVTVideoDecoderUnsupportedDataFormatErr;
    }
    if (d->size.width < 64 || d->size.height < 64 || d->size.width > 8192 || d->size.height > 4352)
        return kVTVideoDecoderUnsupportedDataFormatErr;
    if (!malum_video_start()) return kVTVideoDecoderNotAvailableNowErr;
    mpp_set_log_level(MPP_LOG_ERROR);
    RK_S64 wait = 20;
    RK_U32 off = 0, on = 1;
    if (mpp_create(&d->ctx, &d->mpi)) return kVTAllocationFailedErr;
    d->mpi->control(d->ctx, MPP_DEC_SET_PARSER_SPLIT_MODE, &off);
    if (mpp_init(d->ctx, MPP_CTX_DEC, coding) ||
        mpp_buffer_group_get_internal(&d->group, MPP_BUFFER_TYPE_DRM | MPP_BUFFER_FLAGS_CACHABLE))
        return kVTVideoDecoderNotAvailableNowErr;
    d->mpi->control(d->ctx, MPP_SET_OUTPUT_TIMEOUT, &wait);
    d->mpi->control(d->ctx, MPP_DEC_SET_IMMEDIATE_OUT, &on);
    if (pthread_create(&d->thread, NULL, output, d)) return kVTAllocationFailedErr;
    os_log(logger(), "%dx%d, %d bits, format %u", d->size.width, d->size.height, d->ten ? 10 : 8,
           (unsigned)d->codec);
    return noErr;
}

static OSStatus decode(VTVideoDecoderRef object, VTVideoDecoderFrame frame, CMSampleBufferRef sample,
                       VTDecodeFrameFlags flags, VTDecodeInfoFlags *info) {
    struct decoder *d = of(object);
    size_t size = 0;
    uint8_t *data = d->thread ? annex_b(d, sample, &size) : NULL;
    if (!data) return kVTVideoDecoderBadDataErr;
    wait_for(d, AHEAD - 1);
    pthread_mutex_lock(&d->lock);
    const uint64_t number = ++d->handed_in;
    d->waiting[number % WAITING] = (struct waiting){frame, number};
    pthread_mutex_unlock(&d->lock);
    MppPacket packet;
    mpp_packet_init(&packet, data, size);
    mpp_packet_set_pts(packet, (RK_S64)number);
    MPP_RET put = MPP_NOK;
    for (int tries = 0; tries < 2000 && (put = d->mpi->decode_put_packet(d->ctx, packet)) != MPP_OK; tries++)
        usleep(500);
    mpp_packet_deinit(&packet);
    free(data);
    if (put == MPP_OK)
        d->sets_sent = 1;
    else
        emit(d, number, kVTVideoDecoderMalfunctionErr, NULL);
    if (!(flags & kVTDecodeFrame_EnableAsynchronousDecompression))
        wait_for(d, 0);
    else if (info)
        *info |= kVTDecodeInfo_Asynchronous;
    return noErr;
}

static OSStatus finish_delayed(VTVideoDecoderRef object) {
    struct decoder *d = of(object);
    if (d->thread) wait_for(d, 0);
    return noErr;
}

/* The same stream with the same parameter sets goes on. Anything else gets a new decoder. */
static Boolean can_accept(VTVideoDecoderRef object, CMVideoFormatDescriptionRef format) {
    struct decoder *d = of(object), other = {.codec = d->codec};
    const CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format);
    if (CMFormatDescriptionGetMediaSubType(format) != d->codec || size.width != d->size.width ||
        size.height != d->size.height)
        return false;
    if (d->codec == kCMVideoCodecType_VP9) return true;
    const bool same =
        (d->codec == kCMVideoCodecType_AV1 ? av1_header(&other, format) : parameter_sets(&other, format)) &&
        other.length_bytes == d->length_bytes && d->sets && CFEqual(other.sets, d->sets);
    if (other.sets) CFRelease(other.sets);
    return same;
}

static OSStatus invalidate(CMBaseObjectRef object) {
    struct decoder *d = CMBaseObjectGetDerivedStorage(object);
    if (d->thread) {
        wait_for(d, 0);
        __atomic_store_n(&d->stop, 1, __ATOMIC_RELEASE);
        pthread_join(d->thread, NULL);
        d->thread = NULL;
    }
    if (d->ctx) {
        d->mpi->reset(d->ctx);
        mpp_destroy(d->ctx);
        d->ctx = NULL;
    }
    if (d->group) mpp_buffer_group_put(d->group);
    if (d->surfaces) mpp_buffer_group_put(d->surfaces);
    d->group = d->surfaces = NULL;
    for (int i = 0; i < SURFACES; i++) {
        given_up(&d->surface[i]);
        if (d->surface[i].handle) malum_video_release(d->surface[i].handle);
        d->surface[i].handle = 0;
    }
    if (d->sets) CFRelease(d->sets);
    if (d->other) CVPixelBufferPoolRelease(d->other);
    d->sets = NULL;
    d->other = NULL;
    return noErr;
}
static void finalize(CMBaseObjectRef object) {
    struct decoder *d = CMBaseObjectGetDerivedStorage(object);
    invalidate(object);
    pthread_mutex_destroy(&d->lock);
    pthread_cond_destroy(&d->changed);
}
static CFStringRef copy_description(CMBaseObjectRef object) {
    (void)object;
    return CFSTR("Malum RK3588 video decoder");
}
static OSStatus copy_property(CMBaseObjectRef object, CFStringRef key, CFAllocatorRef allocator,
                              void *value) {
    (void)object, (void)allocator;
    if (!key || !value) return kVTParameterErr;
    if (!CFEqual(key, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder))
        return kVTPropertyNotSupportedErr;
    *(CFTypeRef *)value = CFRetain(kCFBooleanTrue);
    return noErr;
}
static OSStatus set_property(CMBaseObjectRef object, CFStringRef key, CFTypeRef value) {
    (void)object, (void)key, (void)value;
    return kVTPropertyNotSupportedErr;
}
static OSStatus copy_supported(VTVideoDecoderRef object, CFDictionaryRef *out) {
    (void)object;
    *out = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                              &kCFTypeDictionaryValueCallBacks);
    return noErr;
}

static const CMBaseClass kBase = {.version = 1,
                                  .derived_storage = sizeof(struct decoder),
                                  .invalidate = invalidate,
                                  .finalize = finalize,
                                  .copy_description = copy_description,
                                  .copy_property = copy_property,
                                  .set_property = set_property};
static const VTVideoDecoderClass kDecoder = {.version = 1,
                                             .start = start,
                                             .decode = decode,
                                             .copy_supported = copy_supported,
                                             .can_accept = can_accept,
                                             .finish_delayed = finish_delayed};
static const VTVideoDecoderVTable kTable = {{NULL, &kBase}, &kDecoder};

/* CMFactoryFunction in Info.plist */
__attribute__((visibility("default"))) OSStatus MalumVideoDecoder_CreateInstance(CMVideoCodecType codec,
                                                                                 CFAllocatorRef allocator,
                                                                                 VTVideoDecoderRef *out) {
    CMBaseObjectRef object = NULL;
    if (!out) return kVTParameterErr;
    const OSStatus made = CMDerivedObjectCreate(allocator, &kTable.base, VTVideoDecoderGetClassID(), &object);
    if (made) return made;
    struct decoder *d = CMBaseObjectGetDerivedStorage(object);
    memset(d, 0, sizeof *d);
    d->codec = codec;
    pthread_mutex_init(&d->lock, NULL);
    pthread_cond_init(&d->changed, NULL);
    *out = (VTVideoDecoderRef)object;
    return noErr;
}
