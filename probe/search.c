/* movimento por regiao (SSE2), compilado com -O2.
   1) procura o deslocamento de 1 a cada 4 blocos; 2) tira a mediana em 8x5 regioes;
   3) espalha com interpolacao suave; 4) o que nao mudou (HUD) fica parado. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <emmintrin.h>
typedef uint8_t u8;
typedef uint32_t u32;
#define LW 480
#define BW 120
#define BH 68
#define RX 8
#define RY 5
#define MAXV 160

static __m128i block4(const u8 *img, int x, int y)
{
    u32 r[4];
    for (int i = 0; i < 4; i++) memcpy(&r[i], img + (y + i) * LW + x, 4);
    return _mm_set_epi32((int)r[3], (int)r[2], (int)r[1], (int)r[0]);
}

static int sad(__m128i a, __m128i b)
{
    __m128i d = _mm_sad_epu8(a, b);
    return _mm_cvtsi128_si32(d) + _mm_cvtsi128_si32(_mm_srli_si128(d, 8));
}

static void try_vec(const u8 *prev, __m128i c, int x, int y, int dx, int dy, int *best, int *bx, int *by)
{
    int px = x + dx, py = y + dy;
    if (px < 0 || py < 0 || px > LW - 4 || py > 268) return;
    int cost = sad(c, block4(prev, px, py)) + (abs(dx) + abs(dy)) * 3;
    if (cost < *best) { *best = cost; *bx = dx; *by = dy; }
}

/* HUD do Miles Morales, em blocos de 8x8 da saida (240x135): vida, aparelhos, mapa, celular, avisos, dica */
static int is_hud(int x, int y)
{
    static const unsigned char r[][4] = {
        { 0, 0, 75, 18 }, { 157, 0, 240, 18 }, { 197, 85, 240, 133 }, { 198, 73, 240, 85 }, { 0, 120, 72, 131 },
    };
    for (int i = 0; i < 5; i++)
        if (x >= r[i][0] && y >= r[i][1] && x < r[i][2] && y < r[i][3]) return 1;
    return 0;
}

/* personagens e objetos: onde nem "parado" nem o movimento da camera explicam o bloco, procura um movimento proprio.
   So vale se encaixar MUITO melhor e se vizinhos concordarem (senao vira lixo). */
static signed char lx_[BW * BH], ly_[BW * BH];
static unsigned char lok[BW * BH], luse[BW * BH];

static void local_motion(const u8 *cur, const u8 *prev, const int *still, const int *sx, const int *sy)
{
    memset(lok, 0, sizeof(lok));
    memset(luse, 0, sizeof(luse));
    for (int by = 0; by < BH - 1; by++)
        for (int bx = 0; bx < BW; bx++) {
            int i0 = by * BW + bx, x = bx * 4, y = by * 4;
            if (still[i0] <= 160) continue;
            int r = (by * RY / BH) * RX + bx * RX / BW;
            int fx = (sx[r] + 8) >> 4, fy = (sy[r] + 8) >> 4;      /* movimento da regiao, em pixels da miniatura */
            __m128i c = block4(cur, x, y);
            int base = still[i0];
            if (x + fx >= 0 && y + fy >= 0 && x + fx <= LW - 4 && y + fy <= 268) {
                int m = sad(c, block4(prev, x + fx, y + fy));
                if (m < base) base = m;
            }
            if (base <= 160) continue;
            int best = base, dx = 0, dy = 0, found = 0;
            for (int j = -6; j <= 6; j += 2)
                for (int i = -6; i <= 6; i += 2) try_vec(prev, c, x, y, fx + i, fy + j, &best, &dx, &dy);
            if (best < base) {
                found = 1;
                int ox = dx, oy = dy;
                for (int j = -1; j <= 1; j++)
                    for (int i = -1; i <= 1; i++) try_vec(prev, c, x, y, ox + i, oy + j, &best, &dx, &dy);
            }
            if (found && best * 2 < base && dx > -20 && dx < 20 && dy > -20 && dy < 20) {
                lx_[i0] = (signed char)dx; ly_[i0] = (signed char)dy; lok[i0] = 1;
            }
        }
    for (int by = 1; by < BH - 1; by++)
        for (int bx = 1; bx < BW - 1; bx++) {
            int i0 = by * BW + bx, agree = 0;
            if (!lok[i0]) continue;
            for (int j = -1; j <= 1; j++)
                for (int i = -1; i <= 1; i++) {
                    int n = i0 + j * BW + i;
                    if (n != i0 && lok[n] && abs(lx_[n] - lx_[i0]) <= 2 && abs(ly_[n] - ly_[i0]) <= 2) agree++;
                }
            luse[i0] = agree >= 2;
        }
}

/* legenda: letras claras que nao saem do lugar (so na faixa de baixo, no meio) */
static int is_subtitle(const u8 *cur, const u8 *prev, int x, int y)
{
    if (x < 55 || x >= 185 || y < 108 || y >= 127) return 0;
    int lx = (x / 2) * 4, ly = (y / 2) * 4, n = 0;
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            int c = cur[(ly + j) * LW + lx + i], p = prev[(ly + j) * LW + lx + i];
            if (c > 190 && abs(c - p) < 12) n++;
        }
    return n >= 2;
}

__attribute__((visibility("hidden"))) int mov_objects = 1;   /* movimento proprio de personagens e objetos */

static int median(short *v, int n)
{
    for (int i = 1; i < n; i++) {
        short t = v[i];
        int j = i;
        while (j > 0 && v[j - 1] > t) { v[j] = v[j - 1]; j--; }
        v[j] = t;
    }
    return v[n / 2];
}

__attribute__((visibility("hidden"), force_align_arg_pointer))
unsigned mov_search(const unsigned char *cur, const unsigned char *prev, unsigned *vec, int strength)
{
    static int still[BW * BH];
    static short vx[RX * RY][MAXV], vy[RX * RY][MAXV], allx[RX * RY * MAXV], ally[RX * RY * MAXV];
    static int cnt[RX * RY];
    static int sx[RX * RY], sy[RX * RY];          /* vetor suavizado no tempo, em 1/16 de pixel da miniatura */
    static int gx, gy;                            /* movimento geral anterior, usado como palpite */
    int total = 0;
    memset(cnt, 0, sizeof(cnt));
    for (int by = 0; by < BH; by++)
        for (int bx = 0; bx < BW; bx++) {
            int x = bx * 4, y = by * 4;
            if (y > 266) { still[by * BW + bx] = 0; continue; }
            __m128i c = block4(cur, x, y);
            int zero = sad(c, block4(prev, x, y));
            still[by * BW + bx] = zero;
            if ((bx & 1) || (by & 1) || zero <= 96) continue;
            if (sad(c, _mm_set1_epi8((char)(_mm_cvtsi128_si32(c) & 0xFF))) < 48) continue;   /* liso */
            int best = zero, dx = 0, dy = 0;
            try_vec(prev, c, x, y, gx, gy, &best, &dx, &dy);
            for (int j = -8; j <= 8; j += 4)
                for (int i = -8; i <= 8; i += 4) try_vec(prev, c, x, y, i, j, &best, &dx, &dy);
            for (int step = 2; step >= 1; step--) {
                int ox = dx, oy = dy;
                for (int j = -step; j <= step; j += step)
                    for (int i = -step; i <= step; i += step) try_vec(prev, c, x, y, ox + i, oy + j, &best, &dx, &dy);
            }
            if (best * 10 > zero * 7 || best > 480) continue;                                  /* duvidoso nao vota */
            int r = (by * RY / BH) * RX + bx * RX / BW;
            if (cnt[r] < MAXV) { vx[r][cnt[r]] = (short)dx; vy[r][cnt[r]] = (short)dy; cnt[r]++; }
        }
    for (int r = 0; r < RX * RY; r++)
        for (int i = 0; i < cnt[r]; i++) { allx[total] = vx[r][i]; ally[total] = vy[r][i]; total++; }
    int trust = total >= 40;            /* poucos blocos confiaveis (virada brusca, corte): melhor nao inventar */
    gx = trust ? median(allx, total) : 0;
    gy = trust ? median(ally, total) : 0;
    if (!trust) { memset(sx, 0, sizeof(sx)); memset(sy, 0, sizeof(sy)); memset(cnt, 0, sizeof(cnt)); }
    for (int r = 0; r < RX * RY; r++) {
        int mx = cnt[r] >= 6 ? median(vx[r], cnt[r]) : gx;
        int my = cnt[r] >= 6 ? median(vy[r], cnt[r]) : gy;
        sx[r] = (sx[r] + mx * 16 * 3) / 4;        /* 3/4 novo + 1/4 anterior: menos tremedeira */
        sy[r] = (sy[r] + my * 16 * 3) / 4;
    }
    local_motion(cur, prev, still, sx, sy);
    unsigned moving = 0;
    for (int y = 0; y < BH * 2; y++)
        for (int x = 0; x < BW * 2; x++) {
            /* posicao entre os centros das regioes, em 1/256 */
            int fx = (x * 2 + 1) * RX * 128 / (BW * 2) - 128, fy = (y * 2 + 1) * RY * 128 / (BH * 2) - 128;
            fx = fx < 0 ? 0 : fx > (RX - 1) * 256 ? (RX - 1) * 256 : fx;
            fy = fy < 0 ? 0 : fy > (RY - 1) * 256 ? (RY - 1) * 256 : fy;
            int ix = fx >> 8, iy = fy >> 8, ax = fx & 255, ay = fy & 255;
            int ix1 = ix < RX - 1 ? ix + 1 : ix, iy1 = iy < RY - 1 ? iy + 1 : iy;
            int a = iy * RX + ix, b = iy * RX + ix1, c = iy1 * RX + ix, d = iy1 * RX + ix1;
            int px = ((sx[a] * (256 - ax) + sx[b] * ax) / 256 * (256 - ay) + (sx[c] * (256 - ax) + sx[d] * ax) / 256 * ay) / 256;
            int py = ((sy[a] * (256 - ax) + sy[b] * ax) / 256 * (256 - ay) + (sy[c] * (256 - ax) + sy[d] * ax) / 256 * ay) / 256;
            /* deslocamento de meio passo em pixels cheios: miniatura x4, metade = x2 */
            int ox = px * 2 * strength / 1600, oy = py * 2 * strength / 1600;
            int li = (y / 2) * BW + x / 2;
            if (is_hud(x, y) || is_subtitle(cur, prev, x, y)) { ox = 0; oy = 0; }
            else if (luse[li]) {                     /* movimento proprio (personagem, carro...) */
                ox = lx_[li] * 2 * strength / 100;
                oy = ly_[li] * 2 * strength / 100;
            } else if (ox || oy) {
                /* cada bloco escolhe: parado ou andando, o que explicar melhor o que mudou.
                   Assim o que fica preso na tela (Miles, textos) nao e arrastado junto com o cenario. */
                int lx = (x / 2) * 4, ly = (y / 2) * 4;
                int qx = lx + ((px + 8) >> 4), qy = ly + ((py + 8) >> 4);
                if (ly <= 266 && qx >= 0 && qy >= 0 && qx <= LW - 4 && qy <= 268) {
                    int zero = still[(y / 2) * BW + x / 2];
                    int moved = sad(block4(cur, lx, ly), block4(prev, qx, qy));
                    int sub = x >= 68 && x < 172 && y >= 112 && y < 126;    /* faixa das legendas: prefere parado */
                    if (sub ? zero * 10 < moved * 12 : zero + 24 < moved && zero * 10 < moved * 7) { ox = 0; oy = 0; }
                }
            }
            if (ox || oy) moving++;
            vec[y * BW * 2 + x] = ((u32)oy << 16) | ((u32)ox & 0xFFFFu);
        }
    if (mov_objects) {
        /* blocos que a camera nao explica: procura o movimento proprio deles */
        static short ox_[BW * BH], oy_[BW * BH];
        static unsigned char has[BW * BH];
        memset(has, 0, sizeof(has));
        int tried = 0;
        for (int by = 0; by < BH; by++)
            for (int bx = 0; bx < BW; bx++) {
                int k = by * BW + bx, x = bx * 4, y = by * 4;
                if (y > 266 || still[k] <= 96 || is_hud(bx * 2, by * 2) || tried >= 1800) continue;
                int r = (by * RY / BH) * RX + bx * RX / BW, cx = sx[r] / 16, cy = sy[r] / 16;
                __m128i c = block4(cur, x, y);
                if (sad(c, _mm_set1_epi8((char)(_mm_cvtsi128_si32(c) & 0xFF))) < 48) continue;
                int cam = still[k], dx = 0, dy = 0;
                if (x + cx >= 0 && y + cy >= 0 && x + cx <= LW - 4 && y + cy <= 268) {
                    int v = sad(c, block4(prev, x + cx, y + cy));
                    if (v < cam) cam = v;
                }
                if (cam <= 96) continue;                                  /* parado ou camera ja explica */
                tried++;
                int best = cam;
                for (int j = -8; j <= 8; j += 4)
                    for (int i = -8; i <= 8; i += 4) try_vec(prev, c, x, y, i, j, &best, &dx, &dy);
                for (int step = 2; step >= 1; step--) {
                    int px = dx, py = dy;
                    for (int j = -step; j <= step; j += step)
                        for (int i = -step; i <= step; i += step) try_vec(prev, c, x, y, px + i, py + j, &best, &dx, &dy);
                }
                if (best * 10 < cam * 6 && best < 320 && (dx || dy)) { ox_[k] = (short)dx; oy_[k] = (short)dy; has[k] = 1; }
            }
        /* so vale se pelo menos 2 vizinhos andam parecido (bloco sozinho e quase sempre erro) */
        for (int by = 1; by < BH - 1; by++)
            for (int bx = 1; bx < BW - 1; bx++) {
                int k = by * BW + bx, agree = 0;
                if (!has[k]) continue;
                for (int j = -1; j <= 1; j++)
                    for (int i = -1; i <= 1; i++) {
                        int n = k + j * BW + i;
                        if ((i || j) && has[n] && abs(ox_[n] - ox_[k]) <= 2 && abs(oy_[n] - oy_[k]) <= 2) agree++;
                    }
                if (agree < 2) continue;
                int ox = ox_[k] * 2 * strength / 100, oy = oy_[k] * 2 * strength / 100;
                u32 v = ((u32)oy << 16) | ((u32)ox & 0xFFFFu);
                unsigned *o = vec + by * 2 * BW * 2 + bx * 2;
                o[0] = o[1] = o[BW * 2] = o[BW * 2 + 1] = v;
                moving += 4;
            }
    }
    return moving / 4;
}
