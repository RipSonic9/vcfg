/* memprobe: testa system flexible memory dentro do jogo e se a GPU escreve nela.
   Espera 60 s, testa uma vez e grava em /data/memprobe.txt. EXPERIMENTAL. */
#include <Common.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <orbis/libkernel.h>

#define EXPORT __attribute__((visibility("default")))
#define HIDDEN __attribute__((weak)) __attribute__((visibility("hidden")))

EXPORT const char *g_pluginName = "memprobe";
EXPORT const char *g_pluginDesc = "teste de system flexible memory";
EXPORT const char *g_pluginAuth = "teste";
EXPORT uint32_t g_pluginVersion = 0x00000100;

int32_t sceGnmSubmitCommandBuffers(uint32_t count, void **dcb, uint32_t *dcb_size, void **ccb, uint32_t *ccb_size);
int32_t sceGnmSubmitDone(void);

typedef int32_t (*map_system_fn)(void **, size_t, int, int, const char *);

static void out(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
    int fd = open("/data/memprobe.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return;
    write(fd, line, (size_t)n);
    close(fd);
}

static void *probe(void *arg)
{
    (void)arg;
    sceKernelUsleep(60u * 1000u * 1000u);
    out("--- memprobe ---\n");

    map_system_fn map_system = 0;
    int r = sceKernelDlsym(0x2001, "sceKernelMapNamedSystemFlexibleMemory", (void **)&map_system);
    out("dlsym: 0x%08x fn=%p\n", r, (void *)map_system);
    if (r != 0 || !map_system) return 0;

    static const size_t mb[] = { 32, 24, 16, 8 };
    void *mem = 0;
    size_t len = 0;
    for (int i = 0; i < 4 && !mem; i++) {
        void *p = 0;
        len = mb[i] << 20;
        /* 0x33 = CPU ler/escrever + GPU ler/escrever */
        r = map_system(&p, len, 0x33, 0, "memprobe");
        out("system %u MB: 0x%08x addr=%p\n", (unsigned)mb[i], r, p);
        if (r == 0) mem = p;
    }
    if (!mem) return 0;

    /* a GPU grava um numero no fim do bloco (PM4 WRITE_DATA) */
    uint32_t *dcb = (uint32_t *)mem;
    volatile uint32_t *dst = (volatile uint32_t *)((uint8_t *)mem + len - 4096);
    *dst = 0;
    uint64_t addr = (uint64_t)(uintptr_t)dst;
    dcb[0] = 0xC0033700u;
    dcb[1] = 0x00100500u;
    dcb[2] = (uint32_t)addr;
    dcb[3] = (uint32_t)(addr >> 32);
    dcb[4] = 0xCAFE1234u;
    void *dcbs[1] = { dcb };
    uint32_t sizes[1] = { 5 * 4 };
    out("enviando pra GPU...\n");
    r = sceGnmSubmitCommandBuffers(1, dcbs, sizes, 0, 0);
    out("submit: 0x%08x\n", r);
    if (r == 0) {
        sceGnmSubmitDone();
        for (int i = 0; i < 1000 && *dst != 0xCAFE1234u; i++) sceKernelUsleep(1000);
    }
    out(*dst == 0xCAFE1234u ? "RESULTADO: a GPU ESCREVEU na system memory\n"
                            : "RESULTADO: a GPU nao escreveu\n");
    /* o bloco fica mapeado de proposito: liberar com a GPU em duvida pode crashar */
    return 0;
}

int32_t EXPORT plugin_load(int32_t argc, const char *argv[])
{
    (void)argc; (void)argv;
    OrbisPthread t;
    scePthreadCreate(&t, 0, probe, 0, "memprobe");
    return 0;
}

int32_t EXPORT plugin_unload(int32_t argc, const char *argv[]) { (void)argc; (void)argv; return 0; }
int32_t HIDDEN module_start(int64_t argc, const void *args) { (void)argc; (void)args; return 0; }
int32_t HIDDEN module_stop(int64_t argc, const void *args) { (void)argc; (void)args; return 0; }
