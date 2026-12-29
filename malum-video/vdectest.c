/* Decodes a raw stream (Annex B; for VP9 and AV1 an IVF file) with MPP and prints the CRC-32 of each picture as I420 or P010, as
 *   ffmpeg -i FILE -f framecrc -     does not, but   ffmpeg -i FILE -pix_fmt nv12 -f rawvideo   can be compared with -o.
 * vdectest [-o OUT] h264|hevc|vp9|av1 FILE
 *
 * SPDX-License-Identifier: MIT */
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mpp_malum.h"
#include "rk_mpi.h"

static uint32_t crc(uint32_t c, const uint8_t *p, size_t n) {
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t x = i;
            for (int k = 0; k < 8; k++)
                x = x & 1 ? x >> 1 ^ 0xedb88320u : x >> 1;
            table[i] = x;
        }
    for (c = ~c; n--; p++)
        c = table[(c ^ *p) & 0xff] ^ c >> 8;
    return ~c;
}

int main(int argc, char **argv) {
    FILE *out = NULL;
    if (argc > 2 && !strcmp(argv[1], "-o")) {
        out = fopen(argv[2], "wb");
        argc -= 2, argv += 2;
    }
    if (argc != 3) return fprintf(stderr, "vdectest [-o OUT] h264|hevc|vp9|av1 FILE\n"), 2;
    const MppCodingType coding = !strcmp(argv[1], "h264")   ? MPP_VIDEO_CodingAVC
                                 : !strcmp(argv[1], "hevc") ? MPP_VIDEO_CodingHEVC
                                 : !strcmp(argv[1], "av1")  ? MPP_VIDEO_CodingAV1
                                                            : MPP_VIDEO_CodingVP9;
    const int ivf = coding == MPP_VIDEO_CodingVP9 || coding == MPP_VIDEO_CodingAV1;
    FILE *in = fopen(argv[2], "rb");
    if (!in) return perror(argv[2]), 1;
    fseek(in, 0, SEEK_END);
    const size_t size = (size_t)ftell(in);
    rewind(in);
    uint8_t *stream = malloc(size);
    if (fread(stream, 1, size, in) != size) return 1;
    if (!malum_video_start()) return printf("FAIL no decoder\n"), 1;
    MppCtx ctx;
    MppApi *mpi;
    if (mpp_create(&ctx, &mpi)) return printf("FAIL mpp_create\n"), 1;
    RK_U32 split = !ivf;
    mpi->control(ctx, MPP_DEC_SET_PARSER_SPLIT_MODE, &split);
    if (mpp_init(ctx, MPP_CTX_DEC, coding)) return printf("FAIL mpp_init\n"), 1;
    MppBufferGroup group = NULL;
    if (mpp_buffer_group_get_internal(&group, MPP_BUFFER_TYPE_DRM | MPP_BUFFER_FLAGS_CACHABLE))
        return printf("FAIL group\n"), 1;
    size_t at = ivf ? 32 : 0, pictures = 0, bad = 0;
    int ended = 0, idle = 0;
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    const uint64_t began = mach_absolute_time();
    while (idle < 2000) {
        int moved = 0;
        if (!ended) {
            size_t n = ivf && at + 12 <= size ? *(uint32_t *)(stream + at) : 65536, skip = 0;
            if (ivf) skip = 12;
            if (at + skip + n > size) n = at + skip < size ? size - at - skip : 0;
            MppPacket packet;
            mpp_packet_init(&packet, stream + at + skip, n);
            if (at + skip + n >= size) mpp_packet_set_eos(packet);
            if (mpi->decode_put_packet(ctx, packet) == MPP_OK) {
                at += skip + n, moved = 1;
                ended = at >= size;
            }
            mpp_packet_deinit(&packet);
        }
        MppFrame frame = NULL;
        while (mpi->decode_get_frame(ctx, &frame) == MPP_OK && frame) {
            moved = 1;
            const int last = mpp_frame_get_eos(frame);
            if (mpp_frame_get_info_change(frame)) {
                printf("%ux%u, rows of %u, %u of them, format %d\n", mpp_frame_get_width(frame),
                       mpp_frame_get_height(frame), mpp_frame_get_hor_stride(frame),
                       mpp_frame_get_ver_stride(frame), mpp_frame_get_fmt(frame));
                mpi->control(ctx, MPP_DEC_SET_EXT_BUF_GROUP, group);
                mpi->control(ctx, MPP_DEC_SET_INFO_CHANGE_READY, NULL);
            } else if (mpp_frame_get_buffer(frame)) {
                const uint32_t w = mpp_frame_get_width(frame), h = mpp_frame_get_height(frame);
                const uint32_t stride = mpp_frame_get_hor_stride(frame),
                               rows = mpp_frame_get_ver_stride(frame);
                const uint8_t *p = mpp_buffer_get_ptr(mpp_frame_get_buffer(frame));
                uint32_t c = 0;
                mpp_buffer_sync_ro_begin(mpp_frame_get_buffer(frame));
                const uint32_t bytes = mpp_frame_get_fmt(frame) == MPP_FMT_YUV420SP ? w
                                       : coding == MPP_VIDEO_CodingAV1              ? w * 2
                                                                                    : w * 10 / 8;
                for (uint32_t y = 0; y < h + h / 2; y++) {
                    const uint8_t *row = p + (size_t)stride * (y < h ? y : rows + y - h);
                    c = crc(c, row, bytes);
                    if (out) fwrite(row, 1, bytes, out);
                }
                const int wrong = mpp_frame_get_errinfo(frame) || mpp_frame_get_discard(frame);
                bad += wrong;
                printf("%zu %08x%s\n", pictures++, c, wrong ? " with errors" : "");
            }
            mpp_frame_deinit(&frame);
            frame = NULL;
            if (last) idle = 100000;
        }
        if (moved)
            idle = idle >= 100000 ? idle : 0;
        else
            idle++, usleep(1000);
    }
    const double s = (double)(mach_absolute_time() - began) * base.numer / base.denom / 1e9;
    fprintf(stderr, "%zu pictures, %zu with errors, %.2f s, %.1f a second\n", pictures, bad, s,
            (double)pictures / s);
    mpi->reset(ctx);
    mpp_destroy(ctx);
    mpp_buffer_group_put(group);
    if (out) fclose(out);
    return bad || !pictures;
}
