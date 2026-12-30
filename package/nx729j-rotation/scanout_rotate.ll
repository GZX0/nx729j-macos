; SPDX-License-Identifier: MIT
; Derived from UniXNU/AdrenoMetal shaders/scanout_convert.ll
; https://github.com/UniXNU/AdrenoMetal/blob/a28c12ee2abee7ad6297c43f54a2629a6c3c33d1/shaders/scanout_convert.ll
; Copyright (c) 2026 NativeMetal contributors. See LICENSE in this directory.
;
; Experimental full-frame NX729J rotation. Dispatch 70 x 310 groups of 16 x 8
; over the physical 1116 x 2480 destination, NOT over the logical source.
; Buffers match GpuScanoutPresenter.h. 0 source, 1 destination, 2 half-code
; table (rotate_u8 only, 65536 uchars), 3 uint4 {srcW, srcH, srcPitch, dstPitch}.
; Both pitches count uint32_t words. Host must validate allocation lengths,
; alignment, non-overlap, exact destination dimensions and producer fences.
; Half pixels are RGBA16F converted to opaque BGRX using the caller's table.
; BGRA pixels retain all 32 bits, matching NxLandscape.h rather than forcing
; a new alpha value. Partial rectangles must remain on the CPU path.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

define void @nx729j_rotate_u8(ptr addrspace(1) noundef readonly "air-buffer-no-alias" %src, ptr addrspace(1) noundef "air-buffer-no-alias" %dst, ptr addrspace(1) noundef readonly "air-buffer-no-alias" %table, ptr addrspace(2) noundef readonly align 16 dereferenceable(16) "air-buffer-no-alias" %p, <2 x i32> noundef %gid) local_unnamed_addr #0 {
entry:
  %w = load i32, ptr addrspace(2) %p, align 16
  %ph = getelementptr inbounds i32, ptr addrspace(2) %p, i64 1
  %h = load i32, ptr addrspace(2) %ph, align 4
  %pss = getelementptr inbounds i32, ptr addrspace(2) %p, i64 2
  %ss = load i32, ptr addrspace(2) %pss, align 8
  %pds = getelementptr inbounds i32, ptr addrspace(2) %p, i64 3
  %ds = load i32, ptr addrspace(2) %pds, align 4
  %x = extractelement <2 x i32> %gid, i64 0
  %y = extractelement <2 x i32> %gid, i64 1
  %inx = icmp ult i32 %x, 1116
  %iny = icmp ult i32 %y, 2480
  %inside = and i1 %inx, %iny
  %lw = icmp eq i32 %w, 1760
  %lh = icmp eq i32 %h, 792
  %large = and i1 %lw, %lh
  %nw = icmp eq i32 %w, 2480
  %nh = icmp eq i32 %h, 1116
  %native = and i1 %nw, %nh
  %mode = or i1 %large, %native
  %dsok = icmp uge i32 %ds, 1116
  %minss = shl i32 %w, 1
  %wide = icmp uge i32 %ss, %minss
  %odd = and i32 %ss, 1
  %even = icmp eq i32 %odd, 0
  %ssok = and i1 %wide, %even
  %pitches = and i1 %ssok, %dsok
  %valid = and i1 %mode, %pitches
  %in = and i1 %inside, %valid
  br i1 %in, label %body, label %done

body:
  ; nxland::blit full-frame pixel centres, USB port on the right.
  ; sx = floor((2*y+1)*w / (2*2480)), sy = h-1-floor((2*x+1)*h / (2*1116)).
  %twoy = shl i32 %y, 1
  %cy = add i32 %twoy, 1
  %scaledx = mul i32 %cy, %w
  %sx = udiv i32 %scaledx, 4960
  %twox = shl i32 %x, 1
  %cx = add i32 %twox, 1
  %scaledy = mul i32 %cx, %h
  %iy = udiv i32 %scaledy, 2232
  %last = sub i32 %h, 1
  %sy = sub i32 %last, %iy
  %sx64 = zext i32 %sx to i64
  %sy64 = zext i32 %sy to i64
  %x64 = zext i32 %x to i64
  %y64 = zext i32 %y to i64
  %ss64 = zext i32 %ss to i64
  %srow = mul i64 %sy64, %ss64
  %x2 = shl i64 %sx64, 1
  %si = add i64 %srow, %x2
  %sp = getelementptr inbounds i32, ptr addrspace(1) %src, i64 %si
  %lo = load i32, ptr addrspace(1) %sp, align 4
  %si1 = add i64 %si, 1
  %sp1 = getelementptr inbounds i32, ptr addrspace(1) %src, i64 %si1
  %hi = load i32, ptr addrspace(1) %sp1, align 4
  %r = and i32 %lo, 65535
  %g = lshr i32 %lo, 16
  %b = and i32 %hi, 65535
  %r64 = zext i32 %r to i64
  %g64 = zext i32 %g to i64
  %b64 = zext i32 %b to i64
  %rp = getelementptr inbounds i8, ptr addrspace(1) %table, i64 %r64
  %gp = getelementptr inbounds i8, ptr addrspace(1) %table, i64 %g64
  %bp = getelementptr inbounds i8, ptr addrspace(1) %table, i64 %b64
  %r8 = load i8, ptr addrspace(1) %rp, align 1
  %g8 = load i8, ptr addrspace(1) %gp, align 1
  %b8 = load i8, ptr addrspace(1) %bp, align 1
  %rv = zext i8 %r8 to i32
  %gv = zext i8 %g8 to i32
  %bv = zext i8 %b8 to i32
  %rs = shl i32 %rv, 16
  %gs = shl i32 %gv, 8
  %rg = or i32 %rs, %gs
  %rgb = or i32 %rg, %bv
  %px = or i32 %rgb, -16777216
  %ds64 = zext i32 %ds to i64
  %drow = mul i64 %y64, %ds64
  %di = add i64 %drow, %x64
  %dp = getelementptr inbounds i32, ptr addrspace(1) %dst, i64 %di
  store i32 %px, ptr addrspace(1) %dp, align 4
  br label %done

done:
  ret void
}

; Full 32-bit BGRA copy with the same panel transform. No LUT binding.
define void @nx729j_rotate_bgra(ptr addrspace(1) noundef readonly "air-buffer-no-alias" %src, ptr addrspace(1) noundef "air-buffer-no-alias" %dst, ptr addrspace(2) noundef readonly align 16 dereferenceable(16) "air-buffer-no-alias" %p, <2 x i32> noundef %gid) local_unnamed_addr #0 {
entry:
  %w = load i32, ptr addrspace(2) %p, align 16
  %ph = getelementptr inbounds i32, ptr addrspace(2) %p, i64 1
  %h = load i32, ptr addrspace(2) %ph, align 4
  %pss = getelementptr inbounds i32, ptr addrspace(2) %p, i64 2
  %ss = load i32, ptr addrspace(2) %pss, align 8
  %pds = getelementptr inbounds i32, ptr addrspace(2) %p, i64 3
  %ds = load i32, ptr addrspace(2) %pds, align 4
  %x = extractelement <2 x i32> %gid, i64 0
  %y = extractelement <2 x i32> %gid, i64 1
  %inx = icmp ult i32 %x, 1116
  %iny = icmp ult i32 %y, 2480
  %inside = and i1 %inx, %iny
  %lw = icmp eq i32 %w, 1760
  %lh = icmp eq i32 %h, 792
  %large = and i1 %lw, %lh
  %nw = icmp eq i32 %w, 2480
  %nh = icmp eq i32 %h, 1116
  %native = and i1 %nw, %nh
  %mode = or i1 %large, %native
  %dsok = icmp uge i32 %ds, 1116
  %ssok = icmp uge i32 %ss, %w
  %pitches = and i1 %ssok, %dsok
  %valid = and i1 %mode, %pitches
  %in = and i1 %inside, %valid
  br i1 %in, label %body, label %done

body:
  ; nxland::blit full-frame pixel centres, USB port on the right.
  ; sx = floor((2*y+1)*w / (2*2480)), sy = h-1-floor((2*x+1)*h / (2*1116)).
  %twoy = shl i32 %y, 1
  %cy = add i32 %twoy, 1
  %scaledx = mul i32 %cy, %w
  %sx = udiv i32 %scaledx, 4960
  %twox = shl i32 %x, 1
  %cx = add i32 %twox, 1
  %scaledy = mul i32 %cx, %h
  %iy = udiv i32 %scaledy, 2232
  %last = sub i32 %h, 1
  %sy = sub i32 %last, %iy
  %sx64 = zext i32 %sx to i64
  %sy64 = zext i32 %sy to i64
  %x64 = zext i32 %x to i64
  %y64 = zext i32 %y to i64
  %ss64 = zext i32 %ss to i64
  %srow = mul i64 %sy64, %ss64
  %si = add i64 %srow, %sx64
  %sp = getelementptr inbounds i32, ptr addrspace(1) %src, i64 %si
  %px = load i32, ptr addrspace(1) %sp, align 4
  %ds64 = zext i32 %ds to i64
  %drow = mul i64 %y64, %ds64
  %di = add i64 %drow, %x64
  %dp = getelementptr inbounds i32, ptr addrspace(1) %dst, i64 %di
  store i32 %px, ptr addrspace(1) %dp, align 4
  br label %done

done:
  ret void
}

attributes #0 = { mustprogress nofree norecurse nosync nounwind willreturn "frame-pointer"="all" "min-legal-vector-width"="0" "no-builtins" "no-trapping-math"="true" "stack-protector-buffer-size"="8" }

!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6, !7, !8}
!air.kernel = !{!9, !22}
!air.compile_options = !{!17, !18}
!llvm.ident = !{!19}
!air.version = !{!20}
!air.language_version = !{!21}

!0 = !{i32 2, !"SDK Version", [2 x i32] [i32 27, i32 0]}
!1 = !{i32 1, !"wchar_size", i32 4}
!2 = !{i32 7, !"frame-pointer", i32 2}
!3 = !{i32 7, !"air.max_device_buffers", i32 31}
!4 = !{i32 7, !"air.max_constant_buffers", i32 31}
!5 = !{i32 7, !"air.max_threadgroup_buffers", i32 31}
!6 = !{i32 7, !"air.max_textures", i32 128}
!7 = !{i32 7, !"air.max_read_write_textures", i32 8}
!8 = !{i32 7, !"air.max_samplers", i32 16}
!9 = !{ptr @nx729j_rotate_u8, !10, !11}
!10 = !{}
!11 = !{!12, !13, !14, !15, !16}
!12 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"src"}
!13 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read_write", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"dst"}
!14 = !{i32 2, !"air.buffer", !"air.location_index", i32 2, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 1, !"air.arg_type_align_size", i32 1, !"air.arg_type_name", !"uchar", !"air.arg_name", !"table"}
!15 = !{i32 3, !"air.buffer", !"air.buffer_size", i32 16, !"air.location_index", i32 3, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"uint4", !"air.arg_name", !"p"}
!16 = !{i32 4, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}
!17 = !{!"air.compile.denorms_disable"}
!18 = !{!"air.compile.fast_math_enable"}
!19 = !{!"Apple metal version 32023.921 (metalfe-32023.921.6)"}
!20 = !{i32 2, i32 8, i32 0}
!21 = !{!"Metal", i32 4, i32 0, i32 0}
!22 = !{ptr @nx729j_rotate_bgra, !10, !23}
!23 = !{!12, !13, !25, !24}
!24 = !{i32 3, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint2", !"air.arg_name", !"gid"}
!25 = !{i32 2, !"air.buffer", !"air.buffer_size", i32 16, !"air.location_index", i32 3, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"uint4", !"air.arg_name", !"p"}
