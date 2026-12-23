/* NegativeFG degrau 2: mistura o quadro anterior com o atual, mostra a mistura e depois o quadro real. EXPERIMENTAL. */
#include <Common.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "plugin_common.h"
#include "kernel.h"   /* gerado de blend.s */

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
s32 sceGnmMapComputeQueue(u32 pipe, u32 queue, u32 *ring, u32 ring_dw, u32 *rptr);
void sceGnmDingDong(u32 vqueue, u32 next_dw);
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
static u8 *g_extra_mem;
static off_t g_shaved_phys;
static int g_shaved, g_extra_index = -1, g_tried, g_inside;
static s32 g_handle, g_next_index;
static VoAttr g_attr;
static u64 g_first;
static u32 g_flips, g_phase, g_errors;
static u64 g_phase_start;
#define RING_DW 16384u
static u8 *g_bufs[16];
static u32 g_copy_len, g_prev = ~0u, g_wptr, g_vq, g_copies, g_timeouts;
static u32 *g_ring;
static volatile u32 *g_flag;
static u64 g_wait_us;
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
        if (addr && start >= 0 && start + num <= 16) {
            for (s32 i = 0; i < num; i++) g_bufs[start + i] = (u8 *)addr[i];
            if (num > 1) {
                u64 d = (u64)(uintptr_t)addr[1] - (u64)(uintptr_t)addr[0];
                if (d > 0 && d <= FRAME_LEN) g_copy_len = (u32)d;
            }
        }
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
    g_extra_mem = (u8 *)p;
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

/* fila assincrona + 1 MB de system pro anel */
static void make_queue(void)
{
    void *m = 0;
    if (!g_map_system) { out("sem system memory\n"); return; }
    s32 r = g_map_system(&m, 1024u * 1024u, 0x33, 0, "nfg_anel");
    out("anel: 0x%08x %p\n", r, m);
    if (r != 0) return;
    memset(m, 0, 1024u * 1024u);
    u8 *base = (u8 *)(((uintptr_t)m + 0xFFFFu) & ~(uintptr_t)0xFFFFu);
    g_ring = (u32 *)base;
    u32 *rptr = (u32 *)(base + 0x20000);
    g_flag = (volatile u32 *)(base + 0x21000);
    for (u32 pipe = 0; pipe < 7u; pipe++)
        for (u32 q = 0; q < 8u; q++) {
            r = sceGnmMapComputeQueue(pipe, q, g_ring, RING_DW, rptr);
            if (r > 0) { g_vq = (u32)r; out("fila: pipe %u queue %u\n", pipe, q); return; }
        }
    out("nenhuma fila livre 0x%08x\n", r);
}

static u8 *g_code, *g_gfx;                 /* shader e pacotes do grafico */
static volatile u32 *g_fence_a, *g_fence_b; /* a = jogo terminou, b = mistura terminou */
static u32 g_seq, g_skips, g_bad_tail, g_rescues;
static volatile u64 g_armed_at;
static volatile int g_stop;

/* vigia: se a GPU ficar esperando mais de 100 ms, a CPU libera a espera e desliga o teste */
static void *watch(void *arg)
{
    (void)arg;
    while (1) {
        sceKernelUsleep(5000);
        u32 seq = g_seq;
        if (!seq || *g_fence_b == seq || sceKernelGetProcessTime() - g_armed_at < 100000ull) continue;
        g_stop = 1;
        g_rescues++;
        out("VIGIA: travado no quadro %u, a=%u (jogo) b=%u (mistura)\n", seq, *g_fence_a, *g_fence_b);
        *g_fence_a = seq;
        sceKernelUsleep(100000);
        if (*g_fence_b != seq) { out("VIGIA: mistura nao veio, liberando na marra\n"); *g_fence_b = seq; }
        out("VIGIA: liberado\n");
        g_armed_at = sceKernelGetProcessTime();
    }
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

static u32 *blend(u32 *p, const u8 *a, const u8 *b, u8 *o, u32 bytes, u32 mask)
{
    u64 code = (u64)(uintptr_t)(g_code);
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

static void ring_push(const u32 *d, u32 n)
{
    if (g_wptr + n > RING_DW) {
        while (g_wptr < RING_DW) g_ring[g_wptr++] = 0xFFFF1000u;
        g_wptr = 0;
    }
    memcpy(g_ring + g_wptr, d, n * 4u);
    g_wptr = (g_wptr + n) % RING_DW;
    __sync_synchronize();
    sceGnmDingDong(g_vq, g_wptr);
}

static u32 *wait_mem(u32 *p, volatile u32 *at, u32 value)
{
    u64 a = (u64)(uintptr_t)at;
    *p++ = 0xC0053C00u; *p++ = 0x13u; *p++ = (u32)a; *p++ = (u32)(a >> 32); *p++ = value; *p++ = 0xFFFFFFFFu; *p++ = 4u;
    return p;
}

static void make_blend(void)
{
    void *m = 0;
    if (!g_vq) return;
    s32 r = g_map_system(&m, 64u * 1024u, 0x33, 0, "nfg_shader");
    out("shader: 0x%08x %p\n", r, m);
    if (r != 0) return;
    memset(m, 0, 64u * 1024u);
    u8 *base = (u8 *)(((uintptr_t)m + 0xFFu) & ~(uintptr_t)0xFFu);
    memcpy(base, kernel_bin, kernel_bin_len);
    g_fence_a = (volatile u32 *)(base + 0x2000);
    g_fence_b = (volatile u32 *)(base + 0x2040);
    g_gfx = base + 0x3000;
    g_code = base;
    OrbisPthread th;
    out("vigia: 0x%08x\n", scePthreadCreate(&th, 0, watch, 0, "nfg_vigia"));
}

/* monta os dois lados; devolve os pacotes do grafico (0 = nao deu) */
static u32 *arm_blend(const u8 *older, const u8 *newer, u32 *gfx_bytes)
{
    if (*g_fence_b != g_seq) { g_skips++; return 0; }      /* a anterior nao terminou */
    u32 seq = ++g_seq;
    u32 d[256], *p = d;
    p = wait_mem(p, g_fence_a, seq);
    p = blend(p, older, newer, g_extra_mem, g_copy_len & ~1023u, 0x5FF7FDFFu);
    u64 fb = (u64)(uintptr_t)g_fence_b;
    *p++ = 0xC0033700u; *p++ = 0x00100500u; *p++ = (u32)fb; *p++ = (u32)(fb >> 32); *p++ = seq;
    g_armed_at = sceKernelGetProcessTime();
    ring_push(d, (u32)(p - d));

    u32 *g = (u32 *)(g_gfx + (seq % 8u) * 256u), *q = g;
    u64 fa = (u64)(uintptr_t)g_fence_a;
    /* fim do desenho do jogo + descarga dos caches de cor */
    *q++ = 0xC0044700u; *q++ = 0x00030514u; *q++ = (u32)fa; *q++ = ((u32)(fa >> 32) & 0xFFFFu) | 0x20000000u;
    *q++ = seq; *q++ = 0;
    q = wait_mem(q, g_fence_b, seq);                       /* so segue quando a mistura acabar */
    *gfx_bytes = (u32)((u8 *)q - (u8 *)g);
    return g;
}

static int g_mode;
/* /data/nfg_modo: 1 = so troca o flip, 2 = so corta o DCB, 3 = corta + mistura sem mostrar, 4 = tudo */
static int read_mode(void)
{
    char c = '1';
    int fd = open("/data/nfg_modo", O_RDONLY);
    if (fd >= 0) { if (read(fd, &c, 1) != 1) c = '1'; close(fd); }
    return (c >= '1' && c <= '4') ? c - '0' : 1;
}

typedef struct { void *dcb[20], *ccb[20]; u32 dsz[20], csz[20]; u32 count; int swap; } Subs;

/* chamado antes de cada flip do jogo (20 s ligado, aos 90 s). Divide o ultimo DCB antes do pacote de flip (64 dwords)
   e coloca o nosso no meio, sem escrever na memoria do jogo. */
static int pace(u32 index, u32 count, void *dcb[], u32 *dcbSz, void *ccb[], u32 *ccbSz, Subs *n)
{
    u64 now = sceKernelGetProcessTime();
    if (!g_first) { g_first = now; out("primeiro flip; ligo aos 90 s\n"); }
    u64 t = now - g_first;
    u32 prev = g_prev;
    g_prev = index;
    if (!g_tried && t > 30000000ull && g_next_index > 0 && g_next_index < 16) {
        g_tried = 1; make_frame(); make_queue(); make_blend();
    }
    if (g_extra_index < 0 || !g_code || !g_copy_len || t < 90000000ull || g_phase) return 0;
    if (!g_phase_start) { g_phase_start = now; g_mode = read_mode(); out("LIGADO por 20 s, modo %d\n", g_mode); }
    g_flips++;
    if (now - g_phase_start >= 20000000ull || g_stop) {
        out("resumo: jogo %.1f fps, misturas %u, puladas %u, flip estranho %u, erros %u (0x%08x), vigia %u\n",
            g_flips / ((double)(now - g_phase_start) / 1000000.0), g_copies, g_skips, g_bad_tail, g_errors, g_last_error, g_rescues);
        g_phase = 1; out("FIM, tudo desligado\n"); return 0;
    }
    if (prev >= 16u || index >= 16u || prev == index || !g_bufs[prev] || !g_bufs[index]) return 0;
    if (!count || count > 16u || !dcb || !dcbSz) return 0;
    u32 last = count - 1u, dw = dcbSz[last] / 4u;
    n->swap = (g_mode == 1 || g_mode == 4);
    if (g_mode == 1) {                                   /* DCB intacto, so troca o quadro mostrado */
        for (u32 i = 0; i < count; i++) {
            n->dcb[i] = dcb[i]; n->dsz[i] = dcbSz[i];
            n->ccb[i] = ccb ? ccb[i] : 0; n->csz[i] = ccbSz ? ccbSz[i] : 0;
        }
        n->count = count;
        if (g_copies < 3u) out("quadro %u: trocando o flip\n", g_copies);
        g_copies++;
        return 1;
    }
    if (dw < 64u) { g_bad_tail++; return 0; }
    u32 *tail = (u32 *)dcb[last] + dw - 64u;
    if (tail[0] != 0xC03E1000u || (tail[1] & 0xFFFF0000u) != 0x68750000u) {
        if (!g_bad_tail++) out("flip diferente: %08x %08x\n", tail[0], tail[1]);
        return 0;
    }
    u32 gfx_bytes = 0, *ours = 0;
    if (g_copies < 3u) out("quadro %u: flip ok, dw=%u dcbs=%u ccb=%d\n", g_copies, dw, count, ccb != 0);
    if (g_mode >= 3) {
        ours = arm_blend(g_bufs[prev], g_bufs[index], &gfx_bytes);
        if (!ours) return 0;
    }
    u32 k = 0;
    for (u32 i = 0; i < last; i++, k++) {
        n->dcb[k] = dcb[i]; n->dsz[k] = dcbSz[i];
        n->ccb[k] = ccb ? ccb[i] : 0; n->csz[k] = ccbSz ? ccbSz[i] : 0;
    }
    if (dw > 64u) {
        n->dcb[k] = dcb[last]; n->dsz[k] = (dw - 64u) * 4u;
        n->ccb[k] = ccb ? ccb[last] : 0; n->csz[k] = ccbSz ? ccbSz[last] : 0; k++;
    }
    if (ours) { n->dcb[k] = ours; n->dsz[k] = gfx_bytes; n->ccb[k] = 0; n->csz[k] = 0; k++; }
    n->dcb[k] = tail; n->dsz[k] = 64u * 4u; n->ccb[k] = 0; n->csz[k] = 0; k++;
    n->count = k;
    g_copies++;
    return 1;
}

static void real_flip(u32 index, u32 mode, s64 arg)
{
    s32 r = sceVideoOutSubmitFlip(g_handle, (s32)index, mode ? (s32)mode : 1, arg);
    if (r < 0) { g_errors++; g_last_error = r; }
}

static s32 __attribute__((force_align_arg_pointer)) sceGnmSubmitAndFlipCommandBuffers_hook(u32 count, void *dcb[],
        u32 *dcbSz, void *ccb[], u32 *ccbSz, u32 handle, u32 index, u32 mode, s64 arg)
{
    Subs n;
    int mine = !g_inside, ours = 0;
    if (mine) { g_inside = 1; ours = pace(index, count, dcb, dcbSz, ccb, ccbSz, &n); }
    s32 r = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffers,
        s32 (*)(u32, void **, u32 *, void **, u32 *, u32, u32, u32, s64),
        ours ? n.count : count, ours ? n.dcb : dcb, ours ? n.dsz : dcbSz,
        ours && ccb ? n.ccb : ccb, ours && ccbSz ? n.csz : ccbSz,
        handle, ours && n.swap ? (u32)g_extra_index : index, mode, arg);
    if (ours && g_copies <= 3u) out("envio: 0x%08x\n", r);
    if (ours && n.swap) real_flip(index, mode, arg);
    if (ours && g_copies <= 3u) out("passou, a=%u b=%u\n", *g_fence_a, *g_fence_b);
    if (mine) g_inside = 0;
    return r;
}

static s32 __attribute__((force_align_arg_pointer)) sceGnmSubmitAndFlipCommandBuffersForWorkload_hook(u32 wl, u32 count, void *dcb[],
        u32 *dcbSz, void *ccb[], u32 *ccbSz, u32 handle, u32 index, u32 mode, s64 arg)
{
    Subs n;
    int mine = !g_inside, ours = 0;
    if (mine) { g_inside = 1; ours = pace(index, count, dcb, dcbSz, ccb, ccbSz, &n); }
    s32 r = HOOK_CONTINUE(sceGnmSubmitAndFlipCommandBuffersForWorkload,
        s32 (*)(u32, u32, void **, u32 *, void **, u32 *, u32, u32, u32, s64),
        wl, ours ? n.count : count, ours ? n.dcb : dcb, ours ? n.dsz : dcbSz,
        ours && ccb ? n.ccb : ccb, ours && ccbSz ? n.csz : ccbSz,
        handle, ours && n.swap ? (u32)g_extra_index : index, mode, arg);
    if (ours && g_copies <= 3u) out("envio: 0x%08x\n", r);
    if (ours && n.swap) real_flip(index, mode, arg);
    if (ours && g_copies <= 3u) out("passou, a=%u b=%u\n", *g_fence_a, *g_fence_b);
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
