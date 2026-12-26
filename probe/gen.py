# gera app/assets.h (fonte e buraco negro) e app/icon0.png
import numpy as np
from PIL import Image, ImageDraw, ImageFont
F = '/usr/share/fonts/truetype/dejavu/DejaVuSans%s.ttf'
def black_hole(N=576):
    y, x = (np.mgrid[0:N, 0:N] - N/2 + 0.5) / (N/2); r = np.hypot(x, y); R = 0.36
    rng = np.random.default_rng(5)
    def streak(a): return np.interp(a, np.linspace(0, 2, 160), rng.uniform(0.55, 1.0, 160))
    beam = 1.0 - 0.35*np.clip(x, -1, 1); n = y / r.clip(1e-3)
    top = np.exp(-((r-R*1.22)/0.075)**2) * np.clip(-n+0.25, 0, 1)
    I = (top*streak(r) + 0.45*np.exp(-((r-R*1.12)/0.04)**2)*np.clip(n, 0, 1)
         + 0.9*np.exp(-((r-R*1.02)/0.012)**2) + 0.22*np.exp(-((r-R*1.25)/0.22)**2)) * beam
    I[r < R] = 0
    rd = np.hypot(x, y/0.16)
    disk = np.clip((rd-R*1.05)/0.08, 0, 1) * np.exp(-(np.maximum(rd-R*1.05, 0)/0.42)**1.6) * streak(rd) * beam * 1.25
    front = y > 0; disk[(~front) & (r < R)] = 0
    I = np.clip(I*(1-np.clip(disk*1.3, 0, 1)*front) + disk, 0, 1)
    a = np.clip(np.maximum(I*1.4, (r < R).astype(float)), 0, 1)
    g = (I**0.85*255).astype(np.uint8)
    return Image.fromarray(np.dstack([g, g, g, (a*255).astype(np.uint8)]), 'RGBA').rotate(24, resample=Image.BICUBIC)
bh = black_hole()
icon = Image.new('RGB', (576, 576), (4, 3, 8)); icon.paste(bh, (0, 0), bh)
icon.resize((512, 512), Image.LANCZOS).save('probe/icon0.png')
out = ['#include <stdint.h>', 'typedef struct { uint32_t off; uint8_t w, h, adv; int8_t x, y; } Glyph;',
       'typedef struct { const Glyph *g; const uint8_t *a; } Font;']
def arr(name, data): out.append('static const uint8_t %s[] = {%s};' % (name, ','.join(map(str, data))))
for name, size, bold in (('s14', 14, ''), ('s17', 17, '-Bold'), ('s20', 20, ''), ('s44', 44, '-Bold')):
    f = ImageFont.truetype(F % bold, size, layout_engine=ImageFont.Layout.BASIC); glyphs = []; data = []
    for c in range(32, 256):
        ch = ' ' if 127 <= c < 160 else chr(c); l, t, r_, b = f.getbbox(ch); w, h = max(r_-l, 0), max(b-t, 0)
        if w and h:
            m = Image.new('L', (w, h), 0); ImageDraw.Draw(m).text((-l, -t), ch, font=f, fill=255); px = list(m.getdata())
        else:
            w = h = 0; px = []
        glyphs.append('{%d,%d,%d,%d,%d,%d}' % (len(data), w, h, int(round(f.getlength(ch))), l, t)); data += px
    out.append('static const Glyph g_%s[] = {%s};' % (name, ','.join(glyphs)))
    arr('a_%s' % name, data); out.append('static const Font F_%s = { g_%s, a_%s };' % (name, name, name))
small = bh.resize((124, 124), Image.LANCZOS)
arr('bh_rgba', small.tobytes())
open('probe/assets.h', 'w').write('\n'.join(out) + '\n')
