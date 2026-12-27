/* Decodes a film with AVFoundation, and so with whatever decoder macOS chooses, and prints a CRC-32 of each picture as NV12 or P010.
 * vttest FILE       vttest -q FILE: only how long it took       vttest -w FILE: paints over each picture after its checksum. In a film
 * whose pictures do not refer to each other (ffmpeg -g 1) none of that may show up in a later one.
 *
 * SPDX-License-Identifier: MIT */
#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include <zlib.h>

int main(int argc, char **argv) {
    @autoreleasepool {
        const BOOL quiet = argc == 3 && !strcmp(argv[1], "-q"), paint = argc == 3 && !strcmp(argv[1], "-w");
        if (argc != 2 + (quiet || paint)) return fprintf(stderr, "vttest [-q | -w] FILE\n"), 2;
        VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_VP9); /* as browsers do */
        AVURLAsset *asset = [AVURLAsset assetWithURL:[NSURL fileURLWithPath:@(argv[argc - 1])]];
        AVAssetTrack *track = [asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
        if (!track) return printf("FAIL no video\n"), 1;
        CMFormatDescriptionRef format = (__bridge CMFormatDescriptionRef)track.formatDescriptions.firstObject;
        VTDecompressionSessionRef probe = NULL;
        if (VTDecompressionSessionCreate(NULL, format, NULL, NULL, NULL, &probe) == noErr) {
            CFTypeRef hardware = NULL;
            VTSessionCopyProperty(probe, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
                                  NULL, &hardware);
            fprintf(stderr, "hardware decoder: %s\n", hardware == kCFBooleanTrue ? "yes" : "no");
            VTDecompressionSessionInvalidate(probe);
        }
        NSError *error = nil;
        AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:asset error:&error];
        AVAssetReaderTrackOutput *output = [AVAssetReaderTrackOutput
            assetReaderTrackOutputWithTrack:track
                             outputSettings:@{
                                 (id)kCVPixelBufferPixelFormatTypeKey : @[
                                     @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                                     @(kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
                                 ]
                             }];
        output.alwaysCopiesSampleData = NO;
        [reader addOutput:output];
        if (![reader startReading]) return printf("FAIL %s\n", reader.error.description.UTF8String), 1;
        const CFTimeInterval began = CFAbsoluteTimeGetCurrent();
        unsigned n = 0;
        for (;;)
            @autoreleasepool {
                CMSampleBufferRef sample = [output copyNextSampleBuffer];
                if (!sample) break;
                CVPixelBufferRef p = CMSampleBufferGetImageBuffer(sample);
                if (p && !quiet) {
                    const size_t w = CVPixelBufferGetWidth(p), h = CVPixelBufferGetHeight(p);
                    const size_t each =
                        CVPixelBufferGetPixelFormatType(p) == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
                            ? 2
                            : 1;
                    uLong c = 0;
                    CVPixelBufferLockBaseAddress(p, kCVPixelBufferLock_ReadOnly);
                    for (int plane = 0; plane < 2; plane++)
                        for (size_t y = 0; y < (plane ? h / 2 : h); y++)
                            c = crc32(c,
                                      (Bytef *)CVPixelBufferGetBaseAddressOfPlane(p, plane) +
                                          y * CVPixelBufferGetBytesPerRowOfPlane(p, plane),
                                      (uInt)(w * each));
                    CVPixelBufferUnlockBaseAddress(p, kCVPixelBufferLock_ReadOnly);
                    printf("%u %08lx\n", n, c);
                    if (paint && !CVPixelBufferLockBaseAddress(p, 0)) {
                        for (size_t plane = 0; plane < 2; plane++)
                            memset(CVPixelBufferGetBaseAddressOfPlane(p, plane), 0xaa,
                                   CVPixelBufferGetBytesPerRowOfPlane(p, plane) *
                                       CVPixelBufferGetHeightOfPlane(p, plane));
                        CVPixelBufferUnlockBaseAddress(p, 0);
                    }
                }
                n += p != NULL;
                CFRelease(sample);
            }
        const double s = CFAbsoluteTimeGetCurrent() - began;
        fprintf(stderr, "%u pictures, %.2f s, %.1f a second%s\n", n, s, n / s,
                reader.status == AVAssetReaderStatusFailed ? ", FAILED" : "");
        if (reader.error) fprintf(stderr, "%s\n", reader.error.description.UTF8String);
        return reader.status == AVAssetReaderStatusFailed || !n;
    }
}
