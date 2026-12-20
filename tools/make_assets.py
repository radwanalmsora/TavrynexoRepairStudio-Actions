#!/usr/bin/env python3
"""Generates every icon / logo of Tavrynexo Repair Studio (procedural, no external artwork).
   Usage:  python tools/make_assets.py        (requires Pillow)
"""
import math, os
from PIL import Image, ImageDraw, ImageFont, ImageFilter

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
ICON_DIR = os.path.join(ROOT, "resources", "icons")
ASSET_DIR = os.path.join(ROOT, "packaging", "Assets")
DESIGN_DIR = os.path.join(ROOT, "design")
for d in (ICON_DIR, ASSET_DIR, DESIGN_DIR):
    os.makedirs(d, exist_ok=True)

# ---- palette -------------------------------------------------------------
NAVY_TOP, NAVY_BOT = (28, 58, 108), (10, 24, 48)
INK = (22, 37, 64)
TEAL = (20, 184, 166)
AMBER = (245, 158, 11)
AMBER_LIGHT = (252, 196, 72)
RED = (222, 66, 70)
BLUE = (56, 120, 232)
GREEN = (34, 160, 90)
PAPER = (255, 255, 255)
PAPER_EDGE = (214, 222, 233)
GRAY = (122, 137, 158)
CLEAR = (0, 0, 0, 0)

def font(path_candidates, size):
    for p in path_candidates:
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()

INTER_BOLD = ["/usr/share/fonts/opentype/inter/Inter-Bold.otf", "/usr/share/fonts/truetype/inter/Inter-Bold.ttf"]
INTER_SEMI = ["/usr/share/fonts/opentype/inter/Inter-SemiBold.otf", "/usr/share/fonts/truetype/inter/Inter-SemiBold.ttf"]

def vgradient(w, h, top, bot):
    img = Image.new("RGBA", (w, h))
    px = img.load()
    for y in range(h):
        t = y / max(1, h - 1)
        c = tuple(int(top[i] + (bot[i] - top[i]) * t) for i in range(3)) + (255,)
        for x in range(w):
            px[x, y] = c
    return img

# ==========================================================================
#  BRAND MARK: a "T" that has been mended - the stem is split by a diagonal
#  crack and held together by three amber stitches.
# ==========================================================================
def draw_mark(img, ox, oy, scale, stitch_boost=1.0, color=PAPER):
    """Brand symbol (no letters): a hexagon - the 'nexus' - cut by a diagonal seam into two halves that have
       slid apart and are held together by amber stitches: a file that was broken and mended.
       Drawn in a 1024 box placed at (ox, oy) with the given scale."""
    from PIL import ImageChops
    W, H = img.size
    # work at the target resolution in a local layer
    layer_size = int(1024 * scale)
    L = layer_size
    def S(v): return v * scale
    cx = cy = 512
    R = 318
    hexpts = [(cx + R * math.cos(math.radians(-90 + 60 * i)), cy + R * math.sin(math.radians(-90 + 60 * i))) for i in range(6)]
    hexmask = Image.new("L", (L, L), 0)
    ImageDraw.Draw(hexmask).polygon([(S(x), S(y)) for x, y in hexpts], fill=255)
    ang = math.radians(-32)                       # direction of the seam
    dx, dy = math.cos(ang), math.sin(ang)
    nx, ny = -dy, dx
    gap = 26                                      # half width of the open seam
    def half(sign):
        m = Image.new("L", (L, L), 0)
        p0 = (cx + sign * nx * gap - dx * 3000, cy + sign * ny * gap - dy * 3000)
        p1 = (cx + sign * nx * gap + dx * 3000, cy + sign * ny * gap + dy * 3000)
        p2 = (p1[0] + sign * nx * 3000, p1[1] + sign * ny * 3000)
        p3 = (p0[0] + sign * nx * 3000, p0[1] + sign * ny * 3000)
        ImageDraw.Draw(m).polygon([(S(x), S(y)) for x, y in (p0, p1, p2, p3)], fill=255)
        return ImageChops.multiply(m, hexmask)
    slide = 34                                    # the halves slide along the seam
    top = ImageChops.offset(half(-1), int(S(dx * slide)), int(S(dy * slide)))
    bot = ImageChops.offset(half(+1), int(-S(dx * slide)), int(-S(dy * slide)))
    layer = Image.new("RGBA", (L, L), CLEAR)
    layer.paste(Image.new("RGBA", (L, L), color + (255,)), (0, 0), top)
    layer.paste(Image.new("RGBA", (L, L), TEAL + (255,)), (0, 0), bot)
    # stitches across the seam
    d = ImageDraw.Draw(layer)
    boost = stitch_boost
    sw = (24 if boost < 1.5 else 40)
    half_len = (92 if boost < 1.5 else 104)
    offs = (-150, 0, 150) if boost < 1.5 else (-110, 110)
    for t in offs:
        px, py = cx + dx * t, cy + dy * t
        p0 = (S(px - nx * half_len), S(py - ny * half_len)); p1 = (S(px + nx * half_len), S(py + ny * half_len))
        d.line([p0, p1], fill=AMBER, width=int(S(sw)))
        r = S(sw) / 2
        for (qx, qy) in (p0, p1):
            d.ellipse([qx - r, qy - r, qx + r, qy + r], fill=AMBER)
    img.alpha_composite(layer, (int(ox), int(oy)))

def tile_logo(size, small=False):
    S = size * 4
    img = Image.new("RGBA", (S, S), CLEAR)
    bg = vgradient(S, S, NAVY_TOP, NAVY_BOT)
    mask = Image.new("L", (S, S), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, S - 1, S - 1], radius=int(S * 0.225), fill=255)
    img.paste(bg, (0, 0), mask)
    sc = S / 1024.0
    t = sc * 0.98                                   # centred placement
    draw_mark(img, S / 2 - 512 * t, S / 2 - 512 * t, t, stitch_boost=1.7 if small else 1.0)
    return img.resize((size, size), Image.LANCZOS)

def square_logo(size):
    """full-bleed square (Start tiles: the OS rounds the corners itself)"""
    S = size * 4
    img = vgradient(S, S, NAVY_TOP, NAVY_BOT)
    sc = S / 1024.0 * 0.86
    off = S * 0.07
    t = S / 1024.0 * 1.12
    draw_mark(img, S / 2 - 512 * t, S / 2 - 512 * t, t, stitch_boost=1.0)
    return img.resize((size, size), Image.LANCZOS)

def spaced_text(d, xy, text, fnt, fill, spacing):
    x, y = xy
    for ch in text:
        d.text((x, y), ch, font=fnt, fill=fill)
        x += d.textlength(ch, font=fnt) + spacing
    return x

def wide_logo(w, h):
    k = 4
    W, H = w * k, h * k
    img = vgradient(W, H, NAVY_TOP, NAVY_BOT)
    sc = H / 1024.0 * 0.80
    draw_mark(img, H * 0.07, H * 0.10, sc * 1.12, stitch_boost=1.0)
    d = ImageDraw.Draw(img)
    f1 = font(INTER_BOLD, int(H * 0.185))
    f2 = font(INTER_SEMI, int(H * 0.075))
    x0 = int(H * 0.96)
    d.text((x0, int(H * 0.30)), "Tavrynexo", font=f1, fill=PAPER)
    spaced_text(d, (x0 + int(H * 0.012), int(H * 0.57)), "REPAIR STUDIO", f2, TEAL, H * 0.013)
    return img.resize((w, h), Image.LANCZOS)

# ==========================================================================
#  TOOLBAR ICONS (256 grid, flat, one visual language)
# ==========================================================================
K = 8  # supersampling

def canvas():
    return Image.new("RGBA", (256 * K, 256 * K), CLEAR)

def k(v): return v * K

def doc(img, x0, y0, x1, y1, fold=44, lw=10):
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([k(x0), k(y0), k(x1), k(y1)], radius=k(14), fill=INK)
    d.rounded_rectangle([k(x0 + lw), k(y0 + lw), k(x1 - lw), k(y1 - lw)], radius=k(8), fill=PAPER)
    # fold: cut the corner, then draw the folded flap
    d.polygon([(k(x1 - fold - 2), k(y0 - 2)), (k(x1 + 2), k(y0 - 2)), (k(x1 + 2), k(y0 + fold + 2))], fill=CLEAR)
    d.polygon([(k(x1 - fold), k(y0)), (k(x1), k(y0 + fold)), (k(x1 - fold), k(y0 + fold))], fill=INK)
    d.polygon([(k(x1 - fold + lw * 0.9), k(y0 + lw * 1.5 + 4)), (k(x1 - lw * 1.4), k(y0 + fold - 2)), (k(x1 - fold + lw * 0.9), k(y0 + fold - 2))], fill=PAPER_EDGE)

def line(img, pts, color, w):
    d = ImageDraw.Draw(img)
    d.line([(k(x), k(y)) for x, y in pts], fill=color, width=k(w), joint="curve")
    r = k(w) / 2
    for x, y in (pts[0], pts[-1]):
        d.ellipse([k(x) - r, k(y) - r, k(x) + r, k(y) + r], fill=color)

def circle(img, cx, cy, r, fill, outline=None, ow=0):
    d = ImageDraw.Draw(img)
    if outline:
        d.ellipse([k(cx - r), k(cy - r), k(cx + r), k(cy + r)], fill=outline)
        r -= ow
    d.ellipse([k(cx - r), k(cy - r), k(cx + r), k(cy + r)], fill=fill)

def rrect(img, x0, y0, x1, y1, r, fill, outline=None, ow=0):
    d = ImageDraw.Draw(img)
    if outline:
        d.rounded_rectangle([k(x0), k(y0), k(x1), k(y1)], radius=k(r), fill=outline)
        x0 += ow; y0 += ow; x1 -= ow; y1 -= ow; r = max(2, r - ow * 0.6)
    d.rounded_rectangle([k(x0), k(y0), k(x1), k(y1)], radius=k(r), fill=fill)

def icon_add():
    im = canvas(); doc(im, 40, 22, 186, 214)
    line(im, [(70, 112), (150, 112)], PAPER_EDGE, 12); line(im, [(70, 142), (150, 142)], PAPER_EDGE, 12); line(im, [(70, 172), (112, 172)], PAPER_EDGE, 12)
    circle(im, 184, 184, 56, TEAL, INK, 9)
    rrect(im, 160, 177, 208, 191, 5, PAPER); rrect(im, 177, 160, 191, 208, 5, PAPER)
    return im

def icon_analyze():
    im = canvas()
    rrect(im, 44, 38, 212, 232, 18, PAPER, INK, 10)
    rrect(im, 90, 22, 166, 64, 12, INK)
    for i, y in enumerate((100, 144, 188)):
        line(im, [(76, y), (88, y + 13), (110, y - 14)], GREEN, 13)
        line(im, [(128, y), (186, y)], PAPER_EDGE, 13)
    return im

def icon_repair():
    im = canvas(); doc(im, 34, 24, 168, 214)
    line(im, [(62, 78), (130, 78)], PAPER_EDGE, 12); line(im, [(62, 108), (118, 108)], PAPER_EDGE, 12); line(im, [(62, 138), (100, 138)], PAPER_EDGE, 12)
    # wrench drawn horizontally on its own layer, then rotated and placed over the lower-right
    w = Image.new("RGBA", (256 * K, 256 * K), CLEAR)
    d = ImageDraw.Draw(w)
    def shape(grow, col):
        d.rounded_rectangle([k(52 - grow), k(115 - grow), k(172 + grow), k(141 + grow)], radius=k(13), fill=col)
        d.ellipse([k(142 - grow), k(94 - grow), k(210 + grow), k(162 + grow)], fill=col)
        d.ellipse([k(44 - grow), k(108 - grow), k(74 + grow), k(148 + grow)], fill=col)
    shape(9, INK); shape(0, AMBER)
    d.polygon([(k(176), k(128)), (k(232), k(104)), (k(232), k(152))], fill=CLEAR)     # open jaw
    d.polygon([(k(176), k(128)), (k(204), k(113)), (k(204), k(143))], fill=INK)
    d.polygon([(k(176), k(128)), (k(200), k(116)), (k(200), k(140))], fill=PAPER_EDGE)
    d.ellipse([k(54), k(120), k(70), k(136)], fill=INK)
    w = w.rotate(45, resample=Image.BICUBIC, center=(k(128), k(128)))
    im.alpha_composite(w, (k(34), k(30)))
    return im

def icon_scan():
    im = canvas(); d = ImageDraw.Draw(im)
    # folder
    d.polygon([(k(24), k(64)), (k(88), k(64)), (k(106), k(84)), (k(210), k(84)), (k(210), k(206)), (k(24), k(206))], fill=INK)
    d.polygon([(k(36), k(76)), (k(83), k(76)), (k(101), k(96)), (k(198), k(96)), (k(198), k(194)), (k(36), k(194))], fill=AMBER_LIGHT)
    d.rectangle([k(36), k(112), k(198), k(194)], fill=AMBER)
    # magnifier
    line(im, [(176, 176), (232, 232)], INK, 30)
    circle(im, 150, 150, 64, (206, 232, 252), INK, 15)
    d.arc([k(110), k(112), k(166), k(168)], 200, 270, fill=PAPER, width=k(8))
    return im

def icon_quarantine():
    im = canvas(); d = ImageDraw.Draw(im)
    rrect(im, 36, 132, 220, 232, 16, AMBER, INK, 10)
    rrect(im, 36, 116, 220, 152, 12, AMBER_LIGHT, INK, 10)
    rrect(im, 92, 168, 164, 184, 8, INK)
    d.polygon([(k(104), k(12)), (k(152), k(12)), (k(152), k(70)), (k(186), k(70)), (k(128), k(128)), (k(70), k(70)), (k(104), k(70))], fill=INK)
    d.polygon([(k(112), k(24)), (k(144), k(24)), (k(144), k(82)), (k(170), k(82)), (k(128), k(120)), (k(86), k(82)), (k(112), k(82))], fill=RED)
    return im

def icon_restore():
    im = canvas(); d = ImageDraw.Draw(im)
    doc(im, 88, 82, 168, 186, fold=24, lw=7)
    box = [k(34), k(34), k(222), k(222)]
    a0, a1 = 55, 318
    d.arc(box, a0, a1, fill=INK, width=k(36))
    d.arc(box, a0, a1, fill=TEAL, width=k(22))
    r = 94; cx = cy = 128
    ang = math.radians(a1)
    ex, ey = cx + r * math.cos(ang), cy + r * math.sin(ang)
    tx, ty = -math.sin(ang), math.cos(ang)           # tangent (direction of travel)
    nx, ny = math.cos(ang), math.sin(ang)            # normal
    def hd(grow, back, fwd, half):
        return [(ex + tx * fwd, ey + ty * fwd), (ex - tx * back + nx * half, ey - ty * back + ny * half), (ex - tx * back - nx * half, ey - ty * back - ny * half)]
    d.polygon([(k(x), k(y)) for x, y in hd(0, 10, 40, 38)], fill=INK)
    d.polygon([(k(x), k(y)) for x, y in hd(0, 6, 30, 26)], fill=TEAL)
    return im

def icon_stop():
    im = canvas(); d = ImageDraw.Draw(im)
    def octagon(cx, cy, r, fill):
        pts = [(cx + r * math.cos(math.radians(22.5 + 45 * i)), cy + r * math.sin(math.radians(22.5 + 45 * i))) for i in range(8)]
        d.polygon([(k(x), k(y)) for x, y in pts], fill=fill)
    octagon(128, 128, 116, INK); octagon(128, 128, 102, RED)
    rrect(im, 82, 82, 174, 174, 12, PAPER)
    return im

def icon_report():
    im = canvas(); doc(im, 40, 22, 216, 234, fold=48)
    line(im, [(72, 78), (140, 78)], PAPER_EDGE, 12); line(im, [(72, 104), (120, 104)], PAPER_EDGE, 12)
    rrect(im, 74, 150, 100, 202, 5, BLUE); rrect(im, 112, 124, 138, 202, 5, TEAL); rrect(im, 150, 140, 176, 202, 5, AMBER)
    line(im, [(66, 206), (184, 206)], INK, 8)
    return im

def icon_about():
    im = canvas()
    circle(im, 128, 128, 112, BLUE, INK, 10)
    circle(im, 128, 74, 16, PAPER)
    rrect(im, 108, 104, 148, 196, 10, PAPER)
    return im

TOOLBAR = {"tb_add": icon_add, "tb_analyze": icon_analyze, "tb_repair": icon_repair, "tb_scan": icon_scan,
           "tb_quarantine": icon_quarantine, "tb_restore": icon_restore, "tb_stop": icon_stop, "tb_report": icon_report, "tb_about": icon_about}
ICO_SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]

def save_ico(base_rgba, path):
    base = base_rgba.resize((256, 256), Image.LANCZOS) if base_rgba.size != (256, 256) else base_rgba
    base.save(path, format="ICO", sizes=[(s, s) for s in ICO_SIZES])

def main():
    # toolbar icons
    for name, fn in TOOLBAR.items():
        big = fn()
        small = big.resize((256, 256), Image.LANCZOS)
        save_ico(small, os.path.join(ICON_DIR, name + ".ico"))
        small.save(os.path.join(DESIGN_DIR, "icon_" + name[3:] + ".png"))
    # application icon: separate renders keep the small sizes crisp
    frames = [(s, tile_logo(s, small=(s <= 48))) for s in ICO_SIZES]
    biggest = frames[-1][1]
    biggest.save(os.path.join(ICON_DIR, "app.ico"), format="ICO", sizes=[(s, s) for s in ICO_SIZES], append_images=[f for s, f in frames[:-1]])
    # design previews / store listing
    tile_logo(1024).save(os.path.join(DESIGN_DIR, "logo-1024.png"))
    tile_logo(300).save(os.path.join(DESIGN_DIR, "store-icon-300.png"))
    wide_logo(1240, 600).save(os.path.join(DESIGN_DIR, "logo-wide.png"))
    # MSIX assets
    def png(img, name): img.save(os.path.join(ASSET_DIR, name))
    for sc in (100, 125, 150, 200, 400):
        f = sc / 100.0
        s44, s150, s50 = round(44 * f), round(150 * f), round(50 * f)
        png(square_logo(s44) if False else tile_logo(s44, small=True), f"Square44x44Logo.scale-{sc}.png")
        png(square_logo(s150), f"Square150x150Logo.scale-{sc}.png")
        png(wide_logo(round(310 * f), round(150 * f)), f"Wide310x150Logo.scale-{sc}.png")
        png(tile_logo(s50, small=True), f"StoreLogo.scale-{sc}.png")
    for t in (16, 24, 32, 48, 256):
        im = tile_logo(t, small=(t <= 48))
        png(im, f"Square44x44Logo.targetsize-{t}.png")
        png(im, f"Square44x44Logo.targetsize-{t}_altform-unplated.png")
    # un-qualified fall-backs (used when resources.pri is not available)
    png(tile_logo(44, small=True), "Square44x44Logo.png")
    png(square_logo(150), "Square150x150Logo.png")
    png(wide_logo(310, 150), "Wide310x150Logo.png")
    png(tile_logo(50, small=True), "StoreLogo.png")
    print("assets written")

if __name__ == "__main__":
    main()
