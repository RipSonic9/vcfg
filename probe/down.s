// miniatura de brilho 480x270. s0-s7 = quadro, s8-s11 = buffer de saida, s12/s13 = grupo, v0/v1 = thread
.text
  s_lshl_b32 s14, s12, 3
  v_add_i32 v2, vcc, s14, v0
  s_lshl_b32 s15, s13, 3
  v_add_i32 v3, vcc, s15, v1
  v_lshlrev_b32 v4, 2, v2
  v_add_i32 v4, vcc, 1, v4
  v_lshlrev_b32 v5, 2, v3
  v_add_i32 v5, vcc, 1, v5
  v_add_i32 v10, vcc, 2, v4
  v_add_i32 v11, vcc, 2, v5
  image_load v[6:9], v[4:5], s[0:7] dmask:0xf unorm
  image_load v[12:15], v[10:11], s[0:7] dmask:0xf unorm
  s_waitcnt vmcnt(0)
  v_add_f32 v16, v7, v13
  v_add_f32 v16, v16, v16
  v_add_f32 v16, v6, v16
  v_add_f32 v16, v8, v16
  v_add_f32 v16, v12, v16
  v_add_f32 v16, v14, v16
  v_mul_f32 v16, 31.875, v16
  v_cvt_u32_f32 v16, v16
  v_mul_u32_u24 v17, 480, v3
  v_add_i32 v17, vcc, v17, v2
  buffer_store_byte v16, v17, s[8:11], 0 offen
  s_endpgm
