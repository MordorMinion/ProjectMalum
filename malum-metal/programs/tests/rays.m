/* rays: acceleration structures, intersectors and intersection queries against a calculation of the same on the processor.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\n#include <metal_raytracing>\nusing namespace metal; using namespace "
    @"metal::raytracing;\n"
     "struct R{packed_float3 o;float least;packed_float3 d;float most;}; struct H{float t;float2 b;uint "
     "type;uint prim;uint geom;uint inst;uint user;float4 x;};\n"
     "struct K{uint mask;uint cull;uint wind;uint any;uint force;float limit;};\n"
     "static ray of(R r){ return ray(r.o,r.d,r.least,r.most); }\n"
     "kernel void one(uint i[[thread_position_in_grid]],primitive_acceleration_structure "
     "as[[buffer(0)]],device R*r[[buffer(1)]],device H*h[[buffer(2)]],constant K&k[[buffer(3)]]){ "
     "intersector<triangle_data> s; s.set_triangle_cull_mode((triangle_cull_mode)k.cull); "
     "s.set_triangle_front_facing_winding((winding)k.wind); s.accept_any_intersection(k.any!=0); "
     "auto x=s.intersect(of(r[i]),as); h[i].type=(uint)x.type; h[i].t=x.distance; "
     "h[i].b=x.triangle_barycentric_coord; h[i].prim=x.primitive_id; h[i].geom=x.geometry_id; "
     "h[i].x=float4(x.triangle_front_facing,0,0,0); }\n"
     "kernel void scene(uint i[[thread_position_in_grid]],instance_acceleration_structure "
     "as[[buffer(0)]],device R*r[[buffer(1)]],device H*h[[buffer(2)]],constant K&k[[buffer(3)]]){ "
     "intersector<triangle_data,instancing,world_space_data> s; auto x=s.intersect(of(r[i]),as,k.mask); "
     "h[i].type=(uint)x.type; h[i].t=x.distance; h[i].b=x.triangle_barycentric_coord; "
     "h[i].prim=x.primitive_id; h[i].inst=x.instance_id; h[i].user=x.user_instance_id; float3 "
     "p=r[i].o+x.distance*float3(r[i].d); "
     "h[i].x=float4(x.world_to_object_transform*float4(p,1),x.type==intersection_type::none?0:length(x."
     "object_to_world_transform*float4(x.world_to_object_transform*float4(p,1),1)-p)); }\n"
     /* a query that takes a triangle only where its first weight is large enough, and boxes as the balls in them */
     "kernel void ask(uint i[[thread_position_in_grid]],primitive_acceleration_structure "
     "as[[buffer(0)]],device R*r[[buffer(1)]],device H*h[[buffer(2)]],constant K&k[[buffer(3)]],"
     "device packed_float3*box[[buffer(4)]]){ intersection_query<triangle_data> q; intersection_params p; "
     "if(k.force) p.force_opacity((forced_opacity)k.force); q.reset(of(r[i]),as,p); uint n=0; "
     "while(q.next()){ n++; if(q.get_candidate_intersection_type()==intersection_type::triangle){ "
     "if(q.get_candidate_triangle_barycentric_coord().x>k.limit) q.commit_triangle_intersection(); } "
     "else { uint b=q.get_candidate_primitive_id(); float3 "
     "low=box[2*b],high=box[2*b+1],m=(low+high)/2,o=r[i].o-m,d=r[i].d; float "
     "ra=(high.x-low.x)/2,a=dot(d,d),hb=dot(o,d),c=dot(o,o)-ra*ra,e=hb*hb-a*c; "
     "if(e>=0){ float t=(-hb-sqrt(e))/a; if(t>=r[i].least&&t<=q.get_committed_distance()) "
     "q.commit_bounding_box_intersection(t); } } } "
     "h[i].type=(uint)q.get_committed_intersection_type(); h[i].t=q.get_committed_distance(); "
     "h[i].b=q.get_committed_triangle_barycentric_coord(); h[i].prim=q.get_committed_primitive_id(); "
     "h[i].geom=q.get_committed_geometry_id(); h[i].x=float4(n,0,0,0); }\n"
     /* the same decisions as functions of a table */
     "struct Y{uint n;}; struct B{bool ok[[accept_intersection]];float t[[distance]];};\n"
     "static B hit(float3 o,float3 d,float least,float most,float3 low,float3 high){ o-=(low+high)/2; float "
     "ra=(high.x-low.x)/2,a=dot(d,d),hb=dot(o,d),c=dot(o,o)-ra*ra,e=hb*hb-a*c; B b; "
     "b.t=(-hb-sqrt(max(e,0.0f)))/a; b.ok=e>=0&&b.t>=least&&b.t<=most; return b; }\n"
     "[[intersection(triangle,triangle_data)]] bool keep(float2 b[[barycentric_coord]],ray_data "
     "Y&y[[payload]],"
     "constant float&limit[[buffer(0)]]){ y.n++; return b.x>limit; }\n"
     "[[intersection(bounding_box,triangle_data)]] B ball(float3 o[[origin]],float3 d[[direction]],float "
     "least[[min_distance]],"
     "float most[[max_distance]],uint n[[primitive_id]],device packed_float3*box[[buffer(1)]]){ return "
     "hit(o,d,least,most,box[2*n],box[2*n+1]); }\n"
     "[[intersection(triangle,triangle_data,instancing)]] bool keep_in(float2 "
     "b[[barycentric_coord]],ray_data Y&y[[payload]],"
     "constant float&limit[[buffer(0)]]){ y.n++; return b.x>limit; }\n"
     "[[intersection(bounding_box,triangle_data,instancing)]] B ball_in(float3 o[[origin]],float3 "
     "d[[direction]],float least[[min_distance]],"
     "float most[[max_distance]],uint n[[primitive_id]],device packed_float3*box[[buffer(1)]]){ return "
     "hit(o,d,least,most,box[2*n],box[2*n+1]); }\n"
     "kernel void call(uint i[[thread_position_in_grid]],primitive_acceleration_structure "
     "as[[buffer(0)]],device R*r[[buffer(1)]],device H*h[[buffer(2)]],"
     "intersection_function_table<triangle_data> t[[buffer(4)]]){ intersector<triangle_data> s; Y y; y.n=0; "
     "auto x=s.intersect(of(r[i]),as,t,y); "
     "h[i].type=(uint)x.type; h[i].t=x.distance; h[i].b=x.triangle_barycentric_coord; "
     "h[i].prim=x.primitive_id; h[i].geom=x.geometry_id; h[i].x=float4(y.n,0,0,0); }\n"
     "kernel void call_in(uint i[[thread_position_in_grid]],instance_acceleration_structure "
     "as[[buffer(0)]],device R*r[[buffer(1)]],device H*h[[buffer(2)]],"
     "intersection_function_table<triangle_data,instancing> t[[buffer(4)]]){ "
     "intersector<triangle_data,instancing> s; Y y; y.n=0; auto x=s.intersect(of(r[i]),as,t,y); "
     "h[i].type=(uint)x.type; h[i].t=x.distance; h[i].b=x.triangle_barycentric_coord; "
     "h[i].prim=x.primitive_id; h[i].geom=x.geometry_id; h[i].x=float4(y.n,0,0,0); }\n"
     /* in a picture, through an argument buffer */
     "struct A{instance_acceleration_structure as[[id(0)]];device R*unused[[id(1)]];}; vertex float4 v(uint "
     "i[[vertex_id]]){ return float4(i==1?3:-1,i==2?3:-1,0,1); }\n"
     "fragment float4 f(float4 p[[position]],constant A&a[[buffer(0)]]){ ray "
     "r(float3(p.xy/32-1,-10),float3(0,0,1)); intersector<triangle_data,instancing> s; auto "
     "x=s.intersect(r,a.as); "
     "return "
     "x.type==intersection_type::none?float4(0,0,1,1):float4(x.distance/20,float(x.instance_id)/16,0,1); }";
struct R {
    float o[3], least, d[3], most;
};
struct H {
    float t, pad, b[2];
    uint32_t type, prim, geom, inst, user, pad2[3];
    float x[4];
};
struct K {
    uint32_t mask, cull, wind, any, force;
    float limit;
};
enum { RAYS = 4096, TRIANGLES = 1500, BOXES = 300 };
static int bad;
static id<MTLDevice> d;
static id<MTLCommandQueue> q;
static float rnd(float from, float to) {
    return from + (to - from) * (arc4random() / (float)UINT32_MAX);
}
static void say(int wrong, int hits, NSString *what) {
    printf("%s %s (%d of %d rays hit something, %d wrong)\n", wrong ? "FAIL" : "ok  ", what.UTF8String, hits,
           RAYS, wrong);
    bad += wrong != 0;
}
/* The distance to a triangle as doubles, or -1 */
static double meet(const struct R *r, const float *a, const float *b, const float *c, double w[2],
                   BOOL *front) {
    double e1[3], e2[3], s[3], p[3], n[3];
    for (int k = 0; k < 3; k++)
        e1[k] = (double)b[k] - a[k], e2[k] = (double)c[k] - a[k], s[k] = (double)r->o[k] - a[k];
    for (int k = 0; k < 3; k++) {
        const int i = (k + 1) % 3, j = (k + 2) % 3;
        p[k] = r->d[i] * e2[j] - r->d[j] * e2[i];
        n[k] = e1[i] * e2[j] - e1[j] * e2[i];
    }
    const double det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
    if (det == 0) return -1;
    w[0] = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) / det;
    double x[3];
    for (int k = 0; k < 3; k++)
        x[k] = s[(k + 1) % 3] * e1[(k + 2) % 3] - s[(k + 2) % 3] * e1[(k + 1) % 3];
    w[1] = (r->d[0] * x[0] + r->d[1] * x[1] + r->d[2] * x[2]) / det;
    if (w[0] < 0 || w[1] < 0 || w[0] + w[1] > 1) return -1;
    *front = r->d[0] * n[0] + r->d[1] * n[1] + r->d[2] * n[2] < 0;
    return (e2[0] * x[0] + e2[1] * x[1] + e2[2] * x[2]) / det;
}
static id<MTLAccelerationStructure> build(id<MTLCommandBuffer> c, MTLAccelerationStructureDescriptor *a) {
    const MTLAccelerationStructureSizes sizes = [d accelerationStructureSizesWithDescriptor:a];
    id<MTLAccelerationStructure> s = [d newAccelerationStructureWithSize:sizes.accelerationStructureSize];
    id<MTLAccelerationStructureCommandEncoder> e = [c accelerationStructureCommandEncoder];
    [e buildAccelerationStructure:s
                       descriptor:a
                    scratchBuffer:[d newBufferWithLength:sizes.buildScratchBufferSize
                                                 options:MTLResourceStorageModePrivate]
              scratchBufferOffset:0];
    [e endEncoding];
    if (!s) printf("FAIL no structure\n"), bad++;
    return s;
}
static id<MTLLibrary> lib;
static double seconds;
/* for `call` and `call_in`: where the table begins, and what its functions get */
static int shift;
static id<MTLBuffer> least_weight;
static struct H *trace(NSString *kernel, id<MTLAccelerationStructure> s, id<MTLBuffer> rays, struct K k,
                       NSArray *used, id<MTLBuffer> more, id<MTLCommandBuffer> c) {
    static id<MTLBuffer> out;
    static NSMutableDictionary *made;
    if (!out)
        out = [d newBufferWithLength:RAYS * sizeof(struct H) options:0], made = [NSMutableDictionary new];
    memset(out.contents, 0xaa, out.length);
    NSError *e = nil;
    id<MTLComputePipelineState> p =
        made[kernel]
            ?: [d newComputePipelineStateWithFunction:[lib newFunctionWithName:[kernel hasPrefix:@"call"]
                                                                                   ? @"one"
                                                                                   : kernel]
                                                error:&e];
    if (!p)
        return printf("FAIL pipeline %s: %s\n", kernel.UTF8String, e.localizedDescription.UTF8String), bad++,
               NULL;
    made[kernel] = p;
    NSArray<id<MTLFunction>> *asked = nil;
    if ([kernel hasPrefix:@"call"]) {
        NSString *kind = [kernel hasSuffix:@"_in"] ? @"_in" : @"";
        asked = @[
            [lib newFunctionWithName:[@"keep" stringByAppendingString:kind]],
            [lib newFunctionWithName:[@"ball" stringByAppendingString:kind]]
        ];
        MTLComputePipelineDescriptor *cd = [MTLComputePipelineDescriptor new];
        cd.computeFunction = [lib newFunctionWithName:kernel];
        cd.linkedFunctions = [MTLLinkedFunctions new];
        cd.linkedFunctions.functions = asked;
        p = [d newComputePipelineStateWithDescriptor:cd options:0 reflection:nil error:&e];
        if (!p)
            return printf("FAIL pipeline %s: %s\n", kernel.UTF8String, e.localizedDescription.UTF8String),
                   bad++, NULL;
    }
    if (!c) c = [q commandBuffer];
    id<MTLComputeCommandEncoder> x = [c computeCommandEncoder];
    [x setComputePipelineState:p];
    [x setAccelerationStructure:s atBufferIndex:0];
    [x setBuffer:rays offset:0 atIndex:1];
    [x setBuffer:out offset:0 atIndex:2];
    [x setBytes:&k length:sizeof(k) atIndex:3];
    if (asked) {
        MTLIntersectionFunctionTableDescriptor *td =
            [MTLIntersectionFunctionTableDescriptor intersectionFunctionTableDescriptor];
        td.functionCount = 2 + shift;
        id<MTLIntersectionFunctionTable> table = [p newIntersectionFunctionTableWithDescriptor:td];
        for (int n = 0; n < 2; n++)
            [table setFunction:[p functionHandleWithFunction:asked[n]] atIndex:shift + n];
        [table setBuffer:least_weight offset:16 atIndex:0];
        [table setBuffer:more offset:0 atIndex:1];
        [x useResource:least_weight usage:MTLResourceUsageRead];
        [x useResource:more usage:MTLResourceUsageRead];
        [x setIntersectionFunctionTable:table atBufferIndex:4];
    } else if (more) {
        [x setBuffer:more offset:0 atIndex:4];
    }
    for (id one in used)
        [x useResource:one usage:MTLResourceUsageRead];
    [x dispatchThreads:MTLSizeMake(RAYS, 1, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)];
    [x endEncoding];
    const CFAbsoluteTime since = CFAbsoluteTimeGetCurrent();
    [c commit];
    [c waitUntilCompleted];
    seconds = CFAbsoluteTimeGetCurrent() - since;
    return out.contents;
}
int main(void) {
    @autoreleasepool {
        d = MTLCreateSystemDefaultDevice();
        q = [d newCommandQueue];
        NSError *e = nil;
        printf("%s, ray tracing %s\n", d.name.UTF8String, d.supportsRaytracing ? "yes" : "no");
        if (!d.supportsRaytracing) return 1;
        lib = [d newLibraryWithSource:src options:nil error:&e];
        if (!lib) return printf("FAIL %s\n", e.localizedDescription.UTF8String), 1;

        /* triangles all over a cube, and rays through it */
        id<MTLBuffer> points = [d newBufferWithLength:TRIANGLES * 36 options:0],
                      index = [d newBufferWithLength:TRIANGLES * 6 options:0];
        id<MTLBuffer> rays = [d newBufferWithLength:RAYS * sizeof(struct R) options:0],
                      boxes = [d newBufferWithLength:BOXES * 24 options:0];
        /* the processor's own copies: it reads the memory of the GPU's buffers without its cache */
        static float t[TRIANGLES][9], box[BOXES][6];
        static struct R r[RAYS];
        for (int i = 0; i < TRIANGLES; i++) {
            float m[3] = {rnd(-4, 4), rnd(-4, 4), rnd(-4, 4)};
            for (int k = 0; k < 9; k++)
                t[i][k] = m[k % 3] + rnd(-0.7, 0.7);
            for (int k = 0; k < 3; k++)
                ((uint16_t *)index.contents)[3 * i + k] = (TRIANGLES - 1 - i) * 3 + k;
        }
        for (int i = 0; i < RAYS; i++) {
            float to[3];
            for (int k = 0; k < 3; k++)
                r[i].o[k] = rnd(-8, 8), to[k] = rnd(-3, 3), r[i].d[k] = to[k] - r[i].o[k];
            if (i % 16 == 0) r[i].d[i / 16 % 3] = 0;
            r[i].least = i % 5 ? 0 : 0.5;
            r[i].most = i % 7 ? INFINITY : 1;
        }
        memcpy(points.contents, t, sizeof(t));
        memcpy(rays.contents, r, sizeof(r));
        MTLAccelerationStructureTriangleGeometryDescriptor *g[2];
        for (int i = 0; i < 2;
             i++) { /* the same triangles in two halves, the second in reverse order by an index */
            g[i] = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
            g[i].vertexBuffer = points;
            g[i].vertexStride = 12;
            g[i].triangleCount = TRIANGLES / 2;
            g[i].opaque = YES;
        }
        g[1].indexBuffer = index;
        g[1].indexType = MTLIndexTypeUInt16;
        MTLPrimitiveAccelerationStructureDescriptor *pd =
            [MTLPrimitiveAccelerationStructureDescriptor descriptor];
        pd.geometryDescriptors = @[ g[0], g[1] ];
        id<MTLAccelerationStructure> object = nil;
        const struct K plain = {.mask = ~0u, .limit = -1};
        const struct {
            const char *what;
            struct K k;
            BOOL opaque;
        } tries[] = {
            {"the nearest triangle", plain, YES},
            {"from the back only", {.mask = ~0u, .cull = 1}, YES},
            {"from the front only, which goes around the other way",
             {.mask = ~0u, .cull = 2, .wind = 1},
             YES},
            {"any triangle", {.mask = ~0u, .any = 1}, YES},
            {"a query, told of every triangle that is not opaque", {.mask = ~0u, .limit = 0.4}, NO},
            {"a query that takes all as opaque", {.mask = ~0u, .limit = 0.4, .force = 1}, NO},
        };
        for (unsigned n = 0; n < sizeof(tries) / sizeof(*tries); n++) {
            const struct K k = tries[n].k;
            const BOOL ask = n >= 4;
            g[0].opaque = g[1].opaque = tries[n].opaque;
            /* build and use in one command buffer */
            id<MTLCommandBuffer> c = [q commandBuffer];
            object = build(c, pd);
            const struct H *h = trace(ask ? @"ask" : @"one", object, rays, k, nil, boxes, c);
            if (!h) continue;
            int wrong = 0, hits = 0;
            for (int i = 0; i < RAYS; i++) {
                double best = r[i].most, w[2] = {0};
                int prim = -1;
                BOOL front = NO, ok;
                for (int j = 0; j < TRIANGLES; j++) {
                    double x[2];
                    BOOL side;
                    const double at = meet(&r[i], t[j], t[j] + 3, t[j] + 6, x, &side);
                    side ^= k.wind == 1;
                    if (at < r[i].least || at >= best || (k.cull && side == (k.cull == 1)) ||
                        (ask && !k.force && x[0] <= k.limit))
                        continue;
                    best = at, prim = j, front = side;
                    memcpy(w, x, sizeof(w));
                }
                hits += prim >= 0;
                const int have = h[i].type != 1   ? -1
                                 : h[i].geom == 0 ? (int)h[i].prim
                                                  : TRIANGLES - 1 - (int)h[i].prim;
                if (k.any && prim >= 0) {
                    double x[2];
                    BOOL side;
                    ok = have >= 0 &&
                         fabs(meet(&r[i], t[have], t[have] + 3, t[have] + 6, x, &side) - h[i].t) < 1e-4;
                } else {
                    ok = have == prim &&
                         (prim < 0 ||
                          (fabs(h[i].t - best) < 1e-4 * (1 + best) && fabs(h[i].b[0] - w[0]) < 2e-3 &&
                           fabs(h[i].b[1] - w[1]) < 2e-3 && (ask || (h[i].x[0] != 0) == front)));
                }
                /* two triangles at nearly the same place, or a ray along an edge: either answer will do */
                if (!ok && have >= 0 && prim >= 0 && fabs(h[i].t - best) < 1e-5 * (1 + best)) ok = YES;
                if (!ok && wrong++ < 3)
                    printf("     ray %d: triangle %d at %f, not %d at %f\n", i, have, h[i].t, prim,
                           prim < 0 ? -1 : best);
            }
            say(wrong, hits, @(tries[n].what));
        }

        /* boxes, as balls */
        for (int i = 0; i < BOXES; i++) {
            const float size = rnd(0.1, 0.8);
            for (int k = 0; k < 3; k++)
                box[i][k] = rnd(-4, 4), box[i][3 + k] = box[i][k] + 2 * size;
        }
        memcpy(boxes.contents, box, sizeof(box));
        MTLAccelerationStructureBoundingBoxGeometryDescriptor *bg =
            [MTLAccelerationStructureBoundingBoxGeometryDescriptor descriptor];
        bg.boundingBoxBuffer = boxes;
        bg.boundingBoxCount = BOXES;
        bg.intersectionFunctionTableOffset = 1;
        pd.geometryDescriptors = @[ g[0], bg ];
        least_weight = [d newBufferWithLength:32 options:0];
        ((float *)least_weight.contents)[4] = 0.3;
        id<MTLCommandBuffer> c;
        const struct H *h;
        int wrong, hits;
        /* asked by a query, by a function of a table, and by one through an instance with a place of its own in the table */
        for (int way = 0; way < 3; way++) {
            const double limit = way ? 0.3f : -1;
            g[0].opaque = way == 0;
            c = [q commandBuffer];
            id<MTLAccelerationStructure> mixed = build(c, pd), top = mixed;
            shift = 0;
            if (way == 2) {
                const MTLAccelerationStructureInstanceDescriptor in = {
                    .transformationMatrix = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 0}}},
                    .mask = 1,
                    .intersectionFunctionTableOffset = 3};
                MTLInstanceAccelerationStructureDescriptor *sd =
                    [MTLInstanceAccelerationStructureDescriptor descriptor];
                sd.instanceDescriptorBuffer = [d newBufferWithBytes:&in length:sizeof(in) options:0];
                sd.instanceCount = 1;
                sd.instancedAccelerationStructures = @[ mixed ];
                top = build(c, sd);
                shift = 3;
            }
            h = trace(way == 0   ? @"ask"
                      : way == 1 ? @"call"
                                 : @"call_in",
                      top, rays, plain, @[ mixed ], boxes, c);
            wrong = hits = 0;
            for (int i = 0; h && i < RAYS; i++) {
                double best = r[i].most;
                int what = 0, which = -1;
                for (int j = 0; j < TRIANGLES / 2; j++) {
                    double x[2];
                    BOOL side;
                    const double at = meet(&r[i], t[j], t[j] + 3, t[j] + 6, x, &side);
                    if (at >= r[i].least && at < best && x[0] > limit) best = at, what = 1, which = j;
                }
                for (int j = 0; j < BOXES; j++) {
                    double a = 0, hb = 0, cc = 0, ra = (box[j][3] - box[j][0]) / 2.0;
                    for (int k = 0; k < 3; k++) {
                        const double o = r[i].o[k] - (box[j][k] + (double)box[j][3 + k]) / 2;
                        a += (double)r[i].d[k] * r[i].d[k], hb += o * r[i].d[k], cc += o * o;
                    }
                    const double disc = hb * hb - a * (cc - ra * ra),
                                 at = disc < 0 ? -1 : (-hb - sqrt(disc)) / a;
                    if (at >= r[i].least && at < best) best = at, what = 2, which = j;
                }
                hits += what != 0;
                const BOOL ok = (int)h[i].type == what &&
                                (!what || ((int)h[i].prim == which && h[i].geom == (what == 2) &&
                                           fabs(h[i].t - best) < 1e-3 * (1 + best)));
                if (!ok && !(what && h[i].type && fabs(h[i].t - best) < 1e-4) && wrong++ < 3)
                    printf("     ray %d: type %u number %u at %f, not %d %d at %f\n", i, h[i].type, h[i].prim,
                           h[i].t, what, which, best);
            }
            say(wrong, hits,
                way == 0   ? @"balls in boxes, among triangles"
                : way == 1 ? @"the same by functions of a table, which leave out some triangles"
                           : @"and through an instance with its own place in the table");
        }
        g[0].opaque = g[1].opaque = YES;

        /* a scene of 16 of them, moved, turned and stretched; half of them of another object */
        enum { INSTANCES = 16 };
        id<MTLBuffer> instances =
            [d newBufferWithLength:INSTANCES * sizeof(MTLAccelerationStructureUserIDInstanceDescriptor)
                           options:0];
        MTLAccelerationStructureUserIDInstanceDescriptor *in = instances.contents;
        static double matrix[INSTANCES][3][4];
        g[0].triangleCount = 100;
        pd.geometryDescriptors = @[ g[0] ];
        c = [q commandBuffer];
        id<MTLAccelerationStructure> small = build(c, pd);
        g[0].triangleCount = 40;
        id<MTLAccelerationStructure> smaller = build(c, pd);
        for (int i = 0; i < INSTANCES; i++) {
            float m[4][3];
            for (int a = 0; a < 4; a++)
                for (int k = 0; k < 3; k++)
                    m[a][k] = a == 3 ? rnd(-4, 4) : rnd(-0.6, 0.6);
            for (int a = 0; a < 4; a++)
                for (int k = 0; k < 3; k++)
                    matrix[i][k][a] = m[a][k];
            memset(&in[i], 0, sizeof(in[i]));
            memcpy(&in[i].transformationMatrix, m, sizeof(m));
            in[i].mask = 1u << (i % 4);
            in[i].accelerationStructureIndex = i % 2;
            in[i].userID = 1000 + 3 * i;
        }
        MTLInstanceAccelerationStructureDescriptor *sd =
            [MTLInstanceAccelerationStructureDescriptor descriptor];
        sd.instanceDescriptorBuffer = instances;
        sd.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
        sd.instanceDescriptorStride = sizeof(*in);
        sd.instanceCount = INSTANCES;
        sd.instancedAccelerationStructures = @[ small, smaller ];
        id<MTLAccelerationStructure> scene = build(c, sd);
        for (int n = 0; n < 2; n++) {
            const struct K k = {.mask = n ? 5 : ~0u};
            h = trace(@"scene", scene, rays, k, sd.instancedAccelerationStructures, nil, n ? nil : c);
            wrong = hits = 0;
            for (int i = 0; h && i < RAYS; i++) {
                double best = r[i].most;
                int which = -1, prim = -1;
                for (int a = 0; a < INSTANCES; a++) {
                    if (!(in[a].mask & k.mask)) continue;
                    for (int j = 0; j < (a % 2 ? 40 : 100); j++) {
                        float p[3][3];
                        double x[2];
                        BOOL side;
                        for (int v = 0; v < 3; v++)
                            for (int z = 0; z < 3; z++)
                                p[v][z] = matrix[a][z][0] * t[j][3 * v] + matrix[a][z][1] * t[j][3 * v + 1] +
                                          matrix[a][z][2] * t[j][3 * v + 2] + matrix[a][z][3];
                        const double at = meet(&r[i], p[0], p[1], p[2], x, &side);
                        if (at >= r[i].least && at < best) best = at, which = a, prim = j;
                    }
                }
                hits += which >= 0;
                BOOL ok = (h[i].type == 1) == (which >= 0);
                if (ok && which >= 0)
                    ok = fabs(h[i].t - best) < 1e-3 * (1 + best) && h[i].x[3] < 1e-2 &&
                         (((int)h[i].inst == which && (int)h[i].prim == prim &&
                           h[i].user == in[which].userID) ||
                          fabs(h[i].t - best) < 1e-5 * (1 + best));
                if (!ok && wrong++ < 3)
                    printf("     ray %d: type %u instance %u (%u) triangle %u at %f (%f), not %d %d at %f\n",
                           i, h[i].type, h[i].inst, h[i].user, h[i].prim, h[i].t, h[i].x[3], which, prim,
                           best);
            }
            say(wrong, hits, n ? @"a scene through a mask" : @"a scene of 16 instances");
        }

        /* the scene in a picture, by an argument buffer */
        MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
        id<MTLFunction> ff = [lib newFunctionWithName:@"f"];
        rd.vertexFunction = [lib newFunctionWithName:@"v"];
        rd.fragmentFunction = ff;
        rd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
        id<MTLRenderPipelineState> rp = [d newRenderPipelineStateWithDescriptor:rd error:&e];
        if (!rp) printf("FAIL picture: %s\n", e.localizedDescription.UTF8String), bad++;
        id<MTLArgumentEncoder> ae = [ff newArgumentEncoderWithBufferIndex:0];
        id<MTLBuffer> ab = [d newBufferWithLength:ae.encodedLength options:0];
        [ae setArgumentBuffer:ab offset:0];
        [ae setAccelerationStructure:scene atIndex:0];
        [ae setBuffer:rays offset:0 atIndex:1];
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                               width:64
                                                              height:64
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget;
        id<MTLTexture> picture = [d newTextureWithDescriptor:td];
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
        pass.colorAttachments[0].texture = picture;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        c = [q commandBuffer];
        id<MTLRenderCommandEncoder> re = [c renderCommandEncoderWithDescriptor:pass];
        if (rp) {
            [re setRenderPipelineState:rp];
            [re setFragmentBuffer:ab offset:0 atIndex:0];
            [re useResource:scene usage:MTLResourceUsageRead stages:MTLRenderStageFragment];
            [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
        [re endEncoding];
        [c commit];
        [c waitUntilCompleted];
        static float px[64][64][4];
        [picture getBytes:px
              bytesPerRow:sizeof(px[0])
               fromRegion:MTLRegionMake2D(0, 0, 64, 64)
              mipmapLevel:0];
        wrong = hits = 0;
        for (int i = 0; i < 4096; i++)
            r[i] =
                (struct R){{(i % 64 + 0.5f) / 32 - 1, (i / 64 + 0.5f) / 32 - 1, -10}, 0, {0, 0, 1}, INFINITY};
        memcpy(rays.contents, r, sizeof(r));
        h = trace(@"scene", scene, rays, plain, sd.instancedAccelerationStructures, nil, nil);
        for (int i = 0; h && i < 4096; i++) {
            const float *have = px[i / 64][i % 64];
            const BOOL ok = h[i].type == 1 ? fabsf(have[0] - h[i].t / 20) < 1e-4 &&
                                                 fabsf(have[1] - h[i].inst / 16.f) < 1e-4
                                           : have[2] == 1;
            hits += h[i].type == 1;
            if (!ok && wrong++ < 3)
                printf("     pixel %d: %f %f %f, not %f %u\n", i, have[0], have[1], have[2], h[i].t / 20,
                       h[i].inst);
        }
        say(wrong, hits, @"the same in a fragment function, out of an argument buffer");

        /* a plate of many triangles, rays at every corner of its squares: no gap between them */
        enum { SIDE = 63 };
        id<MTLBuffer> plate = [d newBufferWithLength:SIDE * SIDE * 6 * 12 options:0];
        float(*pp)[3] = plate.contents;
        for (int i = 0; i < SIDE * SIDE; i++) {
            static const int cx[6] = {0, 1, 0, 0, 1, 1}, cy[6] = {0, 0, 1, 1, 0, 1};
            for (int k = 0; k < 6; k++, pp++) {
                const float x = (i % SIDE + cx[k]) * 0.1f, y = (i / SIDE + cy[k]) * 0.1f;
                (*pp)[0] = x, (*pp)[1] = y, (*pp)[2] = sinf(x) * cosf(y);
            }
        }
        g[0].vertexBuffer = plate;
        g[0].triangleCount = SIDE * SIDE * 2;
        c = [q commandBuffer];
        id<MTLAccelerationStructure> whole = build(c, pd);
        id<MTLBuffer> bytes = [d newBufferWithLength:8 options:0];
        id<MTLAccelerationStructureCommandEncoder> ce = [c accelerationStructureCommandEncoder];
        [ce writeCompactedAccelerationStructureSize:whole
                                           toBuffer:bytes
                                             offset:0
                                       sizeDataType:MTLDataTypeULong];
        [ce endEncoding];
        [c commit];
        [c waitUntilCompleted];
        const uint64_t used = *(uint64_t *)bytes.contents;
        id<MTLAccelerationStructure> compact = [d newAccelerationStructureWithSize:used];
        c = [q commandBuffer];
        ce = [c accelerationStructureCommandEncoder];
        [ce copyAndCompactAccelerationStructure:whole toAccelerationStructure:compact];
        [ce endEncoding];
        for (int i = 0; i < RAYS; i++) {
            const float x = (i % 64) * 0.1f, y = (i / 64) * 0.1f;
            const float to[3] = {MIN(MAX(x, 1e-3f), SIDE * 0.1f - 1e-3f),
                                 MIN(MAX(y, 1e-3f), SIDE * 0.1f - 1e-3f), sinf(x) * cosf(y)};
            r[i] = (struct R){{3, 3, 20}, 0, {to[0] - 3, to[1] - 3, to[2] - 20}, INFINITY};
        }
        memcpy(rays.contents, r, sizeof(r));
        h = trace(@"one", compact, rays, plain, nil, nil, c);
        wrong = hits = 0;
        for (int i = 0; h && i < RAYS; i++) {
            hits += h[i].type == 1;
            if ((h[i].type != 1 || fabsf(h[i].t - 1) > 5e-3) && wrong++ < 6)
                printf("     corner %d,%d: type %u at %f\n", i % 64, i / 64, h[i].type, h[i].t);
        }
        say(wrong, hits,
            [NSString stringWithFormat:@"no gaps in a plate of triangles, compacted from %lu to %llu bytes",
                                       (unsigned long)whole.size, used]);
        printf("     %.1f million rays a second there\n", RAYS / seconds / 1e6);
    }
    printf(bad ? "%d BAD\n" : "all good\n", bad);
    return bad != 0;
}
