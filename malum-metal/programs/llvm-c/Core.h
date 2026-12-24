/* The part of LLVM's C interface that malum-air2v3d/runtime/air_stitch.c uses to read a module's metadata, on the bitcode
 * reader libmalum-rwa.dylib already has (HakiOS' air_module.h). A value is a metadata node here; one that holds a value of the
 * module (a function, a number) stands for that value.
 *
 * SPDX-License-Identifier: MIT */
#pragma once

#include "air_module.h"
#include "util/ralloc.h"

#include <stdbool.h>
#include <string.h>

typedef void *LLVMContextRef;
typedef struct air_module *LLVMModuleRef;
typedef struct air_md *LLVMValueRef;
typedef struct malum_bitcode {
    const void *data;
    size_t size;
} *LLVMMemoryBufferRef;
typedef int LLVMBool;

static inline LLVMContextRef LLVMContextCreate(void) {
    return ralloc_context(NULL);
}
static inline void LLVMContextDispose(LLVMContextRef context) {
    ralloc_free(context);
}
/* The module lives in its context. */
static inline void LLVMDisposeModule(LLVMModuleRef module) {
    (void)module;
}

static inline const struct air_named_md *malum_named_metadata(LLVMModuleRef module, const char *name) {
    for (unsigned i = 0; i < module->num_named_md; ++i)
        if (!strcmp(module->named_md[i].name, name)) return &module->named_md[i];
    return NULL;
}
static inline unsigned LLVMGetNamedMetadataNumOperands(LLVMModuleRef module, const char *name) {
    const struct air_named_md *found = malum_named_metadata(module, name);
    return found ? found->num_ops : 0;
}
static inline void LLVMGetNamedMetadataOperands(LLVMModuleRef module, const char *name, LLVMValueRef *out) {
    const struct air_named_md *found = malum_named_metadata(module, name);
    if (found) memcpy(out, found->ops, found->num_ops * sizeof *out);
}

static inline LLVMValueRef LLVMIsAMDNode(LLVMValueRef v) {
    return v && v->kind == AIR_MD_NODE ? v : NULL;
}
static inline unsigned LLVMGetMDNodeNumOperands(LLVMValueRef v) {
    return v->kind == AIR_MD_NODE ? v->num_ops : 0;
}
static inline void LLVMGetMDNodeOperands(LLVMValueRef v, LLVMValueRef *out) {
    memcpy(out, v->ops, v->num_ops * sizeof *out);
}
static inline LLVMValueRef LLVMIsAMDString(LLVMValueRef v) {
    return v && v->kind == AIR_MD_STRING ? v : NULL;
}
static inline const char *LLVMGetMDString(LLVMValueRef v, unsigned *length) {
    *length = v->len;
    return air_md_string(v);
}

static inline LLVMValueRef LLVMIsAConstantInt(LLVMValueRef v) {
    uint64_t number;
    return v && v->kind == AIR_MD_VALUE && v->value->type->kind == AIR_TYPE_INT &&
                   air_const_uint(v->value, &number)
               ? v
               : NULL;
}
static inline long long LLVMConstIntGetSExtValue(LLVMValueRef v) {
    const unsigned unused = v->value->type->bits < 64 ? 64 - v->value->type->bits : 0;
    uint64_t number = 0;
    (void)air_const_uint(v->value, &number);
    return (long long)(number << unused) >> unused;
}

/* A function is found through the casts around it, so nothing is a constant expression here. */
static inline LLVMValueRef LLVMIsAConstantExpr(LLVMValueRef v) {
    (void)v;
    return NULL;
}
static inline LLVMValueRef LLVMGetOperand(LLVMValueRef v, unsigned i) {
    (void)v;
    (void)i;
    return NULL;
}
static inline const struct air_value *malum_function(LLVMValueRef v) {
    const struct air_value *value = v && v->kind == AIR_MD_VALUE ? v->value : NULL;
    for (const struct air_constant *k; (k = air_value_as_constant(value));)
        value = k->ckind == AIR_CONST_EXPR && k->num_operands ? k->operands[0] : NULL;
    return value && value->kind == AIR_VALUE_FUNCTION ? value : NULL;
}
static inline LLVMValueRef LLVMIsAFunction(LLVMValueRef v) {
    return malum_function(v) ? v : NULL;
}
static inline const char *LLVMGetValueName2(LLVMValueRef v, size_t *length) {
    const char *name = malum_function(v)->name;
    *length = name ? strlen(name) : 0;
    return name ? name : "";
}
