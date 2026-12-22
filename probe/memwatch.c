/* memwatch: SO OBSERVA as reservas de direct memory do jogo. Saida em /data/memwatch.txt. */
#include <Common.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "plugin_common.h"

attr_public const char *g_pluginName = "memwatch";
attr_public const char *g_pluginDesc = "observa reservas de memoria";
attr_public const char *g_pluginAuth = "teste";
attr_public u32 g_pluginVersion = 0x00000100;

/* declaracoes sem prototipo para nao brigar com os headers */
s32 sceKernelAllocateDirectMemory();
s32 sceKernelAllocateMainDirectMemory();
s32 sceKernelMapDirectMemory();
s32 sceKernelMapNamedDirectMemory();
s32 sceKernelAvailableDirectMemorySize();
size_t sceKernelGetDirectMemorySize();

HOOK_INIT(sceKernelAllocateDirectMemory);
HOOK_INIT(sceKernelAllocateMainDirectMemory);
HOOK_INIT(sceKernelMapDirectMemory);
HOOK_INIT(sceKernelMapNamedDirectMemory);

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
    int fd = open("/data/memwatch.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return;
    write(fd, line, strlen(line));
    fsync(fd);
    close(fd);
}

/* maior bloco direct livre, em KB */
static u32 livre(void)
{
    off_t p = 0;
    size_t s = 0;
    if (sceKernelAvailableDirectMemorySize((off_t)0, (off_t)sceKernelGetDirectMemorySize(), (size_t)0x4000, &p, &s) != 0) return 0;
    return (u32)(s >> 10);
}

static s32 __attribute__((force_align_arg_pointer)) sceKernelAllocateDirectMemory_hook(off_t start, off_t end,
        size_t len, size_t align, s32 type, off_t *phys)
{
    s32 r = HOOK_CONTINUE(sceKernelAllocateDirectMemory,
        s32 (*)(off_t, off_t, size_t, size_t, s32, off_t *), start, end, len, align, type, phys);
    out("alloc len=%llu KB tipo=%d align=0x%llx r=0x%08x phys=0x%llx chamador=%p livre=%u KB\n",
        (unsigned long long)(len >> 10), type, (unsigned long long)align, r,
        (unsigned long long)(r == 0 && phys ? *phys : 0), __builtin_return_address(0), livre());
    return r;
}

static s32 __attribute__((force_align_arg_pointer)) sceKernelAllocateMainDirectMemory_hook(size_t len, size_t align,
        s32 type, off_t *phys)
{
    s32 r = HOOK_CONTINUE(sceKernelAllocateMainDirectMemory,
        s32 (*)(size_t, size_t, s32, off_t *), len, align, type, phys);
    out("alloc-main len=%llu KB tipo=%d r=0x%08x phys=0x%llx livre=%u KB\n",
        (unsigned long long)(len >> 10), type, r, (unsigned long long)(r == 0 && phys ? *phys : 0), livre());
    return r;
}

static s32 __attribute__((force_align_arg_pointer)) sceKernelMapDirectMemory_hook(void **addr, size_t len, s32 prot,
        s32 flags, off_t start, size_t align)
{
    s32 r = HOOK_CONTINUE(sceKernelMapDirectMemory,
        s32 (*)(void **, size_t, s32, s32, off_t, size_t), addr, len, prot, flags, start, align);
    out("map len=%llu KB prot=0x%x phys=0x%llx addr=%p r=0x%08x\n",
        (unsigned long long)(len >> 10), prot, (unsigned long long)start, addr ? *addr : 0, r);
    return r;
}

static s32 __attribute__((force_align_arg_pointer)) sceKernelMapNamedDirectMemory_hook(void **addr, size_t len, s32 prot,
        s32 flags, off_t start, size_t align, const char *name)
{
    s32 r = HOOK_CONTINUE(sceKernelMapNamedDirectMemory,
        s32 (*)(void **, size_t, s32, s32, off_t, size_t, const char *), addr, len, prot, flags, start, align, name);
    out("map-nome \"%.32s\" len=%llu KB prot=0x%x phys=0x%llx addr=%p r=0x%08x\n",
        name ? name : "", (unsigned long long)(len >> 10), prot, (unsigned long long)start, addr ? *addr : 0, r);
    return r;
}

s32 attr_public __attribute__((force_align_arg_pointer)) plugin_load(s32 argc, const char *argv[])
{
    (void)argc; (void)argv;
    g_t0 = sceKernelGetProcessTime();
    out("--- memwatch --- direct total=%llu MB livre=%u KB\n",
        (unsigned long long)(sceKernelGetDirectMemorySize() >> 20), livre());
    HOOK32(sceKernelAllocateDirectMemory);
    HOOK32(sceKernelAllocateMainDirectMemory);
    HOOK32(sceKernelMapDirectMemory);
    HOOK32(sceKernelMapNamedDirectMemory);
    out("hooks ok\n");
    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char *argv[]) { (void)argc; (void)argv; return 0; }
s32 attr_module_hidden module_start(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { (void)argc; (void)args; return 0; }
