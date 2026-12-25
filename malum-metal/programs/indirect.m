/* Indirect command buffers for MalumMaliMetal. The layout is in indirect.h; the driver reads the commands when the command
 * buffer that executes them runs, and draws them one by one.
 *
 * SPDX-License-Identifier: MIT */
#import <objc/runtime.h>
#import <pthread.h>

#import "indirect.h"

/* A buffer in a command: the number of an entry of the table the command names, plus one. Table 0 is what the processor has
 * set, the others are made by malum_icb_will_be_written(). */
enum { TABLES = 256 };

@interface MalumIndirectTable : NSObject {
  @public
    NSMutableArray *_buffers; /* NSNull: none */
    NSMutableData *_offsets;  /* size_t */
}
@end
@implementation MalumIndirectTable
- (instancetype)init {
    if ((self = [super init])) {
        _buffers = [NSMutableArray new];
        _offsets = [NSMutableData new];
    }
    return self;
}
- (void)dealloc {
    [_buffers release];
    [_offsets release];
    [super dealloc];
}
@end

@interface MalumIndirectCommandBuffer : NSObject {
  @public
    id<MTLDevice> _device;
    NSString *_label;
    MTLIndirectCommandBufferDescriptor *_descriptor;
    uint32_t *_words; /* in _backing, or its own memory */
    id<MTLBuffer> _backing;
    NSUInteger _count, _vertexSlots, _fragmentSlots, _threadgroupSlots, _stride;
    MalumIndirectTable *_set;    /* table 0 */
    NSMapTable *_numbers;        /* a buffer's entry in it */
    NSMutableDictionary *_later; /* the other tables by their number */
    uint32_t _epoch;
}
- (uint32_t *)command:(NSUInteger)at;
- (void)set:(id)buffer offset:(NSUInteger)offset in:(uint32_t *)words;
@end

/* What a program encodes a command with. Both kinds, because the methods they share mean the same. */
@interface MalumIndirectCommand : NSObject {
  @public
    MalumIndirectCommandBuffer *_buffer;
    NSUInteger _at;
}
@end

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static NSMapTable *g_pipelines; /* number to pipeline, neither retained */
static uint32_t g_pipeline_number;
static char g_number_key, g_icb_key;

uint32_t malum_pipeline_number(id pipeline) {
    if (!pipeline) return 0;
    pthread_mutex_lock(&g_lock);
    uint32_t number = [objc_getAssociatedObject(pipeline, &g_number_key) unsignedIntValue];
    if (!number) {
        if (!g_pipelines)
            g_pipelines = [[NSMapTable alloc]
                initWithKeyOptions:NSPointerFunctionsOpaqueMemory | NSPointerFunctionsIntegerPersonality
                      valueOptions:NSPointerFunctionsOpaqueMemory | NSPointerFunctionsOpaquePersonality
                          capacity:16];
        number = ++g_pipeline_number;
        NSMapInsert(g_pipelines, (void *)(uintptr_t)number, pipeline);
        objc_setAssociatedObject(pipeline, &g_number_key, @(number), OBJC_ASSOCIATION_RETAIN);
    }
    pthread_mutex_unlock(&g_lock);
    return number;
}
void malum_pipeline_gone(id pipeline) {
    pthread_mutex_lock(&g_lock);
    const uint32_t number = [objc_getAssociatedObject(pipeline, &g_number_key) unsignedIntValue];
    if (number) NSMapRemove(g_pipelines, (void *)(uintptr_t)number);
    pthread_mutex_unlock(&g_lock);
}
static id pipeline_of(uint32_t number) {
    pthread_mutex_lock(&g_lock);
    id pipeline = number && g_pipelines ? [(id)NSMapGet(g_pipelines, (void *)(uintptr_t)number) retain] : nil;
    pthread_mutex_unlock(&g_lock);
    return [pipeline autorelease];
}

@implementation MalumIndirectCommandBuffer
- (uint32_t *)command:(NSUInteger)at {
    return _words + ICB_HEAD + at * _stride;
}
/* Two words for a buffer: its entry in table 0 plus one, and the offset */
- (void)set:(id)buffer offset:(NSUInteger)offset in:(uint32_t *)words {
    if (!buffer) {
        words[0] = words[1] = 0;
        return;
    }
    @synchronized(_set) {
        NSNumber *entry = [_numbers objectForKey:buffer];
        if (!entry) {
            entry = @(_set->_buffers.count);
            [_set->_buffers addObject:buffer];
            [_numbers setObject:entry forKey:buffer];
        }
        words[0] = entry.unsignedIntValue + 1;
        words[1] = (uint32_t)offset;
    }
}
- (void)dealloc {
    if (!_backing) free(_words);
    objc_setAssociatedObject(_backing, &g_icb_key, nil, OBJC_ASSOCIATION_ASSIGN);
    [_backing release];
    [_label release];
    [_descriptor release];
    [_set release];
    [_numbers release];
    [_later release];
    [super dealloc];
}

- (NSUInteger)size {
    return _count;
}
- (id)indirectRenderCommandAtIndex:(NSUInteger)at {
    if (at >= _count) return nil;
    MalumIndirectCommand *command = [[MalumIndirectCommand new] autorelease];
    command->_buffer = [self retain];
    command->_at = at;
    return command;
}
- (id)indirectComputeCommandAtIndex:(NSUInteger)at {
    return [self indirectRenderCommandAtIndex:at];
}
- (void)resetWithRange:(NSRange)range {
    malum_icb_reset(self, range);
}
/* A shader gets it through an argument encoder. */
- (MTLResourceID)gpuResourceID {
    return (MTLResourceID){0};
}

/* as a resource */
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
- (NSUInteger)allocatedSize {
    return (ICB_HEAD + _count * _stride) * 4;
}
- (NSUInteger)storageMode {
    return MTLStorageModeShared;
}
- (NSUInteger)cpuCacheMode {
    return MTLCPUCacheModeDefaultCache;
}
- (NSUInteger)hazardTrackingMode {
    return MTLHazardTrackingModeDefault;
}
- (NSUInteger)resourceOptions {
    return 0;
}
- (NSUInteger)setPurgeableState:(NSUInteger)state {
    (void)state;
    return MTLPurgeableStateNonVolatile;
}
- (kern_return_t)setOwnerWithIdentity:(task_id_token_t)identity {
    (void)identity; /* the program's own memory */
    return KERN_SUCCESS;
}
- (id)heap {
    return nil;
}
- (NSUInteger)heapOffset {
    return 0;
}
- (BOOL)isAliasable {
    return NO;
}
- (void)makeAliasable {
}
@end

@implementation MalumIndirectCommand
- (void)dealloc {
    [_buffer release];
    [super dealloc];
}
- (uint32_t *)words {
    uint32_t *words = [_buffer command:_at];
    words[ICB_TABLE] = 0;
    return words;
}
- (void)set:(id)buffer offset:(NSUInteger)offset slot:(NSUInteger)slot fragment:(BOOL)fragment {
    if (slot >= malum_icb_slots(_buffer, fragment)) return;
    const NSUInteger first = ICB_WORDS + (fragment ? 2 * _buffer->_vertexSlots : 0);
    [_buffer set:buffer offset:offset in:[self words] + first + 2 * slot];
}
- (void)is:(unsigned)kind arguments:(const uint32_t *)arguments count:(unsigned)count {
    uint32_t *words = [self words];
    for (unsigned i = 0; i < count; i++)
        words[ICB_ARGS + i] = arguments[i];
    words[ICB_KIND] = kind;
}
- (void)reset {
    malum_icb_reset(_buffer, NSMakeRange(_at, 1));
}

- (void)setRenderPipelineState:(id)state {
    [self words][ICB_PIPELINE] = malum_pipeline_number(state);
}
- (void)setComputePipelineState:(id)state {
    [self setRenderPipelineState:state];
}
- (void)setVertexBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    [self set:buffer offset:offset slot:index fragment:NO];
}
- (void)setKernelBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    [self set:buffer offset:offset slot:index fragment:NO];
}
- (void)setFragmentBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
    [self set:buffer offset:offset slot:index fragment:YES];
}
- (void)drawPrimitives:(NSUInteger)primitive
           vertexStart:(NSUInteger)start
           vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)instances
          baseInstance:(NSUInteger)first {
    const uint32_t a[] = {(uint32_t)primitive, (uint32_t)start, (uint32_t)count, (uint32_t)instances,
                          (uint32_t)first};
    [self is:ICB_DRAW arguments:a count:5];
}
- (void)drawIndexedPrimitives:(NSUInteger)primitive
                   indexCount:(NSUInteger)count
                    indexType:(NSUInteger)type
                  indexBuffer:(id)buffer
            indexBufferOffset:(NSUInteger)offset
                instanceCount:(NSUInteger)instances
                   baseVertex:(NSInteger)vertex
                 baseInstance:(NSUInteger)first {
    uint32_t a[8] = {(uint32_t)primitive, (uint32_t)count,  (uint32_t)type,
                     (uint32_t)instances, (uint32_t)vertex, (uint32_t)first};
    [_buffer set:buffer offset:offset in:a + 6];
    [self is:ICB_DRAW_INDEXED arguments:a count:8];
}
- (void)concurrentDispatchThreadgroups:(MTLSize)groups threadsPerThreadgroup:(MTLSize)size {
    [self dispatch:ICB_GROUPS grid:groups size:size];
}
- (void)concurrentDispatchThreads:(MTLSize)threads threadsPerThreadgroup:(MTLSize)size {
    [self dispatch:ICB_THREADS grid:threads size:size];
}
- (void)dispatch:(unsigned)kind grid:(MTLSize)grid size:(MTLSize)size {
    const uint32_t a[] = {(uint32_t)grid.width, (uint32_t)grid.height, (uint32_t)grid.depth,
                          (uint32_t)size.width, (uint32_t)size.height, (uint32_t)size.depth};
    [self is:kind arguments:a count:6];
}
- (void)state:(uint32_t)value flag:(uint32_t)flag shift:(unsigned)shift {
    uint32_t *words = [self words];
    words[ICB_STATE] = (words[ICB_STATE] & ~(0xffu << shift)) | ((uint32_t)value & 0x7f) << shift | flag;
}
- (void)setCullMode:(NSUInteger)mode {
    [self state:(uint32_t)mode flag:ICB_CULL shift:0];
}
- (void)setFrontFacingWinding:(NSUInteger)winding {
    [self state:(uint32_t)winding flag:ICB_WINDING shift:8];
}
- (void)setTriangleFillMode:(NSUInteger)mode {
    [self state:(uint32_t)mode flag:ICB_FILL shift:16];
}
- (void)setDepthClipMode:(NSUInteger)mode {
    [self state:(uint32_t)mode flag:(uint32_t)ICB_CLIP shift:24];
}
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp {
    const float values[] = {bias, slope, clamp};
    memcpy([self words] + ICB_BIAS, values, sizeof values);
}
- (void)setDepthStencilState:(id)state {
    [self words][ICB_DEPTH] = malum_pipeline_number(state);
}
- (void)setVertexBuffer:(id)buffer
                 offset:(NSUInteger)offset
        attributeStride:(NSUInteger)stride
                atIndex:(NSUInteger)index {
    (void)stride; /* the pipeline's; one of its own is what supportDynamicAttributeStride would allow */
    [self setVertexBuffer:buffer offset:offset atIndex:index];
}
- (void)setKernelBuffer:(id)buffer
                 offset:(NSUInteger)offset
        attributeStride:(NSUInteger)stride
                atIndex:(NSUInteger)index {
    (void)stride;
    [self setKernelBuffer:buffer offset:offset atIndex:index];
}
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index {
    if (index < _buffer->_threadgroupSlots)
        [self words][_buffer->_stride - _buffer->_threadgroupSlots + index] = (uint32_t)length;
}
- (void)setImageblockWidth:(NSUInteger)width height:(NSUInteger)height {
    (void)width, (void)height; /* the threadgroup's */
}
- (void)setStageInRegion:(MTLRegion)region {
    (void)region;
}
/* Commands of the kinds malum_icb_new() refuses */
- (void)drawPatches:(NSUInteger)points
                                patchStart:(NSUInteger)start
                                patchCount:(NSUInteger)count
                          patchIndexBuffer:(id)indices
                    patchIndexBufferOffset:(NSUInteger)offset
                             instanceCount:(NSUInteger)instances
                              baseInstance:(NSUInteger)first
                  tessellationFactorBuffer:(id)factors
            tessellationFactorBufferOffset:(NSUInteger)factorOffset
    tessellationFactorBufferInstanceStride:(NSUInteger)stride {
}
- (void)drawIndexedPatches:(NSUInteger)points
                                patchStart:(NSUInteger)start
                                patchCount:(NSUInteger)count
                          patchIndexBuffer:(id)indices
                    patchIndexBufferOffset:(NSUInteger)offset
                   controlPointIndexBuffer:(id)controls
             controlPointIndexBufferOffset:(NSUInteger)controlOffset
                             instanceCount:(NSUInteger)instances
                              baseInstance:(NSUInteger)first
                  tessellationFactorBuffer:(id)factors
            tessellationFactorBufferOffset:(NSUInteger)factorOffset
    tessellationFactorBufferInstanceStride:(NSUInteger)stride {
}
- (void)setObjectBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
}
- (void)setMeshBuffer:(id)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index {
}
- (void)setObjectThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index {
}
- (void)drawMeshThreadgroups:(MTLSize)grid
    threadsPerObjectThreadgroup:(MTLSize)object
      threadsPerMeshThreadgroup:(MTLSize)mesh {
}
- (void)drawMeshThreads:(MTLSize)grid
    threadsPerObjectThreadgroup:(MTLSize)object
      threadsPerMeshThreadgroup:(MTLSize)mesh {
}
/* The commands run one after the other anyway. */
- (void)setBarrier {
}
- (void)clearBarrier {
}
@end

static MalumIndirectCommandBuffer *of(id icb) {
    return icb;
}

BOOL malum_icb_is(id object) {
    return [object isKindOfClass:[MalumIndirectCommandBuffer class]];
}

id malum_icb_new(id device, MTLIndirectCommandBufferDescriptor *descriptor, NSUInteger count) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
      class_addProtocol([MalumIndirectCommandBuffer class], objc_getProtocol("MTLIndirectCommandBuffer"));
      class_addProtocol([MalumIndirectCommand class], objc_getProtocol("MTLIndirectRenderCommand"));
      class_addProtocol([MalumIndirectCommand class], objc_getProtocol("MTLIndirectComputeCommand"));
    });
    const NSUInteger known = MTLIndirectCommandTypeDraw | MTLIndirectCommandTypeDrawIndexed |
                             MTLIndirectCommandTypeConcurrentDispatch |
                             MTLIndirectCommandTypeConcurrentDispatchThreads;
    if (count == 0 || (descriptor.commandTypes & ~known) != 0) return nil;
    const BOOL compute = (descriptor.commandTypes & (MTLIndirectCommandTypeConcurrentDispatch |
                                                     MTLIndirectCommandTypeConcurrentDispatchThreads)) != 0;
    MalumIndirectCommandBuffer *icb = [MalumIndirectCommandBuffer new];
    icb->_device = device;
    icb->_descriptor = [descriptor copy];
    icb->_count = count;
    if (!descriptor.inheritBuffers) {
        icb->_vertexSlots =
            compute ? descriptor.maxKernelBufferBindCount : descriptor.maxVertexBufferBindCount;
        icb->_fragmentSlots = compute ? 0 : descriptor.maxFragmentBufferBindCount;
    }
    icb->_threadgroupSlots = compute ? descriptor.maxKernelThreadgroupMemoryBindCount : 0;
    icb->_stride = ICB_WORDS + 2 * (icb->_vertexSlots + icb->_fragmentSlots) + icb->_threadgroupSlots;
    icb->_words = calloc(ICB_HEAD + count * icb->_stride, 4);
    if (!icb->_words) {
        [icb release];
        return nil;
    }
    icb->_words[ICB_STRIDE] = (uint32_t)icb->_stride;
    icb->_words[ICB_FRAGMENT] = (uint32_t)(ICB_WORDS + 2 * icb->_vertexSlots);
    icb->_words[ICB_COUNT] = (uint32_t)count;
    icb->_set = [MalumIndirectTable new];
    icb->_numbers = [[NSMapTable alloc]
        initWithKeyOptions:NSPointerFunctionsOpaqueMemory | NSPointerFunctionsObjectPointerPersonality
              valueOptions:NSPointerFunctionsStrongMemory
                  capacity:16];
    icb->_later = [NSMutableDictionary new];
    return icb;
}

BOOL malum_icb_inherits_buffers(id icb) {
    return of(icb)->_descriptor.inheritBuffers;
}
NSUInteger malum_icb_slots(id icb, BOOL fragment) {
    return fragment ? of(icb)->_fragmentSlots : of(icb)->_vertexSlots;
}

/* The buffer that two words of a command mean */
static struct malum_icb_buffer meant(MalumIndirectCommandBuffer *icb, uint32_t table, const uint32_t *words) {
    struct malum_icb_buffer found = {nil, 0};
    MalumIndirectTable *t = table ? [icb->_later objectForKey:@(table)] : icb->_set;
    const uint32_t entry = words[0];
    if (t && entry != 0 && entry <= t->_buffers.count) {
        id buffer = [t->_buffers objectAtIndex:entry - 1];
        found.buffer = buffer == [NSNull null] ? nil : buffer;
        found.offset = words[1];
        if (table) found.offset += ((const size_t *)t->_offsets.bytes)[entry - 1];
    }
    return found;
}

BOOL malum_icb_read(id object, NSUInteger at, struct malum_icb_command *command) {
    MalumIndirectCommandBuffer *icb = object;
    if (at >= icb->_count) return NO;
    const uint32_t *words = [icb command:at];
    command->kind = words[ICB_KIND];
    if (command->kind == ICB_NOTHING || command->kind > ICB_THREADS) return NO;
    command->args = (const int32_t *)words + ICB_ARGS;
    MTLIndirectCommandBufferDescriptor *d = icb->_descriptor;
    uint32_t state = words[ICB_STATE];
    if (d.inheritCullMode) state &= ~ICB_CULL;
    if (d.inheritFrontFacingWinding) state &= ~ICB_WINDING;
    if (d.inheritTriangleFillMode) state &= ~ICB_FILL;
    if (d.inheritDepthClipMode) state &= ~(uint32_t)ICB_CLIP;
    command->state = state;
    command->bias = d.inheritDepthBias ? NULL : (const float *)words + ICB_BIAS;
    command->depth = d.inheritDepthStencilState ? nil : pipeline_of(words[ICB_DEPTH]);
    command->threadgroup = icb->_threadgroupSlots ? words + icb->_stride - icb->_threadgroupSlots : NULL;
    command->threadgroups = (unsigned)icb->_threadgroupSlots;
    command->pipeline = icb->_descriptor.inheritPipelineState ? nil : pipeline_of(words[ICB_PIPELINE]);
    if (!command->pipeline && !icb->_descriptor.inheritPipelineState) return NO;
    command->index = command->kind == ICB_DRAW_INDEXED ? meant(icb, words[ICB_TABLE], words + ICB_ARGS + 6)
                                                       : (struct malum_icb_buffer){nil, 0};
    return YES;
}
struct malum_icb_buffer malum_icb_buffer_at(id object, NSUInteger at, BOOL fragment, NSUInteger slot) {
    MalumIndirectCommandBuffer *icb = object;
    const uint32_t *words = [icb command:at];
    return meant(icb, words[ICB_TABLE], words + ICB_WORDS + 2 * ((fragment ? icb->_vertexSlots : 0) + slot));
}

void malum_icb_reset(id object, NSRange range) {
    MalumIndirectCommandBuffer *icb = object;
    for (NSUInteger i = range.location; i < NSMaxRange(range) && i < icb->_count; i++)
        memset([icb command:i], 0, icb -> _stride * 4);
}
void malum_icb_copy(id source, NSRange range, id destination, NSUInteger at) {
    MalumIndirectCommandBuffer *from = source, *to = destination;
    for (NSUInteger i = 0; i < range.length && range.location + i < from->_count && at + i < to->_count;
         i++) {
        const uint32_t *words = [from command:range.location + i];
        uint32_t *out = [to command:at + i];
        memset(out, 0, to->_stride * 4);
        memcpy(out, words, ICB_WORDS * 4);
        out[ICB_TABLE] = 0; /* the numbers of the other buffer's tables mean nothing here */
        if (words[ICB_KIND] == ICB_DRAW_INDEXED) {
            const struct malum_icb_buffer index = meant(from, words[ICB_TABLE], words + ICB_ARGS + 6);
            [to set:index.buffer offset:index.offset in:out + ICB_ARGS + 6];
        }
        for (int fragment = 0; fragment < 2; fragment++)
            for (NSUInteger slot = 0;
                 slot < malum_icb_slots(from, fragment) && slot < malum_icb_slots(to, fragment); slot++) {
                const struct malum_icb_buffer b =
                    malum_icb_buffer_at(from, range.location + i, fragment, slot);
                [to set:b.buffer
                    offset:b.offset
                        in:out + ICB_WORDS + 2 * ((fragment ? to->_vertexSlots : 0) + slot)];
            }
    }
}

id malum_icb_of_backing(id buffer) {
    return objc_getAssociatedObject(buffer, &g_icb_key);
}
id malum_icb_backing(id icb) {
    return of(icb)->_backing;
}
id malum_icb_make_backing(id object) {
    MalumIndirectCommandBuffer *icb = object;
    @synchronized(icb->_set) {
        if (!icb->_backing) {
            const NSUInteger bytes = icb.allocatedSize;
            id<MTLBuffer> buffer = [icb->_device newBufferWithLength:bytes options:0];
            if (!buffer) return nil;
            memcpy(buffer.contents, icb->_words, bytes);
            free(icb->_words);
            icb->_words = buffer.contents;
            icb->_backing = buffer;
            objc_setAssociatedObject(buffer, &g_icb_key, icb, OBJC_ASSOCIATION_ASSIGN);
        }
    }
    return icb->_backing;
}
void malum_icb_will_be_written(id object, id const *buffers, const size_t *offsets, unsigned count) {
    MalumIndirectCommandBuffer *icb = object;
    MalumIndirectTable *table = [MalumIndirectTable new];
    for (unsigned i = 0; i < count; i++)
        [table->_buffers addObject:buffers[i] ?: [NSNull null]];
    [table->_offsets appendBytes:offsets length:count * sizeof(size_t)];
    const uint32_t epoch = ++icb->_epoch;
    [icb->_later setObject:table forKey:@(epoch)];
    [table release];
    if (epoch > TABLES) [icb->_later removeObjectForKey:@(epoch - TABLES)];
    icb->_words[ICB_EPOCH] = epoch;
}
