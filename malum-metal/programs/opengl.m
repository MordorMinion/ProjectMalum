/* Functions of OpenGL. AppleMetalOpenGLRenderer makes its functions with -newFunctionWithGLCoreIR:inputsDescription:functionType:
 * and -newFunctionWithPluginData:bitcodeType:, and what they have as code is not LLVM bitcode but what OpenGL's own compiler
 * made of GLSL, or a description of the fixed pipeline's state. Metal's compiler service gives both to a library that belongs to
 * AppleMetalOpenGLRenderer, which makes a module of ordinary Metal functions of them, before the driver's compiler sees it.
 * Here is no driver's compiler in that service, so the same library does it in the program itself.
 *
 * SPDX-License-Identifier: MIT */
#import "opengl.h"

#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>

typedef struct LLVMOpaqueContext *LLVMContextRef;
typedef struct LLVMOpaqueModule *LLVMModuleRef;
typedef struct LLVMOpaqueMemoryBuffer *LLVMMemoryBufferRef;

static struct {
    bool usable;
    char why[200];
    /* AppleMetalOpenGLRenderer's; the last two are what it wants to tell the program, for free() */
    LLVMModuleRef (*generate)(LLVMContextRef, const void *code, size_t size, const void *state,
                              size_t state_size, void **told, size_t *told_size);
    LLVMContextRef (*context_create)(void);
    void (*context_dispose)(LLVMContextRef);
    void (*module_dispose)(LLVMModuleRef);
    LLVMMemoryBufferRef (*write_bitcode)(LLVMModuleRef);
    const char *(*buffer_start)(LLVMMemoryBufferRef);
    size_t (*buffer_size)(LLVMMemoryBufferRef);
    void (*buffer_dispose)(LLVMMemoryBufferRef);
} g;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_bitcode_key, g_told_key;

static void load(void) {
    static const char *const names[] = {
        "/System/Library/Extensions/AppleMetalOpenGLRenderer.bundle/Contents/PlugIns/libGLDPlugin32023.dylib",
        "/System/Library/PrivateFrameworks/GPUCompiler.framework/Versions/32023/Libraries/libLLVM.dylib"};
    void *plugin = dlopen(names[0], RTLD_NOW | RTLD_LOCAL),
         *llvm = plugin ? dlopen(names[1], RTLD_NOW | RTLD_LOCAL) : NULL;
    if (!llvm) {
        snprintf(g.why, sizeof g.why, "%s", dlerror());
        return;
    }
    void (*initialize)(void) = (void (*)(void))dlsym(plugin, "oglCodeGenServiceInitialize");
    struct {
        void **to, *from;
        const char *name;
    } want[] = {
        {(void **)&g.generate, plugin, "oglCodeGenServiceGenerateIRWithPluginDataAndPluginReturnData"},
        {(void **)&g.context_create, llvm, "LLVMContextCreate"},
        {(void **)&g.context_dispose, llvm, "LLVMContextDispose"},
        {(void **)&g.module_dispose, llvm, "LLVMDisposeModule"},
        {(void **)&g.write_bitcode, llvm, "LLVMWriteBitcodeToMemoryBuffer"},
        {(void **)&g.buffer_start, llvm, "LLVMGetBufferStart"},
        {(void **)&g.buffer_size, llvm, "LLVMGetBufferSize"},
        {(void **)&g.buffer_dispose, llvm, "LLVMDisposeMemoryBuffer"},
    };
    for (size_t i = 0; i < sizeof want / sizeof *want; i++)
        if (!(*want[i].to = dlsym(want[i].from, want[i].name))) {
            snprintf(g.why, sizeof g.why, "Apple's libraries have no %s", want[i].name);
            return;
        }
    if (!initialize) {
        snprintf(g.why, sizeof g.why, "Apple's libraries have no oglCodeGenServiceInitialize");
        return;
    }
    initialize();
    g.usable = true;
}

static id ask(id object, const char *what) {
    SEL selector = sel_getUid(what);
    return [object respondsToSelector:selector] ? ((id(*)(id, SEL))objc_msgSend)(object, selector) : nil;
}

NSData *malum_opengl_told(id function) {
    return function ? objc_getAssociatedObject(function, &g_told_key) : nil;
}

NSData *malum_opengl_bitcode(id function, NSData *code, char *why, size_t size) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    NSData *made = objc_getAssociatedObject(function, &g_bitcode_key);
    if (made) return made;
    pthread_once(&once, load);
    if (!g.usable) {
        snprintf(why, size, "OpenGL's functions cannot be translated: %s", g.why);
        return nil;
    }
    NSData *state = ask(function, "pluginData");
    void *told = NULL;
    size_t told_size = 0;
    pthread_mutex_lock(&g_lock);
    LLVMContextRef context = g.context_create();
    LLVMModuleRef module =
        g.generate(context, code.bytes, code.length, state.bytes, state.length, &told, &told_size);
    if (module) {
        LLVMMemoryBufferRef buffer = g.write_bitcode(module);
        made = [NSData dataWithBytes:g.buffer_start(buffer) length:g.buffer_size(buffer)];
        g.buffer_dispose(buffer);
        g.module_dispose(module);
    }
    g.context_dispose(context);
    pthread_mutex_unlock(&g_lock);
    if (told && told_size)
        objc_setAssociatedObject(function, &g_told_key, [NSData dataWithBytes:told length:told_size],
                                 OBJC_ASSOCIATION_RETAIN);
    free(told);
    if (!made) {
        snprintf(
            why, size,
            "Apple's translator made nothing of a function of OpenGL with %lu bytes of code and %lu of state",
            (unsigned long)code.length, (unsigned long)state.length);
        return nil;
    }
    objc_setAssociatedObject(function, &g_bitcode_key, made, OBJC_ASSOCIATION_RETAIN);
    return made;
}
