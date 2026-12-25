/* What OpenGL draws into for a window (gldrawable.m).
 *
 * SPDX-License-Identifier: MIT */
#pragma once
#import <Foundation/Foundation.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurfaceRef.h>

/* -[MTLDevice newGLDrawable], for the accelerator service of the device */
id malum_gl_drawable(io_service_t accelerator);
/* Whether the surface is one of its pictures, which nobody but the GPU looks at */
BOOL malum_gl_picture(IOSurfaceRef surface);
/* DtvMetalDevice.m keeps the textures of the pictures until it is told this */
void malum_gl_picture_gone(IOSurfaceRef surface);
