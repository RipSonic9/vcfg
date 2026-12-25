// Prediz o proximo quadro a partir do quadro atual e dos vetores prev->current.
// s0-s1: tabela; s2/s3: grupo; v0/v1: thread.
// Tabela: prev[0..7], current[8..15], output[16..23], vectors[24..27].
.text
  s_load_dwordx8 s[4:11], s[0:1], 0
  s_load_dwordx8 s[12:19], s[0:1], 8
  s_load_dwordx8 s[20:27], s[0:1], 16
  s_load_dwordx4 s[28:31], s[0:1], 24

  s_lshl_b32 s24, s2, 3
  v_add_i32 v2, vcc, s24, v0
  s_lshl_b32 s25, s3, 3
  v_add_i32 v3, vcc, s25, v1
  s_waitcnt lgkmcnt(0)

  // Vetor por bloco 16x16: busca guarda dx*2/dy*2 (meio deslocamento full-res).
  v_lshrrev_b32 v4, 4, v2
  v_lshrrev_b32 v5, 4, v3
  v_mul_u32_u24 v5, 120, v5
  v_add_i32 v4, vcc, v4, v5
  v_lshlrev_b32 v4, 2, v4
  buffer_load_dword v6, v4, s[28:31], 0 offen
  s_waitcnt vmcnt(0)
  v_bfe_i32 v7, v6, 0, 16
  v_ashrrev_i32 v8, 16, v6

  // Para avançar um quadro inteiro, extrapola o deslocamento pela metade duas vezes.
  v_lshlrev_b32 v7, 1, v7
  v_lshlrev_b32 v8, 1, v8
  v_add_i32 v9, vcc, v2, v7
  v_add_i32 v10, vcc, v3, v8
  v_max_i32 v9, 0, v9
  v_max_i32 v10, 0, v10
  v_min_i32 v9, 1919, v9
  v_min_i32 v10, 1079, v10

  // O vetor aponta para a origem no quadro atual que ocupa o pixel previsto.
  image_load v[11:14], v[9:10], s[12:19] dmask:0xf unorm
  s_waitcnt vmcnt(0)
  image_store v[11:14], v[2:3], s[20:27] dmask:0xf unorm
  s_endpgm
