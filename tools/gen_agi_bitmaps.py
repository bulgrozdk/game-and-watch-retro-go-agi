#!/usr/bin/env python3
"""Generate the launcher banner/logo bitmaps for the AGI tab (RGB565)."""
import re
from pathlib import Path

root = Path(__file__).resolve().parent.parent
font_src = (root / "retro-go-stm32/components/odroid/bitmaps/font_basic.h").read_text()
rows = re.findall(r"\{\s*((?:0x[0-9A-Fa-f]{2}\s*,?\s*){8})\}", font_src)
FONT = [[int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]{2}", r)] for r in rows]


def rgb565(r, g, b):
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def draw_text(buf, w, h, text, x, y, scale, color):
    for ch in text:
        g = FONT[ord(ch)]
        for ry in range(8):
            for rx in range(8):
                if (g[ry] >> rx) & 1:
                    for sy in range(scale):
                        for sx in range(scale):
                            px, py = x + rx * scale + sx, y + ry * scale + sy
                            if 0 <= px < w and 0 <= py < h:
                                buf[py * w + px] = color
        x += 8 * scale


def banner(bg):
    w, h = 320, 32
    buf = [bg] * (w * h)
    draw_text(buf, w, h, "SIERRA AGI", 8, 8, 2, rgb565(255, 255, 255))
    for x in range(w):                      # thin accent line
        buf[(h - 2) * w + x] = rgb565(255, 85, 85)
    return buf


def fmt_short(vals):
    lines = []
    for i in range(0, len(vals), 16):
        lines.append("    " + ",".join(f"0x{v:04x}" for v in vals[i:i + 16]) + ",")
    return "\n".join(lines)


zelda = banner(rgb565(0, 0, 120))
mario = banner(rgb565(0, 0, 120))
(root / "Core/Src/retro-go/bitmaps/header_agi.c").write_text(
    "#if !defined(GNW_TARGET_ZELDA)\n#define GNW_TARGET_ZELDA 0\n#endif /* GNW_TARGET_ZELDA */\n\n"
    "const unsigned short header_agi[] = {\n#if GNW_TARGET_ZELDA != 0\n" + fmt_short(zelda) +
    "\n#else\n" + fmt_short(mario) + "\n#endif /* GNW_TARGET_ZELDA */\n};\n")

lw, lh = 47, 51
logo = [rgb565(0, 0, 170)] * (lw * lh)
draw_text(logo, lw, lh, "AGI", 2, 6, 1, rgb565(255, 255, 255))
for k, ch in enumerate("AGI"):
    draw_text(logo, lw, lh, ch, 4 + k * 14, 8, 1, rgb565(255, 255, 255))
for x in range(lw):
    logo[0 * lw + x] = logo[(lh - 1) * lw + x] = rgb565(255, 85, 85)
for y in range(lh):
    logo[y * lw] = logo[y * lw + lw - 1] = rgb565(255, 85, 85)
# little EGA-colour strip underneath
pal = [(0,0,0),(0,0,170),(0,170,0),(0,170,170),(170,0,0),(170,0,170),(170,85,0),(170,170,170),
       (85,85,85),(85,85,255),(85,255,85),(85,255,255),(255,85,85),(255,85,255),(255,255,85),(255,255,255)]
for i, c in enumerate(pal):
    for yy in range(26, 44):
        for xx in range(i * 2 + 7, i * 2 + 9):
            logo[yy * lw + xx] = rgb565(*c)
data = b"".join(v.to_bytes(2, "little") for v in logo)
body = ""
for i in range(0, len(data), 12):
    body += "  " + ", ".join(f"0x{b:02x}" for b in data[i:i + 12]) + ",\n"
(root / "Core/Src/retro-go/bitmaps/logo_agi.c").write_text("const unsigned char logo_agi[] = {\n" + body + "};\n")
print("ok")
