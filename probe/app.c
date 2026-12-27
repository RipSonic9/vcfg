/* NegativeFG - app (Quadros do Vazio). Usa stb_image (launcher/third_party) e o GoldHEN SDK (MIT, VCFG). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <orbis/libkernel.h>
#include <orbis/VideoOut.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <GoldHEN.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO_FAILURE_STRINGS
#include "stb_image.h"
#include "assets.h"

#define W 1280
#define H 720
#define INK 0xF0ECFA
#define DIM 0x827896
#define PUR 0x8A2BE2
#define LPUR 0xBE82FF
#define PANEL 0x0E0B18
#define INI "/data/GoldHEN/plugins.ini"
#define PRX "/data/GoldHEN/plugins/negativefg.prx"
#define CFG "/data/negativefg.cfg"
#define LOG "/data/negativefg.txt"

static uint32_t cv[W * H];
static void *fb[2];
static int vo, cur_fb;

static void blend(int x, int y, uint32_t c, int a)
{
    if (x < 0 || y < 0 || x >= W || y >= H || a <= 0) return;
    uint32_t d = cv[y * W + x], r = 0;
    if (a > 255) a = 255;
    for (int s = 0; s < 24; s += 8) r |= ((((c >> s) & 255) * a + ((d >> s) & 255) * (255 - a)) / 255) << s;
    cv[y * W + x] = 0xFF000000u | r;
}

/* retangulo com cantos redondos; borda > 0 desenha so o contorno */
static void rrect(int x, int y, int w, int h, int rad, uint32_t c, int border)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            float dx = fmaxf(fmaxf((float)(rad - i) - 0.5f, (float)(i - (w - 1 - rad)) - 0.5f), 0.f);
            float dy = fmaxf(fmaxf((float)(rad - j) - 0.5f, (float)(j - (h - 1 - rad)) - 0.5f), 0.f);
            float d = (dx > 0 && dy > 0) ? sqrtf(dx * dx + dy * dy) - rad : -1.f;
            float a = fminf(fmaxf(0.5f - d, 0.f), 1.f);
            if (border && i >= border && j >= border && i < w - border && j < h - border &&
                !(dx > 0 && dy > 0 && d >= -(float)border)) continue;
            blend(x + i, y + j, c, (int)(a * 255));
        }
}

static const char *utf8(const char *s, int *cp)
{
    unsigned char c = (unsigned char)*s;
    if ((c & 0xE0) == 0xC0 && s[1]) { *cp = ((c & 31) << 6) | (s[1] & 63); return s + 2; }
    *cp = c < 128 ? c : '?';
    return s + 1;
}

static int text_w(const Font *f, const char *s)
{
    int w = 0, cp;
    while (*s) { s = utf8(s, &cp); if (cp >= 32 && cp < 256) w += f->g[cp - 32].adv; }
    return w;
}

static void text(const Font *f, int x, int y, const char *s, uint32_t c)
{
    int cp;
    while (*s) {
        s = utf8(s, &cp);
        if (cp < 32 || cp > 255) continue;
        const Glyph *g = &f->g[cp - 32];
        for (int j = 0; j < g->h; j++)
            for (int i = 0; i < g->w; i++) blend(x + g->x + i, y + g->y + j, c, f->a[g->off + j * g->w + i]);
        x += g->adv;
    }
}
static void ctext(const Font *f, int cx, int y, const char *s, uint32_t c) { text(f, cx - text_w(f, s) / 2, y, s, c); }

/* ---- dados ---- */
typedef struct { const char *name, *id; int ok; uint8_t *icon; int iw, ih; int on; } Game;
static Game games[3] = {
    { "Spider-Man: Miles Morales", "CUSA17722", 1, 0, 0, 0, 0 },
    { "Grand Theft Auto V", "CUSA00411", 0, 0, 0, 0, 0 },
    { "Red Dead Redemption 2", "CUSA03041", 0, 0, 0, 0, 0 },
};
static int sel, tab, row, forca = 100, marca = 8, objetos = 1, other_plugin;
static char msg[160] = "Escolha as opções e aperte Salvar";
static char logbuf[1400];
static uint8_t *prx_data;
static size_t prx_len;

static uint8_t *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = n >= 0 ? malloc((size_t)n + 1) : 0;
    if (b) { *len = fread(b, 1, (size_t)n, f); b[*len] = 0; }
    fclose(f);
    return b;
}

static int write_all(const char *path, const void *d, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = fwrite(d, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

/* le o plugins.ini; se set >= 0, regrava com a nossa linha ligada/desligada na secao do jogo */
static int ini_game(const char *id, int set)
{
    size_t n = 0;
    char *old = (char *)read_all(INI, &n);
    static char out[32768];
    char head[16];
    int in = 0, found = 0, seen = 0;
    size_t o = 0;
    if (n > 30000) { free(old); return -1; }
    snprintf(head, sizeof(head), "[%s]", id);
    other_plugin = 0;
    for (char *p = old; p && *p; ) {
        char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) + 1 : strlen(p);
        int mine = 0;
        if (*p == '[') { in = !strncmp(p, head, strlen(head)); if (in) seen = 1; }
        else if (in && *p == '/') {
            mine = !strncmp(p, PRX, strlen(PRX));
            if (mine) found = 1; else other_plugin = 1;
        }
        if (!mine) { memcpy(out + o, p, len); o += len; if (!e) out[o++] = '\n'; }
        if (set == 1 && *p == '[' && in) o += (size_t)sprintf(out + o, "%s\n", PRX);
        p = e ? e + 1 : 0;
    }
    if (set == 1 && !seen) o += (size_t)sprintf(out + o, "%s\n%s\n", head, PRX);
    if (set >= 0) {
        if (old) write_all(INI ".bak_nfg", old, n);
        if (!write_all(INI, out, o)) found = -1;
        else found = set;
    }
    free(old);
    return found;
}

static void load_state(void)
{
    struct jailbreak_backup jb;
    memset(&jb, 0, sizeof(jb));
    if (sys_sdk_jailbreak(&jb) != 0) { snprintf(msg, sizeof(msg), "Sem acesso: ative o GoldHEN"); return; }
    for (int i = 0; i < 3; i++) {
        static const char *fmt[2] = { "/user/appmeta/%s/icon0.png", "/user/appmeta/external/%s/icon0.png" };
        for (int k = 0; k < 2 && !games[i].icon; k++) {
            char p[128];
            size_t n = 0;
            snprintf(p, sizeof(p), fmt[k], games[i].id);
            uint8_t *b = read_all(p, &n);
            int c;
            if (b) games[i].icon = stbi_load_from_memory(b, (int)n, &games[i].iw, &games[i].ih, &c, 4);
            free(b);
        }
        games[i].on = ini_game(games[i].id, -1) == 1;
    }
    size_t n = 0;
    char *c = (char *)read_all(CFG, &n);
    if (c) {
        char *p = strstr(c, "forca="); if (p) forca = atoi(p + 6);
        p = strstr(c, "marca="); if (p) marca = atoi(p + 6);
        p = strstr(c, "objetos="); if (p) objetos = atoi(p + 8);
        free(c);
    }
    sys_sdk_unjailbreak(&jb);
}

static void load_log(void)
{
    struct jailbreak_backup jb;
    memset(&jb, 0, sizeof(jb));
    logbuf[0] = 0;
    if (sys_sdk_jailbreak(&jb) != 0) return;
    FILE *f = fopen(LOG, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f), take = n > 1300 ? 1300 : n;
        fseek(f, n - take, SEEK_SET);
        logbuf[fread(logbuf, 1, (size_t)take, f)] = 0;
        fclose(f);
    }
    sys_sdk_unjailbreak(&jb);
}

static void save(void)
{
    struct jailbreak_backup jb;
    char c[64];
    memset(&jb, 0, sizeof(jb));
    if (sys_sdk_jailbreak(&jb) != 0) { snprintf(msg, sizeof(msg), "Não salvou: sem acesso"); return; }
    int ok = 1;
    mkdir("/data/GoldHEN", 0777);
    mkdir("/data/GoldHEN/plugins", 0777);
    int n = snprintf(c, sizeof(c), "forca=%d\nmarca=%d\nobjetos=%d\n", forca, marca, objetos);
    ok &= write_all(CFG, c, (size_t)n);
    if (games[0].on) ok &= prx_data && write_all(PRX, prx_data, prx_len);
    if (ok) ok = ini_game(games[0].id, games[0].on) >= 0;
    sys_sdk_unjailbreak(&jb);
    snprintf(msg, sizeof(msg), !ok ? "Erro ao salvar" : other_plugin && games[0].on
             ? "Salvo. Atenção: há outro plugin neste jogo" : "Salvo! Abra o jogo de novo");
}

/* ---- tela ---- */
static void stars(float t)
{
    static float s[170][4];
    static int init;
    if (!init) {
        unsigned r = 12345;
        for (int i = 0; i < 170; i++) {
            r = r * 1103515245u + 12345u; s[i][0] = (float)((r >> 8) % W);
            r = r * 1103515245u + 12345u; s[i][1] = (float)((r >> 8) % H);
            r = r * 1103515245u + 12345u; s[i][2] = (float)((r >> 8) % 628) / 100.f;
            r = r * 1103515245u + 12345u; s[i][3] = 4.f + (float)((r >> 8) % 100) / 10.f;
        }
        init = 1;
    }
    for (int i = 0; i < 170; i++) {
        int x = (int)(s[i][0] + s[i][3] * cosf(t + s[i][2])), y = (int)(s[i][1] + s[i][3] * sinf(t + s[i][2]));
        int v = (int)(150 + 105 * sinf(t * 2 + s[i][2] * 3));
        int sz = i % 4 == 0 ? 2 : 1;
        for (int j = 0; j <= sz; j++) for (int k = 0; k <= sz; k++) blend(x + k, y + j, 0xFFFFFF, v);
    }
}

static void image(const uint8_t *px, int sw, int sh, int x, int y, int w, int h, int rad)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            const uint8_t *p = px + ((j * sh / h) * sw + i * sw / w) * 4;
            int dx = i < rad ? rad - i : i > w - 1 - rad ? i - (w - 1 - rad) : 0;
            int dy = j < rad ? rad - j : j > h - 1 - rad ? j - (h - 1 - rad) : 0;
            if (dx * dx + dy * dy > rad * rad) continue;
            blend(x + i, y + j, ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2], p[3]);
        }
}

static void button(int cx, int cy, int cross)
{
    rrect(cx - 16, cy - 16, 32, 32, 16, 0x1C1C22, 0);
    rrect(cx - 16, cy - 16, 32, 32, 16, 0x5A5A68, 2);
    if (cross) {
        for (int i = -7; i <= 7; i++)
            for (int k = 0; k < 2; k++) { blend(cx + i + k, cy + i, 0x7CACE8, 255); blend(cx + i + k, cy - i, 0x7CACE8, 255); }
    } else rrect(cx - 8, cy - 8, 17, 17, 8, 0xFF6868, 3);
}

static int key(int x, const char *label)
{
    int w = text_w(&F_s14, label) + 22;
    rrect(x, 663, w, 30, 9, 0x1C1C22, 0);
    rrect(x, 663, w, 30, 9, 0x5A5A68, 2);
    ctext(&F_s14, x + w / 2, 670, label, INK);
    return x + w + 8;
}

static void line(int i, const char *label, const char *value, int strong)
{
    int y = 214 + i * 66;
    if (row == i) rrect(466, y - 10, 750, 56, 12, 0x1A102E, 0);
    text(&F_s20, 486, y + 6, label, INK);
    rrect(950, y, 246, 38, 19, strong ? PUR : 0x24183E, 0);
    ctext(&F_s17, 1073, y + 9, value, INK);
}

static void draw(float t)
{
    static const char *tabs[4] = { "FRAME GEN", "VISUAL", "COMPATIBILIDADE", "DEBUG" };
    char b[64];
    for (int i = 0; i < W * H; i++) cv[i] = 0xFF040308u;
    stars(t);
    image(bh_rgba, 124, 124, 20, 8, 124, 124, 0);
    text(&F_s44, 148, 30, "NEGATIVE", INK);
    text(&F_s44, 148 + text_w(&F_s44, "NEGATIVE "), 30, "FG", LPUR);
    text(&F_s17, 150, 90, "Quadros do Vazio  -  v35 Experimental", DIM);
    rrect(48, 130, 372, 510, 18, PANEL, 0);
    text(&F_s17, 70, 150, "JOGOS", DIM);
    for (int i = 0; i < 3; i++) {
        int y = 185 + i * 86;
        rrect(62, y, 344, 74, 14, i == sel ? 0x1E1234 : PANEL, 0);
        rrect(62, y, 344, 74, 14, i == sel ? PUR : 0x231C37, 2);
        if (games[i].icon) image(games[i].icon, games[i].iw, games[i].ih, 70, y + 8, 58, 58, 10);
        else rrect(70, y + 8, 58, 58, 10, 0x28194A, 0);
        text(&F_s14, 140, y + 16, games[i].name, INK);
        snprintf(b, sizeof(b), "%s  -  %s", games[i].id, !games[i].ok ? "Em breve" : games[i].on ? "Ativado" : "Desligado");
        text(&F_s14, 140, y + 44, b, games[i].on ? LPUR : DIM);
    }
    int x = 450;
    for (int i = 0; i < 4; i++) {
        int w = text_w(&F_s17, tabs[i]) + 36;
        rrect(x, 130, w, 44, 22, i == tab ? PUR : PANEL, 0);
        rrect(x, 130, w, 44, 22, 0x3C2864, 1);
        text(&F_s17, x + 18, 143, tabs[i], i == tab ? INK : DIM);
        x += w + 12;
    }
    rrect(450, 192, 782, 448, 18, PANEL, 0);
    if (tab == 0 && games[sel].ok) {
        line(0, "Frame generation", games[sel].on ? "Ativado" : "Desligado", games[sel].on);
        snprintf(b, sizeof(b), "%d%%", forca); line(1, "Força do movimento", b, 0);
        line(2, "Marca de teste", marca ? "8 s" : "Desligado", 0);
        line(3, "Personagens e objetos", objetos ? "Ativado" : "Desligado", objetos);
        rrect(466, 500, 250, 54, 27, row == 4 ? LPUR : PUR, 0);
        ctext(&F_s17, 591, 517, "SALVAR", INK);
        text(&F_s17, 486, 590, msg, LPUR);
    } else if (tab == 0) {
        text(&F_s20, 486, 230, "Este jogo ainda não tem suporte.", INK);
    } else if (tab == 1) {
        text(&F_s20, 486, 230, "Filtros visuais: em breve.", INK);
    } else if (tab == 2) {
        text(&F_s20, 486, 230, "Testado só em: Miles Morales (CUSA17722), PS4 13.52.", INK);
        text(&F_s20, 486, 268, "Não use junto com GnmScale, VCFG ou XeMoFX.", INK);
        text(&F_s20, 486, 306, "Experimental: o jogo pode travar.", INK);
        text(&F_s20, 486, 344, "No jogo: L3 + R3 liga e desliga.", INK);
    } else {
        text(&F_s17, 486, 214, "Fim do log  (Triângulo atualiza)", DIM);
        int y = 244;
        for (char *p = logbuf; *p && y < 620; ) {
            char l[96];
            size_t n = strcspn(p, "\n"), m = n > 95 ? 95 : n;
            memcpy(l, p, m); l[m] = 0;
            text(&F_s14, 486, y, l, INK);
            y += 20;
            p += n + (p[n] == '\n');
        }
    }
    button(64, 678, 1); text(&F_s17, 90, 670, "Selecionar", DIM);
    button(232, 678, 0); text(&F_s17, 258, 670, "Sair", DIM);
    x = key(330, "L1"); x = key(x, "R1"); text(&F_s17, x + 4, 670, "Abas", DIM);
    x = key(x + 76, "L2"); x = key(x, "R2"); text(&F_s17, x + 4, 670, "Jogo", DIM);
}

static void press(uint32_t b)
{
    if (b & 0x400) { tab = (tab + 3) % 4; row = 0; if (tab == 3) load_log(); }
    if (b & 0x800) { tab = (tab + 1) % 4; row = 0; if (tab == 3) load_log(); }
    if (b & 0x100) sel = (sel + 2) % 3;
    if (b & 0x200) sel = (sel + 1) % 3;
    if (b & 0x10) row = (row + 4) % 5;
    if (b & 0x40) row = (row + 1) % 5;
    if ((b & 0x1000) && tab == 3) load_log();
    if ((b & 0x4000) && tab == 0 && games[sel].ok) {
        if (row == 0) { games[sel].on = !games[sel].on; snprintf(msg, sizeof(msg), "Aperte Salvar para aplicar"); }
        if (row == 1) forca = forca >= 100 ? 0 : forca + 50;
        if (row == 2) marca = marca ? 0 : 8;
        if (row == 3) objetos = !objetos;
        if (row == 4) save();
    }
}

int main(void)
{
    vo = sceVideoOutOpen(0xff, 0, 0, NULL);
    for (int i = 0; i < 2; i++) {
        off_t phys;
        if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), 0x400000, 0x200000, 3, &phys)) return 1;
        if (sceKernelMapDirectMemory(&fb[i], 0x400000, 0x33, 0, phys, 0x200000)) return 1;
        memset(fb[i], 0, 0x400000);
    }
    OrbisVideoOutBufferAttribute attr;
    memset(&attr, 0, sizeof(attr));
    sceVideoOutSetBufferAttribute(&attr, 0x80000000, 1, 0, W, H, W);
    if (sceVideoOutRegisterBuffers(vo, 0, fb, 2, &attr) < 0) return 1;
    sceVideoOutSetFlipRate(vo, 0);
    prx_data = read_all("/app0/negativefg.prx", &prx_len);      /* antes do jailbreak */
    int32_t uid = 0;
    sceUserServiceInitialize(NULL);
    sceUserServiceGetInitialUser(&uid);
    scePadInit();
    int pad = scePadOpen(uid, 0, 0, NULL);
    load_state();
    sceSystemServiceHideSplashScreen();
    uint32_t last = 0;
    float t = 0;
    for (;;) {
        OrbisPadData d;
        memset(&d, 0, sizeof(d));
        if (scePadReadState(pad, &d) == 0) {
            uint32_t b = d.buttons, newb = b & ~last;
            last = b;
            if (newb & 0x2000) break;
            press(newb);
        }
        draw(t);
        memcpy(fb[cur_fb], cv, sizeof(cv));
        sceVideoOutSubmitFlip(vo, cur_fb, 1, 0);
        sceVideoOutWaitVblank(vo);
        cur_fb ^= 1;
        t += 0.03f;
    }
    if (sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE) == 0) sceSystemServiceLoadExec("exit", NULL);
    for (;;) sceKernelUsleep(1000000);
}
