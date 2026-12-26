; A fragment shader that keeps its pixels and writes no colour. The driver uses it for pipelines without a fragment function, which
; draw into the depth and stencil buffers only, as programs do for shadows. build_programs.sh makes AIR of it.
; SPDX-License-Identifier: MIT
source_filename = "rw_depth_only"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx15.0.0"

define void @rw_depth_only_fragment() {
  ret void
}

!air.fragment = !{!0}
!air.version = !{!2}
!0 = !{ptr @rw_depth_only_fragment, !1, !1}
!1 = !{}
!2 = !{i32 2, i32 7, i32 0}
