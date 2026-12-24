; A video picture's two planes to RGB, for malum_gpud: Apple's texture unit does this for CoreAnimation's shaders.
; build_rwa_software.sh makes AIR of it with llvm-as.
; SPDX-License-Identifier: MIT
source_filename = "ycbcr_frag"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx15.0.0"

; %k: what red, green and blue are made of (luma, Cb, Cr and 1), then from pixels to texture coordinates: the factors for
; luma and for chroma, and what to add for chroma.
define <4 x float> @ycbcr_frag(<4 x float> %position, ptr addrspace(1) %luma, ptr addrspace(1) %chroma, ptr addrspace(2) %linear, ptr addrspace(2) %k) {
  %pixel = shufflevector <4 x float> %position, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %pscale = getelementptr inbounds <4 x float>, ptr addrspace(2) %k, i64 3
  %scale = load <4 x float>, ptr addrspace(2) %pscale, align 16
  %padd = getelementptr inbounds <4 x float>, ptr addrspace(2) %k, i64 4
  %add = load <4 x float>, ptr addrspace(2) %padd, align 16
  %lscale = shufflevector <4 x float> %scale, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %cscale = shufflevector <4 x float> %scale, <4 x float> poison, <2 x i32> <i32 2, i32 3>
  %cadd = shufflevector <4 x float> %add, <4 x float> poison, <2 x i32> <i32 0, i32 1>
  %lat = fmul <2 x float> %pixel, %lscale
  %cmul = fmul <2 x float> %pixel, %cscale
  %cat = fadd <2 x float> %cmul, %cadd
  %lread = tail call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %luma, ptr addrspace(2) %linear, <2 x float> %lat, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %cread = tail call { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1) %chroma, ptr addrspace(2) %linear, <2 x float> %cat, i1 true, <2 x i32> zeroinitializer, i1 true, float 0.0, float 0.0, i32 0)
  %l = extractvalue { <4 x float>, i8 } %lread, 0
  %c = extractvalue { <4 x float>, i8 } %cread, 0
  %lc = shufflevector <4 x float> %l, <4 x float> %c, <4 x i32> <i32 0, i32 4, i32 5, i32 poison>
  %ycc = insertelement <4 x float> %lc, float 1.0, i64 3
  %red = load <4 x float>, ptr addrspace(2) %k, align 16
  %pgreen = getelementptr inbounds <4 x float>, ptr addrspace(2) %k, i64 1
  %green = load <4 x float>, ptr addrspace(2) %pgreen, align 16
  %pblue = getelementptr inbounds <4 x float>, ptr addrspace(2) %k, i64 2
  %blue = load <4 x float>, ptr addrspace(2) %pblue, align 16
  %r = tail call float @air.dot.v4f32(<4 x float> %ycc, <4 x float> %red)
  %g = tail call float @air.dot.v4f32(<4 x float> %ycc, <4 x float> %green)
  %b = tail call float @air.dot.v4f32(<4 x float> %ycc, <4 x float> %blue)
  %o1 = insertelement <4 x float> <float poison, float poison, float poison, float 1.0>, float %r, i64 0
  %o2 = insertelement <4 x float> %o1, float %g, i64 1
  %o3 = insertelement <4 x float> %o2, float %b, i64 2
  ret <4 x float> %o3
}

declare { <4 x float>, i8 } @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>, i1, <2 x i32>, i1, float, float, i32)
declare float @air.dot.v4f32(<4 x float>, <4 x float>)

!air.version = !{!0}
!air.language_version = !{!1}
!air.fragment = !{!2}
!0 = !{i32 2, i32 7, i32 0}
!1 = !{!"Metal", i32 3, i32 2, i32 0}
!2 = !{ptr @ycbcr_frag, !3, !4}
!3 = !{!5}
!4 = !{!6, !7, !8, !9, !10}
!5 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!6 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"position"}
!7 = !{i32 1, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"luma"}
!8 = !{i32 2, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float, sample>", !"air.arg_name", !"chroma"}
!9 = !{i32 3, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", !"air.arg_name", !"linear"}
!10 = !{i32 4, !"air.buffer", !"air.buffer_size", i32 80, !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 80, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"k"}
