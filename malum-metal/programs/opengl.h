/* What Apple's OpenGL on top of Metal gives as the code of a function (opengl.m).
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#import <Foundation/Foundation.h>

/* The function's code as LLVM bitcode, or nil and why. `code` is its bitcodeData, which is not bitcode. */
NSData *malum_opengl_bitcode(id function, NSData *code, char *why, size_t size);
/* What Apple's translator told about it: a property list that OpenGL reads out of the pipeline's reflection; or nil. */
NSData *malum_opengl_told(id function);
