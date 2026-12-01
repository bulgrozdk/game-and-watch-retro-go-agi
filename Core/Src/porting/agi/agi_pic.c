/* AGI picture resource decoder: draws into agi_g.pic_vis / agi_g.pic_pri. */
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include "agi.h"

static struct {
    const uint8_t *d; int len, pos;
    bool scr_on, pri_on;
    uint8_t scr_col, pri_col;
    int pen_code, pen_num;
} P;

void agi_pic_clear(void)
{
    memset(agi_g.pic_vis, 15, sizeof agi_g.pic_vis);
    memset(agi_g.pic_pri, 4, sizeof agi_g.pic_pri);
}

static inline void put_pix(int x, int y)
{
    if (x < 0 || y < 0 || x >= AGI_PIC_W || y >= AGI_PIC_H) return;
    if (P.scr_on) agi_g.pic_vis[y * AGI_PIC_W + x] = P.scr_col;
    if (P.pri_on) agi_g.pic_pri[y * AGI_PIC_W + x] = P.pri_col;
}

static double rnd(double v, double dir)
{
    if (dir < 0) return (v - floor(v) <= 0.501) ? floor(v) : ceil(v);
    return (v - floor(v) < 0.499) ? floor(v) : ceil(v);
}

static void draw_line(int x1, int y1, int x2, int y2)
{
    x1 = x1 < 0 ? 0 : (x1 > 159 ? 159 : x1); y1 = y1 < 0 ? 0 : (y1 > 167 ? 167 : y1);
    x2 = x2 < 0 ? 0 : (x2 > 159 ? 159 : x2); y2 = y2 < 0 ? 0 : (y2 > 167 ? 167 : y2);
    int height = y2 - y1, width = x2 - x1;
    double addX, addY, x, y;
    if (width == 0 && height == 0) { put_pix(x1, y1); return; }
    if (abs(width) > abs(height)) {
        y = y1;
        addX = (width == 0) ? 0 : (width > 0 ? 1 : -1);
        addY = height / (double)abs(width);
        for (x = x1; (int)x != x2; x += addX) { put_pix((int)x, (int)rnd(y, addY)); y += addY; }
        put_pix(x2, y2);
    } else {
        x = x1;
        addY = (height == 0) ? 0 : (height > 0 ? 1 : -1);
        addX = width / (double)abs(height);
        for (y = y1; (int)y != y2; y += addY) { put_pix((int)rnd(x, addX), (int)y); x += addX; }
        put_pix(x2, y2);
    }
}

static inline int next_byte(void) { return P.pos < P.len ? P.d[P.pos++] : 0xFF; }
static inline int peek_byte(void) { return P.pos < P.len ? P.d[P.pos] : 0xFF; }

static void abs_line(void)
{
    int x1 = next_byte(), y1 = next_byte();
    if (x1 >= 0xF0 || y1 >= 0xF0) { P.pos--; return; }
    put_pix(x1, y1);
    for (;;) {
        int x2 = next_byte(); if (x2 >= 0xF0) { P.pos--; return; }
        int y2 = next_byte(); if (y2 >= 0xF0) { P.pos--; return; }
        draw_line(x1, y1, x2, y2);
        x1 = x2; y1 = y2;
    }
}

static void rel_line(void)
{
    int x1 = next_byte(), y1 = next_byte();
    if (x1 >= 0xF0 || y1 >= 0xF0) { P.pos--; return; }
    put_pix(x1, y1);
    for (;;) {
        int d = next_byte(); if (d >= 0xF0) { P.pos--; return; }
        int dx = ((d >> 4) & 7) * ((d & 0x80) ? -1 : 1);
        int dy = (d & 7) * ((d & 0x08) ? -1 : 1);
        draw_line(x1, y1, x1 + dx, y1 + dy);
        x1 += dx; y1 += dy;
    }
}

static void corner(bool y_first)
{
    int x1 = next_byte(), y1 = next_byte();
    if (x1 >= 0xF0 || y1 >= 0xF0) { P.pos--; return; }
    put_pix(x1, y1);
    for (;;) {
        if (y_first) {
            int y2 = next_byte(); if (y2 >= 0xF0) break;
            draw_line(x1, y1, x1, y2); y1 = y2;
            int x2 = next_byte(); if (x2 >= 0xF0) break;
            draw_line(x1, y1, x2, y1); x1 = x2;
        } else {
            int x2 = next_byte(); if (x2 >= 0xF0) break;
            draw_line(x1, y1, x2, y1); x1 = x2;
            int y2 = next_byte(); if (y2 >= 0xF0) break;
            draw_line(x1, y1, x1, y2); y1 = y2;
        }
    }
    P.pos--;
}

/* ---- flood fill ---- */
static bool ok_fill(int x, int y)
{
    if (!P.scr_on && !P.pri_on) return false;
    if (P.scr_on && P.scr_col == 15) return false;
    if (x < 0 || y < 0 || x >= AGI_PIC_W || y >= AGI_PIC_H) return false;
    int i = y * AGI_PIC_W + x;
    if (!P.pri_on && P.scr_on) return agi_g.pic_vis[i] == 15;
    if (P.pri_on && !P.scr_on) return agi_g.pic_pri[i] == 4;
    return agi_g.pic_vis[i] == 15;
}

#define FILL_STACK 1536
static struct { int16_t x, y; } fstack[FILL_STACK];

static void fill_at(int x0, int y0)
{
    int sp = 0;
    if (!ok_fill(x0, y0)) return;
    fstack[sp].x = (int16_t)x0; fstack[sp].y = (int16_t)y0; sp++;
    while (sp > 0) {
        sp--;
        int x = fstack[sp].x, y = fstack[sp].y;
        if (!ok_fill(x, y)) continue;
        int l = x, r = x;
        while (l > 0 && ok_fill(l - 1, y)) l--;
        while (r < AGI_PIC_W - 1 && ok_fill(r + 1, y)) r++;
        for (int i = l; i <= r; i++) put_pix(i, y);
        for (int dy = -1; dy <= 1; dy += 2) {
            int ny = y + dy;
            if (ny < 0 || ny >= AGI_PIC_H) continue;
            bool run = false;
            for (int i = l; i <= r; i++) {
                if (ok_fill(i, ny)) {
                    if (!run && sp < FILL_STACK) {
                        fstack[sp].x = (int16_t)i; fstack[sp].y = (int16_t)ny; sp++;
                    }
                    run = true;
                } else run = false;
            }
        }
    }
}

static void do_fill(void)
{
    for (;;) {
        int x = next_byte(); if (x >= 0xF0) break;
        int y = next_byte(); if (y >= 0xF0) break;
        fill_at(x, y);
    }
    P.pos--;
}

/* ---- pen plotting ---- */
static void plot_pattern(int x, int y)
{
    int size = P.pen_code & 7;
    bool square = (P.pen_code & 0x10) != 0;
    bool splat = (P.pen_code & 0x20) != 0;
    int r = size;
    if (x < r) x = r;
    if (x > 159 - r) x = 159 - r;
    if (y < r) y = r;
    if (y > 167 - r) y = 167 - r;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (!square && r > 0 && dx * dx + dy * dy > r * r + r / 2) continue;
            if (splat) {
                uint32_t h = (uint32_t)(x + dx) * 73856093u ^ (uint32_t)(y + dy) * 19349663u ^
                             (uint32_t)P.pen_num * 83492791u;
                h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
                if (h & 1) continue;
            }
            put_pix(x + dx, y + dy);
        }
    }
}

static void plot_brush(void)
{
    for (;;) {
        if (P.pen_code & 0x20) {
            int n = next_byte();
            if (n >= 0xF0) break;
            P.pen_num = (n >> 1) & 0x7F;
        }
        int x = next_byte(); if (x >= 0xF0) break;
        int y = next_byte(); if (y >= 0xF0) break;
        plot_pattern(x, y);
    }
    P.pos--;
}

void agi_pic_draw(int n, bool clear)
{
    AgiRes r;
    if (clear) agi_pic_clear();
    if (!agi_res_get(AGI_PIC, n, &r)) return;
    P.d = r.data; P.len = r.len; P.pos = 0;
    P.scr_on = P.pri_on = false;
    P.scr_col = 15; P.pri_col = 4;
    P.pen_code = 0; P.pen_num = 0;
    while (P.pos < P.len) {
        int op = next_byte();
        switch (op) {
        case 0xF0: P.scr_col = (uint8_t)(next_byte() & 15); P.scr_on = true; break;
        case 0xF1: P.scr_on = false; break;
        case 0xF2: P.pri_col = (uint8_t)(next_byte() & 15); P.pri_on = true; break;
        case 0xF3: P.pri_on = false; break;
        case 0xF4: corner(true); break;
        case 0xF5: corner(false); break;
        case 0xF6: abs_line(); break;
        case 0xF7: rel_line(); break;
        case 0xF8: do_fill(); break;
        case 0xF9: P.pen_code = next_byte(); break;
        case 0xFA: plot_brush(); break;
        case 0xFF: return;
        default: break;   /* stray data byte */
        }
    }
    (void)peek_byte;
}
