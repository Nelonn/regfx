"""text_contrast_compare.py regfx.rgba skia.rgba [side_by_side.png]

Ink weight and pixel difference per panel between `regfx_effects_gm --scene text_contrast <dir>`
(<dir>/text_contrast.rgba) and `regfx_skia_text_ref <font> <out.rgba>`. Needs numpy and Pillow."""
import sys
import numpy as np
from PIL import Image

W, H, PW, PH = 900, 520, 450, 260
PANELS = [((0, 0, 0), (255, 255, 255)), ((255, 255, 255), (0, 0, 0)), ((200, 200, 200), (40, 40, 40)),
          ((90, 160, 255), (16, 20, 24))]
NAMES = ['black on white', 'white on black', 'light gray on dark gray', 'blue on near black']


def load(p):
    return np.fromfile(p, dtype=np.uint8).reshape(H, W, 4).astype(np.float64)


a, b = load(sys.argv[1]), load(sys.argv[2])
for i, (text, bg) in enumerate(PANELS):
    x0, y0 = (i % 2) * PW, (i // 2) * PH
    ch = int(np.argmax(np.abs(np.array(text) - np.array(bg))))
    span = float(text[ch] - bg[ch])
    ca = (a[y0:y0 + PH, x0:x0 + PW, ch] - bg[ch]) / span
    cb = (b[y0:y0 + PH, x0:x0 + PW, ch] - bg[ch]) / span
    d = np.abs(a[y0:y0 + PH, x0:x0 + PW, :3] - b[y0:y0 + PH, x0:x0 + PW, :3])
    ink = (ca > 0.02) | (cb > 0.02)
    print('%-24s ink regfx/skia = %.3f   mean |diff| on ink = %.2f/255   max = %d' %
          (NAMES[i], ca.sum() / cb.sum(), d[ink].mean(), d.max()))

if len(sys.argv) > 3:
    z = 3
    crop = (0, 0, 300, 110)
    rows = []
    for img in (a, b):
        for (px, py) in ((0, 0), (PW, 0)):
            im = Image.fromarray(img[py + crop[1]:py + crop[3], px + crop[0]:px + crop[2], :3].astype(np.uint8))
            rows.append(im.resize((im.width * z, im.height * z), Image.NEAREST))
    out = Image.new('RGB', (rows[0].width * 2 + 6, rows[0].height * 2 + 6), (128, 128, 128))
    out.paste(rows[0], (0, 0))
    out.paste(rows[1], (rows[0].width + 6, 0))
    out.paste(rows[2], (0, rows[0].height + 6))
    out.paste(rows[3], (rows[0].width + 6, rows[0].height + 6))
    out.save(sys.argv[3])
