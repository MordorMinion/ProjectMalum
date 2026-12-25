/* Heaps and fences for MalumMaliMetal.
 *
 * SPDX-License-Identifier: MIT
 *
 * A heap here keeps count, and what is made from it has memory of its own. A program may let resources of a heap overlap
 * only when it does not expect the older one's contents to survive, so memory of their own is right for them too. It costs
 * the memory that overlapping would have saved.
 *
 * The GPU runs what it is given in order, so a fence has nothing to do but exist. */
#import <Metal/Metal.h>
#import <objc/runtime.h>
#import <stdatomic.h>

#include "heap.h"

enum { BUFFER_ALIGN = 256, TEXTURE_ALIGN = 16384 };

static NSUInteger round_up(NSUInteger value, NSUInteger align) {
    return (value + align - 1) / align * align;
}

@interface MalumHeap : NSObject {
  @public
    id<MTLDevice> _device;
    NSString *_label;
    NSUInteger _size, _type, _options;
    _Atomic NSUInteger _used;
}
@end

/* What a resource has of its heap, from its creation until it is gone or may be overlapped */
@interface MalumHeapShare : NSObject {
  @public
    MalumHeap *_heap;
    NSUInteger _bytes, _offset;
    BOOL _aliasable;
}
- (void)giveBack;
@end

@implementation MalumHeapShare
- (void)giveBack {
    atomic_fetch_sub(&_heap->_used, _bytes);
    _bytes = 0;
}
- (void)dealloc {
    [self giveBack];
    [_heap release];
    [super dealloc];
}
@end

static char g_share;

static MalumHeapShare *share_of(id resource) {
    return objc_getAssociatedObject(resource, &g_share);
}
id malum_heap_of(id resource) {
    MalumHeapShare *share = share_of(resource);
    return share ? share->_heap : nil;
}
NSUInteger malum_heap_offset(id resource) {
    MalumHeapShare *share = share_of(resource);
    return share ? share->_offset : 0;
}
BOOL malum_heap_aliasable(id resource) {
    MalumHeapShare *share = share_of(resource);
    return share && share->_aliasable;
}
void malum_heap_make_aliasable(id resource) {
    MalumHeapShare *share = share_of(resource);
    if (!share || share->_aliasable) return;
    share->_aliasable = YES;
    [share giveBack];
}
MTLSizeAndAlign malum_heap_buffer_size(NSUInteger length) {
    return (MTLSizeAndAlign){round_up(length, BUFFER_ALIGN), BUFFER_ALIGN};
}
MTLSizeAndAlign malum_heap_texture_size(NSUInteger bytes) {
    return (MTLSizeAndAlign){round_up(bytes, TEXTURE_ALIGN), TEXTURE_ALIGN};
}

@implementation MalumHeap
- (id<MTLDevice>)device {
    return _device;
}
- (NSString *)label {
    return _label;
}
- (void)setLabel:(NSString *)label {
    NSString *copy = [label copy];
    [_label release];
    _label = copy;
}
- (NSUInteger)size {
    return _size;
}
- (NSUInteger)usedSize {
    return atomic_load(&_used);
}
- (NSUInteger)currentAllocatedSize {
    return atomic_load(&_used);
}
- (NSUInteger)allocatedSize {
    return atomic_load(&_used);
}
- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)alignment {
    const NSUInteger left = _size - atomic_load(&_used);
    return alignment ? left / alignment * alignment : left;
}
- (NSUInteger)type {
    return _type;
}
- (NSUInteger)resourceOptions {
    return _options;
}
- (NSUInteger)cpuCacheMode {
    return _options & 15;
}
- (NSUInteger)storageMode {
    return _options >> 4 & 15;
}
- (NSUInteger)hazardTrackingMode {
    return _options >> 8 & 3;
}
- (NSUInteger)setPurgeableState:(NSUInteger)state {
    (void)state;
    return MTLPurgeableStateNonVolatile;
}

/* What Metal's private protocol asks on top, for its own frameworks */
- (NSUInteger)unfilteredResourceOptions {
    return _options;
}
- (NSUInteger)protectionOptions {
    return 0;
}
- (NSUInteger)memoryPoolId {
    return 0;
}
- (NSString *)formattedDescription:(NSUInteger)indent {
    (void)indent;
    return [self description];
}
/* no ray tracing */
- (id)newAccelerationStructureWithSize:(NSUInteger)size {
    (void)size;
    return nil;
}
- (id)newAccelerationStructureWithSize:(NSUInteger)size offset:(NSUInteger)offset {
    (void)size, (void)offset;
    return nil;
}
- (id)newAccelerationStructureWithSize:(NSUInteger)size resourceIndex:(NSUInteger)index {
    (void)size, (void)index;
    return nil;
}
- (id)newAccelerationStructureWithSize:(NSUInteger)size
                                offset:(NSUInteger)offset
                         resourceIndex:(NSUInteger)index {
    (void)size, (void)offset, (void)index;
    return nil;
}
- (id)newAccelerationStructureWithDescriptor:(id)descriptor {
    (void)descriptor;
    return nil;
}
- (id)newAccelerationStructureWithDescriptor:(id)descriptor offset:(NSUInteger)offset {
    (void)descriptor, (void)offset;
    return nil;
}

/* The resource `make` makes, if `bytes` of the heap are left. A placement heap does not count: the program does. */
- (id)share:(NSUInteger)bytes at:(NSUInteger)offset make:(id (^)(void))make {
    const BOOL placed = _type == MTLHeapTypePlacement;
    if (placed) {
        if (offset > _size || bytes > _size - offset) return nil;
        bytes = 0;
    }
    NSUInteger used = atomic_load(&_used);
    do {
        if (bytes > _size - used) return nil;
        offset = placed ? offset : used;
    } while (!atomic_compare_exchange_weak(&_used, &used, used + bytes));
    MalumHeapShare *share = [MalumHeapShare new];
    share->_heap = [self retain];
    share->_bytes = bytes;
    share->_offset = offset;
    id resource = make();
    if (resource) objc_setAssociatedObject(resource, &g_share, share, OBJC_ASSOCIATION_RETAIN);
    [share release];
    return resource;
}
- (id)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(NSUInteger)offset {
    return [self share:malum_heap_buffer_size(length).size
                    at:offset
                  make:^{
                    return (id)[_device newBufferWithLength:length options:options];
                  }];
}
- (id)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    return _type == MTLHeapTypePlacement ? nil : [self newBufferWithLength:length options:options offset:0];
}
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor offset:(NSUInteger)offset {
    return [self share:[_device heapTextureSizeAndAlignWithDescriptor:descriptor].size
                    at:offset
                  make:^{
                    return (id)[_device newTextureWithDescriptor:descriptor];
                  }];
}
- (id)newTextureWithDescriptor:(MTLTextureDescriptor *)descriptor {
    return _type == MTLHeapTypePlacement ? nil : [self newTextureWithDescriptor:descriptor offset:0];
}
- (void)dealloc {
    [_label release];
    [super dealloc];
}
@end

id malum_heap_new(id device, MTLHeapDescriptor *descriptor) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      class_addProtocol([MalumHeap class], objc_getProtocol("MTLHeap"));
    });
    /* sparse textures are the one kind that needs a real heap */
    if (descriptor.size == 0 || descriptor.type == MTLHeapTypeSparse) return nil;
    MalumHeap *heap = [MalumHeap new];
    heap->_device = device;
    heap->_size = descriptor.size;
    heap->_type = descriptor.type;
    heap->_options = descriptor.resourceOptions;
    return heap;
}

@interface MalumFence : NSObject {
  @public
    id<MTLDevice> _device;
}
@property(copy) NSString *label;
@end
@implementation MalumFence
- (id<MTLDevice>)device {
    return _device;
}
- (void)dealloc {
    [_label release];
    [super dealloc];
}
@end

id malum_fence_new(id device) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      class_addProtocol([MalumFence class], objc_getProtocol("MTLFence"));
    });
    MalumFence *fence = [MalumFence new];
    fence->_device = device;
    return fence;
}
