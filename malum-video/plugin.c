/* VideoToolbox's decoder of the RK3588: a plug-in for /Library/Video/Plug-Ins, which macOS loads into VTDecoderXPCService and
 * prefers to its own decoders, as its rating in Info.plist is higher. H.264, HEVC and VP9, 4:2:0, with 8 bits and HEVC with 10. What it
 * does not take goes to macOS's software.
 *
 * MPP gives the pictures in the order they come in (MPP_DEC_SET_IMMEDIATE_OUT), as VideoToolbox wants them. They are copied from its
 * buffers into those of the session: MPP needs them for later pictures, and 10 bits have to be put into 16.
 *
 * SPDX-License-Identifier: MIT */
#include <arm_neon.h>
#include <os/log.h>
#include <pthread.h>
#include <string.h>

#include "mpp_log.h"
#include "mpp_malum.h"
#include "rk_mpi.h"
#include "vt_decoder_spi.h"

enum { WAITING = 16, AHEAD = 4 }; /* AHEAD: pictures that are decoded while the next are handed in */

struct waiting {
    VTVideoDecoderFrame frame;
    uint64_t number; /* 0: free */
};
struct decoder {
    VTVideoDecoderSession session;
    CMVideoCodecType codec;
    CMVideoDimensions size;
    MppCtx ctx;
    MppApi *mpi;
    MppBufferGroup group;
    CFDataRef sets; /* parameter sets, with start codes */
    int length_bytes, ten, full_range, attributes_set, sets_sent, stop;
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

/* The parameter sets of avcC or hvcC, and how long the lengths are; false if it is not one of the formats the decoder has. */
static bool parameter_sets(struct decoder *d, CMVideoFormatDescriptionRef format) {
    size_t count = 0;
    int length = 0;
    CFMutableDataRef sets = CFDataCreateMutable(NULL, 0);
    const bool avc = d->codec == kCMVideoCodecType_H264;
    for (size_t i = 0; i == 0 || i < count; i++) {
        const uint8_t *set = NULL;
        size_t size = 0;
        const OSStatus got =
            avc ? CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, i, &set, &size, &count, &length)
                : CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(format, i, &set, &size, &count, &length);
        if (got || !set) break;
        CFDataAppendBytes(sets, kStart, sizeof kStart);
        CFDataAppendBytes(sets, set, (CFIndex)size);
    }
    d->sets = sets;
    d->length_bytes = length;
    if (count == 0 || CFDataGetLength(sets) == 0) return false;
    if (avc) {
        /* profile_idc of the avcC: up to High, 8 bits, 4:2:0 */
        CFDataRef box = atom(format, CFSTR("avcC"));
        const uint8_t profile = box && CFDataGetLength(box) > 3 ? CFDataGetBytePtr(box)[1] : 0;
        return profile == 66 || profile == 77 || profile == 88 || profile == 100;
    }
    CFDataRef box = atom(format, CFSTR("hvcC"));
    if (!box || CFDataGetLength(box) < 23) return false;
    const uint8_t *b = CFDataGetBytePtr(box);
    const int chroma = b[16] & 3, luma_bits = 8 + (b[17] & 7), chroma_bits = 8 + (b[18] & 7);
    d->ten = luma_bits == 10;
    return chroma == 1 && luma_bits == chroma_bits && (luma_bits == 8 || luma_bits == 10);
}

/* One picture with start codes in place of its lengths, behind the parameter sets if the decoder does not have them yet; NULL if the
 * lengths make no sense. For VP9 it is what it is. */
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

static bool copy_picture(struct decoder *d, MppFrame frame, CVPixelBufferRef to) {
    MppBuffer buffer = mpp_frame_get_buffer(frame);
    const size_t stride = mpp_frame_get_hor_stride(frame), rows = mpp_frame_get_ver_stride(frame);
    const size_t x = mpp_frame_get_offset_x(frame), y = mpp_frame_get_offset_y(frame);
    const size_t w = MIN(mpp_frame_get_width(frame), CVPixelBufferGetWidth(to)),
                 h = MIN(mpp_frame_get_height(frame), CVPixelBufferGetHeight(to));
    const int ten = (mpp_frame_get_fmt(frame) & MPP_FRAME_FMT_MASK) == MPP_FMT_YUV420SP_10BIT;
    if ((!ten && (mpp_frame_get_fmt(frame) & MPP_FRAME_FMT_MASK) != MPP_FMT_YUV420SP) || ten != d->ten)
        return false;
    mpp_buffer_sync_ro_begin(buffer);
    const uint8_t *from = mpp_buffer_get_ptr(buffer);
    if (!from || CVPixelBufferLockBaseAddress(to, 0)) return false;
    for (size_t plane = 0; plane < 2; plane++) {
        const uint8_t *in = from + stride * (plane ? rows + y / 2 : y) + (ten ? x * 10 / 8 : x);
        uint8_t *out = CVPixelBufferGetBaseAddressOfPlane(to, plane);
        const size_t step = CVPixelBufferGetBytesPerRowOfPlane(to, plane), n = (w + 1) & ~(size_t)1;
        for (size_t row = 0; row < (plane ? (h + 1) / 2 : h); row++, in += stride, out += step)
            if (ten)
                unpack_ten((uint16_t *)(void *)out, in, n);
            else
                memcpy(out, in, plane ? n : w);
    }
    CVPixelBufferUnlockBaseAddress(to, 0);
    return true;
}

static CVPixelBufferPoolRef pool_of(struct decoder *d) {
    if (!d->attributes_set) {
        const int32_t format = d->ten ? (d->full_range ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
                                                       : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
                                      : (d->full_range ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                                                       : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
        CFNumberRef numbers[3] = {CFNumberCreate(NULL, kCFNumberSInt32Type, &format),
                                  CFNumberCreate(NULL, kCFNumberSInt32Type, &d->size.width),
                                  CFNumberCreate(NULL, kCFNumberSInt32Type, &d->size.height)};
        CFDictionaryRef none = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                  &kCFTypeDictionaryValueCallBacks);
        const void *keys[] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey,
                              kCVPixelBufferHeightKey, kCVPixelBufferIOSurfacePropertiesKey};
        const void *values[] = {numbers[0], numbers[1], numbers[2], none};
        CFDictionaryRef attributes = CFDictionaryCreate(NULL, keys, values, 4, &kCFTypeDictionaryKeyCallBacks,
                                                        &kCFTypeDictionaryValueCallBacks);
        const OSStatus set = VTDecoderSessionSetPixelBufferAttributes(d->session, attributes);
        CFRelease(attributes);
        CFRelease(none);
        for (int i = 0; i < 3; i++)
            CFRelease(numbers[i]);
        if (set) os_log_error(logger(), "pixel buffer attributes: %d", (int)set);
        d->attributes_set = 1;
    }
    return VTDecoderSessionGetPixelBufferPool(d->session);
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
        d->mpi->control(d->ctx, MPP_DEC_SET_EXT_BUF_GROUP, d->group);
        d->mpi->control(d->ctx, MPP_DEC_SET_INFO_CHANGE_READY, NULL);
        return;
    }
    const uint64_t number = (uint64_t)mpp_frame_get_pts(frame);
    CVPixelBufferRef picture = NULL;
    OSStatus status = noErr;
    if (number <= d->emitted || !mpp_frame_get_buffer(frame)) return;
    CVPixelBufferPoolRef pool = pool_of(d);
    if (!pool || CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &picture))
        status = kVTAllocationFailedErr;
    else if (!copy_picture(d, frame, picture))
        status = kVTVideoDecoderMalfunctionErr;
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
        if (b && (b[6] >> 4) != 8) return kVTVideoDecoderUnsupportedDataFormatErr;
        if (b) d->full_range = b[6] & 1;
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
    const bool same = parameter_sets(&other, format) && other.length_bytes == d->length_bytes && d->sets &&
                      CFEqual(other.sets, d->sets);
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
    d->group = NULL;
    if (d->sets) CFRelease(d->sets);
    d->sets = NULL;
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
