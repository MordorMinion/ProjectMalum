/* The interface of VideoToolbox's decoder plug-ins, which no SDK has. Layouts and names after WebKit's CMBaseObjectSPI.h and
 * VTVideoDecoderSPI.h; the last members after VideoToolbox of macOS 27.2. WebKit's notice:
 *
 * Copyright (C) 2018-2020 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 *
 * SPDX-License-Identifier: BSD-2-Clause */
#pragma once
#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>

typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef struct OpaqueCMBaseClass *CMBaseClassID;
typedef struct OpaqueVTVideoDecoder *VTVideoDecoderRef;
typedef struct OpaqueVTVideoDecoderSession *VTVideoDecoderSession;
typedef struct OpaqueVTVideoDecoderFrame *VTVideoDecoderFrame;

enum { kCMBaseObjectError_ValueNotAvailable = -12783 };

#pragma pack(push, 4)
typedef struct {
    uintptr_t version; /* 1 */
    size_t derived_storage;
    Boolean (*equal)(CMBaseObjectRef, CMBaseObjectRef);
    OSStatus (*invalidate)(CMBaseObjectRef);
    void (*finalize)(CMBaseObjectRef);
    CFStringRef (*copy_description)(CMBaseObjectRef);
    OSStatus (*copy_property)(CMBaseObjectRef, CFStringRef key, CFAllocatorRef, void *value);
    OSStatus (*set_property)(CMBaseObjectRef, CFStringRef key, CFTypeRef value);
    OSStatus (*barrier)(CMBaseObjectRef);
    const void *protocols;
} CMBaseClass;
typedef struct {
    uintptr_t version; /* 1 */
    OSStatus (*start)(VTVideoDecoderRef, VTVideoDecoderSession, CMVideoFormatDescriptionRef);
    OSStatus (*decode)(VTVideoDecoderRef, VTVideoDecoderFrame, CMSampleBufferRef, VTDecodeFrameFlags,
                       VTDecodeInfoFlags *);
    OSStatus (*copy_supported)(VTVideoDecoderRef, CFDictionaryRef *);
    OSStatus (*set_properties)(VTVideoDecoderRef, CFDictionaryRef);
    OSStatus (*copy_serializable)(VTVideoDecoderRef, CFDictionaryRef *);
    Boolean (*can_accept)(VTVideoDecoderRef, CMVideoFormatDescriptionRef);
    OSStatus (*finish_delayed)(VTVideoDecoderRef);
    void *reserved[3];
} VTVideoDecoderClass;
#pragma pack(pop)
typedef struct {
    const void *reserved;
    const CMBaseClass *base;
} CMBaseVTable;
typedef struct {
    CMBaseVTable base;
    const VTVideoDecoderClass *decoder;
} VTVideoDecoderVTable;

OSStatus CMDerivedObjectCreate(CFAllocatorRef, const CMBaseVTable *, CMBaseClassID, CMBaseObjectRef *);
void *CMBaseObjectGetDerivedStorage(CMBaseObjectRef);
CMBaseClassID VTVideoDecoderGetClassID(void);
CVPixelBufferPoolRef VTDecoderSessionGetPixelBufferPool(VTVideoDecoderSession);
OSStatus VTDecoderSessionSetPixelBufferAttributes(VTVideoDecoderSession, CFDictionaryRef);
OSStatus VTDecoderSessionEmitDecodedFrame(VTVideoDecoderSession, VTVideoDecoderFrame, OSStatus,
                                          VTDecodeInfoFlags, CVImageBufferRef);
