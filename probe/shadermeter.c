/* shadermeter: roda um shader de compute na fila assincrona, cada vez mais, ate o jogo cair de 30.
   Resultado em /data/shadermeter.txt. EXPERIMENTAL. Os hooks vem do VCFG (MIT, Melnikoff07). */
#include <Common.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "plugin_common.h"
#include "kernel.h"   /* gerado de kernel.s na compilacao */

attr_public const char *g_pluginName = "shadermeter";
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

HOOK_INIT(sceGnmSubmitAndFlipCommandBuffers);
HOOK_INIT(sceGnmSubmitAndFlipCommandBuffersForWorkload);

#define MB (1u << 20)
#define SLOTS 4
#define SLOT_SIZE (64u * 1024u)
static const u32 k_levels[] = { 0, 2, 4, 8, 12, 16, 24, 32, 48, 64, 96 };   /* MB processados por frame */
#define NLEVELS (sizeof(k_levels) / sizeof(k_levels[0]))

static u8 *g_mem;
static u32 g_level, g_slot, g_flips, g_samples, g_done;
static u64 g_first, g_level_start, g_ticks;
static int g_inside;
static void out(const char *fmt, ...);
#define RING_DW 16384u
static u32 *g_ring;            /* 64 KB em 17 MB do bloco */
static u32 g_wptr, g_vq;
static u64 g_sent_at[SLOTS];

#define CODE_AT (19u * MB)
static int g_ran;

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

static u32 *dispatch(u32 *p, u32 mbytes)
{
    u64 code = (u64)(uintptr_t)(g_mem + CODE_AT);
    u64 in = (u64)(uintptr_t)g_mem, outp = (u64)(uintptr_t)(g_mem + 8u * MB);
    u32 zero3[3] = { 0, 0, 0 };
    u32 threads[3] = { 64, 1, 1 };
    u32 pgm[2] = { (u32)(code >> 8), (u32)(code >> 40) };
    u32 rsrc[2] = { 0x002C0041u, 0x00000090u };
    u32 limits[3] = { 0, 0xFFFFFFFFu, 0xFFFFFFFFu };
    u32 user[8] = { (u32)in, (u32)(in >> 32) & 0xFFFFu, 8u * MB, 0x00024FACu,
                    (u32)outp, (u32)(outp >> 32) & 0xFFFFu, 8u * MB, 0x00024FACu };
    p = flush_caches(p);
    p = set_sh(p, 0x2E04u, zero3, 3);
    p = set_sh(p, 0x2E07u, threads, 3);
    p = set_sh(p, 0x2E0Cu, pgm, 2);
    p = set_sh(p, 0x2E12u, rsrc, 2);
    p = set_sh(p, 0x2E15u, limits, 3);
    p = set_sh(p, 0x2E40u, user, 8);
    while (mbytes) {
        u32 now_mb = mbytes > 8u ? 8u : mbytes;
        *p++ = 0xC0031502u; *p++ = now_mb * 1024u; *p++ = 1; *p++ = 1; *p++ = 1;
        *p++ = 0xC0004602u; *p++ = 0x00000407u;          /* espera o shader terminar */
        mbytes -= now_mb;
    }
    return flush_caches(p);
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

static void out(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
    int fd = open("/data/shadermeter.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return;
    write(fd, line, (size_t)n);
    fsync(fd);
    close(fd);
}

static u32 *copy_clock(u32 *p, u64 *dst)
{
    u64 a = (u64)(uintptr_t)dst;
    *p++ = 0xC0044000u; *p++ = 0x00110509u; *p++ = 0; *p++ = 0; *p++ = (u32)a; *p++ = (u32)(a >> 32);
    return p;
}

static void work(void)
{
    if (g_done || !g_mem) return;
    u64 now = sceKernelGetProcessTime();
    if (!g_first) { g_first = now; out("primeiro flip; comeco em 90 s\n"); }
    if (now - g_first < 90000000ull) return;
    if (!g_level_start) g_level_start = now;
    u64 t = now - g_level_start;
    if (!g_vq && !map_queue()) { g_done = 1; return; }

    u8 *slot = g_mem + 16u * MB + g_slot * SLOT_SIZE;
    volatile u32 *busy = (volatile u32 *)(slot + SLOT_SIZE - 64);
    volatile u64 *ts = (volatile u64 *)(slot + SLOT_SIZE - 48);
    if (*busy == 1) {
        if (now - g_sent_at[g_slot] > 5000000ull) { out("a fila nao respondeu, parando\n"); g_done = 1; }
        return;
    }
    if (*busy == 2 && !g_ran && *(volatile u32 *)(g_mem + 8u * MB) != 0u) { g_ran = 1; out("shader rodou\n"); }
    if (*busy == 2 && t > 2000000ull) { g_ticks += ts[1] - ts[0]; g_samples++; }

    u32 *d = (u32 *)slot, *p = d;   /* monta aqui e copia pro anel */
    p = copy_clock(p, (u64 *)&ts[0]);
    if (k_levels[g_level]) p = dispatch(p, k_levels[g_level]);
    p = copy_clock(p, (u64 *)&ts[1]);
    u64 flag = (u64)(uintptr_t)busy;
    *p++ = 0xC0033700u; *p++ = 0x00100500u; *p++ = (u32)flag; *p++ = (u32)(flag >> 32); *p++ = 2;

    u32 n = (u32)(p - d);
    if (g_wptr + n > RING_DW) {                 /* nao cortar um pacote na volta do anel */
        while (g_wptr < RING_DW) g_ring[g_wptr++] = 0xFFFF1000u;
        g_wptr = 0;
    }
    memcpy(g_ring + g_wptr, d, n * 4u);
    g_wptr = (g_wptr + n) % RING_DW;
    static u32 said;
    if (said != g_level + 1u) { said = g_level + 1u; out("nivel %u MB: enviando\n", k_levels[g_level]); }
    *busy = 1;
    g_sent_at[g_slot] = now;
    __sync_synchronize();
    sceGnmDingDong(g_vq, g_wptr);
    g_slot = (g_slot + 1u) % SLOTS;
    if (t > 2000000ull) g_flips++;

    if (t >= 14000000ull) {
        double secs = (double)(t - 2000000ull) / 1000000.0;
        double fps = g_flips / secs;
        u32 hz = sceKernelIsNeoMode() ? 911000000u : 800000000u;
        double ms = (g_samples && hz) ? (double)g_ticks * 1000.0 / g_samples / hz : -1.0;
        out("shader %3u MB/frame: fps %.1f, custo GPU %.2f ms\n", k_levels[g_level], fps, ms);
        g_flips = g_samples = 0;
        g_ticks = 0;
        g_level_start = now;
        if ((g_level > 0 && fps < 25.0) || g_level + 1 >= NLEVELS) { out("FIM\n"); g_done = 1; }
        else g_level++;
    }
}

static s32 __attribute__((force_align_arg_pointer)) sceGnmSubmitAndFlipCommandBuffers_hook(u32 count, void *dcb[], u32 *dcbSz, void *ccb[], u32 *ccbSz, u32 handle, u32 index, u32 mode, s64 arg)
{
    int mine = !g_inside;
    if (mine) { g_inside = 1; work(); }
    s32 r = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffers,
        s32 (*)(u32, void **, u32 *, void **, u32 *, u32, u32, u32, s64),
        count, dcb, dcbSz, ccb, ccbSz, handle, index, mode, arg);
    if (mine) g_inside = 0;
    return r;
}

static s32 __attribute__((force_align_arg_pointer)) sceGnmSubmitAndFlipCommandBuffersForWorkload_hook(u32 wl, u32 count, void *dcb[], u32 *dcbSz, void *ccb[],
                                                             u32 *ccbSz, u32 handle, u32 index, u32 mode, s64 arg)
{
    int mine = !g_inside;
    if (mine) { g_inside = 1; work(); }
    s32 r = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffersForWorkload,
        s32 (*)(u32, u32, void **, u32 *, void **, u32 *, u32, u32, u32, s64),
        wl, count, dcb, dcbSz, ccb, ccbSz, handle, index, mode, arg);
    if (mine) g_inside = 0;
    return r;
}

s32 attr_public __attribute__((force_align_arg_pointer)) plugin_load(s32 argc, const char *argv[])
{
    (void)argc; (void)argv;
    map_system_fn map_system = 0;
    void *m = 0;
    out("--- shadermeter ---\n");
    if (sceKernelDlsym(0x2001, "sceKernelMapNamedSystemFlexibleMemory", (void **)&map_system) != 0 || !map_system) return 0;
    s32 r = map_system(&m, 24u * MB, 0x33, 0, "shadermeter");
    out("memoria: 0x%08x %p\n", r, m);
    if (r != 0) return 0;
    memset(m, 0, 24u * MB);
    out("memoria zerada\n");
    memcpy((u8 *)m + CODE_AT, kernel_bin, kernel_bin_len);
    for (u32 i = 0; i < 8u * MB / 4u; i++) ((u32 *)m)[i] = 0x3F800000u;   /* 1.0f */
    g_mem = (u8 *)m;
    HOOK32(sceGnmSubmitAndFlipCommandBuffers);
    out("hook 1 ok\n");
    HOOK32(sceGnmSubmitAndFlipCommandBuffersForWorkload);
    out("hook 2 ok\n");
    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char *argv[]) { (void)argc; (void)argv; return 0; }
s32 attr_module_hidden module_start(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
