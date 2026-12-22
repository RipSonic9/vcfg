/* asyncmeter: mesmas copias, mas na fila de computacao assincrona, cada vez mais, ate o jogo cair de 30.
   Resultado em /data/asyncmeter.txt. EXPERIMENTAL. Os hooks vem do VCFG (MIT, Melnikoff07). */
#include <Common.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "plugin_common.h"

attr_public const char *g_pluginName = "asyncmeter";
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
static const u32 k_levels[] = { 0, 8, 16, 24, 32, 48, 64, 80, 96, 128, 160, 192, 256 };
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
    int fd = open("/data/asyncmeter.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);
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
    if (*busy == 2 && t > 2000000ull) { g_ticks += ts[1] - ts[0]; g_samples++; }

    u32 *d = (u32 *)slot, *p = d;   /* monta aqui e copia pro anel */
    p = copy_clock(p, (u64 *)&ts[0]);
    for (u32 i = 0; i < k_levels[g_level]; i++) {
        u64 src = (u64)(uintptr_t)(g_mem + (i % 8u) * MB);
        u64 dst = (u64)(uintptr_t)(g_mem + 8u * MB + (i % 8u) * MB);
        *p++ = 0xC0055000u; *p++ = 0x80000000u;
        *p++ = (u32)src; *p++ = (u32)(src >> 32);
        *p++ = (u32)dst; *p++ = (u32)(dst >> 32);
        *p++ = MB;
    }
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
        out("copia %3u MB/frame: fps %.1f, custo GPU %.2f ms\n", k_levels[g_level], fps, ms);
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
    out("--- asyncmeter ---\n");
    if (sceKernelDlsym(0x2001, "sceKernelMapNamedSystemFlexibleMemory", (void **)&map_system) != 0 || !map_system) return 0;
    s32 r = map_system(&m, 24u * MB, 0x33, 0, "asyncmeter");
    out("memoria: 0x%08x %p\n", r, m);
    if (r != 0) return 0;
    memset(m, 0, 24u * MB);
    out("memoria zerada\n");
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
