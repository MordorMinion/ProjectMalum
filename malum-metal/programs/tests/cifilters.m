/* cifilters: Core Image filters on the Metal device against its CPU renderer.
 *
 * "cifilters ref FILE" must run without a Metal device (MALUM_APP_METAL=0) and keeps the CPU's pictures; "cifilters FILE" compares
 * the GPU's with them. One process cannot do both: Core Image's "software" context uses the Metal device too when there is one.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <CoreImage/CoreImage.h>
#import <Metal/Metal.h>
static uint8_t *draw(CIContext *c, CIImage *i, CGColorSpaceRef s) {
    uint8_t *b = calloc(1, 96 * 96 * 4);
    [c render:i
          toBitmap:b
          rowBytes:96 * 4
            bounds:CGRectMake(0, 0, 96, 96)
            format:kCIFormatRGBA8
        colorSpace:s];
    return b;
}
int main(int n, char **v) {
    @autoreleasepool {
        CGColorSpaceRef s = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        int ref = n > 2 && !strcmp(v[1], "ref");
        const char *path = v[n - 1];
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        if (n < 2 || ref != (d == nil)) {
            printf("FAIL wrong mode: %s a Metal device\n", d ? "there is" : "there is no");
            return 1;
        }
        FILE *fp = fopen(path, ref ? "wb" : "rb");
        if (!fp) {
            printf("FAIL no reference\n");
            return 1;
        }
        CIContext *g = ref ? [CIContext contextWithOptions:@{
            kCIContextUseSoftwareRenderer : @YES
        }]
                           : [CIContext contextWithMTLDevice:d];
        uint8_t p[96 * 96 * 4];
        for (int y = 0; y < 96; y++)
            for (int x = 0; x < 96; x++) {
                uint8_t *q = p + (y * 96 + x) * 4;
                q[0] = x * 2.6;
                q[1] = y * 2.6;
                q[2] = (x / 12 + y / 12) & 1 ? 220 : 30;
                q[3] = 255;
            }
        CIImage *im = [CIImage imageWithBitmapData:[NSData dataWithBytes:p length:sizeof p]
                                       bytesPerRow:384
                                              size:CGSizeMake(96, 96)
                                            format:kCIFormatRGBA8
                                        colorSpace:s];
        NSArray *f = @[
            @"none",
            @"CIGaussianBlur",
            @"CIColorControls",
            @"CISepiaTone",
            @"CIBoxBlur",
            @"CIAffineTransform",
            @"CILanczosScaleTransform",
            @"CIBlendWithAlphaMask",
            @"CIPixellate",
            @"CIColorCube",
            @"CISharpenLuminance",
            @"CIMorphologyMaximum",
            @"CIAreaAverage",
            @"CIVignette",
            @"CIBloom",
            @"CIMaximumComponent",
            @"CILinearGradient",
            @"CIPerspectiveTransform",
            @"CIRoundedRectangleGenerator",
            @"CIHueAdjust",
            @"CIDissolveTransition",
            @"CISourceOverCompositing",
            @"CIMotionBlur",
            @"CITwirlDistortion"
        ];
        int bad = 0;
        for (NSString *k in f) {
            @autoreleasepool {
                CIImage *o = im;
                if ([k isEqual:@"CIAffineTransform"])
                    o = [im imageByApplyingTransform:CGAffineTransformRotate(
                                                         CGAffineTransformMakeTranslation(20, -10), .3)];
                else if ([k isEqual:@"CIBlendWithAlphaMask"])
                    o = [im imageByApplyingFilter:k
                              withInputParameters:@{
                                  @"inputMaskImage" : [im imageByApplyingFilter:@"CIGaussianBlur"],
                                  @"inputBackgroundImage" : [im imageByApplyingFilter:@"CIColorInvert"]
                              }];
                else if ([k isEqual:@"CIDissolveTransition"])
                    o = [im imageByApplyingFilter:k
                              withInputParameters:@{
                                  @"inputTargetImage" : [im imageByApplyingFilter:@"CIColorInvert"],
                                  @"inputTime" : @.4
                              }];
                else if ([k isEqual:@"CISourceOverCompositing"])
                    o = [[im imageByApplyingFilter:@"CIColorMatrix"
                               withInputParameters:@{@"inputAVector" : [CIVector vectorWithX:0 Y:0 Z:0 W:.5]}]
                        imageByCompositingOverImage:[im imageByApplyingFilter:@"CIColorInvert"]];
                else if ([k isEqual:@"CIColorCube"]) {
                    float q[8][4] = {{0, 0, 0, 1}, {0, 1, 0, 1}, {1, 0, 0, 1}, {1, 1, 0, 1},
                                     {0, 0, 1, 1}, {0, 1, 1, 1}, {1, 0, 1, 1}, {1, 1, 1, 1}};
                    o = [im imageByApplyingFilter:k
                              withInputParameters:@{
                                  @"inputCubeDimension" : @2,
                                  @"inputCubeData" : [NSData dataWithBytes:q length:sizeof q]
                              }];
                } else if ([k isEqual:@"CIAreaAverage"])
                    o = [[im imageByApplyingFilter:k
                               withInputParameters:@{@"inputExtent" : [CIVector vectorWithX:0 Y:0 Z:96 W:96]}]
                        imageByClampingToExtent];
                else if ([k isEqual:@"CIPerspectiveTransform"])
                    o = [im imageByApplyingFilter:k
                              withInputParameters:@{
                                  @"inputTopLeft" : [CIVector vectorWithX:10 Y:90],
                                  @"inputTopRight" : [CIVector vectorWithX:80 Y:70],
                                  @"inputBottomLeft" : [CIVector vectorWithX:5 Y:8],
                                  @"inputBottomRight" : [CIVector vectorWithX:92 Y:20]
                              }];
                else if ([k isEqual:@"CITwirlDistortion"])
                    o = [im imageByApplyingFilter:k
                              withInputParameters:@{
                                  @"inputCenter" : [CIVector vectorWithX:48 Y:48],
                                  @"inputRadius" : @40
                              }];
                else if ([k hasSuffix:@"Generator"] || [k hasSuffix:@"Gradient"])
                    o = [CIFilter filterWithName:k].outputImage;
                else if (![k isEqual:@"none"])
                    o = [im imageByApplyingFilter:k];
                if (!o) {
                    printf("skip %s\n", k.UTF8String);
                    continue;
                }
                o = [o imageByCroppingToRect:CGRectMake(0, 0, 96, 96)];
                if (!ref && getenv("ONLY") && ![k isEqual:@(getenv("ONLY"))]) {
                    fseek(fp, 96 * 96 * 4, SEEK_CUR);
                    continue;
                }
                if (ref) {
                    uint8_t *a = draw(g, o, s);
                    fwrite(a, 1, 96 * 96 * 4, fp);
                    free(a);
                    continue;
                }
                uint8_t *b = malloc(96 * 96 * 4);
                if (fread(b, 1, 96 * 96 * 4, fp) != 96 * 96 * 4) {
                    printf("FAIL reference too short\n");
                    return 1;
                }
                int lo = 255, hi = 0;
                for (int i = 0; i < 96 * 96 * 4; i++) {
                    if (b[i] < lo) lo = b[i];
                    if (b[i] > hi) hi = b[i];
                }
                double av = 0;
                int mx = 0, far = 0, unstable = 0;
                uint8_t *first = NULL;
                double t = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                for (int k2 = 0; k2 < 8; k2++) {
                    uint8_t *a = draw(g, o, s);
                    if (getenv("DUMP")) {
                        FILE *q = fopen(
                            [NSString stringWithFormat:@"%s/%@.%d", getenv("DUMP"), k, k2].UTF8String, "wb");
                        if (q) {
                            fwrite(a, 1, 96 * 96 * 4, q);
                            fclose(q);
                        }
                    }
                    long sum = 0;
                    int m = 0, w = 0;
                    for (int i = 0; i < 96 * 96 * 4; i++) {
                        int e = abs(a[i] - b[i]);
                        sum += e;
                        if (e > m) m = e;
                        if (e > 12) w++;
                    }
                    if (sum / (96 * 96 * 4.0) > av) av = sum / (96 * 96 * 4.0);
                    if (m > mx) mx = m;
                    if (w > far) far = w;
                    if (first) {
                        unstable += !!memcmp(first, a, 96 * 96 * 4);
                        free(a);
                    } else
                        first = a;
                }
                t = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t) / 1e6;
                free(first);
                int blank = hi == 0, ok = !blank && av < 1.5 && far < 96 * 96 * 4 / 200 && !unstable;
                bad += !ok;
                printf("%s %-28s mean %6.2f, most %3d, %5d values off by more than 12, %d of 7 repeats "
                       "differ, reference %d..%d, %.0f ms\n",
                       ok ? "ok  " : "FAIL", k.UTF8String, av, mx, far, unstable, lo, hi, t);
                fflush(stdout);
                free(b);
            }
        }
        fclose(fp);
        if (ref) {
            printf("reference written\n");
            return 0;
        }
        printf(bad ? "%d FAILED\n" : "all good\n", bad);
    }
    return 0;
}
