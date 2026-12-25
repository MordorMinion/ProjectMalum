/* mesh: object and mesh functions.
 *
 * SPDX-License-Identifier: MIT
 *
 * A picture of 8 by 8 squares of 8 pixels, each drawn by a threadgroup of a mesh function in a colour that says which. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct V{float4 p[[position]];float2 at;}; struct P{float4 c[[flat]];}; struct I{V v;P p;};\n"
     "using M=metal::mesh<V,P,4,2,topology::triangle>;\n"
     "static float4 corner(uint2 s,uint t){ return "
     "float4((float2(s)+float2(t&1,t>>1))*float2(0.25,-0.25)+float2(-1,1),0,1); }\n"
     "static void square(M m,uint2 s,float4 c){ for(uint t=0;t<4;t++){ V v; v.p=corner(s,t); "
     "v.at=float2(t&1,t>>1); "
     "m.set_vertex(t,v);} m.set_indices(0,uchar4(0,1,2,2)); m.set_index(4,1); m.set_index(5,3); P p; p.c=c; "
     "m.set_primitive(0,p); "
     "m.set_primitive(1,p); m.set_primitive_count(2); }\n"
     /* the place in the grid is the square */
     "[[mesh]] void plain(M m,uint3 g[[threadgroup_position_in_grid]],uint3 "
     "n[[threadgroups_per_grid]],constant float&b[[buffer(3)]]){ "
     "square(m,g.xy,float4(float2(g.xy)/16,float(n.x*n.y)/255,b)); }\n"
     /* threads of a threadgroup share the work, with the thread's place in the whole grid */
     "[[mesh,max_total_threads_per_threadgroup(4)]] void shared(M m,uint3 w[[thread_position_in_grid]],uint "
     "t[[thread_index_in_threadgroup]],"
     "uint3 g[[threadgroup_position_in_grid]]){ V v; v.p=corner(w.xy/uint2(4,1),t); "
     "v.at=float2(t&1,t>>1); m.set_vertex(t,v); threadgroup_barrier(mem_flags::mem_threadgroup); if(t<2){ P "
     "p; p.c=float4(float2(g.xy)/16,0,1); "
     "m.set_primitive(t,p); m.set_index(t*3,t); m.set_index(t*3+1,t+1); m.set_index(t*3+2,t+2);} if(t==0) "
     "m.set_primitive_count(2); }\n"
     /* an object threadgroup is a row; it asks for as many squares as its number, and one more */
     "struct L{float4 c;uint row;uint3 pad;};\n"
     "[[object]] void row(object_data L&l[[payload]],mesh_grid_properties g,uint3 "
     "at[[threadgroup_position_in_grid]],constant float4*c[[buffer(0)]]){ "
     "uint i=at.x+at.y*4; l.c=c[i]; l.row=i; if(i!=5) g.set_threadgroups_per_grid(uint3(i+1,1,1)); }\n"
     "[[mesh]] void inrow(M m,const object_data L&l[[payload]],uint3 g[[threadgroup_position_in_grid]],uint3 "
     "n[[threadgroups_per_grid]]){ "
     "square(m,uint2(g.x,l.row),l.c+float4(0,0,float(g.x)/16,float(n.x)/16)); }\n"
     "[[object]] void none(mesh_grid_properties g){ g.set_threadgroups_per_grid(uint3(0,1,1)); }\n"
     /* threads that do not fill the last threadgroup: how many ran */
     "[[object]] void count(object_data L&l[[payload]],mesh_grid_properties g,uint3 "
     "at[[threadgroup_position_in_grid]],uint3 s[[threads_per_threadgroup]],"
     "uint3 u[[dispatch_threads_per_threadgroup]],uint t[[thread_index_in_threadgroup]]){ if(t==0){ "
     "l.c=float4(float2(s.x,u.x)/16,0,0); l.row=at.x; g.set_threadgroups_per_grid(uint3(1,1,1)); } }\n"
     /* points and lines */
     "struct D{float4 p[[position]];float s[[point_size]];float4 c;};\n"
     "[[mesh]] void points(metal::mesh<D,void,64,64,topology::point> m,texture2d<float> "
     "t[[texture(0)]],sampler s[[sampler(0)]]){ "
     "for(uint i=0;i<64;i++){ D d; float2 u=(float2(i%8,i/8)+0.5)/8; "
     "d.p=float4(u*float2(2,-2)+float2(-1,1),0,1); d.s=8; "
     "d.c=t.sample(s,u,level(0)); m.set_vertex(i,d); m.set_index(i,i); } m.set_primitive_count(64); }\n"
     "fragment float4 fd(D i[[stage_in]]){ return i.c; }\n"
     "struct E{float4 p[[position]];float4 c;}; fragment float4 fe(E i[[stage_in]]){ return i.c; }\n"
     "[[mesh]] void lines(metal::mesh<E,void,16,8,topology::line> m){ for(uint i=0;i<16;i++){ E d; float "
     "y=1-(float(i/2)*8+0.5)/32; "
     "d.p=float4(i&1?1:-1,y,0,1); d.c=float4(1,float(i/2)/16,0,1); m.set_vertex(i,d); m.set_index(i,i);} "
     "m.set_primitive_count(8); }\n"
     /* what a primitive can have besides */
     "struct Q{bool gone[[primitive_culled]];float4 c[[flat]];}; struct W{float4 p[[position]];float "
     "d[[clip_distance]][2];}; struct J{Q q;};\n"
     "[[mesh]] void special(metal::mesh<W,Q,4,2,topology::triangle> m,uint3 "
     "g[[threadgroup_position_in_grid]]){ for(uint t=0;t<4;t++){ W w; w.p=corner(g.xy,t); "
     "w.d[0]=g.y<4?1:-1; w.d[1]=g.x<6?1:-1; m.set_vertex(t,w);} for(uint t=0;t<2;t++){ m.set_index(t*3,t); "
     "m.set_index(t*3+1,t+1); m.set_index(t*3+2,t+2); "
     "Q q; q.gone=g.x==1; q.c=float4(1,0,0,1); m.set_primitive(t,q);} m.set_primitive_count(2); }\n"
     "fragment float4 fq(J i[[stage_in]]){ return i.q.c; }\n"
     "struct R{uint layer[[render_target_array_index]];float4 c[[flat]];};\n"
     "struct X{float4 p[[position]];}; struct K{R r;};\n"
     "[[mesh]] void layers(metal::mesh<X,R,4,2,topology::triangle> m,uint3 "
     "g[[threadgroup_position_in_grid]]){ for(uint t=0;t<4;t++){ X x; x.p=corner(g.xy,t); "
     "m.set_vertex(t,x);} "
     "for(uint t=0;t<2;t++){ m.set_index(t*3,t); m.set_index(t*3+1,t+1); m.set_index(t*3+2,t+2); R r; "
     "r.layer=g.x&1; r.c=float4(0,1,0,1); m.set_primitive(t,r);} m.set_primitive_count(2); }\n"
     "fragment float4 fr(K i[[stage_in]]){ return i.r.c; }\n"
     /* one pixel for each threadgroup of a mesh so large that its memory takes several draws */
     "[[mesh]] void large(metal::mesh<V,P,256,512,topology::triangle> m,uint3 "
     "g[[threadgroup_position_in_grid]]){ for(uint t=0;t<4;t++){ V v; "
     "v.p=float4((float2(g.xy)+float2(t&1,t>>1))/32*float2(1,-1)+float2(-1,1),0,1); v.at=0; "
     "m.set_vertex(t,v);} for(uint t=0;t<2;t++){ m.set_index(t*3,t); "
     "m.set_index(t*3+1,t+1); m.set_index(t*3+2,t+2); P p; p.c=float4(float2(g.xy)/64,0,1); "
     "m.set_primitive(t,p);} m.set_primitive_count(2); }\n"
     "fragment float4 f(I i[[stage_in]]){ return i.p.c; } fragment float4 fat(I i[[stage_in]]){ return "
     "float4(i.v.at,0,1); }";
enum { SIZE = 64 };
static int bad;
static id<MTLDevice> d;
static id<MTLCommandQueue> q;
static id<MTLTexture> t;
static void expect(BOOL ok, const char *what) {
    if (ok) return;
    printf("FAIL %s\n", what);
    bad++;
}
static id<MTLLibrary> lib;
static id<MTLRenderPipelineState> make(NSString *object, NSString *mesh, NSString *fragment) {
    MTLMeshRenderPipelineDescriptor *p = [MTLMeshRenderPipelineDescriptor new];
    NSError *e = nil;
    p.objectFunction = object ? [lib newFunctionWithName:object] : nil;
    p.meshFunction = [lib newFunctionWithName:mesh];
    p.fragmentFunction = [lib newFunctionWithName:fragment];
    p.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
    id<MTLRenderPipelineState> state = [d newRenderPipelineStateWithMeshDescriptor:p
                                                                           options:0
                                                                        reflection:nil
                                                                             error:&e];
    if (!state) {
        printf("FAIL pipeline %s: %s\n", mesh.UTF8String, e.localizedDescription.UTF8String);
        bad++;
    }
    return state;
}
/* (of a wrong picture: # drawn, . empty, - missing, + too much) One pass over `target`, cleared to blue, with `draw`; then every pixel against `want`: red, green, blue and alpha times
 * 255, or NO for the clear */
static void pass(const char *what, id<MTLTexture> target, id<MTLRenderPipelineState> pipeline,
                 void (^draw)(id<MTLRenderCommandEncoder>), BOOL (^want)(int x, int y, int slice, float *c)) {
    if (!pipeline) return;
    id<MTLCommandBuffer> c = [q commandBuffer];
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
    rp.colorAttachments[0].texture = target;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
    if (target.arrayLength > 1) rp.renderTargetArrayLength = target.arrayLength;
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:rp];
    [e setRenderPipelineState:pipeline];
    draw(e);
    [e endEncoding];
    [c commit];
    [c waitUntilCompleted];
    int wrong = c.status != MTLCommandBufferStatusCompleted;
    static uint8_t have[SIZE * SIZE * 4];
    for (int slice = 0; slice < (int)target.arrayLength; slice++) {
        [target getBytes:have
              bytesPerRow:SIZE * 4
            bytesPerImage:0
               fromRegion:MTLRegionMake2D(0, 0, SIZE, SIZE)
              mipmapLevel:0
                    slice:slice];
        for (int i = 0; i < SIZE * SIZE; i++) {
            float w[4] = {0, 0, 0, 1};
            if (!want(i % SIZE, i / SIZE, slice, w)) memcpy(w, (float[]){0, 0, 1, 1}, sizeof(w));
            for (int k = 0; k < 4; k++)
                if (fabsf(have[i * 4 + k] - fminf(w[k], 1) * 255) > 1.01f) {
                    if (wrong++ < 3)
                        printf("     %s: %d,%d (%d) channel %d is %d, not %.0f\n", what, i % SIZE, i / SIZE,
                               slice, k, have[i * 4 + k], w[k] * 255);
                    break;
                }
        }
    }
    printf("%s %s\n", wrong ? "FAIL" : "ok  ", what);
    for (int i = 0; wrong && i < 64; i++) { /* the middle of every square, of the last slice */
        float w[4] = {0, 0, 0, 1};
        const int x = i % 8 * 8 + 4, y = i / 8 * 8 + 4;
        const BOOL there = want(x, y, (int)target.arrayLength - 1, w);
        const uint8_t *c = have + (y * SIZE + x) * 4;
        const BOOL clear = c[0] == 0 && c[1] == 0 && c[2] == 255;
        printf("%s%c%s", i % 8 ? "" : "     ",
               there   ? clear ? '-' : '#'
               : clear ? '.'
                       : '+',
               i % 8 == 7 ? "\n" : "");
    }
    bad += wrong != 0;
}
#define SET(...) (memcpy(w, (float[4]){__VA_ARGS__}, sizeof(float[4])), YES)
int main(void) {
    @autoreleasepool {
        d = MTLCreateSystemDefaultDevice();
        q = [d newCommandQueue];
        NSError *err = nil;
        MTLCompileOptions *options = [MTLCompileOptions new];
        options.languageVersion = MTLLanguageVersion3_0;
        lib = [d newLibraryWithSource:src options:options error:&err];
        printf("%s, mesh functions (Metal 3 %s)\n", d.name.UTF8String,
               [d supportsFamily:MTLGPUFamilyMetal3] ? "yes" : "no");
        if (!lib) return printf("FAIL %s\n", err.localizedDescription.UTF8String), 1;
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                               width:SIZE
                                                              height:SIZE
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        t = [d newTextureWithDescriptor:td];
        td.textureType = MTLTextureType2DArray;
        td.arrayLength = 2;
        id<MTLTexture> array = [d newTextureWithDescriptor:td];
        const MTLSize one = MTLSizeMake(1, 1, 1);

        const float b = 0.5;
        BOOL (^plain)(int, int, int, float *) = ^BOOL(int x, int y, int s, float *w) {
          return x / 8 < 6 && y / 8 < 5 ? SET(x / 8 / 16.f, y / 8 / 16.f, 30 / 255.f, b) : NO;
        };
        id<MTLRenderPipelineState> p = make(nil, @"plain", @"f");
        pass(
            "a mesh function alone, a square for each place in its grid", t, p,
            ^(id<MTLRenderCommandEncoder> e) {
              [e setMeshBytes:&b length:4 atIndex:3];
              [e drawMeshThreadgroups:MTLSizeMake(6, 5, 1)
                  threadsPerObjectThreadgroup:one
                    threadsPerMeshThreadgroup:one];
            },
            plain);
        const uint32_t grid[] = {9, 9, 9, 6, 5, 1};
        id<MTLBuffer> args = [d newBufferWithBytes:grid length:sizeof(grid) options:0];
        pass(
            "the grid from a buffer", t, p,
            ^(id<MTLRenderCommandEncoder> e) {
              [e setMeshBytes:&b length:4 atIndex:3];
              [e drawMeshThreadgroupsWithIndirectBuffer:args
                                   indirectBufferOffset:12
                            threadsPerObjectThreadgroup:one
                              threadsPerMeshThreadgroup:one];
            },
            plain);
        pass(
            "interpolated between the vertices", t, make(nil, @"plain", @"fat"),
            ^(id<MTLRenderCommandEncoder> e) {
              [e setMeshBytes:&b length:4 atIndex:3];
              [e drawMeshThreadgroups:MTLSizeMake(8, 8, 1)
                  threadsPerObjectThreadgroup:one
                    threadsPerMeshThreadgroup:one];
            },
            ^BOOL(int x, int y, int s, float *w) {
              return SET((x % 8 + 0.5f) / 8, (y % 8 + 0.5f) / 8, 0, 1);
            });
        p = make(nil, @"shared", @"f");
        pass(
            "four threads a square, the threads that fill none left out", t, p,
            ^(id<MTLRenderCommandEncoder> e) {
              [e drawMeshThreads:MTLSizeMake(4 * 7 + 3, 8, 1)
                  threadsPerObjectThreadgroup:one
                    threadsPerMeshThreadgroup:MTLSizeMake(4, 1, 1)];
            },
            ^BOOL(int x, int y, int s, float *w) {
              return x / 8 < 7 ? SET(x / 8 / 16.f, y / 8 / 16.f, 0, 1) : NO;
            });

        float colours[8][4];
        for (int i = 0; i < 8; i++)
            for (int k = 0; k < 4; k++)
                colours[i][k] = k < 2 ? (i * (k + 1) % 8) / 8.f : 0;
        id<MTLBuffer> cb = [d newBufferWithBytes:colours length:sizeof(colours) options:0];
        BOOL (^rows)(int, int, int, float *) = ^BOOL(int x, int y, int s, float *w) {
          const int i = y / 8, n = x / 8;
          return n <= i && i != 5 ? SET(i / 8.f, i * 2 % 8 / 8.f, n / 16.f, (i + 1) / 16.f) : NO;
        };
        p = make(@"row", @"inrow", @"f");
        if (p) {
            expect(p.maxTotalThreadsPerObjectThreadgroup > 0 && p.maxTotalThreadsPerMeshThreadgroup > 0 &&
                       p.objectThreadExecutionWidth > 0 && p.meshThreadExecutionWidth > 0 &&
                       p.maxTotalThreadgroupsPerMeshGrid > 0,
                   "the pipeline's numbers");
        }
        pass(
            "an object function that asks for a different number each, one for none", t, p,
            ^(id<MTLRenderCommandEncoder> e) {
              [e setObjectBuffer:cb offset:0 atIndex:0];
              [e drawMeshThreadgroups:MTLSizeMake(4, 2, 1)
                  threadsPerObjectThreadgroup:one
                    threadsPerMeshThreadgroup:one];
            },
            rows);
        const uint32_t grid2[] = {4, 2, 1};
        memcpy(args.contents, grid2, sizeof(grid2));
        pass(
            "two such draws in a pass, the first of nothing", t, p,
            ^(id<MTLRenderCommandEncoder> e) {
              [e setObjectBuffer:cb offset:0 atIndex:0];
              [e drawMeshThreadgroups:MTLSizeMake(0, 2, 1)
                  threadsPerObjectThreadgroup:one
                    threadsPerMeshThreadgroup:one];
              [e drawMeshThreadgroupsWithIndirectBuffer:args
                                   indirectBufferOffset:0
                            threadsPerObjectThreadgroup:one
                              threadsPerMeshThreadgroup:one];
            },
            rows);
        pass(
            "an object function that asks for nothing: the pass clears all the same", t,
            make(@"none", @"plain", @"f"),
            ^(id<MTLRenderCommandEncoder> e) {
              [e setMeshBytes:&b length:4 atIndex:3];
              [e drawMeshThreadgroups:one threadsPerObjectThreadgroup:one threadsPerMeshThreadgroup:one];
            },
            ^BOOL(int x, int y, int s, float *w) {
              return NO;
            });
        pass(
            "object threads that do not fill the last threadgroup", t, make(@"count", @"inrow", @"f"),
            ^(id<MTLRenderCommandEncoder> e) {
              [e drawMeshThreads:MTLSizeMake(8 * 4 + 3, 1, 1)
                  threadsPerObjectThreadgroup:MTLSizeMake(8, 1, 1)
                    threadsPerMeshThreadgroup:one];
            },
            ^BOOL(int x, int y, int s, float *w) {
              return x < 8 && y < 40 ? SET((y < 32 ? 8 : 3) / 16.f, 0.5, 0, 1 / 16.f) : NO;
            });

        td.textureType = MTLTextureType2D;
        td.arrayLength = 1;
        td.width = td.height = 8;
        id<MTLTexture> small = [d newTextureWithDescriptor:td];
        uint8_t px[64][4];
        for (int i = 0; i < 64; i++)
            memcpy(px[i], (uint8_t[]){i * 4, 255 - i * 3, i, 255}, 4);
        [small replaceRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0 withBytes:px bytesPerRow:32];
        const uint8_t(*texel)[4] = px;
        pass(
            "points, coloured by a texture the mesh function reads", t, make(nil, @"points", @"fd"),
            ^(id<MTLRenderCommandEncoder> e) {
              [e setMeshTexture:small atIndex:0];
              [e setMeshSamplerState:[d newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]] atIndex:0];
              [e drawMeshThreadgroups:one threadsPerObjectThreadgroup:one threadsPerMeshThreadgroup:one];
            },
            ^BOOL(int x, int y, int s, float *w) {
              const uint8_t *c = texel[y / 8 * 8 + x / 8];
              return SET(c[0] / 255.f, c[1] / 255.f, c[2] / 255.f, 1);
            });
        pass(
            "lines", t, make(nil, @"lines", @"fe"),
            ^(id<MTLRenderCommandEncoder> e) {
              [e drawMeshThreadgroups:one threadsPerObjectThreadgroup:one threadsPerMeshThreadgroup:one];
            },
            ^BOOL(int x, int y, int s, float *w) {
              return y % 8 == 0 ? SET(1, y / 8 / 16.f, 0, 1) : NO;
            });
        pass(
            "culled primitives and clip distances", t, make(nil, @"special", @"fq"),
            ^(id<MTLRenderCommandEncoder> e) {
              [e drawMeshThreadgroups:MTLSizeMake(8, 8, 1)
                  threadsPerObjectThreadgroup:one
                    threadsPerMeshThreadgroup:one];
            },
            ^BOOL(int x, int y, int s, float *w) {
              return x / 8 != 1 && x / 8 < 6 && y / 8 < 4 ? SET(1, 0, 0, 1) : NO;
            });
        pass(
            "primitives into the slices of an array", array, make(nil, @"layers", @"fr"),
            ^(id<MTLRenderCommandEncoder> e) {
              [e drawMeshThreadgroups:MTLSizeMake(8, 8, 1)
                  threadsPerObjectThreadgroup:one
                    threadsPerMeshThreadgroup:one];
            },
            ^BOOL(int x, int y, int s, float *w) {
              return (x / 8 & 1) == s ? SET(0, 1, 0, 1) : NO;
            });
        pass(
            "4096 threadgroups of the largest mesh", t, make(nil, @"large", @"f"),
            ^(id<MTLRenderCommandEncoder> e) {
              [e drawMeshThreadgroups:MTLSizeMake(64, 64, 1)
                  threadsPerObjectThreadgroup:one
                    threadsPerMeshThreadgroup:one];
            },
            ^BOOL(int x, int y, int s, float *w) {
              return SET(x / 64.f, y / 64.f, 0, 1);
            });
    }
    printf(bad ? "%d BAD\n" : "all good\n", bad);
    return bad != 0;
}
