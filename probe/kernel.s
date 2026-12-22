// s0-s3 = buffer de entrada, s4-s7 = buffer de saida, s8 = grupo x, v0 = thread
.text
  s_lshl_b32 s9, s8, 6
  v_add_i32 v1, vcc, s9, v0
  v_lshlrev_b32 v1, 4, v1
  buffer_load_dwordx4 v[2:5], v1, s[0:3], 0 offen
  s_waitcnt vmcnt(0)
.rept 8
  v_mac_f32 v2, 0.5, v3
  v_mac_f32 v3, 0.5, v4
  v_mac_f32 v4, 0.5, v5
  v_mac_f32 v5, 0.5, v2
.endr
  buffer_store_dwordx4 v[2:5], v1, s[4:7], 0 offen
  s_endpgm
