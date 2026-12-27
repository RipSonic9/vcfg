; MF8 motion-preserving pass: keep ME1's local block flow intact.
; Table ABI: +0x100 V#F output (120x68 float2), +0x180 V#FT raw ME1 field.
; Dispatch ABI: 30x68 groups, 64 lanes, four 16-lane block subgroups.
; The previous MF8 spatial ICM pass could replace a small object's own vector
; with a neighbour/camera vector when the object occupied only part of a block.
; This pass deliberately does not borrow vectors from adjacent blocks.
; A 0.5 full-resolution-pixel deadzone suppresses tiny near-zero numerical noise.
; This is an isolation/quality experiment, not a final edge-aware regularizer.
target triple = "amdgcn--"
declare <2 x float> @llvm.amdgcn.raw.buffer.load.v2f32(<4 x i32>, i32, i32, i32 immarg)
declare void @llvm.amdgcn.raw.buffer.store.v2f32(<2 x float>, <4 x i32>, i32, i32, i32 immarg)
declare float @llvm.fabs.f32(float)
declare float @llvm.maxnum.f32(float, float)

define amdgpu_cs void @main(ptr addrspace(4) inreg %tbl, i32 inreg %gx, i32 inreg %gy, i32 %tid) #0 {
entry:
  %pf = getelementptr i8, ptr addrspace(4) %tbl, i64 256
  %vf = load <4 x i32>, ptr addrspace(4) %pf, align 16, !invariant.load !0
  %pt = getelementptr i8, ptr addrspace(4) %tbl, i64 384
  %vt = load <4 x i32>, ptr addrspace(4) %pt, align 16, !invariant.load !0
  %sub = and i32 %tid, 15
  %j = lshr i32 %tid, 4
  %gx4 = shl i32 %gx, 2
  %bx = add i32 %gx4, %j
  %row = mul i32 %gy, 120
  %idx = add i32 %row, %bx
  %off = shl i32 %idx, 3
  %v = call <2 x float> @llvm.amdgcn.raw.buffer.load.v2f32(<4 x i32> %vt, i32 %off, i32 0, i32 0)
  %x = extractelement <2 x float> %v, i32 0
  %y = extractelement <2 x float> %v, i32 1
  %ax = call float @llvm.fabs.f32(float %x)
  %ay = call float @llvm.fabs.f32(float %y)
  %mag = call float @llvm.maxnum.f32(float %ax, float %ay)
  %quiet = fcmp olt float %mag, 0.5
  %ox = select i1 %quiet, float 0.0, float %x
  %oy = select i1 %quiet, float 0.0, float %y
  %oxv = insertelement <2 x float> undef, float %ox, i32 0
  %out = insertelement <2 x float> %oxv, float %oy, i32 1
  %leader = icmp eq i32 %sub, 0
  br i1 %leader, label %store, label %done
store:
  call void @llvm.amdgcn.raw.buffer.store.v2f32(<2 x float> %out, <4 x i32> %vf, i32 %off, i32 0, i32 0)
  br label %done
done:
  ret void
}

attributes #0 = { "amdgpu-flat-work-group-size"="64,64" }
!0 = !{}
