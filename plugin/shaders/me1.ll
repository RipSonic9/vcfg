 ; ME1 motion-preservation v2: robust pyramidal Lucas-Kanade with a tighter final patch.
; ABI preserved: L3 +0xC0/+0xD0, L2 +0xA0/+0xB0, L1 +0x80/+0x90, output +0x180 (FT).
; Existing dispatch: 30x68 groups, 64 threads/group, four 16-lane block subgroups.
; Each block solves L3/L2/L1; final L1 refinement uses a 0.75-radius 8x8 lattice to reduce foreground/background mixing.
; Confidence uses a clipped photometric residual so a few occluded/mixed samples do not zero an otherwise valid local vector.
; Output convention: current(x,y) ~= previous(x + flow.x, y + flow.y), in full-res pixels.
; Pair with motion-preserving mf8: preserve the block own-flow instead of smoothing it toward the camera field.
; Experimental: build and PS4 validation required; not a release-ready claim.
target triple = "amdgcn--"
declare i32 @llvm.amdgcn.raw.buffer.load.i32(<4 x i32>, i32, i32, i32 immarg)
declare void @llvm.amdgcn.raw.buffer.store.v2f32(<2 x float>, <4 x i32>, i32, i32, i32 immarg)
declare void @llvm.amdgcn.s.barrier()
declare float @llvm.floor.f32(float)
declare float @llvm.fabs.f32(float)
declare float @llvm.maxnum.f32(float, float)
declare float @llvm.minnum.f32(float, float)
declare i32 @llvm.smax.i32(i32, i32)
declare i32 @llvm.smin.i32(i32, i32)

@xx = internal addrspace(3) global [64 x float] undef, align 16
@xy = internal addrspace(3) global [64 x float] undef, align 16
@yy = internal addrspace(3) global [64 x float] undef, align 16
@bxv = internal addrspace(3) global [64 x float] undef, align 16
@byv = internal addrspace(3) global [64 x float] undef, align 16
@flowx = internal addrspace(3) global [64 x float] undef, align 16
@flowy = internal addrspace(3) global [64 x float] undef, align 16
@valid = internal addrspace(3) global [64 x i32] undef, align 16

; Clamp-to-edge byte load from a 960x540 u8 luma plane.
define internal float @px(<4 x i32> %d, i32 %x0, i32 %y0, i32 %w, i32 %h) alwaysinline {
entry:
  %x1 = call i32 @llvm.smax.i32(i32 %x0, i32 0)
  %wm1 = sub i32 %w, 1
  %x = call i32 @llvm.smin.i32(i32 %x1, i32 %wm1)
  %y1 = call i32 @llvm.smax.i32(i32 %y0, i32 0)
  %hm1 = sub i32 %h, 1
  %y = call i32 @llvm.smin.i32(i32 %y1, i32 %hm1)
  %row = mul i32 %y, %w
  %off0 = add i32 %row, %x
  %aligned = and i32 %off0, -4
  %shift0 = and i32 %off0, 3
  %shift = shl i32 %shift0, 3
  %word = call i32 @llvm.amdgcn.raw.buffer.load.i32(<4 x i32> %d, i32 %aligned, i32 0, i32 0)
  %shr = lshr i32 %word, %shift
  %byte = and i32 %shr, 255
  %f = uitofp i32 %byte to float
  ret float %f
}

; Bilinear clamp-to-edge sample. Coordinates are L1 pixels.
define internal float @sample(<4 x i32> %d, float %xf, float %yf, i32 %w, i32 %h) alwaysinline {
entry:
  %xc0 = call float @llvm.maxnum.f32(float %xf, float 0.0)
  %wf = uitofp i32 %w to float
  %wmax = fsub float %wf, 1.0
  %xc = call float @llvm.minnum.f32(float %xc0, float %wmax)
  %yc0 = call float @llvm.maxnum.f32(float %yf, float 0.0)
  %hf = uitofp i32 %h to float
  %hmax = fsub float %hf, 1.0
  %yc = call float @llvm.minnum.f32(float %yc0, float %hmax)
  %xfloor = call float @llvm.floor.f32(float %xc)
  %yfloor = call float @llvm.floor.f32(float %yc)
  %x0 = fptosi float %xfloor to i32
  %y0 = fptosi float %yfloor to i32
  %x1a = add i32 %x0, 1
  %y1a = add i32 %y0, 1
  %wm1 = sub i32 %w, 1
  %hm1 = sub i32 %h, 1
  %x1 = call i32 @llvm.smin.i32(i32 %x1a, i32 %wm1)
  %y1 = call i32 @llvm.smin.i32(i32 %y1a, i32 %hm1)
  %fx = fsub float %xc, %xfloor
  %fy = fsub float %yc, %yfloor
  %p00 = call float @px(<4 x i32> %d, i32 %x0, i32 %y0, i32 %w, i32 %h)
  %p10 = call float @px(<4 x i32> %d, i32 %x1, i32 %y0, i32 %w, i32 %h)
  %p01 = call float @px(<4 x i32> %d, i32 %x0, i32 %y1, i32 %w, i32 %h)
  %p11 = call float @px(<4 x i32> %d, i32 %x1, i32 %y1, i32 %w, i32 %h)
  %dx0 = fsub float %p10, %p00
  %dx1 = fsub float %p11, %p01
  %tx = fmul float %dx0, %fx
  %top = fadd float %p00, %tx
  %bx = fmul float %dx1, %fx
  %bot = fadd float %p01, %bx
  %dy = fsub float %bot, %top
  %fyv = fmul float %dy, %fy
  %out = fadd float %top, %fyv
  ret float %out
}


define amdgpu_cs void @main(ptr addrspace(4) inreg %tbl, i32 inreg %gx, i32 inreg %gy, i32 %tid) #0 {
entry:
  %pcur1 = getelementptr i8, ptr addrspace(4) %tbl, i64 128
  %cur1 = load <4 x i32>, ptr addrspace(4) %pcur1, align 16, !invariant.load !0
  %pprev1 = getelementptr i8, ptr addrspace(4) %tbl, i64 144
  %prev1 = load <4 x i32>, ptr addrspace(4) %pprev1, align 16, !invariant.load !0
  %pcur2 = getelementptr i8, ptr addrspace(4) %tbl, i64 160
  %cur2 = load <4 x i32>, ptr addrspace(4) %pcur2, align 16, !invariant.load !0
  %pprev2 = getelementptr i8, ptr addrspace(4) %tbl, i64 176
  %prev2 = load <4 x i32>, ptr addrspace(4) %pprev2, align 16, !invariant.load !0
  %pcur3 = getelementptr i8, ptr addrspace(4) %tbl, i64 192
  %cur3 = load <4 x i32>, ptr addrspace(4) %pcur3, align 16, !invariant.load !0
  %pprev3 = getelementptr i8, ptr addrspace(4) %tbl, i64 208
  %prev3 = load <4 x i32>, ptr addrspace(4) %pprev3, align 16, !invariant.load !0
  %po = getelementptr i8, ptr addrspace(4) %tbl, i64 384
  %out = load <4 x i32>, ptr addrspace(4) %po, align 16, !invariant.load !0

  ; Existing 30x68 dispatch: four independent 16-lane subgroups per workgroup.
  %sub = and i32 %tid, 15
  %base = and i32 %tid, 48
  %j = lshr i32 %tid, 4
  %gx4 = shl i32 %gx, 2
  %bx = add i32 %gx4, %j

  ; L3: 240x135. Flow is solved at the coarsest scale first.
  %bx2 = shl i32 %bx, 1
  %by2 = shl i32 %gy, 1
  %x3i = add i32 %bx2, 1
  %y3i = add i32 %by2, 1
  %x3f0 = sitofp i32 %x3i to float
  %y3f0 = sitofp i32 %y3i to float
  %x3 = fadd float %x3f0, 0.0
  %y3 = fadd float %y3f0, 0.0
  %l3_0 = call <2 x float> @lk_iteration(<4 x i32> %cur3, <4 x i32> %prev3, float %x3, float %y3, float 0.0, float 0.0, i32 %tid, i32 %base, i32 %sub, i32 240, i32 135, float 3.0)
  %l3_0u = extractelement <2 x float> %l3_0, i32 0
  %l3_0v = extractelement <2 x float> %l3_0, i32 1
  %l3_1 = call <2 x float> @lk_iteration(<4 x i32> %cur3, <4 x i32> %prev3, float %x3, float %y3, float %l3_0u, float %l3_0v, i32 %tid, i32 %base, i32 %sub, i32 240, i32 135, float 3.0)
  %l3_1u = extractelement <2 x float> %l3_1, i32 0
  %l3_1v = extractelement <2 x float> %l3_1, i32 1
  %l3_2 = call <2 x float> @lk_iteration(<4 x i32> %cur3, <4 x i32> %prev3, float %x3, float %y3, float %l3_1u, float %l3_1v, i32 %tid, i32 %base, i32 %sub, i32 240, i32 135, float 3.0)
  %l3_2u = extractelement <2 x float> %l3_2, i32 0
  %l3_2v = extractelement <2 x float> %l3_2, i32 1
  %l3_3 = call <2 x float> @lk_iteration(<4 x i32> %cur3, <4 x i32> %prev3, float %x3, float %y3, float %l3_2u, float %l3_2v, i32 %tid, i32 %base, i32 %sub, i32 240, i32 135, float 3.0)
  %l3_3u = extractelement <2 x float> %l3_3, i32 0
  %l3_3v = extractelement <2 x float> %l3_3, i32 1
  %l3_4 = call <2 x float> @lk_iteration(<4 x i32> %cur3, <4 x i32> %prev3, float %x3, float %y3, float %l3_3u, float %l3_3v, i32 %tid, i32 %base, i32 %sub, i32 240, i32 135, float 3.0)
  %l3_4u = extractelement <2 x float> %l3_4, i32 0
  %l3_4v = extractelement <2 x float> %l3_4, i32 1
  %l3_5 = call <2 x float> @lk_iteration(<4 x i32> %cur3, <4 x i32> %prev3, float %x3, float %y3, float %l3_4u, float %l3_4v, i32 %tid, i32 %base, i32 %sub, i32 240, i32 135, float 3.0)
  %l3_5u = extractelement <2 x float> %l3_5, i32 0
  %l3_5v = extractelement <2 x float> %l3_5, i32 1
  %l3_6 = call <2 x float> @lk_iteration(<4 x i32> %cur3, <4 x i32> %prev3, float %x3, float %y3, float %l3_5u, float %l3_5v, i32 %tid, i32 %base, i32 %sub, i32 240, i32 135, float 3.0)
  %l3_6u = extractelement <2 x float> %l3_6, i32 0
  %l3_6v = extractelement <2 x float> %l3_6, i32 1
  %l3u = fadd float %l3_6u, 0.0
  %l3v = fadd float %l3_6v, 0.0
  %l2u0 = fmul float %l3u, 2.0
  %l2v0 = fmul float %l3v, 2.0
  %bx4 = shl i32 %bx, 2
  %by4 = shl i32 %gy, 2
  %x2i = add i32 %bx4, 2
  %y2i = add i32 %by4, 2
  %x2f0 = sitofp i32 %x2i to float
  %y2f0 = sitofp i32 %y2i to float
  %x2 = fadd float %x2f0, 0.0
  %y2 = fadd float %y2f0, 0.0
  %l2_0 = call <2 x float> @lk_iteration(<4 x i32> %cur2, <4 x i32> %prev2, float %x2, float %y2, float %l2u0, float %l2v0, i32 %tid, i32 %base, i32 %sub, i32 480, i32 270, float 2.0)
  %l2_0u = extractelement <2 x float> %l2_0, i32 0
  %l2_0v = extractelement <2 x float> %l2_0, i32 1
  %l2_1 = call <2 x float> @lk_iteration(<4 x i32> %cur2, <4 x i32> %prev2, float %x2, float %y2, float %l2_0u, float %l2_0v, i32 %tid, i32 %base, i32 %sub, i32 480, i32 270, float 2.0)
  %l2_1u = extractelement <2 x float> %l2_1, i32 0
  %l2_1v = extractelement <2 x float> %l2_1, i32 1
  %l2_2 = call <2 x float> @lk_iteration(<4 x i32> %cur2, <4 x i32> %prev2, float %x2, float %y2, float %l2_1u, float %l2_1v, i32 %tid, i32 %base, i32 %sub, i32 480, i32 270, float 2.0)
  %l2_2u = extractelement <2 x float> %l2_2, i32 0
  %l2_2v = extractelement <2 x float> %l2_2, i32 1
  %l2u = fadd float %l2_2u, 0.0
  %l2v = fadd float %l2_2v, 0.0
  %l1u0 = fmul float %l2u, 2.0
  %l1v0 = fmul float %l2v, 2.0
  %bx8 = shl i32 %bx, 3
  %by8 = shl i32 %gy, 3
  %x1i = add i32 %bx8, 4
  %y1i = add i32 %by8, 4
  %x1f0 = sitofp i32 %x1i to float
  %y1f0 = sitofp i32 %y1i to float
  %x1 = fadd float %x1f0, 0.0
  %y1 = fadd float %y1f0, 0.0
  %l1_0 = call <2 x float> @lk_iteration(<4 x i32> %cur1, <4 x i32> %prev1, float %x1, float %y1, float %l1u0, float %l1v0, i32 %tid, i32 %base, i32 %sub, i32 960, i32 540, float 1.0)
  %l1_0u = extractelement <2 x float> %l1_0, i32 0
  %l1_0v = extractelement <2 x float> %l1_0, i32 1
  %l1_1 = call <2 x float> @lk_iteration(<4 x i32> %cur1, <4 x i32> %prev1, float %x1, float %y1, float %l1_0u, float %l1_0v, i32 %tid, i32 %base, i32 %sub, i32 960, i32 540, float 0.75)
  %l1_1u = extractelement <2 x float> %l1_1, i32 0
  %l1_1v = extractelement <2 x float> %l1_1, i32 1
  %l1_2 = call <2 x float> @lk_iteration(<4 x i32> %cur1, <4 x i32> %prev1, float %x1, float %y1, float %l1_1u, float %l1_1v, i32 %tid, i32 %base, i32 %sub, i32 960, i32 540, float 0.75)
  %l1_2u = extractelement <2 x float> %l1_2, i32 0
  %l1_2v = extractelement <2 x float> %l1_2, i32 1
  %u2 = fadd float %l1_2u, 0.0
  %v2 = fadd float %l1_2v, 0.0
  %okv = call i32 @lk_confidence(<4 x i32> %cur1, <4 x i32> %prev1, float %x1, float %y1, float %u2, float %v2, i32 %tid, i32 %base, i32 %sub, i32 960, i32 540, float 0.75)
  %ok = icmp ne i32 %okv, 0
  %isleader = icmp eq i32 %sub, 0
  br i1 %isleader, label %store, label %done
store:
  %ucl0 = call float @llvm.maxnum.f32(float %u2, float -32.0)
  %ucl = call float @llvm.minnum.f32(float %ucl0, float 32.0)
  %vcl0 = call float @llvm.maxnum.f32(float %v2, float -32.0)
  %vcl = call float @llvm.minnum.f32(float %vcl0, float 32.0)
  %ux0 = fmul float %ucl, 2.0
  %vy0 = fmul float %vcl, 2.0
  %ux = select i1 %ok, float %ux0, float 0.0
  %vy = select i1 %ok, float %vy0, float 0.0
  %ox = insertelement <2 x float> undef, float %ux, i32 0
  %ov = insertelement <2 x float> %ox, float %vy, i32 1
  %row = mul i32 %gy, 120
  %idx = add i32 %row, %bx
  %off = shl i32 %idx, 3
  call void @llvm.amdgcn.raw.buffer.store.v2f32(<2 x float> %ov, <4 x i32> %out, i32 %off, i32 0, i32 0)
  br label %done
done:
  ret void
}

; One robust LK normal-equation update over a 8x8 lattice. All 16 lanes in
; the subgroup participate; lane zero reduces the five sums and broadcasts
; the updated flow through LDS. Huber threshold = 24 luma levels.
define internal <2 x float> @lk_iteration(<4 x i32> %cur, <4 x i32> %prev, float %cx, float %cy, float %u, float %v, i32 %tid, i32 %base, i32 %sub, i32 %w, i32 %h, float %radius) alwaysinline {
entry:
  %a00_init = fadd float 0.0, 0.0
  %a01_init = fadd float 0.0, 0.0
  %a11_init = fadd float 0.0, 0.0
  %b0_init = fadd float 0.0, 0.0
  %b1_init = fadd float 0.0, 0.0
  %i0 = add i32 %sub, 0
  %i0x = and i32 %i0, 7
  %i0y = lshr i32 %i0, 3
  %i0xf0 = uitofp i32 %i0x to float
  %i0yf0 = uitofp i32 %i0y to float
  %i0xf1 = fsub float %i0xf0, 3.0
  %i0yf1 = fsub float %i0yf0, 3.0
  %i0xf = fmul float %i0xf1, %radius
  %i0yf = fmul float %i0yf1, %radius
  %x0 = fadd float %cx, %i0xf
  %y0 = fadd float %cy, %i0yf
  %i0xi = fptosi float %x0 to i32
  %i0yi = fptosi float %y0 to i32
  %i0xpi = add i32 %i0xi, 1
  %i0xmi = sub i32 %i0xi, 1
  %i0ypi = add i32 %i0yi, 1
  %i0ymi = sub i32 %i0yi, 1
  %i0c = call float @px(<4 x i32> %cur, i32 %i0xi, i32 %i0yi, i32 %w, i32 %h)
  %i0cxp = call float @px(<4 x i32> %cur, i32 %i0xpi, i32 %i0yi, i32 %w, i32 %h)
  %i0cxm = call float @px(<4 x i32> %cur, i32 %i0xmi, i32 %i0yi, i32 %w, i32 %h)
  %i0cyp = call float @px(<4 x i32> %cur, i32 %i0xi, i32 %i0ypi, i32 %w, i32 %h)
  %i0cym = call float @px(<4 x i32> %cur, i32 %i0xi, i32 %i0ymi, i32 %w, i32 %h)
  %i0gxd = fsub float %i0cxp, %i0cxm
  %i0gx = fmul float %i0gxd, 0.5
  %i0gyd = fsub float %i0cyp, %i0cym
  %i0gy = fmul float %i0gyd, 0.5
  %i0wx = fadd float %x0, %u
  %i0wy = fadd float %y0, %v
  %i0p = call float @sample(<4 x i32> %prev, float %i0wx, float %i0wy, i32 %w, i32 %h)
  %i0it = fsub float %i0p, %i0c
  %i0abs = call float @llvm.fabs.f32(float %i0it)
  %i0large = fcmp ogt float %i0abs, 24.0
  %i0ratio = fdiv float 24.0, %i0abs
  %i0weight = select i1 %i0large, float %i0ratio, float 1.0
  %i0gx2 = fmul float %i0gx, %i0gx
  %i0xx0 = fmul float %i0gx2, %i0weight
  %i0xy0 = fmul float %i0gx, %i0gy
  %i0xy = fmul float %i0xy0, %i0weight
  %i0gy2 = fmul float %i0gy, %i0gy
  %i0yy = fmul float %i0gy2, %i0weight
  %i0xit = fmul float %i0gx, %i0it
  %i0b0 = fmul float %i0xit, %i0weight
  %i0yit = fmul float %i0gy, %i0it
  %i0b1 = fmul float %i0yit, %i0weight
  %a00_1 = fadd float %a00_init, %i0xx0
  %a01_1 = fadd float %a01_init, %i0xy
  %a11_1 = fadd float %a11_init, %i0yy
  %b0_1 = fadd float %b0_init, %i0b0
  %b1_1 = fadd float %b1_init, %i0b1
  %i1 = add i32 %sub, 16
  %i1x = and i32 %i1, 7
  %i1y = lshr i32 %i1, 3
  %i1xf0 = uitofp i32 %i1x to float
  %i1yf0 = uitofp i32 %i1y to float
  %i1xf1 = fsub float %i1xf0, 3.0
  %i1yf1 = fsub float %i1yf0, 3.0
  %i1xf = fmul float %i1xf1, %radius
  %i1yf = fmul float %i1yf1, %radius
  %x1 = fadd float %cx, %i1xf
  %y1 = fadd float %cy, %i1yf
  %i1xi = fptosi float %x1 to i32
  %i1yi = fptosi float %y1 to i32
  %i1xpi = add i32 %i1xi, 1
  %i1xmi = sub i32 %i1xi, 1
  %i1ypi = add i32 %i1yi, 1
  %i1ymi = sub i32 %i1yi, 1
  %i1c = call float @px(<4 x i32> %cur, i32 %i1xi, i32 %i1yi, i32 %w, i32 %h)
  %i1cxp = call float @px(<4 x i32> %cur, i32 %i1xpi, i32 %i1yi, i32 %w, i32 %h)
  %i1cxm = call float @px(<4 x i32> %cur, i32 %i1xmi, i32 %i1yi, i32 %w, i32 %h)
  %i1cyp = call float @px(<4 x i32> %cur, i32 %i1xi, i32 %i1ypi, i32 %w, i32 %h)
  %i1cym = call float @px(<4 x i32> %cur, i32 %i1xi, i32 %i1ymi, i32 %w, i32 %h)
  %i1gxd = fsub float %i1cxp, %i1cxm
  %i1gx = fmul float %i1gxd, 0.5
  %i1gyd = fsub float %i1cyp, %i1cym
  %i1gy = fmul float %i1gyd, 0.5
  %i1wx = fadd float %x1, %u
  %i1wy = fadd float %y1, %v
  %i1p = call float @sample(<4 x i32> %prev, float %i1wx, float %i1wy, i32 %w, i32 %h)
  %i1it = fsub float %i1p, %i1c
  %i1abs = call float @llvm.fabs.f32(float %i1it)
  %i1large = fcmp ogt float %i1abs, 24.0
  %i1ratio = fdiv float 24.0, %i1abs
  %i1weight = select i1 %i1large, float %i1ratio, float 1.0
  %i1gx2 = fmul float %i1gx, %i1gx
  %i1xx0 = fmul float %i1gx2, %i1weight
  %i1xy0 = fmul float %i1gx, %i1gy
  %i1xy = fmul float %i1xy0, %i1weight
  %i1gy2 = fmul float %i1gy, %i1gy
  %i1yy = fmul float %i1gy2, %i1weight
  %i1xit = fmul float %i1gx, %i1it
  %i1b0 = fmul float %i1xit, %i1weight
  %i1yit = fmul float %i1gy, %i1it
  %i1b1 = fmul float %i1yit, %i1weight
  %a00_2 = fadd float %a00_1, %i1xx0
  %a01_2 = fadd float %a01_1, %i1xy
  %a11_2 = fadd float %a11_1, %i1yy
  %b0_2 = fadd float %b0_1, %i1b0
  %b1_2 = fadd float %b1_1, %i1b1
  %i2 = add i32 %sub, 32
  %i2x = and i32 %i2, 7
  %i2y = lshr i32 %i2, 3
  %i2xf0 = uitofp i32 %i2x to float
  %i2yf0 = uitofp i32 %i2y to float
  %i2xf1 = fsub float %i2xf0, 3.0
  %i2yf1 = fsub float %i2yf0, 3.0
  %i2xf = fmul float %i2xf1, %radius
  %i2yf = fmul float %i2yf1, %radius
  %x2 = fadd float %cx, %i2xf
  %y2 = fadd float %cy, %i2yf
  %i2xi = fptosi float %x2 to i32
  %i2yi = fptosi float %y2 to i32
  %i2xpi = add i32 %i2xi, 1
  %i2xmi = sub i32 %i2xi, 1
  %i2ypi = add i32 %i2yi, 1
  %i2ymi = sub i32 %i2yi, 1
  %i2c = call float @px(<4 x i32> %cur, i32 %i2xi, i32 %i2yi, i32 %w, i32 %h)
  %i2cxp = call float @px(<4 x i32> %cur, i32 %i2xpi, i32 %i2yi, i32 %w, i32 %h)
  %i2cxm = call float @px(<4 x i32> %cur, i32 %i2xmi, i32 %i2yi, i32 %w, i32 %h)
  %i2cyp = call float @px(<4 x i32> %cur, i32 %i2xi, i32 %i2ypi, i32 %w, i32 %h)
  %i2cym = call float @px(<4 x i32> %cur, i32 %i2xi, i32 %i2ymi, i32 %w, i32 %h)
  %i2gxd = fsub float %i2cxp, %i2cxm
  %i2gx = fmul float %i2gxd, 0.5
  %i2gyd = fsub float %i2cyp, %i2cym
  %i2gy = fmul float %i2gyd, 0.5
  %i2wx = fadd float %x2, %u
  %i2wy = fadd float %y2, %v
  %i2p = call float @sample(<4 x i32> %prev, float %i2wx, float %i2wy, i32 %w, i32 %h)
  %i2it = fsub float %i2p, %i2c
  %i2abs = call float @llvm.fabs.f32(float %i2it)
  %i2large = fcmp ogt float %i2abs, 24.0
  %i2ratio = fdiv float 24.0, %i2abs
  %i2weight = select i1 %i2large, float %i2ratio, float 1.0
  %i2gx2 = fmul float %i2gx, %i2gx
  %i2xx0 = fmul float %i2gx2, %i2weight
  %i2xy0 = fmul float %i2gx, %i2gy
  %i2xy = fmul float %i2xy0, %i2weight
  %i2gy2 = fmul float %i2gy, %i2gy
  %i2yy = fmul float %i2gy2, %i2weight
  %i2xit = fmul float %i2gx, %i2it
  %i2b0 = fmul float %i2xit, %i2weight
  %i2yit = fmul float %i2gy, %i2it
  %i2b1 = fmul float %i2yit, %i2weight
  %a00_3 = fadd float %a00_2, %i2xx0
  %a01_3 = fadd float %a01_2, %i2xy
  %a11_3 = fadd float %a11_2, %i2yy
  %b0_3 = fadd float %b0_2, %i2b0
  %b1_3 = fadd float %b1_2, %i2b1
  %i3 = add i32 %sub, 48
  %i3x = and i32 %i3, 7
  %i3y = lshr i32 %i3, 3
  %i3xf0 = uitofp i32 %i3x to float
  %i3yf0 = uitofp i32 %i3y to float
  %i3xf1 = fsub float %i3xf0, 3.0
  %i3yf1 = fsub float %i3yf0, 3.0
  %i3xf = fmul float %i3xf1, %radius
  %i3yf = fmul float %i3yf1, %radius
  %x3 = fadd float %cx, %i3xf
  %y3 = fadd float %cy, %i3yf
  %i3xi = fptosi float %x3 to i32
  %i3yi = fptosi float %y3 to i32
  %i3xpi = add i32 %i3xi, 1
  %i3xmi = sub i32 %i3xi, 1
  %i3ypi = add i32 %i3yi, 1
  %i3ymi = sub i32 %i3yi, 1
  %i3c = call float @px(<4 x i32> %cur, i32 %i3xi, i32 %i3yi, i32 %w, i32 %h)
  %i3cxp = call float @px(<4 x i32> %cur, i32 %i3xpi, i32 %i3yi, i32 %w, i32 %h)
  %i3cxm = call float @px(<4 x i32> %cur, i32 %i3xmi, i32 %i3yi, i32 %w, i32 %h)
  %i3cyp = call float @px(<4 x i32> %cur, i32 %i3xi, i32 %i3ypi, i32 %w, i32 %h)
  %i3cym = call float @px(<4 x i32> %cur, i32 %i3xi, i32 %i3ymi, i32 %w, i32 %h)
  %i3gxd = fsub float %i3cxp, %i3cxm
  %i3gx = fmul float %i3gxd, 0.5
  %i3gyd = fsub float %i3cyp, %i3cym
  %i3gy = fmul float %i3gyd, 0.5
  %i3wx = fadd float %x3, %u
  %i3wy = fadd float %y3, %v
  %i3p = call float @sample(<4 x i32> %prev, float %i3wx, float %i3wy, i32 %w, i32 %h)
  %i3it = fsub float %i3p, %i3c
  %i3abs = call float @llvm.fabs.f32(float %i3it)
  %i3large = fcmp ogt float %i3abs, 24.0
  %i3ratio = fdiv float 24.0, %i3abs
  %i3weight = select i1 %i3large, float %i3ratio, float 1.0
  %i3gx2 = fmul float %i3gx, %i3gx
  %i3xx0 = fmul float %i3gx2, %i3weight
  %i3xy0 = fmul float %i3gx, %i3gy
  %i3xy = fmul float %i3xy0, %i3weight
  %i3gy2 = fmul float %i3gy, %i3gy
  %i3yy = fmul float %i3gy2, %i3weight
  %i3xit = fmul float %i3gx, %i3it
  %i3b0 = fmul float %i3xit, %i3weight
  %i3yit = fmul float %i3gy, %i3it
  %i3b1 = fmul float %i3yit, %i3weight
  %a00_4 = fadd float %a00_3, %i3xx0
  %a01_4 = fadd float %a01_3, %i3xy
  %a11_4 = fadd float %a11_3, %i3yy
  %b0_4 = fadd float %b0_3, %i3b0
  %b1_4 = fadd float %b1_3, %i3b1
  %wxx2 = fadd float %a00_4, 0.0
  %wxy2 = fadd float %a01_4, 0.0
  %wyy2 = fadd float %a11_4, 0.0
  %bxx = fadd float %b0_4, 0.0
  %byy = fadd float %b1_4, 0.0
  %pxx = getelementptr [64 x float], ptr addrspace(3) @xx, i32 0, i32 %tid
  %pxy = getelementptr [64 x float], ptr addrspace(3) @xy, i32 0, i32 %tid
  %pyy = getelementptr [64 x float], ptr addrspace(3) @yy, i32 0, i32 %tid
  %pbx = getelementptr [64 x float], ptr addrspace(3) @bxv, i32 0, i32 %tid
  %pby = getelementptr [64 x float], ptr addrspace(3) @byv, i32 0, i32 %tid
  store float %wxx2, ptr addrspace(3) %pxx, align 4
  store float %wxy2, ptr addrspace(3) %pxy, align 4
  store float %wyy2, ptr addrspace(3) %pyy, align 4
  store float %bxx, ptr addrspace(3) %pbx, align 4
  store float %byy, ptr addrspace(3) %pby, align 4
  fence syncscope("workgroup") release
  call void @llvm.amdgcn.s.barrier()
  fence syncscope("workgroup") acquire
  %leader = icmp eq i32 %sub, 0
  br i1 %leader, label %reduce, label %broadcast
reduce:
  %rxx = call float @sum16(ptr addrspace(3) @xx, i32 %base)
  %rxy = call float @sum16(ptr addrspace(3) @xy, i32 %base)
  %ryy = call float @sum16(ptr addrspace(3) @yy, i32 %base)
  %rbx = call float @sum16(ptr addrspace(3) @bxv, i32 %base)
  %rby = call float @sum16(ptr addrspace(3) @byv, i32 %base)
  %det0 = fmul float %rxx, %ryy
  %det1 = fmul float %rxy, %rxy
  %det = fsub float %det0, %det1
  %good = fcmp ogt float %det, 64.0
  %nux0 = fmul float %ryy, %rbx
  %nux1 = fmul float %rxy, %rby
  %nux = fsub float %nux0, %nux1
  %nuy0 = fmul float %rxx, %rby
  %nuy1 = fmul float %rxy, %rbx
  %nuy = fsub float %nuy0, %nuy1
  ; Residual is previous(warped) - current. The inverse-compositional
  ; update therefore applies the negative normal-equation solution.
  %du0 = fdiv float %nux, %det
  %dv0 = fdiv float %nuy, %det
  %duneg = fneg float %du0
  %dvneg = fneg float %dv0
  %du = select i1 %good, float %duneg, float 0.0
  %dv = select i1 %good, float %dvneg, float 0.0
  %duc0 = call float @llvm.maxnum.f32(float %du, float -2.0)
  %duc = call float @llvm.minnum.f32(float %duc0, float 2.0)
  %dvc0 = call float @llvm.maxnum.f32(float %dv, float -2.0)
  %dvc = call float @llvm.minnum.f32(float %dvc0, float 2.0)
  %un = fadd float %u, %duc
  %vn = fadd float %v, %dvc
  %fxp = getelementptr [64 x float], ptr addrspace(3) @flowx, i32 0, i32 %base
  %fyp = getelementptr [64 x float], ptr addrspace(3) @flowy, i32 0, i32 %base
  store float %un, ptr addrspace(3) %fxp, align 4
  store float %vn, ptr addrspace(3) %fyp, align 4
  br label %broadcast
broadcast:
  fence syncscope("workgroup") release
  call void @llvm.amdgcn.s.barrier()
  fence syncscope("workgroup") acquire
  %fxx = getelementptr [64 x float], ptr addrspace(3) @flowx, i32 0, i32 %base
  %fyy = getelementptr [64 x float], ptr addrspace(3) @flowy, i32 0, i32 %base
  %nu = load float, ptr addrspace(3) %fxx, align 4
  %nv = load float, ptr addrspace(3) %fyy, align 4
  %a = insertelement <2 x float> undef, float %nu, i32 0
  %b = insertelement <2 x float> %a, float %nv, i32 1
  ret <2 x float> %b
}

; Reject poorly matched patches instead of emitting a confident-looking bad vector.
define internal i32 @lk_confidence(<4 x i32> %cur, <4 x i32> %prev, float %cx, float %cy, float %u, float %v, i32 %tid, i32 %base, i32 %sub, i32 %w, i32 %h, float %radius) alwaysinline {
entry:
  %r0 = fadd float 0.0, 0.0
  %c0i = add i32 %sub, 0
  %c0x = and i32 %c0i, 7
  %c0y = lshr i32 %c0i, 3
  %c0xf0 = uitofp i32 %c0x to float
  %c0yf0 = uitofp i32 %c0y to float
  %c0xf1 = fsub float %c0xf0, 3.0
  %c0yf1 = fsub float %c0yf0, 3.0
  %c0xf = fmul float %c0xf1, %radius
  %c0yf = fmul float %c0yf1, %radius
  %c0px = fadd float %cx, %c0xf
  %c0py = fadd float %cy, %c0yf
  %c0xi = fptosi float %c0px to i32
  %c0yi = fptosi float %c0py to i32
  %c0cur = call float @px(<4 x i32> %cur, i32 %c0xi, i32 %c0yi, i32 %w, i32 %h)
  %c0wx = fadd float %c0px, %u
  %c0wy = fadd float %c0py, %v
  %c0prev = call float @sample(<4 x i32> %prev, float %c0wx, float %c0wy, i32 %w, i32 %h)
  %c0diff = fsub float %c0prev, %c0cur
  %c0abs = call float @llvm.fabs.f32(float %c0diff)
  %c0clip = call float @llvm.minnum.f32(float %c0abs, float 24.0)
  %r1 = fadd float %r0, %c0clip
  %c1i = add i32 %sub, 16
  %c1x = and i32 %c1i, 7
  %c1y = lshr i32 %c1i, 3
  %c1xf0 = uitofp i32 %c1x to float
  %c1yf0 = uitofp i32 %c1y to float
  %c1xf1 = fsub float %c1xf0, 3.0
  %c1yf1 = fsub float %c1yf0, 3.0
  %c1xf = fmul float %c1xf1, %radius
  %c1yf = fmul float %c1yf1, %radius
  %c1px = fadd float %cx, %c1xf
  %c1py = fadd float %cy, %c1yf
  %c1xi = fptosi float %c1px to i32
  %c1yi = fptosi float %c1py to i32
  %c1cur = call float @px(<4 x i32> %cur, i32 %c1xi, i32 %c1yi, i32 %w, i32 %h)
  %c1wx = fadd float %c1px, %u
  %c1wy = fadd float %c1py, %v
  %c1prev = call float @sample(<4 x i32> %prev, float %c1wx, float %c1wy, i32 %w, i32 %h)
  %c1diff = fsub float %c1prev, %c1cur
  %c1abs = call float @llvm.fabs.f32(float %c1diff)
  %c1clip = call float @llvm.minnum.f32(float %c1abs, float 24.0)
  %r2 = fadd float %r1, %c1clip
  %c2i = add i32 %sub, 32
  %c2x = and i32 %c2i, 7
  %c2y = lshr i32 %c2i, 3
  %c2xf0 = uitofp i32 %c2x to float
  %c2yf0 = uitofp i32 %c2y to float
  %c2xf1 = fsub float %c2xf0, 3.0
  %c2yf1 = fsub float %c2yf0, 3.0
  %c2xf = fmul float %c2xf1, %radius
  %c2yf = fmul float %c2yf1, %radius
  %c2px = fadd float %cx, %c2xf
  %c2py = fadd float %cy, %c2yf
  %c2xi = fptosi float %c2px to i32
  %c2yi = fptosi float %c2py to i32
  %c2cur = call float @px(<4 x i32> %cur, i32 %c2xi, i32 %c2yi, i32 %w, i32 %h)
  %c2wx = fadd float %c2px, %u
  %c2wy = fadd float %c2py, %v
  %c2prev = call float @sample(<4 x i32> %prev, float %c2wx, float %c2wy, i32 %w, i32 %h)
  %c2diff = fsub float %c2prev, %c2cur
  %c2abs = call float @llvm.fabs.f32(float %c2diff)
  %c2clip = call float @llvm.minnum.f32(float %c2abs, float 24.0)
  %r3 = fadd float %r2, %c2clip
  %c3i = add i32 %sub, 48
  %c3x = and i32 %c3i, 7
  %c3y = lshr i32 %c3i, 3
  %c3xf0 = uitofp i32 %c3x to float
  %c3yf0 = uitofp i32 %c3y to float
  %c3xf1 = fsub float %c3xf0, 3.0
  %c3yf1 = fsub float %c3yf0, 3.0
  %c3xf = fmul float %c3xf1, %radius
  %c3yf = fmul float %c3yf1, %radius
  %c3px = fadd float %cx, %c3xf
  %c3py = fadd float %cy, %c3yf
  %c3xi = fptosi float %c3px to i32
  %c3yi = fptosi float %c3py to i32
  %c3cur = call float @px(<4 x i32> %cur, i32 %c3xi, i32 %c3yi, i32 %w, i32 %h)
  %c3wx = fadd float %c3px, %u
  %c3wy = fadd float %c3py, %v
  %c3prev = call float @sample(<4 x i32> %prev, float %c3wx, float %c3wy, i32 %w, i32 %h)
  %c3diff = fsub float %c3prev, %c3cur
  %c3abs = call float @llvm.fabs.f32(float %c3diff)
  %c3clip = call float @llvm.minnum.f32(float %c3abs, float 24.0)
  %r4 = fadd float %r3, %c3clip
  %pr = getelementptr [64 x float], ptr addrspace(3) @xx, i32 0, i32 %tid
  store float %r4, ptr addrspace(3) %pr, align 4
  fence syncscope("workgroup") release
  call void @llvm.amdgcn.s.barrier()
  fence syncscope("workgroup") acquire
  %leader = icmp eq i32 %sub, 0
  br i1 %leader, label %reduce, label %broadcast
reduce:
  %total = call float @sum16(ptr addrspace(3) @xx, i32 %base)
  %avg = fdiv float %total, 64.0
  %good = fcmp ole float %avg, 20.0
  %goodi = zext i1 %good to i32
  %pv = getelementptr [64 x i32], ptr addrspace(3) @valid, i32 0, i32 %base
  store i32 %goodi, ptr addrspace(3) %pv, align 4
  br label %broadcast
broadcast:
  fence syncscope("workgroup") release
  call void @llvm.amdgcn.s.barrier()
  fence syncscope("workgroup") acquire
  %pvalid = getelementptr [64 x i32], ptr addrspace(3) @valid, i32 0, i32 %base
  %result = load i32, ptr addrspace(3) %pvalid, align 4
  ret i32 %result
}

define internal float @sum16(ptr addrspace(3) %arr, i32 %base) alwaysinline {
entry:
  %p0 = getelementptr float, ptr addrspace(3) %arr, i32 %base
  %p1i = add i32 %base, 1
  %p1 = getelementptr float, ptr addrspace(3) %arr, i32 %p1i
  %p2i = add i32 %base, 2
  %p2 = getelementptr float, ptr addrspace(3) %arr, i32 %p2i
  %p3i = add i32 %base, 3
  %p3 = getelementptr float, ptr addrspace(3) %arr, i32 %p3i
  %p4i = add i32 %base, 4
  %p4 = getelementptr float, ptr addrspace(3) %arr, i32 %p4i
  %p5i = add i32 %base, 5
  %p5 = getelementptr float, ptr addrspace(3) %arr, i32 %p5i
  %p6i = add i32 %base, 6
  %p6 = getelementptr float, ptr addrspace(3) %arr, i32 %p6i
  %p7i = add i32 %base, 7
  %p7 = getelementptr float, ptr addrspace(3) %arr, i32 %p7i
  %p8i = add i32 %base, 8
  %p8 = getelementptr float, ptr addrspace(3) %arr, i32 %p8i
  %p9i = add i32 %base, 9
  %p9 = getelementptr float, ptr addrspace(3) %arr, i32 %p9i
  %p10i = add i32 %base, 10
  %p10 = getelementptr float, ptr addrspace(3) %arr, i32 %p10i
  %p11i = add i32 %base, 11
  %p11 = getelementptr float, ptr addrspace(3) %arr, i32 %p11i
  %p12i = add i32 %base, 12
  %p12 = getelementptr float, ptr addrspace(3) %arr, i32 %p12i
  %p13i = add i32 %base, 13
  %p13 = getelementptr float, ptr addrspace(3) %arr, i32 %p13i
  %p14i = add i32 %base, 14
  %p14 = getelementptr float, ptr addrspace(3) %arr, i32 %p14i
  %p15i = add i32 %base, 15
  %p15 = getelementptr float, ptr addrspace(3) %arr, i32 %p15i
  %v0 = load float, ptr addrspace(3) %p0, align 4
  %v1 = load float, ptr addrspace(3) %p1, align 4
  %v2 = load float, ptr addrspace(3) %p2, align 4
  %v3 = load float, ptr addrspace(3) %p3, align 4
  %v4 = load float, ptr addrspace(3) %p4, align 4
  %v5 = load float, ptr addrspace(3) %p5, align 4
  %v6 = load float, ptr addrspace(3) %p6, align 4
  %v7 = load float, ptr addrspace(3) %p7, align 4
  %v8 = load float, ptr addrspace(3) %p8, align 4
  %v9 = load float, ptr addrspace(3) %p9, align 4
  %v10 = load float, ptr addrspace(3) %p10, align 4
  %v11 = load float, ptr addrspace(3) %p11, align 4
  %v12 = load float, ptr addrspace(3) %p12, align 4
  %v13 = load float, ptr addrspace(3) %p13, align 4
  %v14 = load float, ptr addrspace(3) %p14, align 4
  %v15 = load float, ptr addrspace(3) %p15, align 4
  %s0 = fadd float %v0, %v1
  %s1 = fadd float %v2, %v3
  %s2 = fadd float %v4, %v5
  %s3 = fadd float %v6, %v7
  %s4 = fadd float %v8, %v9
  %s5 = fadd float %v10, %v11
  %s6 = fadd float %v12, %v13
  %s7 = fadd float %v14, %v15
  %t0 = fadd float %s0, %s1
  %t1 = fadd float %s2, %s3
  %t2 = fadd float %s4, %s5
  %t3 = fadd float %s6, %s7
  %u0 = fadd float %t0, %t1
  %u1 = fadd float %t2, %t3
  %sum = fadd float %u0, %u1
  ret float %sum
}

attributes #0 = { "amdgpu-flat-work-group-size"="64,64" }
!0 = !{}
