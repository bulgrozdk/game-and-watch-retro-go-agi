/*
 * AGI graphics layer: 320x200 indexed canvases, view/cel rendering with
 * priority, text, message windows, menus, status/input lines, inventory.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "agi.h"

uint8_t agi_canvas_gfx[AGI_SCREEN_W * AGI_SCREEN_H];
uint8_t agi_canvas_txt[AGI_SCREEN_W * AGI_SCREEN_H];
static uint8_t win_save[AGI_SCREEN_W * AGI_SCREEN_H];

/* Text written with display() over the picture area. The picture is
 * recomposed every cycle, so remember the cells and draw them again. */
static uint8_t ovl_ch[AGI_TEXT_ROWS][AGI_TEXT_COLS];
static uint8_t ovl_col[AGI_TEXT_ROWS][AGI_TEXT_COLS];

void agi_ovl_set(int row, int col, const char *s, int fg, int bg)
{
    for (; *s; s++) {
        if (*s == '\n') { row++; col = 0; continue; }
        if (col >= AGI_TEXT_COLS) { col = 0; row++; }
        if (row >= 0 && row < AGI_TEXT_ROWS && col >= 0) {
            ovl_ch[row][col] = (uint8_t)*s;
            ovl_col[row][col] = (uint8_t)((fg & 15) | ((bg & 15) << 4));
        }
        col++;
    }
}

void agi_ovl_clear(int r0, int r1)
{
    if (r0 < 0) r0 = 0;
    if (r1 >= AGI_TEXT_ROWS) r1 = AGI_TEXT_ROWS - 1;
    for (int r = r0; r <= r1; r++) memset(ovl_ch[r], 0, AGI_TEXT_COLS);
}
static int win_x, win_y, win_w, win_h;
bool agi_box_enter;

const uint16_t agi_palette565[16] = {
    0x0000, 0x0015, 0x0540, 0x0555, 0xA800, 0xA815, 0xAAA0, 0xAD55,
    0x52AA, 0x52BF, 0x57EA, 0x57FF, 0xFAAA, 0xFABF, 0xFFEA, 0xFFFF,
};

uint8_t *agi_cv(void) { return agi_g.text_mode ? agi_canvas_txt : agi_canvas_gfx; }
const uint8_t *agi_canvas(void) { return agi_cv(); }

/* ------------------------------------------------------------------ */
/* views                                                               */
/* ------------------------------------------------------------------ */
static const uint8_t *view_data(int view, int *len)
{
    AgiRes r;
    if (!agi_res_get(AGI_VIEW, view, &r)) return NULL;
    if (len) *len = r.len;
    return r.data;
}

int agi_view_nloops(int view)
{
    const uint8_t *v = view_data(view, NULL);
    return v ? v[2] : 0;
}

int agi_view_ncels(int view, int loop)
{
    int len;
    const uint8_t *v = view_data(view, &len);
    if (!v || loop >= v[2]) return 0;
    int lo = rd16(v + 5 + 2 * loop);
    if (lo >= len) return 0;
    return v[lo];
}

const char *agi_view_desc(int view)
{
    int len;
    const uint8_t *v = view_data(view, &len);
    if (!v) return "";
    int o = rd16(v + 3);
    if (o == 0 || o >= len) return "";
    return (const char *)v + o;
}

bool agi_view_cel(int view, int loop, int cel, AgiCel *c)
{
    int len;
    const uint8_t *v = view_data(view, &len);
    if (!v || loop >= v[2]) return false;
    int lo = rd16(v + 5 + 2 * loop);
    if (lo + 1 >= len) return false;
    const uint8_t *lp = v + lo;
    if (cel >= lp[0]) return false;
    int co = rd16(lp + 1 + 2 * cel);
    if (lo + co + 3 > len) return false;
    const uint8_t *cp = lp + co;
    c->w = cp[0]; c->h = cp[1];
    c->trans = cp[2] & 15;
    c->mirror = (cp[2] & 0x80) && (((cp[2] >> 4) & 7) != loop);
    c->rle = cp + 3;
    return true;
}

void agi_obj_setcel(AgiObj *o)
{
    AgiCel c;
    o->nloops = (uint8_t)agi_view_nloops(o->view);
    if (o->loop >= o->nloops && o->nloops) o->loop = 0;
    o->ncels = (uint8_t)agi_view_ncels(o->view, o->loop);
    if (o->cel >= o->ncels && o->ncels) o->cel = 0;
    if (agi_view_cel(o->view, o->loop, o->cel, &c)) { o->w = (int16_t)c.w; o->h = (int16_t)c.h; }
    else { o->w = 0; o->h = 0; }
}

int agi_prio_from_y(int y)
{
    if (y < 48) return 4;
    int p = (y - 48) / 12 + 5;
    return p > 15 ? 15 : p;
}

static int bg_priority(int x, int y)
{
    int p = agi_g.pic_pri[y * AGI_PIC_W + x];
    if (p < 4) {
        for (int yy = y + 1; yy < AGI_PIC_H; yy++) {
            int q = agi_g.pic_pri[yy * AGI_PIC_W + x];
            if (q >= 4) return q;
        }
        return 4;
    }
    return p;
}

/* mode 0: composite onto the graphics canvas; mode 1: bake into the picture */
static void blit_cel(const AgiCel *c, int x, int ybot, int pri, int mode)
{
    static uint8_t row[256];
    const uint8_t *p = c->rle;
    int top = ybot - c->h + 1;
    int w = c->w > 255 ? 255 : c->w;
    int y0 = agi_g.pic_row * 8;
    for (int r = 0; r < c->h; r++) {
        int col = 0;
        for (;;) {
            uint8_t b = *p++;
            if (b == 0) break;
            uint8_t color = b >> 4;
            int n = b & 15;
            while (n-- > 0 && col < w) row[col++] = color;
        }
        while (col < w) row[col++] = c->trans;
        int py = top + r;
        if (py < 0 || py >= AGI_PIC_H) continue;
        for (int k = 0; k < w; k++) {
            uint8_t px = c->mirror ? row[w - 1 - k] : row[k];
            if (px == c->trans) continue;
            int pxx = x + k;
            if (pxx < 0 || pxx >= AGI_PIC_W) continue;
            if (pri < bg_priority(pxx, py)) continue;
            if (mode == 0) {
                int cy = y0 + py;
                if (cy >= AGI_SCREEN_H) continue;
                uint8_t *d = &agi_canvas_gfx[cy * AGI_SCREEN_W + pxx * 2];
                d[0] = d[1] = px;
            } else {
                agi_g.pic_vis[py * AGI_PIC_W + pxx] = px;
                agi_g.pic_pri[py * AGI_PIC_W + pxx] = (uint8_t)pri;
            }
        }
    }
}

void agi_gfx_add_to_pic(int view, int loop, int cel, int x, int y, int pri, int margin)
{
    AgiCel c;
    if (!agi_view_cel(view, loop, cel, &c)) return;
    if (pri == 0) pri = agi_prio_from_y(y);
    blit_cel(&c, x, y, pri, 1);
    if (margin < 4 && y >= 0 && y < AGI_PIC_H) {
        for (int k = 0; k < c.w; k++)
            if (x + k >= 0 && x + k < AGI_PIC_W) agi_g.pic_pri[y * AGI_PIC_W + x + k] = (uint8_t)margin;
    }
}

/* Draw a cel unclipped onto an arbitrary canvas, 2x horizontal (show.obj). */
void agi_draw_cel_canvas(uint8_t *cv, const AgiCel *c, int cx, int cy)
{
    static uint8_t row[256];
    const uint8_t *p = c->rle;
    int w = c->w > 255 ? 255 : c->w;
    for (int r = 0; r < c->h; r++) {
        int col = 0;
        for (;;) {
            uint8_t b = *p++;
            if (b == 0) break;
            int n = b & 15;
            while (n-- > 0 && col < w) row[col++] = b >> 4;
        }
        while (col < w) row[col++] = c->trans;
        for (int k = 0; k < w; k++) {
            uint8_t px = c->mirror ? row[w - 1 - k] : row[k];
            int X = cx + k * 2, Y = cy + r;
            if (px == c->trans || X < 0 || X > 318 || Y < 0 || Y >= AGI_SCREEN_H) continue;
            cv[Y * AGI_SCREEN_W + X] = cv[Y * AGI_SCREEN_W + X + 1] = px;
        }
    }
}

void agi_gfx_compose(void)
{
    if (!agi_g.pic_shown || agi_g.text_mode) { agi_g.gfx_dirty = true; return; }
    int y0 = agi_g.pic_row * 8;
    for (int y = 0; y < AGI_PIC_H; y++) {
        if (y0 + y >= AGI_SCREEN_H) break;
        uint8_t *d = &agi_canvas_gfx[(y0 + y) * AGI_SCREEN_W];
        const uint8_t *s = &agi_g.pic_vis[y * AGI_PIC_W];
        for (int x = 0; x < AGI_PIC_W; x++) { d[2 * x] = d[2 * x + 1] = s[x]; }
    }
    uint8_t order[AGI_MAX_OBJS];
    int n = 0;
    for (int i = 0; i < AGI_MAX_OBJS; i++) {
        AgiObj *o = &agi_g.obj[i];
        if ((o->flags & (OF_ANIMATED | OF_DRAWN)) != (OF_ANIMATED | OF_DRAWN)) continue;
        if (!(o->flags & OF_FIXEDPRI)) o->priority = (uint8_t)agi_prio_from_y(o->y);
        /* insertion sort by (priority, y) */
        int k = n++;
        while (k > 0) {
            AgiObj *q = &agi_g.obj[order[k - 1]];
            if (q->priority > o->priority || (q->priority == o->priority && q->y > o->y)) { order[k] = order[k - 1]; k--; }
            else break;
        }
        order[k] = (uint8_t)i;
    }
    for (int k = 0; k < n; k++) {
        AgiObj *o = &agi_g.obj[order[k]];
        AgiCel c;
        if (!agi_view_cel(o->view, o->loop, o->cel, &c)) continue;
        blit_cel(&c, o->x, o->y, o->priority, 0);
    }
    /* display() text that lives over the picture area */
    for (int r = agi_g.pic_row; r < agi_g.pic_row + AGI_PIC_H / 8 && r < AGI_TEXT_ROWS; r++)
        for (int c = 0; c < AGI_TEXT_COLS; c++)
            if (ovl_ch[r][c]) agi_put_char(agi_canvas_gfx, c, r, ovl_ch[r][c], ovl_col[r][c] & 15, ovl_col[r][c] >> 4);
    agi_g.gfx_dirty = true;
}

void agi_show_pri_screen(void)
{
    int y0 = agi_g.pic_row * 8;
    for (int y = 0; y < AGI_PIC_H && y0 + y < AGI_SCREEN_H; y++)
        for (int x = 0; x < AGI_PIC_W; x++)
            agi_canvas_gfx[(y0 + y) * AGI_SCREEN_W + 2 * x] =
            agi_canvas_gfx[(y0 + y) * AGI_SCREEN_W + 2 * x + 1] = agi_g.pic_pri[y * AGI_PIC_W + x];
    agi_g.gfx_dirty = true;
    agi_wait_enter_esc();
    agi_gfx_compose();
}

/* ------------------------------------------------------------------ */
/* text                                                                */
/* ------------------------------------------------------------------ */
void agi_fill_rect(uint8_t *cv, int x, int y, int w, int h, int color)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > AGI_SCREEN_W) w = AGI_SCREEN_W - x;
    if (y + h > AGI_SCREEN_H) h = AGI_SCREEN_H - y;
    for (int j = 0; j < h; j++) memset(&cv[(y + j) * AGI_SCREEN_W + x], color, (size_t)w);
}

void agi_put_char(uint8_t *cv, int col, int row, int ch, int fg, int bg)
{
    if (col < 0 || col >= AGI_TEXT_COLS || row < 0 || row >= AGI_TEXT_ROWS) return;
    const uint8_t *font = agi_plat_font();
    const uint8_t *g = font + ((ch & 0x7F) * 8);
    for (int r = 0; r < 8; r++) {
        uint8_t bits = g[r];
        uint8_t *d = &cv[(row * 8 + r) * AGI_SCREEN_W + col * 8];
        for (int c = 0; c < 8; c++) d[c] = (bits >> c) & 1 ? (uint8_t)fg : (uint8_t)bg;
    }
    agi_g.gfx_dirty = true;
}

void agi_put_text(uint8_t *cv, int col, int row, const char *s, int fg, int bg)
{
    for (; *s; s++) {
        if (*s == '\n') { row++; col = 0; continue; }
        if (col >= AGI_TEXT_COLS) { col = 0; row++; }
        agi_put_char(cv, col++, row, (uint8_t)*s, fg, bg);
    }
}

void agi_clear_rows(int r0, int r1, int color)
{
    if (r0 < 0) r0 = 0;
    if (r1 >= AGI_TEXT_ROWS) r1 = AGI_TEXT_ROWS - 1;
    if (r1 < r0) return;
    agi_fill_rect(agi_cv(), 0, r0 * 8, AGI_SCREEN_W, (r1 - r0 + 1) * 8, color);
    if (!agi_g.text_mode) agi_ovl_clear(r0, r1);
    agi_g.gfx_dirty = true;
}

void agi_set_text_mode(bool on)
{
    if (on == agi_g.text_mode) return;
    agi_g.text_mode = on;
    if (on) memset(agi_canvas_txt, agi_g.text_bg, sizeof agi_canvas_txt);
    agi_g.gfx_dirty = true;
}

/* ------------------------------------------------------------------ */
/* modal helpers                                                       */
/* ------------------------------------------------------------------ */
void agi_wait_key(uint8_t *ascii, uint8_t *scan)
{
    uint8_t a, s;
    agi_g.modal++;
    for (;;) {
        agi_plat_frame();
        if (agi_g.quit) { agi_g.modal--; if (ascii) *ascii = 27; if (scan) *scan = 0; return; }
        if (agi_key_pop(&a, &s)) break;
    }
    agi_g.modal--;
    if (ascii) *ascii = a;
    if (scan) *scan = s;
}

bool agi_wait_enter_esc(void)
{
    for (;;) {
        uint8_t a, s;
        agi_wait_key(&a, &s);
        if (agi_g.quit) return false;
        if (a == AGI_KEY_ENTER) return true;
        if (a == AGI_KEY_ESC) return false;
    }
}

/* ------------------------------------------------------------------ */
/* windows                                                             */
/* ------------------------------------------------------------------ */
static void win_open(int x, int y, int w, int h)
{
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + w > AGI_SCREEN_W) w = AGI_SCREEN_W - x;
    if (y + h > AGI_SCREEN_H) h = AGI_SCREEN_H - y;
    win_x = x; win_y = y; win_w = w; win_h = h;
    uint8_t *cv = agi_cv();
    for (int j = 0; j < h; j++)
        memcpy(&win_save[j * w], &cv[(y + j) * AGI_SCREEN_W + x], (size_t)w);
}

static void win_close(void)
{
    uint8_t *cv = agi_cv();
    for (int j = 0; j < win_h; j++)
        memcpy(&cv[(win_y + j) * AGI_SCREEN_W + win_x], &win_save[j * win_w], (size_t)win_w);
    agi_g.gfx_dirty = true;
}

static void win_frame(uint8_t *cv, int x, int y, int w, int h)
{
    agi_fill_rect(cv, x, y, w, h, 15);
    agi_fill_rect(cv, x + 2, y + 2, w - 4, 1, 4);
    agi_fill_rect(cv, x + 2, y + h - 3, w - 4, 1, 4);
    agi_fill_rect(cv, x + 2, y + 2, 1, h - 4, 4);
    agi_fill_rect(cv, x + w - 3, y + 2, 1, h - 4, 4);
}

/* wrap text to width columns; returns number of lines, lines go to out[] */
static int wrap_text(const char *s, int maxw, char out[][41], int maxlines, int *wmax)
{
    int n = 0, l = 0;
    char cur[41];
    int mw = 0;
    const char *p = s;
    cur[0] = 0;
    #define FLUSH() do { if (n < maxlines) { cur[l] = 0; strcpy(out[n], cur); if (l > mw) mw = l; n++; } l = 0; } while (0)
    while (*p) {
        if (*p == '\n') { FLUSH(); p++; continue; }
        const char *q = p;
        while (*q && *q != ' ' && *q != '\n') q++;
        int wl = (int)(q - p);
        if (l > 0 && l + 1 + wl > maxw) FLUSH();
        if (l > 0) cur[l++] = ' ';
        for (int i = 0; i < wl; i++) {
            if (l >= maxw) FLUSH();
            if (l < 40) cur[l++] = p[i];
        }
        p = q;
        while (*p == ' ') {
            if (l > 0 && l < maxw && p[1] != ' ' && p[1] != 0 && p[1] != '\n') break;
            p++;
        }
        if (*p == ' ') p++;
    }
    if (l > 0 || n == 0) FLUSH();
    #undef FLUSH
    if (wmax) *wmax = mw;
    return n;
}

void agi_message_box(const char *text, int row, int col, int width)
{
    static char buf[400];
    static char lines[24][41];
    agi_format(text ? text : "", buf, sizeof buf);
    agi_plat_log(buf);
    if (width <= 0 || width > 36) width = 30;
    int mw = 0;
    int n = wrap_text(buf, width, lines, 24, &mw);
    int w = mw * 8 + 16;
    int h = n * 8 + 16;
    int x, y;
    if (row < 0 || col < 0) {
        x = (AGI_SCREEN_W - w) / 2;
        int top = agi_g.pic_row * 8;
        y = top + (AGI_PIC_H - h) / 2;
        if (agi_g.text_mode) y = (AGI_SCREEN_H - h) / 2;
    } else {
        x = col * 8 - 8; y = row * 8 - 8;
        if (x + w > AGI_SCREEN_W) x = AGI_SCREEN_W - w;
        if (y + h > AGI_SCREEN_H) y = AGI_SCREEN_H - h;
    }
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    win_open(x, y, w, h);
    uint8_t *cv = agi_cv();
    win_frame(cv, x, y, w, h);
    /* glyphs must sit at pixel-aligned (not cell-aligned) coordinates */
    {
        const uint8_t *font = agi_plat_font();
        for (int i = 0; i < n; i++) {
            for (int k = 0; lines[i][k]; k++) {
                const uint8_t *g = font + ((lines[i][k] & 0x7F) * 8);
                for (int r = 0; r < 8; r++)
                    for (int c = 0; c < 8; c++)
                        if ((g[r] >> c) & 1) {
                            int X = x + 8 + k * 8 + c, Y = y + 8 + i * 8 + r;
                            if (X < AGI_SCREEN_W && Y < AGI_SCREEN_H) cv[Y * AGI_SCREEN_W + X] = 0;
                        }
            }
        }
    }
    agi_g.gfx_dirty = true;

    uint32_t timeout = (uint32_t)agi_g.var[V_WINTIME] * 500u;
    uint32_t t0 = agi_plat_millis();
    agi_g.modal++;
    for (;;) {
        agi_plat_frame();
        if (agi_g.quit) break;
        uint8_t a, s;
        if (agi_key_pop(&a, &s)) {
            agi_box_enter = (a == AGI_KEY_ENTER);
            if (timeout || a == AGI_KEY_ENTER || a == AGI_KEY_ESC) break;
        }
        if (timeout && agi_plat_millis() - t0 >= timeout) break;
    }
    agi_g.modal--;
    if (timeout) agi_g.var[V_WINTIME] = 0;
    win_close();
    /* window text drew into the pic area: nothing else to repair */
}

/* ------------------------------------------------------------------ */
/* status / input line                                                 */
/* ------------------------------------------------------------------ */
void agi_status_draw(void)
{
    if (agi_g.text_mode) return;
    uint8_t *cv = agi_canvas_gfx;
    int r = agi_g.status_row;
    agi_fill_rect(cv, 0, r * 8, AGI_SCREEN_W, 8, agi_g.status_on ? 15 : 0);
    if (!agi_g.status_on) return;
    char b[48];
    snprintf(b, sizeof b, " Score:%d of %d", agi_g.var[V_SCORE], agi_g.var[V_MAXSCORE]);
    agi_put_text(cv, 0, r, b, 0, 15);
    agi_put_text(cv, 30, r, agi_g.flag[F_SOUNDON] ? "Sound:on " : "Sound:off", 0, 15);
}

void agi_input_draw(void)
{
    if (agi_g.text_mode) return;
    uint8_t *cv = agi_canvas_gfx;
    int r = agi_g.input_row;
    agi_fill_rect(cv, 0, r * 8, AGI_SCREEN_W, 8, 0);
    if (!agi_g.accept_input) return;
    char b[96];
    const char *pr = agi_g.str[0][0] ? agi_g.str[0] : ">";
    snprintf(b, sizeof b, "%s%s%c", pr, agi_g.in_buf, agi_g.cursor_char ? agi_g.cursor_char : '_');
    b[AGI_TEXT_COLS] = 0;
    agi_put_text(cv, 0, r, b, 15, 0);
}

void agi_get_line(const char *prompt, char *buf, int maxlen, int row, int col, bool digits)
{
    static char fm[120];
    int len = (int)strlen(buf);
    uint8_t *cv = agi_cv();
    agi_format(prompt ? prompt : "", fm, sizeof fm);
    agi_plat_log(fm);
    agi_g.text_wanted = 2;
    agi_g.in_len = len;
    for (;;) {
        static char line[200];
        snprintf(line, sizeof line, "%s%s%c", fm, buf, '_');
        agi_fill_rect(cv, col * 8, row * 8, AGI_SCREEN_W - col * 8, 8, agi_g.text_bg);
        agi_put_text(cv, col, row, line, agi_g.text_fg, agi_g.text_bg);
        uint8_t a, s;
        agi_wait_key(&a, &s);
        if (agi_g.quit) break;
        if (a == AGI_KEY_ENTER) break;
        if (a == AGI_KEY_BS) { if (len > 0) buf[--len] = 0; }
        else if (a >= 32 && a < 127 && len < maxlen && (!digits || (a >= '0' && a <= '9'))) {
            buf[len++] = (char)a; buf[len] = 0;
        }
        snprintf(agi_g.in_buf, sizeof agi_g.in_buf, "%s", buf);
        agi_g.in_len = len;
    }
    agi_g.text_wanted = 0;
    agi_g.in_buf[0] = 0; agi_g.in_len = 0;
    agi_fill_rect(cv, col * 8, row * 8, AGI_SCREEN_W - col * 8, 8, agi_g.text_bg);
}

/* ------------------------------------------------------------------ */
/* menus                                                               */
/* ------------------------------------------------------------------ */
static int menu_col(int m)
{
    int c = 1;
    for (int i = 0; i < m; i++) c += (int)strlen(agi_g.menu[i].name) + 1;
    return c;
}

static void menu_draw_bar(uint8_t *cv, int sel)
{
    agi_fill_rect(cv, 0, 0, AGI_SCREEN_W, 8, 15);
    for (int i = 0; i < agi_g.nmenus; i++) {
        int c = menu_col(i);
        if (i == sel) agi_fill_rect(cv, (c - 1) * 8 + 4, 0, ((int)strlen(agi_g.menu[i].name) + 1) * 8, 8, 0);
        agi_put_text(cv, c, 0, agi_g.menu[i].name, i == sel ? 15 : 0, i == sel ? 0 : 15);
    }
}

void agi_menu_input(void)
{
    if (!agi_g.nmenus || !agi_g.flag[F_MENUS] || agi_g.text_mode) return;
    uint8_t *cv = agi_cv();
    int sel = 0, item = 0;
    /* save top area (bar + largest dropdown) */
    int maxrows = 2;
    for (int i = 0; i < agi_g.nmenus; i++) if (agi_g.menu[i].nitems + 2 > maxrows) maxrows = agi_g.menu[i].nitems + 2;
    win_open(0, 0, AGI_SCREEN_W, maxrows * 8);
    agi_g.text_wanted = 0;
    for (;;) {
        /* restore & redraw */
        for (int j = 0; j < win_h; j++)
            memcpy(&cv[(win_y + j) * AGI_SCREEN_W], &win_save[j * win_w], (size_t)win_w);
        menu_draw_bar(cv, sel);
        AgiMenu *m = &agi_g.menu[sel];
        int w = 0;
        for (int k = 0; k < m->nitems; k++) { int l = (int)strlen(m->items[k].text); if (l > w) w = l; }
        int c0 = menu_col(sel) - 1;
        if (c0 + w + 2 > AGI_TEXT_COLS) c0 = AGI_TEXT_COLS - w - 2;
        agi_fill_rect(cv, c0 * 8, 8, (w + 2) * 8, m->nitems * 8 + 8, 15);
        agi_fill_rect(cv, c0 * 8, 8, (w + 2) * 8, 1, 0);
        agi_fill_rect(cv, c0 * 8, 8 + m->nitems * 8 + 7, (w + 2) * 8, 1, 0);
        agi_fill_rect(cv, c0 * 8, 8, 1, m->nitems * 8 + 8, 0);
        agi_fill_rect(cv, c0 * 8 + (w + 2) * 8 - 1, 8, 1, m->nitems * 8 + 8, 0);
        for (int k = 0; k < m->nitems; k++) {
            int en = m->items[k].enabled;
            int fg = en ? 0 : 8, bg = 15;
            if (k == item) { fg = 15; bg = 0; agi_fill_rect(cv, (c0 + 1) * 8, 12 + k * 8, w * 8, 8, 0); }
            /* draw at pixel row 12 + 8k (half-row offset), so do it manually */
            const uint8_t *font = agi_plat_font();
            for (int q = 0; m->items[k].text[q]; q++) {
                const uint8_t *g = font + ((m->items[k].text[q] & 0x7F) * 8);
                for (int r = 0; r < 8; r++)
                    for (int cc = 0; cc < 8; cc++) {
                        int X = (c0 + 1) * 8 + q * 8 + cc, Y = 12 + k * 8 + r;
                        cv[Y * AGI_SCREEN_W + X] = ((g[r] >> cc) & 1) ? (uint8_t)fg : (uint8_t)bg;
                    }
            }
        }
        agi_g.gfx_dirty = true;
        uint8_t a, s;
        agi_wait_key(&a, &s);
        if (agi_g.quit) break;
        if (a == AGI_KEY_ESC) break;
        if (a == 0 && s == AGI_SC_LEFT)  { sel = (sel + agi_g.nmenus - 1) % agi_g.nmenus; item = 0; }
        else if (a == 0 && s == AGI_SC_RIGHT) { sel = (sel + 1) % agi_g.nmenus; item = 0; }
        else if (a == 0 && s == AGI_SC_UP)    { if (m->nitems) item = (item + m->nitems - 1) % m->nitems; }
        else if (a == 0 && s == AGI_SC_DOWN)  { if (m->nitems) item = (item + 1) % m->nitems; }
        else if (a == AGI_KEY_ENTER) {
            if (item < m->nitems && m->items[item].enabled) {
                agi_g.ctrl[m->items[item].ctrl] = 1;
                break;
            }
        }
    }
    win_close();
    agi_status_draw();
}

/* ------------------------------------------------------------------ */
/* inventory / show.obj                                                */
/* ------------------------------------------------------------------ */
void agi_inventory(void)
{
    static uint8_t list[AGI_MAX_ITEMS];
    int n = 0;
    for (int i = 1; i < agi_g.nitems; i++) if (agi_g.item_room[i] == 255) list[n++] = i;
    bool sel_mode = agi_g.flag[F_SELITEMS] != 0;
    int cur = 0;
    bool prev_text = agi_g.text_mode;
    agi_g.text_mode = true;
    memset(agi_canvas_txt, 0, sizeof agi_canvas_txt);
    for (;;) {
        uint8_t *cv = agi_canvas_txt;
        memset(cv, 0, sizeof agi_canvas_txt);
        agi_put_text(cv, 11, 0, "You are carrying:", 15, 0);
        if (n == 0) agi_put_text(cv, 16, 2, "nothing", 15, 0);
        for (int i = 0; i < n; i++) {
            int col = (i & 1) ? 22 : 3;
            int row = 2 + i / 2;
            bool hl = sel_mode && i == cur;
            char nm[24];
            snprintf(nm, sizeof nm, "%.17s", agi_g.item_name[list[i]]);
            if (hl) agi_put_text(cv, col - 1, row, "[", 15, 0);
            agi_put_text(cv, col, row, nm, hl ? 0 : 15, hl ? 15 : 0);
        }
        agi_put_text(cv, 2, 24, sel_mode ? "Press ENTER to select, ESC to cancel"
                                          : "Press a key to return to the game", 15, 0);
        agi_g.gfx_dirty = true;
        uint8_t a, s;
        agi_wait_key(&a, &s);
        if (agi_g.quit) break;
        if (!sel_mode) break;
        if (a == AGI_KEY_ESC) { agi_g.var[V_SELITEM] = 255; break; }
        if (a == AGI_KEY_ENTER && n) { agi_g.var[V_SELITEM] = (uint8_t)list[cur]; break; }
        if (a == 0 && n) {
            if (s == AGI_SC_LEFT || s == AGI_SC_UP) cur = (cur + n - 1) % n;
            if (s == AGI_SC_RIGHT || s == AGI_SC_DOWN) cur = (cur + 1) % n;
        }
    }
    agi_g.text_mode = prev_text;
    agi_g.gfx_dirty = true;
}

void agi_show_obj(int view)
{
    AgiCel c;
    if (!agi_view_cel(view, 0, 0, &c)) return;
    static char desc[200];
    static char lines[16][41];
    agi_format(agi_view_desc(view), desc, sizeof desc);
    int mw = 0;
    int n = wrap_text(desc, 30, lines, 16, &mw);
    int tw = mw * 8, cw = c.w * 2;
    int w = (tw > cw ? tw : cw) + 20;
    int h = c.h + n * 8 + 24;
    int x = (AGI_SCREEN_W - w) / 2, y = agi_g.pic_row * 8 + (AGI_PIC_H - h) / 2;
    if (y < 0) y = 0;
    win_open(x, y, w, h);
    uint8_t *cv = agi_cv();
    win_frame(cv, x, y, w, h);
    agi_draw_cel_canvas(cv, &c, x + (w - cw) / 2, y + 8);
    const uint8_t *font = agi_plat_font();
    for (int i = 0; i < n; i++) {
        int sx = x + (w - (int)strlen(lines[i]) * 8) / 2;
        for (int k = 0; lines[i][k]; k++) {
            const uint8_t *g = font + ((lines[i][k] & 0x7F) * 8);
            for (int r = 0; r < 8; r++)
                for (int cc = 0; cc < 8; cc++)
                    if ((g[r] >> cc) & 1) {
                        int X = sx + k * 8 + cc, Y = y + 16 + c.h + i * 8 + r;
                        if (X < AGI_SCREEN_W && Y < AGI_SCREEN_H) cv[Y * AGI_SCREEN_W + X] = 0;
                    }
        }
    }
    agi_g.gfx_dirty = true;
    agi_wait_enter_esc();
    win_close();
}

void agi_shake(int n)
{
    for (int i = 0; i < n * 2; i++) {
        agi_g.shake_dx = (i & 1) ? 6 : -6;
        agi_g.shake_dy = (i & 1) ? 3 : -3;
        agi_g.gfx_dirty = true;
        agi_plat_frame();
        agi_plat_frame();
    }
    agi_g.shake_dx = agi_g.shake_dy = 0;
    agi_g.gfx_dirty = true;
}
