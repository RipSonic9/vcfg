// s0-s7 = imagem de origem, s8-s15 = imagem de saida, s16/s17 = grupo x/y, v0/v1 = thread x/y
.text
  s_lshl_b32 s18, s16, 3
  v_add_i32 v2, vcc, s18, v0
  s_lshl_b32 s19, s17, 3
  v_add_i32 v3, vcc, s19, v1
  v_add_i32 v4, vcc, 16, v2
  v_mov_b32 v5, v3
  image_load v[6:9], v[4:5], s[0:7] dmask:0xf unorm
  s_waitcnt vmcnt(0)
  image_store v[6:9], v[2:3], s[8:15] dmask:0xf unorm
  s_endpgm
