; A fragment shader that draws nothing: DarwinTV's rw_null.metal, which its driver uses in place of CoreAnimation's universal
; shader, written as LLVM assembly because this build has no Metal compiler. build_programs.sh makes AIR of it.
; SPDX-License-Identifier: MIT
source_filename = "rw_null"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx15.0.0"

define <4 x half> @rw_null_fragment() {
  tail call void @air.discard_fragment()
  ret <4 x half> zeroinitializer
}

declare void @air.discard_fragment()

!air.fragment = !{!0}
!air.version = !{!4}
!0 = !{ptr @rw_null_fragment, !1, !3}
!1 = !{!2}
!2 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"half4"}
!3 = !{}
!4 = !{i32 2, i32 7, i32 0}
