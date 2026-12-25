/* tiles: tile functions between the draws of a pass.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct A{float4 c[[color(0)]];float2 n[[color(1)]];};\n"
     "struct O{float4 p[[position]];}; vertex O v(uint i[[vertex_id]],constant float4&r[[buffer(0)]]){ O o; "
     "o.p=float4(float2(i&1?r.z:r.x,i&2?r.w:r.y),0,1); return o; }\n"
     /* the first draw: every pixel says where it is */
     "fragment A place(O i[[stage_in]]){ A a; a.c=float4(i.p.xy/64,0.25,1); a.n=float2(i.p.x*2,i.p.y); "
     "return a; }\n"
     /* a thread for each pixel: takes from both attachments, a buffer and its own place */
     "kernel void each(imageblock<A> b,ushort2 p[[thread_position_in_threadgroup]],uint2 "
     "g[[thread_position_in_grid]],constant float&k[[buffer(0)]]){ "
     "A a=b.read(p); a.c=float4(a.c.x*k,a.n.y/64,float(g.x&1),a.c.z); a.n=a.n.yx+1; b.write(a,p); }\n"
     /* one thread for the whole tile, which looks at every pixel twice: how bright is the brightest? */
     "kernel void whole(imageblock<A> b,uint2 t[[threadgroup_position_in_grid]]){ float most=0; "
     "for(ushort y=0;y<b.get_height();y++) for(ushort x=0;x<b.get_width();x++) "
     "most=max(most,b.read(ushort2(x,y)).c.x); "
     "for(ushort y=0;y<b.get_height();y++) for(ushort x=0;x<b.get_width();x++){ A a; "
     "a.c=float4(most,float2(t)/8,1); a.n=float2(b.get_width(),b.get_height()); b.write(a,ushort2(x,y)); } "
     "}\n"
     /* what the tile function left, read by the next draw */
     "fragment A after(O i[[stage_in]],A a){ a.c.z=1-a.c.z; return a; }";
enum { WIDTH = 50, HEIGHT = 37 };
static int bad;
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> l = [d newLibraryWithSource:src options:nil error:&e];
        if (!l) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;
        id<MTLRenderPipelineState> draw[2], tile[2];
        for (int i = 0; i < 2; i++) {
            MTLRenderPipelineDescriptor *p = [MTLRenderPipelineDescriptor new];
            p.vertexFunction = [l newFunctionWithName:@"v"];
            p.fragmentFunction = [l newFunctionWithName:i ? @"after" : @"place"];
            p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
            p.colorAttachments[1].pixelFormat = MTLPixelFormatRG16Float;
            MTLTileRenderPipelineDescriptor *t = [MTLTileRenderPipelineDescriptor new];
            t.tileFunction = [l newFunctionWithName:i ? @"whole" : @"each"];
            t.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
            t.colorAttachments[1].pixelFormat = MTLPixelFormatRG16Float;
            t.threadgroupSizeMatchesTileSize = i == 0;
            draw[i] = [d newRenderPipelineStateWithDescriptor:p error:&e];
            if (!draw[i]) return printf("FAIL draw: %s\n", e.localizedDescription.UTF8String), 1;
            tile[i] = [d newRenderPipelineStateWithTileDescriptor:t options:0 reflection:nil error:&e];
            if (!tile[i]) return printf("FAIL tile function: %s\n", e.localizedDescription.UTF8String), 1;
        }
        /* a whole texture, and a level of a slice; tiles of the driver's size and of 32 by 16 */
        for (int kind = 0; kind < 4; kind++) {
            const int level = kind & 1, slice = level ? 2 : 0;
            id<MTLTexture> t[2];
            for (int i = 0; i < 2; i++) {
                MTLTextureDescriptor *td = [MTLTextureDescriptor
                    texture2DDescriptorWithPixelFormat:i ? MTLPixelFormatRG16Float : MTLPixelFormatRGBA8Unorm
                                                 width:WIDTH << level
                                                height:HEIGHT << level
                                             mipmapped:NO];
                td.mipmapLevelCount = 1 + level;
                if (level) td.textureType = MTLTextureType2DArray, td.arrayLength = 3;
                td.usage = MTLTextureUsageRenderTarget;
                t[i] = [d newTextureWithDescriptor:td];
            }
            for (int which = 0; which < 2; which++) {
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
                for (int i = 0; i < 2; i++) {
                    rp.colorAttachments[i].texture = t[i];
                    rp.colorAttachments[i].level = level;
                    rp.colorAttachments[i].slice = slice;
                    rp.colorAttachments[i].loadAction = MTLLoadActionClear;
                    rp.colorAttachments[i].storeAction = MTLStoreActionStore;
                }
                if (kind >= 2) rp.tileWidth = 32, rp.tileHeight = 16;
                id<MTLCommandBuffer> c = [q commandBuffer];
                id<MTLRenderCommandEncoder> r = [c renderCommandEncoderWithDescriptor:rp];
                const int tw = (int)r.tileWidth, th = (int)r.tileHeight;
                const float all[4] = {-1, 1, 1, -1}, left[4] = {-1, 1, 0, -1}, k = 0.5;
                [r setRenderPipelineState:draw[0]];
                [r setVertexBytes:all length:16 atIndex:0];
                [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                [r setRenderPipelineState:tile[which]];
                [r setTileBytes:&k length:4 atIndex:0];
                [r dispatchThreadsPerTile:which ? MTLSizeMake(1, 1, 1) : MTLSizeMake(tw, th, 1)];
                /* the left half of the picture is drawn over once more */
                [r setRenderPipelineState:draw[1]];
                [r setVertexBytes:left length:16 atIndex:0];
                [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
                [r endEncoding];
                [c commit];
                [c waitUntilCompleted];
                static uint8_t px[HEIGHT][WIDTH][4];
                static __fp16 nx[HEIGHT][WIDTH][2];
                [t[0] getBytes:px
                      bytesPerRow:sizeof(px[0])
                    bytesPerImage:0
                       fromRegion:MTLRegionMake2D(0, 0, WIDTH, HEIGHT)
                      mipmapLevel:level
                            slice:slice];
                [t[1] getBytes:nx
                      bytesPerRow:sizeof(nx[0])
                    bytesPerImage:0
                       fromRegion:MTLRegionMake2D(0, 0, WIDTH, HEIGHT)
                      mipmapLevel:level
                            slice:slice];
                int wrong = 0;
                for (int y = 0; y < HEIGHT; y++)
                    for (int x = 0; x < WIDTH; x++) {
                        const float fx = x + 0.5f, fy = y + 0.5f;
                        float want[4], n[2];
                        if (which) {
                            const float most = MIN((x / tw + 1) * tw, WIDTH) - 0.5f;
                            memcpy(want, (float[]){most / 64, x / tw / 8.f, y / th / 8.f, 1}, sizeof(want));
                            n[0] = tw, n[1] = th;
                        } else {
                            memcpy(want, (float[]){fx / 64 * k, fy / 64, x & 1, 0.25f}, sizeof(want));
                            n[0] = fy + 1, n[1] = fx * 2 + 1;
                        }
                        if (x < WIDTH / 2) want[2] = 1 - want[2];
                        BOOL ok = nx[y][x][0] == n[0] && nx[y][x][1] == n[1];
                        for (int i = 0; i < 4; i++)
                            ok = ok && fabsf(px[y][x][i] - want[i] * 255) <= 1.51f;
                        if (!ok && wrong++ < 2)
                            printf("     %d,%d: %d %d %d %d, %g %g; not %.0f %.0f %.0f %.0f, %g %g\n", x, y,
                                   px[y][x][0], px[y][x][1], px[y][x][2], px[y][x][3], nx[y][x][0],
                                   nx[y][x][1], want[0] * 255, want[1] * 255, want[2] * 255, want[3] * 255,
                                   n[0], n[1]);
                    }
                printf("%s %s, tiles of %d by %d, %s: %d wrong\n", wrong ? "FAIL" : "ok  ",
                       which ? "a thread for each tile" : "a thread for each pixel", tw, th,
                       level ? "in a level of a slice" : "in a whole texture", wrong);
                bad += wrong != 0;
            }
        }
    }
    printf(bad ? "%d BAD\n" : "all good\n", bad);
    return bad != 0;
}
