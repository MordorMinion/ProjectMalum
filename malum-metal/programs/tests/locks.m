/* locks: a program may hold a lock on any object that Metal gave it while another thread works with that object. MoltenVK does
 * so with the device while a function gets its constants.
 *
 * SPDX-License-Identifier: MIT */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
static NSString *const src =
    @"#include <metal_stdlib>\nusing namespace metal;\n constant int n[[function_constant(0)]];\n"
     "kernel void k(device int*o[[buffer(0)]],constant int&add[[buffer(1)]]){ o[0]=n+add; }";
int main(void) {
    @autoreleasepool {
        id<MTLDevice> d = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q = [d newCommandQueue];
        NSError *e = nil;
        id<MTLLibrary> lib = [d newLibraryWithSource:src options:nil error:&e];
        id<MTLBuffer> out = [d newBufferWithLength:64 options:0];
        id<MTLCommandBuffer> cb = [q commandBuffer];
        dispatch_semaphore_t made = dispatch_semaphore_create(0), done = dispatch_semaphore_create(0);
        __block id<MTLFunction> f = nil;
        int value = 40, bad = 0;
        if (!lib || !cb) return puts("FAIL no library or no command buffer"), 1;
        @synchronized(d) {
            @synchronized(q) {
                @synchronized(cb) {
                    dispatch_async(dispatch_get_global_queue(0, 0), ^{
                      MTLFunctionConstantValues *v = [MTLFunctionConstantValues new];
                      [v setConstantValue:&(int){2} type:MTLDataTypeInt atIndex:0];
                      [lib newFunctionWithName:@"k"
                                constantValues:v
                             completionHandler:^(id<MTLFunction> made_, NSError *error) {
                               f = made_;
                               dispatch_semaphore_signal(made);
                             }];
                    });
                    if (dispatch_semaphore_wait(made, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) ||
                        !f)
                        return puts("FAIL no function while the program has its locks"), 1;
                    dispatch_async(dispatch_get_global_queue(0, 0), ^{
                      id<MTLComputePipelineState> p = [d newComputePipelineStateWithFunction:f error:NULL];
                      id<MTLComputeCommandEncoder> x = [cb computeCommandEncoder];
                      if (p) {
                          [x setComputePipelineState:p];
                          [x setBuffer:out offset:0 atIndex:0];
                          [x setBytes:&value length:4 atIndex:1];
                          [x dispatchThreadgroups:MTLSizeMake(1, 1, 1)
                              threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
                      }
                      [x endEncoding];
                      [cb addCompletedHandler:^(id<MTLCommandBuffer> b) {
                        dispatch_semaphore_signal(done);
                      }];
                      [cb commit];
                    });
                    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)))
                        return puts("FAIL no result while the program has its locks"), 1;
                }
            }
        }
        if (*(int *)out.contents != 42) printf("FAIL %d, not 42\n", *(int *)out.contents), bad++;
        puts(bad ? "BAD" : "all good");
        return bad != 0;
    }
}
