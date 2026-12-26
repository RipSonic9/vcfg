/* busca de movimento por blocos (SSE2). Compilado com -O2, separado do resto do plugin. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <emmintrin.h>
typedef uint8_t u8;
typedef uint32_t u32;
#define LW 480
#define BW 120
#define BH 68

static __m128i block4(const u8 *img, int x, int y)
{
    u32 r[4];
    for (int i = 0; i < 4; i++) memcpy(&r[i], img + (y + i) * LW + x, 4);
    return _mm_set_epi32((int)r[3], (int)r[2], (int)r[1], (int)r[0]);
}

static void try_vec(const u8 *prev, __m128i cur, int x, int y, int dx, int dy, int *best, int *bx, int *by)
{
    int px = x + dx, py = y + dy;
    if (px < 0 || py < 0 || px > LW - 4 || py > 268 - 0) return;
    __m128i d = _mm_sad_epu8(cur, block4(prev, px, py));
    int cost = _mm_cvtsi128_si32(d) + _mm_cvtsi128_si32(_mm_srli_si128(d, 8)) + (abs(dx) + abs(dy)) * 4;
    if (cost < *best) { *best = cost; *bx = dx; *by = dy; }
}

/* para cada bloco: onde ele estava no quadro anterior; guarda o deslocamento de meio passo em pixels */
static int cam_x, cam_y;               /* movimento dominante do quadro anterior (camera) */

static unsigned search(const u8 *cur, const u8 *prev, u32 *vec, int g_strength)
{
    unsigned moving = 0;
    static unsigned short hist[64 * 64];
    memset(hist, 0, sizeof(hist));
    int top = 0, next_x = 0, next_y = 0;
    for (int by = 0; by < BH; by++)
        for (int bx = 0; bx < BW; bx++) {
            int x = bx * 4, y = by * 4, best = 1 << 30, dx = 0, dy = 0;
            if (y > 266) { vec[by * BW + bx] = 0; continue; }
            __m128i c = block4(cur, x, y);
            try_vec(prev, c, x, y, 0, 0, &best, &dx, &dy);
            int still = best;
            /* bloco liso: qualquer posicao "encaixa", entao nao mexe */
            __m128i flat = _mm_sad_epu8(c, _mm_set1_epi8((char)(_mm_cvtsi128_si32(c) & 0xFF)));
            if (_mm_cvtsi128_si32(flat) + _mm_cvtsi128_si32(_mm_srli_si128(flat, 8)) < 40) { vec[by * BW + bx] = 0; continue; }
            if (best > 48) {                                  /* parado nao precisa procurar */
                if (cam_x || cam_y) try_vec(prev, c, x, y, cam_x, cam_y, &best, &dx, &dy);
                /* grosso (passo 4), depois ajuste de 2 e de 1: menos da metade das tentativas */
                for (int j = -8; j <= 8; j += 4)
                    for (int i = -8; i <= 8; i += 4) try_vec(prev, c, x, y, i, j, &best, &dx, &dy);
                for (int step = 2; step >= 1; step--) {
                    int cx = dx, cy = dy;
                    for (int j = -step; j <= step; j += step)
                        for (int i = -step; i <= step; i += step) try_vec(prev, c, x, y, cx + i, cy + j, &best, &dx, &dy);
                }
            }
            if (best * 10 > still * 8 || best > 480) {        /* duvidoso: segue a camera, se nao for parado */
                dx = still > 96 ? cam_x : 0;
                dy = still > 96 ? cam_y : 0;
            } else if (dx >= -32 && dx < 32 && dy >= -32 && dy < 32) {
                int k = (dy + 32) * 64 + dx + 32;
                if (++hist[k] > top) { top = hist[k]; next_x = dx; next_y = dy; }
            }
            if (dx || dy) moving++;
            vec[by * BW + bx] = ((u32)(dy * 2 * g_strength / 100) << 16) | ((u32)(dx * 2 * g_strength / 100) & 0xFFFFu);
        }
    cam_x = top > 200 ? next_x : 0;
    cam_y = top > 200 ? next_y : 0;
    return moving;
}

static int median9(int *v)
{
    for (int i = 1; i < 9; i++)
        for (int j = i; j > 0 && v[j] < v[j - 1]; j--) { int t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
    return v[4];
}

static void smooth(const u32 *in, u32 *outv)
{
    for (int y = 0; y < BH; y++)
        for (int x = 0; x < BW; x++) {
            int vx[9], vy[9], n = 0;
            for (int j = -1; j <= 1; j++)
                for (int i = -1; i <= 1; i++) {
                    int px = x + i < 0 ? 0 : x + i >= BW ? BW - 1 : x + i, py = y + j < 0 ? 0 : y + j >= BH ? BH - 1 : y + j;
                    u32 v = in[py * BW + px];
                    vx[n] = (short)(v & 0xFFFFu);
                    vy[n] = (short)(v >> 16);
                    n++;
                }
            outv[y * BW + x] = ((u32)median9(vy) << 16) | ((u32)median9(vx) & 0xFFFFu);
        }
}

__attribute__((visibility("hidden"), force_align_arg_pointer))
unsigned mov_search(const unsigned char *cur, const unsigned char *prev, unsigned *vec, int strength)
{
    static u32 raw[BW * BH];
    static u32 sm[BW * BH];
    unsigned moving = search(cur, prev, raw, strength);
    smooth(raw, sm);
    /* dobra a resolucao dos vetores misturando vizinhos: emendas de 8x8 em vez de 16x16 */
    for (int y = 0; y < BH * 2; y++)
        for (int x = 0; x < BW * 2; x++) {
            int bx = x / 2, by = y / 2;
            int nx = bx + ((x & 1) ? 1 : -1), ny = by + ((y & 1) ? 1 : -1);
            nx = nx < 0 ? 0 : nx >= BW ? BW - 1 : nx;
            ny = ny < 0 ? 0 : ny >= BH ? BH - 1 : ny;
            u32 a = sm[by * BW + bx], b = sm[by * BW + nx], c = sm[ny * BW + bx], d = sm[ny * BW + nx];
            int vx = (9 * (short)a + 3 * (short)b + 3 * (short)c + (short)d) / 16;
            int vy = (9 * (short)(a >> 16) + 3 * (short)(b >> 16) + 3 * (short)(c >> 16) + (short)(d >> 16)) / 16;
            vec[y * BW * 2 + x] = ((u32)vy << 16) | ((u32)vx & 0xFFFFu);
        }
    return moving;
}
