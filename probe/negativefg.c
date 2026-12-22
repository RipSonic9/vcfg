/* NegativeFG: um flip nosso antes de cada flip do jogo (30 -> 60). Por enquanto o quadro e rosa/verde. EXPERIMENTAL. */
#include <Common.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "plugin_common.h"

attr_public const char *g_pluginName = "NegativeFG";
attr_public const char *g_pluginDesc = "teste de quadro extra";
attr_public const char *g_pluginAuth = "teste";
attr_public u32 g_pluginVersion = 0x00000100;

size_t sceKernelGetDirectMemorySize();
typedef struct { s32 format, tiling, aspect; u32 width, height, pitch, option, r0; u64 r1; } VoAttr;
s32 sceVideoOutRegisterBuffers(s32 handle, s32 start, void *const *addr, s32 num, const VoAttr *attr);
s32 sceGnmSubmitAndFlipCommandBuffers(u32 count, void *dcb[], u32 *dcbSz, void *ccb[], u32 *ccbSz,
                                      u32 handle, u32 index, u32 mode, s64 arg);
s32 sceGnmSubmitAndFlipCommandBuffersForWorkload(u32 wl, u32 count, void *dcb[], u32 *dcbSz, void *ccb[], u32 *ccbSz,
                                                 u32 handle, u32 index, u32 mode, s64 arg);
s32 sceVideoOutSubmitFlip(s32 handle, s32 index, s32 mode, s64 arg);
s32 sceVideoOutSetFlipRate(s32 handle, s32 rate);
typedef s32 (*map_system_fn)(void **, size_t, s32, s32, const char *);

HOOK_INIT(sceKernelAllocateDirectMemory);
HOOK_INIT(sceKernelMapDirectMemory);
HOOK_INIT(sceVideoOutRegisterBuffers);
HOOK_INIT(sceVideoOutSetFlipRate);
HOOK_INIT(sceGnmSubmitAndFlipCommandBuffers);
HOOK_INIT(sceGnmSubmitAndFlipCommandBuffersForWorkload);

#define BIG_LEN (59392ull * 1024ull)   /* a reserva de CPU vista no memwatch */
#define TAIL (2ull * 1024ull * 1024ull)
#define FRAME_LEN (8ull * 1024ull * 1024ull)

static map_system_fn g_map_system;
static off_t g_shaved_phys;
static int g_shaved, g_extra_index = -1, g_tried, g_inside;
static s32 g_handle, g_next_index;
static VoAttr g_attr;
static u64 g_first;
static u32 g_flips, g_phase, g_errors;
static u64 g_phase_start;
static s32 g_rate, g_last_error;

static u32 g_lines;
static u64 g_t0;

static void out(const char *fmt, ...)
{
    char line[320];
    if (g_lines >= 1500u) return;
    g_lines++;
    int h = snprintf(line, sizeof(line), "[%7.2f] ", (double)(sceKernelGetProcessTime() - g_t0) / 1000000.0);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + h, sizeof(line) - h, fmt, ap);
    va_end(ap);
    int fd = open("/data/negativefg.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return;
    write(fd, line, strlen(line));
    fsync(fd);
    close(fd);
}

static s32 __attribute__((force_align_arg_pointer)) sceKernelAllocateDirectMemory_hook(off_t start, off_t end,
        size_t len, size_t align, s32 type, off_t *phys)
{
    int cut = !g_shaved && g_map_system && type == 0 && len == BIG_LEN;
    s32 r = HOOK_CONTINUE(sceKernelAllocateDirectMemory,
        s32 (*)(off_t, off_t, size_t, size_t, s32, off_t *), start, end, cut ? len - TAIL : len, align, type, phys);
    if (cut) {
        out("reserva de 58 MB: peguei so 56, r=0x%08x\n", r);
        if (r == 0 && phys) { g_shaved = 1; g_shaved_phys = *phys; }
    }
    return r;
}

static s32 __attribute__((force_align_arg_pointer)) sceKernelMapDirectMemory_hook(void **addr, size_t len, s32 prot,
        s32 flags, off_t start, size_t align)
{
    int cut = g_shaved == 1 && len == BIG_LEN && start == g_shaved_phys;
    s32 r = HOOK_CONTINUE(sceKernelMapDirectMemory,
        s32 (*)(void **, size_t, s32, s32, off_t, size_t), addr, cut ? len - TAIL : len, prot, flags, start, align);
    if (!cut || r != 0) return r;
    g_shaved = 2;
    void *want = (u8 *)*addr + (len - TAIL), *got = want;
    s32 t = g_map_system(&got, TAIL, prot, 0x10 /* fixo */, "nfg_cauda");
    out("cauda em system: r=0x%08x quero %p veio %p\n", t, want, got);
    if (t == 0 && got == want) return 0;
    /* plano B: devolve os 2 MB de direct e mapeia tudo como o jogo pediu */
    off_t rest = 0;
    s32 a = HOOK_CONTINUE(sceKernelAllocateDirectMemory,
        s32 (*)(off_t, off_t, size_t, size_t, s32, off_t *),
        start + (off_t)(len - TAIL), start + (off_t)len, TAIL, 0x4000, 0, &rest);
    s32 b = HOOK_CONTINUE(sceKernelMapDirectMemory,
        s32 (*)(void **, size_t, s32, s32, off_t, size_t), &want, TAIL, prot, 0x10, rest, 0x4000);
    out("plano B: alloc 0x%08x map 0x%08x\n", a, b);
    g_shaved = 0;
    g_map_system = 0;
    return 0;
}

static s32 __attribute__((force_align_arg_pointer)) sceVideoOutRegisterBuffers_hook(s32 handle, s32 start,
        void *const *addr, s32 num, const VoAttr *attr)
{
    s32 r = HOOK_CONTINUE(sceVideoOutRegisterBuffers,
        s32 (*)(s32, s32, void *const *, s32, const VoAttr *), handle, start, addr, num, attr);
    if (r >= 0 && attr) {
        g_handle = handle; g_attr = *attr; g_next_index = start + num;
        out("jogo registrou %d buffers, formato 0x%08x\n", num, (u32)attr->format);
    }
    return r;
}

static void make_frame(void)
{
    off_t phys = 0;
    void *p = 0;
    s32 r = HOOK_CONTINUE(sceKernelAllocateDirectMemory,
        s32 (*)(off_t, off_t, size_t, size_t, s32, off_t *),
        (off_t)0, (off_t)sceKernelGetDirectMemorySize(), FRAME_LEN, 0x10000, 3, &phys);
    out("quadro extra, alloc: 0x%08x\n", r);
    if (r != 0) return;
    r = HOOK_CONTINUE(sceKernelMapDirectMemory,
        s32 (*)(void **, size_t, s32, s32, off_t, size_t), &p, FRAME_LEN, 0x33, 0, phys, 0x10000);
    out("quadro extra, map: 0x%08x %p\n", r, p);
    if (r != 0) return;
    u32 *px = (u32 *)p;       /* 10 bits: rosa e verde */
    for (u32 i = 0; i < FRAME_LEN / 4u; i++) px[i] = ((i >> 14) & 1u) ? 0xFFF003FFu : 0xC00FFC00u;
    __sync_synchronize();
    void *list[1] = { p };
    r = HOOK_CONTINUE(sceVideoOutRegisterBuffers,
        s32 (*)(s32, s32, void *const *, s32, const VoAttr *), g_handle, g_next_index, list, 1, &g_attr);
    out("quadro extra, registro: 0x%08x\n", r);
    if (r >= 0) g_extra_index = g_next_index;
}

static s32 __attribute__((force_align_arg_pointer)) sceVideoOutSetFlipRate_hook(s32 handle, s32 rate)
{
    g_rate = rate;
    out("jogo pediu flip rate %d\n", rate);
    return HOOK_CONTINUE(sceVideoOutSetFlipRate, s32 (*)(s32, s32), handle, rate);
}

static void set_rate(s32 rate)
{
    s32 r = HOOK_CONTINUE(sceVideoOutSetFlipRate, s32 (*)(s32, s32), g_handle, rate);
    out("flip rate %d: 0x%08x\n", rate, r);
}

/* chamado antes de cada flip do jogo. Fases de 10 s: fases impares = ligado */
static void pace(u32 mode, s64 arg)
{
    u64 now = sceKernelGetProcessTime();
    if (!g_first) { g_first = now; out("primeiro flip; comeco em 60 s\n"); }
    u64 t = now - g_first;
    if (!g_tried && t > 30000000ull && g_next_index > 0 && g_next_index < 16) { g_tried = 1; make_frame(); }
    if (g_extra_index < 0 || t < 60000000ull || g_phase >= 6u) return;
    if (!g_phase_start) { g_phase_start = now; out("fase 0 (desligado)\n"); }
    g_flips++;
    if (now - g_phase_start >= 10000000ull) {
        out("fase %u (%s): jogo %.1f fps, erros de flip %u (ultimo 0x%08x)\n", g_phase, (g_phase & 1u) ? "LIGADO" : "desligado",
            g_flips / ((double)(now - g_phase_start) / 1000000.0), g_errors, g_last_error);
        g_flips = g_errors = 0; g_phase_start = now; g_phase++;
        if (g_rate != 0) set_rate((g_phase & 1u) && g_phase < 6u ? 0 : g_rate);
        if (g_phase >= 6u) { out("FIM\n"); return; }
    }
    if (g_phase & 1u) {
        s32 r = sceVideoOutSubmitFlip(g_handle, g_extra_index, mode ? (s32)mode : 1, arg);
        if (r < 0) { g_errors++; g_last_error = r; }
    }
}

static s32 __attribute__((force_align_arg_pointer)) sceGnmSubmitAndFlipCommandBuffers_hook(u32 count, void *dcb[],
        u32 *dcbSz, void *ccb[], u32 *ccbSz, u32 handle, u32 index, u32 mode, s64 arg)
{
    int mine = !g_inside;
    if (mine) { g_inside = 1; pace(mode, arg); }
    s32 r = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffers,
        s32 (*)(u32, void **, u32 *, void **, u32 *, u32, u32, u32, s64),
        count, dcb, dcbSz, ccb, ccbSz, handle, index, mode, arg);
    if (mine) g_inside = 0;
    return r;
}

static s32 __attribute__((force_align_arg_pointer)) sceGnmSubmitAndFlipCommandBuffersForWorkload_hook(u32 wl, u32 count,
        void *dcb[], u32 *dcbSz, void *ccb[], u32 *ccbSz, u32 handle, u32 index, u32 mode, s64 arg)
{
    int mine = !g_inside;
    if (mine) { g_inside = 1; pace(mode, arg); }
    s32 r = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffersForWorkload,
        s32 (*)(u32, u32, void **, u32 *, void **, u32 *, u32, u32, u32, s64),
        wl, count, dcb, dcbSz, ccb, ccbSz, handle, index, mode, arg);
    if (mine) g_inside = 0;
    return r;
}

s32 attr_public __attribute__((force_align_arg_pointer)) plugin_load(s32 argc, const char *argv[])
{
    (void)argc; (void)argv;
    g_t0 = sceKernelGetProcessTime();
    out("--- NegativeFG ---\n");
    if (sceKernelDlsym(0x2001, "sceKernelMapNamedSystemFlexibleMemory", (void **)&g_map_system) != 0) g_map_system = 0;
    HOOK32(sceKernelAllocateDirectMemory);
    HOOK32(sceKernelMapDirectMemory);
    HOOK32(sceVideoOutRegisterBuffers);
    HOOK32(sceVideoOutSetFlipRate);
    HOOK32(sceGnmSubmitAndFlipCommandBuffers);
    HOOK32(sceGnmSubmitAndFlipCommandBuffersForWorkload);
    out("hooks ok\n");
    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char *argv[]) { (void)argc; (void)argv; return 0; }
s32 attr_module_hidden module_start(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
