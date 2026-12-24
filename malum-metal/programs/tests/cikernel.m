/* cikernel: Core Image kernels made of source text, on the GPU.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <CoreImage/CoreImage.h>
#import <Metal/Metal.h>
int main(int n, char **v) {
    @autoreleasepool {
        NSString *one = @"kernel vec4 k(sampler s, float a, __color c){ vec2 d=samplerCoord(s); return "
                        @"sample(s,d+vec2(a,0.0))*c; }",
                 *two = @"kernel vec4 k(sampler s, float a){ return sample(s,samplerCoord(s))*a; }\nkernel "
                        @"vec4 m(sampler s){ return sample(s,samplerCoord(s)).bgra; }";
        for (NSString *t in @[ two, one ]) {
            NSArray *k = [CIKernel kernelsWithString:t];
            printf("%lu kernels\n", k.count);
            for (CIKernel *x in k)
                printf("  %s\n", x.name.UTF8String);
        }
        CIKernel *k = [CIKernel kernelWithString:one];
        uint8_t p[64 * 64 * 4];
        for (int i = 0; i < 64 * 64; i++) {
            p[i * 4] = i % 64 * 4;
            p[i * 4 + 1] = i / 64 * 4;
            p[i * 4 + 2] = 9;
            p[i * 4 + 3] = 255;
        }
        CGColorSpaceRef s = CGColorSpaceCreateDeviceRGB();
        CIImage *im = [CIImage imageWithBitmapData:[NSData dataWithBytes:p length:sizeof p]
                                       bytesPerRow:256
                                              size:CGSizeMake(64, 64)
                                            format:kCIFormatRGBA8
                                        colorSpace:nil];
        CIImage *o = [k applyWithExtent:im.extent
                            roiCallback:^(int i, CGRect r) {
                              return CGRectInset(r, -8, -8);
                            }
                              arguments:@[ im, @4, [CIColor colorWithRed:1 green:.5 blue:1] ]];
        uint8_t q[64 * 64 * 4] = {0};
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        CIContext *c = d ? [CIContext contextWithMTLDevice:d
                                                   options:@{kCIContextWorkingColorSpace : [NSNull null]}]
                         : [CIContext contextWithOptions:@{kCIContextWorkingColorSpace : [NSNull null]}];
        [c render:o toBitmap:q rowBytes:256 bounds:im.extent format:kCIFormatRGBA8 colorSpace:nil];
        uint8_t *x = q + (20 * 64 + 20) * 4;
        printf("%s %d %d %d %d\n", abs(x[0] - 96) < 3 && abs(x[1] - 40) < 3 ? "all good" : "FAIL", x[0], x[1],
               x[2], x[3]);
    }
    return 0;
}
