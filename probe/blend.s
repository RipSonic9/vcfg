// s0-s3 = quadro A, s4-s7 = quadro B, s8-s11 = saida, s12 = mascara, s13 = grupo, v0 = thread
.text
  s_lshl_b32 s14, s13, 6
  v_add_i32 v1, vcc, s14, v0
  v_lshlrev_b32 v1, 4, v1
  buffer_load_dwordx4 v[2:5], v1, s[0:3], 0 offen
  buffer_load_dwordx4 v[6:9], v1, s[4:7], 0 offen
  s_waitcnt vmcnt(0)
.irp n,0,1,2,3
  v_xor_b32 v10, v[2+\n], v[6+\n]
  v_and_b32 v[2+\n], v[2+\n], v[6+\n]
  v_lshrrev_b32 v10, 1, v10
  v_and_b32 v10, s12, v10
  v_add_i32 v[2+\n], vcc, v[2+\n], v10
.endr
  buffer_store_dwordx4 v[2:5], v1, s[8:11], 0 offen
  s_endpgm
