/* See Core.h. SPDX-License-Identifier: MIT */
#pragma once

#include "Core.h"

#include <stdlib.h>

static inline LLVMMemoryBufferRef LLVMCreateMemoryBufferWithMemoryRangeCopy(const char *data, size_t size,
                                                                            const char *name) {
    (void)name;
    struct malum_bitcode *b = malloc(sizeof *b + size);
    if (!b) return NULL;
    b->data = memcpy(b + 1, data, size);
    b->size = size;
    return b;
}
static inline void LLVMDisposeMemoryBuffer(LLVMMemoryBufferRef buffer) {
    free(buffer);
}
/* 0 and the module, or not 0. The module points into the bitcode, so it gets a copy that lives as long. */
static inline LLVMBool LLVMParseBitcodeInContext2(LLVMContextRef context, LLVMMemoryBufferRef buffer,
                                                  LLVMModuleRef *module) {
    void *copy = ralloc_size(context, buffer->size);
    const char *error = NULL;
    if (!copy) return 1;
    memcpy(copy, buffer->data, buffer->size);
    *module = air_module_read(context, copy, buffer->size, &error);
    return *module == NULL;
}
