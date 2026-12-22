/* fgblend etapa 2: registra um quadro extra, mistura os dois anteriores e alterna a exibicao no flip. */
#include <Common.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "plugin_common.h"
#include "kernel.h"   /* gerado de blend.s na compilacao */

attr_public const char *g_pluginName = "fgblend";
attr_public const char *g_pluginDesc = "mede a folga de GPU";
attr_public const char *g_pluginAuth = "teste";
attr_public u32 g_pluginVersion = 0x00000100;

s32 sceGnmSubmitCommandBuffers(u32 count, void *dcb[], u32 *dcbSz, void *ccb[], u32 *ccbSz);
s32 sceGnmSubmitAndFlipCommandBuffers(u32 count, void *dcb[], u32 *dcbSz, void *ccb[], u32 *ccbSz,
                                      u32 handle, u32 index, u32 mode, s64 arg);
s32 sceGnmSubmitAndFlipCommandBuffersForWorkload(u32 wl, u32 count, void *dcb[], u32 *dcbSz, void *ccb[], u32 *ccbSz,
                                                 u32 handle, u32 index, u32 mode, s64 arg);
s32 sceGnmMapComputeQueue(u32 pipe, u32 queue, u32 *ring, u32 ring_dw, u32 *rptr);
void sceGnmDingDong(u32 vqueue, u32 next_dw);
typedef s32 (*map_system_fn)(void **, size_t, int, int, const char *);

typedef struct { s32 format, tiling, aspect; u32 width, height, pitch, option, r0; u64 r1; } VoAttr;
s32 sceVideoOutRegisterBuffers(s32 handle, s32 start, void *const *addr, s32 num, const VoAttr *attr);

HOOK_INIT(sceGnmSubmitAndFlipCommandBuffers);
HOOK_INIT(sceGnmSubmitAndFlipCommandBuffersForWorkload);
HOOK_INIT(sceVideoOutRegisterBuffers);
s32 sceVideoOutUnregisterBuffers(s32 handle, s32 group);

#define MB (1u << 20)
#define CODE_AT (19u * MB)
#define EXTRA_SIZE (9u * MB)

static u8 *g_mem, *g_extra, *g_bufs[16];
static VoAttr g_attr;
static u32 g_phase, g_flips, g_samples, g_done, g_tested, g_prev = ~0u, g_prev2 = ~0u, g_bytes;
static u64 g_first, g_start, g_ticks, g_sent;
static int g_inside;
static int g_mid_index = -1, g_mid_registered;
#define RING_DW 16384u
static u32 *g_ring, g_wptr, g_vq;

static void out(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
    int fd = open("/data/fgblend.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return;
    write(fd, line, (size_t)n);
    fsync(fd);
    close(fd);
}

static int map_queue(void)
{
    g_ring = (u32 *)(g_mem + 17u * MB);
    u32 *rptr = (u32 *)(g_mem + 18u * MB);
    s32 r = 0;
    for (u32 pipe = 0; pipe < 7u; pipe++)
        for (u32 q = 0; q < 8u; q++) {
            r = sceGnmMapComputeQueue(pipe, q, g_ring, RING_DW, rptr);
            if (r > 0) { g_vq = (u32)r; out("fila: pipe %u queue %u id %d\n", pipe, q, r); return 1; }
        }
    out("nenhuma fila livre, ultimo erro 0x%08x\n", r);
    return 0;
}

static u32 *set_sh(u32 *p, u32 reg, const u32 *v, u32 n)
{
    *p++ = 0xC0000002u | (n << 16) | (0x76u << 8);
    *p++ = reg - 0x2C00u;
    for (u32 i = 0; i < n; i++) *p++ = v[i];
    return p;
}

static u32 *flush_caches(u32 *p)
{
    *p++ = 0xC0055802u; *p++ = 0x28C00000u; *p++ = 0xFFFFFFFFu; *p++ = 0xFFu; *p++ = 0; *p++ = 0; *p++ = 0x0Au;
    return p;
}

static u32 *copy_clock(u32 *p, u64 *dst)
{
    u64 a = (u64)(uintptr_t)dst;
    *p++ = 0xC0044000u; *p++ = 0x00110509u; *p++ = 0; *p++ = 0; *p++ = (u32)a; *p++ = (u32)(a >> 32);
    return p;
}

static u32 *blend(u32 *p, const u8 *a, const u8 *b, u8 *o, u32 bytes, u32 mask)
{
    u64 code = (u64)(uintptr_t)(g_mem + CODE_AT);
    u64 x = (u64)(uintptr_t)a, y = (u64)(uintptr_t)b, z = (u64)(uintptr_t)o;
    u32 zero3[3] = { 0, 0, 0 }, threads[3] = { 64, 1, 1 }, limits[3] = { 0, 0xFFFFFFFFu, 0xFFFFFFFFu };
    u32 pgm[2] = { (u32)(code >> 8), (u32)(code >> 40) };
    u32 rsrc[2] = { 0x002C0082u, 0x0000009Au };
    u32 user[13] = { (u32)x, (u32)(x >> 32) & 0xFFFFu, bytes, 0x00024FACu,
                     (u32)y, (u32)(y >> 32) & 0xFFFFu, bytes, 0x00024FACu,
                     (u32)z, (u32)(z >> 32) & 0xFFFFu, bytes, 0x00024FACu, mask };
    p = flush_caches(p);
    p = set_sh(p, 0x2E04u, zero3, 3);
    p = set_sh(p, 0x2E07u, threads, 3);
    p = set_sh(p, 0x2E0Cu, pgm, 2);
    p = set_sh(p, 0x2E12u, rsrc, 2);
    p = set_sh(p, 0x2E15u, limits, 3);
    p = set_sh(p, 0x2E40u, user, 13);
    *p++ = 0xC0031502u; *p++ = bytes / 1024u; *p++ = 1; *p++ = 1; *p++ = 1;
    *p++ = 0xC0004602u; *p++ = 0x00000407u;
    return flush_caches(p);
}

/* um trabalho por vez: monta, copia pro anel e toca a campainha */
static volatile u32 *busy_flag(void) { return (volatile u32 *)(g_mem + 16u * MB + 4096u); }
static volatile u64 *stamps(void) { return (volatile u64 *)(g_mem + 16u * MB + 4160u); }

static void send(const u8 *a, const u8 *b, u8 *o, u32 bytes, u32 mask)
{
    u32 d[256], *p = d;
    p = copy_clock(p, (u64 *)&stamps()[0]);
    p = blend(p, a, b, o, bytes, mask);
    p = copy_clock(p, (u64 *)&stamps()[1]);
    u64 f = (u64)(uintptr_t)busy_flag();
    *p++ = 0xC0033700u; *p++ = 0x00100500u; *p++ = (u32)f; *p++ = (u32)(f >> 32); *p++ = 2;
    u32 n = (u32)(p - d);
    if (g_wptr + n > RING_DW) {
        while (g_wptr < RING_DW) g_ring[g_wptr++] = 0xFFFF1000u;
        g_wptr = 0;
    }
    memcpy(g_ring + g_wptr, d, n * 4u);
    g_wptr = (g_wptr + n) % RING_DW;
    *busy_flag() = 1;
    g_sent = sceKernelGetProcessTime();
    __sync_synchronize();
    sceGnmDingDong(g_vq, g_wptr);
}

static int self_test(void)
{
    u32 *a = (u32 *)g_mem, *b = (u32 *)(g_mem + 4u * MB), *o = (u32 *)(g_mem + 8u * MB);
    for (u32 i = 0; i < MB / 4u; i++) { a[i] = i * 2654435761u; b[i] = ~i * 40503u; o[i] = 0xDEADBEEFu; }
    send((u8 *)a, (u8 *)b, (u8 *)o, MB, 0x7F7F7F7Fu);
    for (int i = 0; i < 1000 && *busy_flag() != 2; i++) sceKernelUsleep(1000);
    if (*busy_flag() != 2) { out("autoteste: a GPU nao respondeu\n"); return 0; }
    u32 bad = 0;
    for (u32 i = 0; i < MB / 4u; i++)
        if (o[i] != (a[i] & b[i]) + (((a[i] ^ b[i]) >> 1) & 0x7F7F7F7Fu)) bad++;
    out("autoteste: %u erros em %u\n", bad, MB / 4u);
    return bad == 0;
}

static int work(u32 index)
{
    if (g_done || !g_mem) return 0;
    u64 now = sceKernelGetProcessTime();
    if (!g_first) { g_first = now; out("primeiro flip; comeco em 90 s\n"); }
    u32 a = g_prev2, b = g_prev;
    g_prev2 = g_prev; g_prev = index;
    if (now - g_first < 90000000ull) return 0;
    if (!g_tested) {
        g_tested = 1;
        if (!map_queue() || !self_test()) { g_done = 1; out("FIM (falhou)\n"); }
        g_start = sceKernelGetProcessTime();
        return 0;
    }
    u64 t = now - g_start;
    int on = g_phase & 1u;
    int show_mid = 0;
    if (on && g_extra && a < 16u && b < 16u && g_bufs[a] && g_bufs[b]) {
        if (*busy_flag() == 1) {
            if (now - g_sent > 5000000ull) { out("a fila nao respondeu\n"); g_done = 1; }
        } else {
            if (t > 2000000ull && stamps()[1] > stamps()[0]) { g_ticks += stamps()[1] - stamps()[0]; g_samples++; }
            u32 fmt = (u32)g_attr.format;
            u32 mask = (fmt >> 24) == 0x88u ? 0x5FF7FDFFu : 0x7F7F7F7Fu;   /* 10 bits ou 8 bits */
            send(g_bufs[a], g_bufs[b], g_extra, g_bytes, mask);
            for (int i = 0; i < 50 && *busy_flag() == 1; i++) sceKernelUsleep(100);
            if (*busy_flag() == 2) show_mid = g_mid_registered;
        }
    }
    if (t > 2000000ull) g_flips++;
    if (t >= 17000000ull) {
        u32 hz = sceKernelIsNeoMode() ? 911000000u : 800000000u;
        double ms = g_samples ? (double)g_ticks * 1000.0 / g_samples / hz : -1.0;
        out("mistura %s: fps %.1f, custo GPU %.2f ms, amostras %u\n",
            on ? "LIGADA" : "desligada", g_flips / ((double)(t - 2000000ull) / 1000000.0), ms, g_samples);
        g_flips = g_samples = 0; g_ticks = 0; g_start = now;
        if (++g_phase >= 4u) { out("FIM\n"); g_done = 1; }
    }
    return show_mid;
}

static s32 __attribute__((force_align_arg_pointer)) sceVideoOutRegisterBuffers_hook(s32 handle, s32 start,
        void *const *addr, s32 num, const VoAttr *attr)
{
    s32 r = HOOK_CONTINUE(sceVideoOutRegisterBuffers,
        s32 (*)(s32, s32, void *const *, s32, const VoAttr *), handle, start, addr, num, attr);
    if (r >= 0 && attr && addr && start >= 0 && num > 0 && start + num <= 16) {
        g_attr = *attr;
        for (s32 i = 0; i < num; i++) g_bufs[start + i] = (u8 *)addr[i];
        u64 bytes = (u64)attr->pitch * attr->height * 4u;
        if (bytes > EXTRA_SIZE) bytes = EXTRA_SIZE;
        g_bytes = (u32)bytes & ~1023u;
        out("buffers: inicio %d qtd %d formato 0x%08x tiling %d %ux%u pitch %u\n",
            start, num, (u32)attr->format, attr->tiling, attr->width, attr->height, attr->pitch);
        for (s32 i = 0; i < num; i++) out("  buffer %d: %p\n", start + i, addr[i]);
        if (g_extra && !g_mid_registered && start + num < 16) {
            s32 base = start + num;
            void *ext[1] = { g_extra };
            s32 rr = HOOK_CONTINUE(sceVideoOutRegisterBuffers,
                s32 (*)(s32, s32, void *const *, s32, const VoAttr *),
                handle, base, ext, 1, attr);
            if (rr >= 0) {
                g_mid_index = start + num;
                g_mid_registered = 1;
                g_bufs[g_mid_index] = g_extra;
                out("extra buffer registrado: indice %d resultado 0x%08x\n", g_mid_index, (u32)rr);
            } else {
                out("extra buffer rejeitado: 0x%08x\n", (u32)rr);
            }
        }
    }
    return r;
}

static s32 __attribute__((force_align_arg_pointer)) sceGnmSubmitAndFlipCommandBuffers_hook(u32 count, void *dcb[], u32 *dcbSz, void *ccb[], u32 *ccbSz, u32 handle, u32 index, u32 mode, s64 arg)
{
    int mine = !g_inside;
    int show_mid = 0;
    if (mine) { g_inside = 1; show_mid = work(index); }
    s32 r = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffers,
        s32 (*)(u32, void **, u32 *, void **, u32 *, u32, u32, u32, s64),
        count, dcb, dcbSz, ccb, ccbSz, handle, show_mid ? (u32)g_mid_index : index, mode, arg);
    if (mine) g_inside = 0;
    return r;
}

static s32 __attribute__((force_align_arg_pointer)) sceGnmSubmitAndFlipCommandBuffersForWorkload_hook(u32 wl, u32 count, void *dcb[], u32 *dcbSz, void *ccb[],
                                                             u32 *ccbSz, u32 handle, u32 index, u32 mode, s64 arg)
{
    int mine = !g_inside;
    int show_mid = 0;
    if (mine) { g_inside = 1; show_mid = work(index); }
    s32 r = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffersForWorkload,
        s32 (*)(u32, u32, void **, u32 *, void **, u32 *, u32, u32, u32, s64),
        wl, count, dcb, dcbSz, ccb, ccbSz, handle, show_mid ? (u32)g_mid_index : index, mode, arg);
    if (mine) g_inside = 0;
    return r;
}

s32 attr_public __attribute__((force_align_arg_pointer)) plugin_load(s32 argc, const char *argv[])
{
    (void)argc; (void)argv;
    map_system_fn map_system = 0;
    void *m = 0;
    out("--- fgblend etapa 1 ---\n");
    if (sceKernelDlsym(0x2001, "sceKernelMapNamedSystemFlexibleMemory", (void **)&map_system) != 0 || !map_system) return 0;
    s32 r = map_system(&m, 24u * MB + EXTRA_SIZE, 0x33, 0, "fgblend");
    out("system 33 MB: 0x%08x %p\n", r, m);
    if (r != 0) return 0;
    memset(m, 0, 24u * MB + EXTRA_SIZE);
    g_extra = (u8 *)m + 24u * MB;   /* por enquanto na system: nao tira direct do jogo */
    memcpy((u8 *)m + CODE_AT, kernel_bin, kernel_bin_len);
    g_mem = (u8 *)m;
    HOOK32(sceVideoOutRegisterBuffers);
    HOOK32(sceGnmSubmitAndFlipCommandBuffers);
    HOOK32(sceGnmSubmitAndFlipCommandBuffersForWorkload);
    out("hooks ok\n");
    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char *argv[]) { (void)argc; (void)argv; return 0; }
s32 attr_module_hidden module_start(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
