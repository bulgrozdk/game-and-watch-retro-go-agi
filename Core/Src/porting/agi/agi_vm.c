/*
 * AGI virtual machine: logic bytecode interpreter, commands, animated
 * object motion, input handling, the interpreter cycle and state save.
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "agi.h"

extern void agi_items_reset(void);

/* ------------------------------------------------------------------ */
/* key queue                                                           */
/* ------------------------------------------------------------------ */
void agi_key_push(uint8_t ascii, uint8_t scan)
{
    int n = (agi_g.key_head + 1) & 63;
    if (n == agi_g.key_tail) return;
    agi_g.key_q[agi_g.key_head][0] = ascii;
    agi_g.key_q[agi_g.key_head][1] = scan;
    agi_g.key_head = n;
}

bool agi_key_pop(uint8_t *ascii, uint8_t *scan)
{
    if (agi_g.key_head == agi_g.key_tail) return false;
    *ascii = agi_g.key_q[agi_g.key_tail][0];
    *scan = agi_g.key_q[agi_g.key_tail][1];
    agi_g.key_tail = (agi_g.key_tail + 1) & 63;
    return true;
}

/* ------------------------------------------------------------------ */
/* script log (restore)                                                */
/* ------------------------------------------------------------------ */
int agi_script_log(int type, int a, int b, int c, int d, int e, int f)
{
    if (type == SC_DRAWPIC) agi_g.script_cnt = 0;
    int max = agi_g.script_max > 0 && agi_g.script_max < AGI_SCRIPT_MAX ? agi_g.script_max : AGI_SCRIPT_MAX;
    if (agi_g.script_cnt >= max) return 0;
    AgiScriptEnt *s = &agi_g.script[agi_g.script_cnt++];
    s->type = (uint8_t)type; s->a = (uint8_t)a; s->b = (uint8_t)b; s->c = (uint8_t)c;
    s->d = (uint8_t)d; s->e = (uint8_t)e; s->f = (uint8_t)f; s->g = 0;
    return 1;
}

static void script_replay(void)
{
    agi_pic_clear();
    for (int i = 0; i < agi_g.script_cnt; i++) {
        AgiScriptEnt *s = &agi_g.script[i];
        if (s->type == SC_DRAWPIC) agi_pic_draw(s->a, true);
        else if (s->type == SC_OVERLAY) agi_pic_draw(s->a, false);
        else if (s->type == SC_ADDPIC) agi_gfx_add_to_pic(s->a, s->b, s->c, s->d, s->e, s->f, s->g);
    }
}

/* ------------------------------------------------------------------ */
/* objects                                                             */
/* ------------------------------------------------------------------ */
#define OBJ(i) (&agi_g.obj[(i) < AGI_MAX_OBJS ? (i) : 0])
static const int8_t DX[9] = { 0, 0, 1, 1, 1, 0, -1, -1, -1 };
static const int8_t DY[9] = { 0, -1, -1, 0, 1, 1, 1, 0, -1 };

static int get_dir(int x, int y, int dx, int dy, int step)
{
    static const int8_t tbl[9] = { 8, 1, 2, 7, 0, 3, 6, 5, 4 };
    int cx = (dx > x + step) ? 2 : (dx < x - step ? 0 : 1);
    int cy = (dy > y + step) ? 2 : (dy < y - step ? 0 : 1);
    return tbl[cy * 3 + cx];
}

static bool in_block(int x, int y)
{
    return x >= agi_g.bx1 && x <= agi_g.bx2 && y >= agi_g.by1 && y <= agi_g.by2;
}

static bool collide(int idx, AgiObj *o, int x, int y)
{
    for (int j = 0; j < AGI_MAX_OBJS; j++) {
        AgiObj *p = &agi_g.obj[j];
        if (j == idx) continue;
        if ((p->flags & (OF_ANIMATED | OF_DRAWN)) != (OF_ANIMATED | OF_DRAWN)) continue;
        if (p->flags & OF_IGNOREOBJS) continue;
        if (p->x + p->w < x || p->x > x + o->w) continue;
        if (y == p->y || (y > p->y && o->y < p->y) || (y < p->y && o->y > p->y)) return true;
    }
    return false;
}

static bool check_ctrl(AgiObj *o, int x, int y, bool *sig, bool *allwater)
{
    bool ok = true, sg = false, aw = true;
    if (o->priority == 15) { *sig = false; *allwater = false; return true; }
    if (y < 0 || y >= AGI_PIC_H) { *sig = false; *allwater = false; return true; }
    for (int k = 0; k < o->w; k++) {
        int xx = x + k;
        if (xx < 0 || xx >= AGI_PIC_W) continue;
        int p = agi_g.pic_pri[y * AGI_PIC_W + xx];
        if (p == 0) ok = false;
        else if (p == 1) { if (!(o->flags & OF_IGNOREBLK)) ok = false; }
        else if (p == 2) sg = true;
        if (p != 3) aw = false;
    }
    if (o->w == 0) aw = false;
    if (aw) { if (o->flags & OF_ONLAND) ok = false; }
    else    { if (o->flags & OF_ONWATER) ok = false; }
    *sig = sg; *allwater = aw;
    return ok;
}

static bool try_move(int idx, AgiObj *o, int nx, int ny)
{
    int ox = o->x, oy = o->y, x = nx, y = ny, border = 0;
    if (x < 0) { x = 0; border = 4; }
    else if (x + o->w > AGI_PIC_W) { x = AGI_PIC_W - o->w; border = 2; }
    if (y > AGI_PIC_H - 1) { y = AGI_PIC_H - 1; border = 3; }
    if (y - o->h + 1 < 0) { y = o->h - 1; border = 1; }
    else if (!(o->flags & OF_IGNOREHOR) && y <= agi_g.horizon) { y = agi_g.horizon + 1; border = 1; }

    bool blocked = false;
    if (agi_g.block_on && !(o->flags & OF_IGNOREBLK) && in_block(ox, oy) != in_block(x, y)) blocked = true;
    if (!blocked && !(o->flags & OF_IGNOREOBJS) && collide(idx, o, x, y)) blocked = true;
    bool sig, aw;
    if (!blocked && !check_ctrl(o, x, y, &sig, &aw)) blocked = true;
    if (blocked) { x = ox; y = oy; border = 0; }
    o->x = (int16_t)x; o->y = (int16_t)y;
    if (idx == 0) {
        check_ctrl(o, x, y, &sig, &aw);
        agi_g.flag[F_EGOWATER] = aw;
        agi_g.flag[F_EGOSIGNAL] = sig;
    }
    if (border) {
        if (idx == 0) agi_g.var[V_EGOEDGE] = (uint8_t)border;
        else { agi_g.var[V_OBJEDGEOBJ] = (uint8_t)idx; agi_g.var[V_OBJEDGE] = (uint8_t)border; }
    }
    return x != ox || y != oy;
}

static void loop_from_dir(AgiObj *o)
{
    static const int8_t t2[9] = { 4, 4, 0, 0, 0, 4, 1, 1, 1 };
    static const int8_t t4[9] = { 4, 3, 0, 0, 0, 2, 1, 1, 1 };
    if (o->direction == 0 || o->direction > 8) return;
    int l;
    if (o->nloops >= 4) l = t4[o->direction];
    else if (o->nloops >= 2) l = t2[o->direction];
    else return;
    if (l < 4 && l < o->nloops && l != o->loop) { o->loop = (uint8_t)l; agi_obj_setcel(o); }
}

static void cycle_cel(AgiObj *o)
{
    int last = o->ncels - 1;
    if (last < 0) return;
    switch (o->cycle) {
    case CYC_NORMAL:
        o->cel = (uint8_t)(o->cel + 1 >= o->ncels ? 0 : o->cel + 1);
        break;
    case CYC_ENDLOOP:
        if (o->cel < last) o->cel++;
        if (o->cel >= last) { agi_g.flag[o->cyc_flag] = 1; o->flags &= ~OF_CYCLING; o->cycle = CYC_NORMAL; }
        break;
    case CYC_REVLOOP:
        if (o->cel > 0) o->cel--;
        if (o->cel == 0) { agi_g.flag[o->cyc_flag] = 1; o->flags &= ~OF_CYCLING; o->cycle = CYC_NORMAL; }
        break;
    case CYC_REVCYCLE:
        o->cel = (uint8_t)(o->cel == 0 ? last : o->cel - 1);
        break;
    }
    agi_obj_setcel(o);
}

static void motion_update(int i, AgiObj *o)
{
    switch (o->motion) {
    case MOT_MOVEOBJ: {
        int d = get_dir(o->x, o->y, o->mx, o->my, o->m_step);
        if (d == 0) {
            o->step_size = o->m_oldstep;
            o->motion = MOT_NORMAL;
            o->direction = 0;
            agi_g.flag[o->m_flag] = 1;
            return;
        }
        o->direction = (uint8_t)d;
        break;
    }
    case MOT_WANDER:
        if (o->wander_count == 0 || (o->direction && !o->moved)) {
            o->direction = (uint8_t)agi_rand(1, 8);
            o->wander_count = (uint8_t)agi_rand(4, 20);
        } else o->wander_count--;
        break;
    case MOT_FOLLOW: {
        AgiObj *e = &agi_g.obj[0];
        int ex = e->x + e->w / 2, ox = o->x + o->w / 2;
        int d = get_dir(ox, o->y, ex, e->y, o->f_step);
        if (d == 0) {
            o->direction = 0; o->motion = MOT_NORMAL; agi_g.flag[o->f_flag] = 1;
            return;
        }
        if (o->f_count && o->f_count != 0xFF) o->f_count--;
        else {
            if (o->f_count == 0xFF) o->f_count = 0;
            if (!o->moved && o->direction) { o->direction = (uint8_t)agi_rand(1, 8); o->f_count = (uint8_t)agi_rand(3, 6); }
            else o->direction = (uint8_t)d;
        }
        break;
    }
    default: break;
    }
    if (o->direction && o->direction <= 8) {
        int st = o->step_size;
        o->moved = try_move(i, o, o->x + DX[o->direction] * st, o->y + DY[o->direction] * st);
    } else o->moved = 0;
}

void agi_update_objects(void)
{
    for (int i = 0; i < AGI_MAX_OBJS; i++) {
        AgiObj *o = &agi_g.obj[i];
        if ((o->flags & (OF_ANIMATED | OF_UPDATE | OF_DRAWN)) != (OF_ANIMATED | OF_UPDATE | OF_DRAWN)) continue;
        o->old_x = o->x; o->old_y = o->y;
        if (o->flags & OF_MOTION) {
            if (o->step_count > 0) o->step_count--;
            if (o->step_count == 0) {
                o->step_count = o->step_time ? o->step_time : 1;
                motion_update(i, o);
            }
        }
        if (!(o->flags & OF_FIXLOOP)) loop_from_dir(o);
        if (o->flags & OF_CYCLING) {
            if (o->cycle_count > 0) o->cycle_count--;
            if (o->cycle_count == 0) {
                o->cycle_count = o->cycle_time ? o->cycle_time : 1;
                cycle_cel(o);
            }
        }
    }
    agi_g.var[V_EGODIR] = agi_g.obj[0].direction;
}

/* ------------------------------------------------------------------ */
/* rooms                                                               */
/* ------------------------------------------------------------------ */
void agi_new_room(int n)
{
    agi_snd_stop();
    for (int i = 0; i < AGI_MAX_OBJS; i++) agi_g.obj[i].flags &= ~(OF_ANIMATED | OF_DRAWN);
    agi_res_flush();
    agi_g.script_cnt = 0;
    agi_g.player_control = true;
    agi_g.block_on = false;
    agi_g.horizon = 36;
    agi_g.var[V_PREVROOM] = agi_g.var[V_ROOM];
    agi_g.var[V_ROOM] = (uint8_t)n;
    agi_g.var[V_OBJEDGEOBJ] = 0;
    agi_g.var[V_OBJEDGE] = 0;
    AgiObj *e = &agi_g.obj[0];
    switch (agi_g.var[V_EGOEDGE]) {
    case 1: e->y = AGI_PIC_H - 1; break;
    case 2: e->x = 0; break;
    case 3: e->y = agi_g.horizon + 1; break;
    case 4: e->x = (int16_t)(AGI_PIC_W - e->w); break;
    }
    agi_g.var[V_EGOEDGE] = 0;
    agi_g.flag[F_NEWROOM] = 1;
    agi_g.exit_logics = true;
}

/* ------------------------------------------------------------------ */
/* tests / commands                                                    */
/* ------------------------------------------------------------------ */
static const uint8_t test_argc[19] = { 0, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 5, 1, 0, 0, 2, 5, 5, 5 };

static const uint8_t cmd_argc[170] = {
    0,1,1,2,2,2,2,2,2,2,2,2,1,1,1,1,1,1,1,1,
    1,1,1,1,1,1,0,1,1,0,1,1,1,1,0,1,1,3,3,3,
    3,2,2,2,2,1,1,2,2,2,2,2,2,2,2,2,1,2,1,1,
    1,1,1,1,1,1,1,1,1,3,1,1,1,2,1,2,2,1,1,2,
    2,5,5,3,1,1,2,2,1,1,4,0,1,1,1,2,2,2,1,2,
    0,1,1,3,3,3,0,0,1,2,1,3,0,0,2,5,2,1,2,0,
    0,3,7,7,0,0,0,0,0,1,3,0,0,1,1,0,0,0,0,0,
    0,0,1,1,1,0,0,3,3,0,3,4,4,1,5,2,1,2,0,1,
    1,0,1,0,0,2,2,2,2,0,
};

static int cmd_args(int op)
{
    if (op >= 170) return 0;
    if (op == 0x86 && agi_g.ver <= 0x2089) return 0;
    if ((op == 0x97 || op == 0x98) && agi_g.ver < 0x2440) return 3;
    return cmd_argc[op];
}

#define V(x) agi_g.var[(uint8_t)(x)]
#define FL(x) agi_g.flag[(uint8_t)(x)]

static bool agi_said(const uint8_t *a)
{
    if (agi_g.flag[F_SAIDOK] || !agi_g.flag[F_CMDENTERED]) return false;
    int n = a[0], c = 0;
    bool rol = false;
    for (int z = 0; z < n; z++) {
        uint16_t w = rd16(a + 1 + 2 * z);
        if (w == 9999) { rol = true; break; }
        if (w == 1) { if (c >= agi_g.nwords) return false; c++; continue; }
        if (c >= agi_g.nwords || agi_g.word_num[c] != w) return false;
        c++;
    }
    if (!rol && c != agi_g.nwords) return false;
    agi_g.flag[F_SAIDOK] = 1;
    return true;
}

static bool str_same(const char *a, const char *b)
{
    for (;;) {
        while (*a && !((*a >= '0' && *a <= '9') || ((*a | 32) >= 'a' && (*a | 32) <= 'z'))) a++;
        while (*b && !((*b >= '0' && *b <= '9') || ((*b | 32) >= 'a' && (*b | 32) <= 'z'))) b++;
        if (!*a || !*b) return *a == *b;
        if ((*a | 32) != (*b | 32)) return false;
        a++; b++;
    }
}

static bool do_test(int op, const uint8_t *a)
{
    switch (op) {
    case 0x01: return V(a[0]) == a[1];
    case 0x02: return V(a[0]) == V(a[1]);
    case 0x03: return V(a[0]) < a[1];
    case 0x04: return V(a[0]) < V(a[1]);
    case 0x05: return V(a[0]) > a[1];
    case 0x06: return V(a[0]) > V(a[1]);
    case 0x07: return FL(a[0]) != 0;
    case 0x08: return FL(V(a[0])) != 0;
    case 0x09: return a[0] < agi_g.nitems && agi_g.item_room[a[0]] == 255;
    case 0x0A: return a[0] < agi_g.nitems && agi_g.item_room[a[0]] == V(a[1]);
    case 0x0B: { AgiObj *o = OBJ(a[0]);
        return o->x >= a[1] && o->y >= a[2] && o->x <= a[3] && o->y <= a[4]; }
    case 0x0C: return agi_g.ctrl[a[0]] != 0;
    case 0x0D: return agi_g.cycle_key != 0;
    case 0x0F: return agi_g.str[a[0] % AGI_STR_COUNT][0] || agi_g.str[a[1] % AGI_STR_COUNT][0]
                      ? str_same(agi_g.str[a[0] % AGI_STR_COUNT], agi_g.str[a[1] % AGI_STR_COUNT]) : true;
    case 0x10: { AgiObj *o = OBJ(a[0]);
        return o->x >= a[1] && o->y >= a[2] && o->x + o->w - 1 <= a[3] && o->y <= a[4]; }
    case 0x11: { AgiObj *o = OBJ(a[0]); int cx = o->x + o->w / 2;
        return cx >= a[1] && o->y >= a[2] && cx <= a[3] && o->y <= a[4]; }
    case 0x12: { AgiObj *o = OBJ(a[0]); int rx = o->x + o->w - 1;
        return rx >= a[1] && o->y >= a[2] && rx <= a[3] && o->y <= a[4]; }
    }
    return false;
}

static int test_len(int op, const uint8_t *a)
{
    if (op == 0x0E) return 1 + 2 * a[0];
    return op <= 0x12 ? test_argc[op] : 0;
}

static bool eval_if(const uint8_t *code, int len, int *pip)
{
    int ip = *pip;
    bool result = true, or_mode = false, or_res = false, not_mode = false;
    while (ip < len) {
        uint8_t op = code[ip++];
        if (op == 0xFF) break;
        if (op == 0xFC) {
            if (!or_mode) { or_mode = true; or_res = false; }
            else { or_mode = false; if (!or_res) result = false; }
            continue;
        }
        if (op == 0xFD) { not_mode = !not_mode; continue; }
        int alen = test_len(op, code + ip);
        bool eval = result && !(or_mode && or_res);
        if (eval) {
            bool r = (op == 0x0E) ? agi_said(code + ip) : do_test(op, code + ip);
            if (not_mode) r = !r;
            if (or_mode) { if (r) or_res = true; }
            else if (!r) result = false;
        }
        not_mode = false;
        ip += alen;
    }
    *pip = ip;
    return result;
}

/* ------------------------------------------------------------------ */
/* save / restore state                                                */
/* ------------------------------------------------------------------ */
typedef struct { uint8_t *p; size_t cap, n; bool ovf; } W;
static void w8(W *w, uint32_t v) { if (w->n < w->cap) w->p[w->n++] = (uint8_t)v; else w->ovf = true; }
static void w16(W *w, uint32_t v) { w8(w, v); w8(w, v >> 8); }
static void wbuf(W *w, const void *b, size_t n) { const uint8_t *s = b; while (n--) w8(w, *s++); }
typedef struct { const uint8_t *p; size_t n, i; bool bad; } R;
static uint8_t r8(R *r) { if (r->i < r->n) return r->p[r->i++]; r->bad = true; return 0; }
static uint16_t r16(R *r) { uint16_t a = r8(r); return (uint16_t)(a | (r8(r) << 8)); }
static void rbuf(R *r, void *b, size_t n) { uint8_t *d = b; while (n--) *d++ = r8(r); }

size_t agi_state_save(uint8_t *buf, size_t cap)
{
    W w = { buf, cap, 0, false };
    wbuf(&w, "AGIS", 4);
    w16(&w, 1);
    wbuf(&w, agi_g.var, 256);
    wbuf(&w, agi_g.flag, 256);
    wbuf(&w, agi_g.str, sizeof agi_g.str);
    w16(&w, agi_g.nitems);
    wbuf(&w, agi_g.item_room, agi_g.nitems);
    int no = agi_g.max_anim + 1; if (no > AGI_MAX_OBJS) no = AGI_MAX_OBJS;
    w8(&w, no);
    for (int i = 0; i < no; i++) wbuf(&w, &agi_g.obj[i], sizeof(AgiObj));
    w16(&w, agi_g.horizon);
    w8(&w, agi_g.block_on); w16(&w, agi_g.bx1); w16(&w, agi_g.by1); w16(&w, agi_g.bx2); w16(&w, agi_g.by2);
    w8(&w, agi_g.pic_row); w8(&w, agi_g.input_row); w8(&w, agi_g.status_row);
    w8(&w, agi_g.status_on); w8(&w, agi_g.player_control); w8(&w, agi_g.accept_input);
    w8(&w, agi_g.text_fg); w8(&w, agi_g.text_bg); w8(&w, agi_g.cursor_char); w8(&w, agi_g.pic_shown);
    w8(&w, agi_g.nkeys);
    for (int i = 0; i < agi_g.nkeys; i++) { w8(&w, agi_g.keymap[i].ascii); w8(&w, agi_g.keymap[i].scan); w8(&w, agi_g.keymap[i].ctrl); }
    w8(&w, agi_g.nmenus); w8(&w, agi_g.menu_submitted);
    for (int i = 0; i < agi_g.nmenus; i++) {
        AgiMenu *m = &agi_g.menu[i];
        w8(&w, m->mlogic); w8(&w, m->mmsg); w8(&w, m->nitems);
        for (int k = 0; k < m->nitems; k++) {
            w8(&w, m->items[k].mlogic); w8(&w, m->items[k].mmsg);
            w8(&w, m->items[k].ctrl); w8(&w, m->items[k].enabled);
        }
    }
    w16(&w, agi_g.script_cnt); w16(&w, agi_g.script_max);
    wbuf(&w, agi_g.script, (size_t)agi_g.script_cnt * sizeof(AgiScriptEnt));
    wbuf(&w, agi_g.last_line, sizeof agi_g.last_line);
    return w.ovf ? 0 : w.n;
}

bool agi_state_load(const uint8_t *buf, size_t len)
{
    R r = { buf, len, 0, false };
    char magic[4];
    rbuf(&r, magic, 4);
    if (memcmp(magic, "AGIS", 4) != 0 || r16(&r) != 1) return false;
    rbuf(&r, agi_g.var, 256);
    rbuf(&r, agi_g.flag, 256);
    rbuf(&r, agi_g.str, sizeof agi_g.str);
    int ni = r16(&r);
    uint8_t tmp[AGI_MAX_ITEMS];
    rbuf(&r, tmp, ni > AGI_MAX_ITEMS ? AGI_MAX_ITEMS : ni);
    if (ni == agi_g.nitems) memcpy(agi_g.item_room, tmp, (size_t)ni);
    int no = r8(&r);
    for (int i = 0; i < no && i < AGI_MAX_OBJS; i++) rbuf(&r, &agi_g.obj[i], sizeof(AgiObj));
    agi_g.horizon = (int)(int16_t)r16(&r);
    agi_g.block_on = r8(&r);
    agi_g.bx1 = (int16_t)r16(&r); agi_g.by1 = (int16_t)r16(&r); agi_g.bx2 = (int16_t)r16(&r); agi_g.by2 = (int16_t)r16(&r);
    agi_g.pic_row = r8(&r); agi_g.input_row = r8(&r); agi_g.status_row = r8(&r);
    agi_g.status_on = r8(&r); agi_g.player_control = r8(&r); agi_g.accept_input = r8(&r);
    agi_g.text_fg = r8(&r); agi_g.text_bg = r8(&r); agi_g.cursor_char = (char)r8(&r); agi_g.pic_shown = r8(&r);
    agi_g.nkeys = r8(&r);
    for (int i = 0; i < agi_g.nkeys && i < AGI_MAX_KEYS; i++) {
        agi_g.keymap[i].ascii = r8(&r); agi_g.keymap[i].scan = r8(&r); agi_g.keymap[i].ctrl = r8(&r);
    }
    agi_g.nmenus = r8(&r); agi_g.menu_submitted = r8(&r);
    for (int i = 0; i < agi_g.nmenus && i < AGI_MAX_MENUS; i++) {
        AgiMenu *m = &agi_g.menu[i];
        m->mlogic = r8(&r); m->mmsg = r8(&r); m->nitems = r8(&r);
        m->name = agi_msg(m->mlogic, m->mmsg); if (!m->name) m->name = "?";
        for (int k = 0; k < m->nitems && k < AGI_MAX_MITEMS; k++) {
            m->items[k].mlogic = r8(&r); m->items[k].mmsg = r8(&r);
            m->items[k].ctrl = r8(&r); m->items[k].enabled = r8(&r);
            m->items[k].text = agi_msg(m->items[k].mlogic, m->items[k].mmsg);
            if (!m->items[k].text) m->items[k].text = "?";
        }
    }
    agi_g.script_cnt = r16(&r); agi_g.script_max = r16(&r);
    if (agi_g.script_cnt > AGI_SCRIPT_MAX) agi_g.script_cnt = AGI_SCRIPT_MAX;
    rbuf(&r, agi_g.script, (size_t)agi_g.script_cnt * sizeof(AgiScriptEnt));
    rbuf(&r, agi_g.last_line, sizeof agi_g.last_line);
    if (r.bad) return false;
    agi_g.in_len = 0; agi_g.in_buf[0] = 0;
    agi_g.text_mode = false;
    agi_g.snd_playing = false;
    agi_snd_stop();
    agi_res_flush();
    for (int i = 0; i < AGI_MAX_OBJS; i++) if (agi_g.obj[i].flags & OF_ANIMATED) agi_obj_setcel(&agi_g.obj[i]);
    script_replay();
    memset(agi_canvas_gfx, 0, sizeof agi_canvas_gfx);
    agi_gfx_compose();
    agi_status_draw();
    return true;
}

/* ------------------------------------------------------------------ */
/* commands                                                            */
/* ------------------------------------------------------------------ */
static void say(int msgno)
{
    const char *m = agi_msg(agi_g.cur_logic, msgno);
    if (m) agi_message_box(m, -1, -1, 30);
}

static void snd_play(int n, int flag_no)
{
    AgiRes r;
    FL(flag_no) = 0;
    if (!agi_g.flag[F_SOUNDON] || !agi_res_get(AGI_SOUND, n, &r)) { FL(flag_no) = 1; return; }
    agi_snd_start(r.data, r.len, (uint8_t)flag_no);
}

static void do_save(void)
{
    static uint8_t sbuf[8192];
    size_t n = agi_state_save(sbuf, sizeof sbuf);
    if (n && agi_plat_save(sbuf, n)) agi_message_box("Game saved.", -1, -1, 30);
    else agi_message_box("Unable to save the game.", -1, -1, 30);
}

static void quit_game(int mode)
{
    if (mode != 1) {
        agi_message_box("Press ENTER to quit.\nPress ESC to keep playing.", -1, -1, 30);
        if (!agi_box_enter) return;
    }
    agi_g.quit = true;
    agi_g.exit_logics = true;
}

static void exec_cmd(int op, const uint8_t *a)
{
    switch (op) {
    case 0x01: if (V(a[0]) != 255) V(a[0])++; break;   /* AGI: saturates at 255 */
    case 0x02: if (V(a[0]) != 0) V(a[0])--; break;     /* AGI: saturates at 0 */
    case 0x03: V(a[0]) = a[1]; break;
    case 0x04: V(a[0]) = V(a[1]); break;
    case 0x05: V(a[0]) = (uint8_t)(V(a[0]) + a[1]); break;
    case 0x06: V(a[0]) = (uint8_t)(V(a[0]) + V(a[1])); break;
    case 0x07: V(a[0]) = (uint8_t)(V(a[0]) - a[1]); break;
    case 0x08: V(a[0]) = (uint8_t)(V(a[0]) - V(a[1])); break;
    case 0x09: V(V(a[0])) = V(a[1]); break;
    case 0x0A: V(a[0]) = V(V(a[1])); break;
    case 0x0B: V(V(a[0])) = a[1]; break;
    case 0x0C: FL(a[0]) = 1; break;
    case 0x0D: FL(a[0]) = 0; break;
    case 0x0E: FL(a[0]) = !FL(a[0]); break;
    case 0x0F: FL(V(a[0])) = 1; break;
    case 0x10: FL(V(a[0])) = 0; break;
    case 0x11: FL(V(a[0])) = !FL(V(a[0])); break;
    case 0x12: agi_new_room(a[0]); break;
    case 0x13: agi_new_room(V(a[0])); break;
    case 0x14: agi_logic_load(a[0]); break;
    case 0x15: agi_logic_load(V(a[0])); break;
    case 0x16: agi_run_logic(a[0]); break;
    case 0x17: agi_run_logic(V(a[0])); break;
    case 0x18: case 0x19: case 0x1B: case 0x1C: {
        int n = (op == 0x18 || op == 0x19 || op == 0x1B || op == 0x1C) ? V(a[0]) : 0;
        if (op == 0x19) { agi_pic_draw(n, true); agi_script_log(SC_DRAWPIC, n, 0, 0, 0, 0, 0); agi_g.pic_shown = false; }
        else if (op == 0x1C) { agi_pic_draw(n, false); agi_script_log(SC_OVERLAY, n, 0, 0, 0, 0, 0); }
        break; }
    case 0x1A: agi_g.pic_shown = true; agi_set_text_mode(false);
        agi_ovl_clear(agi_g.pic_row, agi_g.pic_row + AGI_PIC_H / 8 - 1);   /* show.pic repaints the playfield */
        agi_gfx_compose(); break;
    case 0x1D: agi_show_pri_screen(); break;
    case 0x1E: case 0x1F: break;                       /* load.view */
    case 0x20: break;                                   /* discard.view */
    case 0x21: {
        AgiObj *o = OBJ(a[0]);
        if (o->flags & OF_ANIMATED) break;
        o->flags = OF_ANIMATED | OF_UPDATE | OF_CYCLING | OF_MOTION;
        o->motion = MOT_NORMAL; o->cycle = CYC_NORMAL; o->direction = 0;
        o->step_size = 1; o->step_time = 1; o->step_count = 1;
        o->cycle_time = 1; o->cycle_count = 1; o->priority = 0; o->moved = 0;
        break; }
    case 0x22: for (int i = 0; i < AGI_MAX_OBJS; i++) agi_g.obj[i].flags &= ~OF_ANIMATED; break;
    case 0x23: {
        AgiObj *o = OBJ(a[0]);
        if (o->flags & OF_DRAWN) break;
        agi_obj_setcel(o);
        if (o->x + o->w > AGI_PIC_W) o->x = (int16_t)(AGI_PIC_W - o->w);
        if (o->x < 0) o->x = 0;
        if (o->y < o->h - 1) o->y = (int16_t)(o->h - 1);
        if (o->y >= AGI_PIC_H) o->y = AGI_PIC_H - 1;
        loop_from_dir(o);
        o->flags |= OF_DRAWN;
        break; }
    case 0x24: OBJ(a[0])->flags &= ~OF_DRAWN; break;
    case 0x25: { AgiObj *o = OBJ(a[0]); o->x = o->old_x = a[1]; o->y = o->old_y = a[2]; break; }
    case 0x26: { AgiObj *o = OBJ(a[0]); o->x = o->old_x = V(a[1]); o->y = o->old_y = V(a[2]); break; }
    case 0x27: { AgiObj *o = OBJ(a[0]); V(a[1]) = (uint8_t)o->x; V(a[2]) = (uint8_t)o->y; break; }
    case 0x28: { AgiObj *o = OBJ(a[0]); o->x += (int8_t)V(a[1]); o->y += (int8_t)V(a[2]); break; }
    case 0x29: { AgiObj *o = OBJ(a[0]); o->view = a[1]; agi_obj_setcel(o); break; }
    case 0x2A: { AgiObj *o = OBJ(a[0]); o->view = V(a[1]); agi_obj_setcel(o); break; }
    case 0x2B: { AgiObj *o = OBJ(a[0]); o->loop = a[1]; agi_obj_setcel(o); break; }
    case 0x2C: { AgiObj *o = OBJ(a[0]); o->loop = V(a[1]); agi_obj_setcel(o); break; }
    case 0x2D: OBJ(a[0])->flags |= OF_FIXLOOP; break;
    case 0x2E: OBJ(a[0])->flags &= ~OF_FIXLOOP; break;
    case 0x2F: { AgiObj *o = OBJ(a[0]); o->cel = a[1]; agi_obj_setcel(o); break; }
    case 0x30: { AgiObj *o = OBJ(a[0]); o->cel = V(a[1]); agi_obj_setcel(o); break; }
    case 0x31: { AgiObj *o = OBJ(a[0]); V(a[1]) = (uint8_t)(o->ncels ? o->ncels - 1 : 0); break; }
    case 0x32: V(a[1]) = OBJ(a[0])->cel; break;
    case 0x33: V(a[1]) = OBJ(a[0])->loop; break;
    case 0x34: V(a[1]) = OBJ(a[0])->view; break;
    case 0x35: V(a[1]) = OBJ(a[0])->nloops; break;
    case 0x36: { AgiObj *o = OBJ(a[0]); o->priority = a[1]; o->flags |= OF_FIXEDPRI; break; }
    case 0x37: { AgiObj *o = OBJ(a[0]); o->priority = V(a[1]); o->flags |= OF_FIXEDPRI; break; }
    case 0x38: OBJ(a[0])->flags &= ~OF_FIXEDPRI; break;
    case 0x39: V(a[1]) = OBJ(a[0])->priority; break;
    case 0x3A: OBJ(a[0])->flags &= ~OF_UPDATE; break;
    case 0x3B: OBJ(a[0])->flags |= OF_UPDATE; break;
    case 0x3C: break;
    case 0x3D: OBJ(a[0])->flags |= OF_IGNOREHOR; break;
    case 0x3E: OBJ(a[0])->flags &= ~OF_IGNOREHOR; break;
    case 0x3F: agi_g.horizon = a[0]; break;
    case 0x40: OBJ(a[0])->flags |= OF_ONWATER; break;
    case 0x41: OBJ(a[0])->flags |= OF_ONLAND; break;
    case 0x42: OBJ(a[0])->flags &= ~(OF_ONWATER | OF_ONLAND); break;
    case 0x43: OBJ(a[0])->flags |= OF_IGNOREOBJS; break;
    case 0x44: OBJ(a[0])->flags &= ~OF_IGNOREOBJS; break;
    case 0x45: {
        AgiObj *p = OBJ(a[0]), *q = OBJ(a[1]);
        if (!(p->flags & OF_DRAWN) || !(q->flags & OF_DRAWN)) V(a[2]) = 255;
        else { int d = abs(p->x - q->x) + abs(p->y - q->y); V(a[2]) = (uint8_t)(d > 254 ? 254 : d); }
        break; }
    case 0x46: OBJ(a[0])->flags &= ~OF_CYCLING; break;
    case 0x47: OBJ(a[0])->flags |= OF_CYCLING; break;
    case 0x48: { AgiObj *o = OBJ(a[0]); o->cycle = CYC_NORMAL; o->flags |= OF_CYCLING; break; }
    case 0x49: { AgiObj *o = OBJ(a[0]); o->cycle = CYC_ENDLOOP; o->cyc_flag = a[1]; FL(a[1]) = 0;
        o->flags |= OF_CYCLING; o->flags |= OF_UPDATE; break; }
    case 0x4A: { AgiObj *o = OBJ(a[0]); o->cycle = CYC_REVCYCLE; o->flags |= OF_CYCLING; break; }
    case 0x4B: { AgiObj *o = OBJ(a[0]); o->cycle = CYC_REVLOOP; o->cyc_flag = a[1]; FL(a[1]) = 0;
        o->flags |= OF_CYCLING; o->flags |= OF_UPDATE; break; }
    case 0x4C: { AgiObj *o = OBJ(a[0]); o->cycle_time = V(a[1]); o->cycle_count = o->cycle_time; break; }
    case 0x4D: { AgiObj *o = OBJ(a[0]); o->flags &= ~OF_MOTION; o->direction = 0; o->motion = MOT_NORMAL;
        if (a[0] == 0) V(V_EGODIR) = 0;
        break; }
    case 0x4E: OBJ(a[0])->flags |= OF_MOTION; break;
    case 0x4F: OBJ(a[0])->step_size = V(a[1]); break;
    case 0x50: { AgiObj *o = OBJ(a[0]); o->step_time = V(a[1]); o->step_count = o->step_time; break; }
    case 0x51: case 0x52: {
        AgiObj *o = OBJ(a[0]);
        int x = op == 0x51 ? a[1] : V(a[1]), y = op == 0x51 ? a[2] : V(a[2]);
        int st = op == 0x51 ? a[3] : V(a[3]);
        o->mx = (int16_t)x; o->my = (int16_t)y;
        o->m_oldstep = o->step_size;
        o->m_step = (uint8_t)(st ? st : o->step_size);
        o->step_size = o->m_step;
        o->m_flag = a[4]; FL(a[4]) = 0;
        o->motion = MOT_MOVEOBJ; o->flags |= OF_MOTION | OF_UPDATE;
        if (a[0] == 0) agi_g.player_control = false;
        break; }
    case 0x53: {
        AgiObj *o = OBJ(a[0]);
        o->f_step = a[1] ? a[1] : o->step_size;
        o->f_flag = a[2]; FL(a[2]) = 0; o->f_count = 0xFF;
        o->motion = MOT_FOLLOW; o->flags |= OF_MOTION | OF_UPDATE;
        break; }
    case 0x54: { AgiObj *o = OBJ(a[0]); o->motion = MOT_WANDER; o->wander_count = 0;
        o->flags |= OF_MOTION | OF_UPDATE; if (a[0] == 0) agi_g.player_control = false; break; }
    case 0x55: { AgiObj *o = OBJ(a[0]); o->motion = MOT_NORMAL; o->flags |= OF_MOTION; break; }
    case 0x56: OBJ(a[0])->direction = V(a[1]); break;
    case 0x57: V(a[1]) = OBJ(a[0])->direction; break;
    case 0x58: OBJ(a[0])->flags |= OF_IGNOREBLK; break;
    case 0x59: OBJ(a[0])->flags &= ~OF_IGNOREBLK; break;
    case 0x5A: agi_g.block_on = true; agi_g.bx1 = a[0]; agi_g.by1 = a[1]; agi_g.bx2 = a[2]; agi_g.by2 = a[3]; break;
    case 0x5B: agi_g.block_on = false; break;
    case 0x5C: if (a[0] < agi_g.nitems) agi_g.item_room[a[0]] = 255; break;
    case 0x5D: if (V(a[0]) < agi_g.nitems) agi_g.item_room[V(a[0])] = 255; break;
    case 0x5E: if (a[0] < agi_g.nitems) agi_g.item_room[a[0]] = 0; break;
    case 0x5F: if (a[0] < agi_g.nitems) agi_g.item_room[a[0]] = a[1]; break;
    case 0x60: if (a[0] < agi_g.nitems) agi_g.item_room[a[0]] = V(a[1]); break;
    case 0x61: V(a[1]) = V(a[0]) < agi_g.nitems ? agi_g.item_room[V(a[0])] : 0; break;
    case 0x62: break;                                   /* load.sound */
    case 0x63: snd_play(a[0], a[1]); break;
    case 0x64: agi_snd_stop(); break;
    case 0x65: say(a[0]); break;
    case 0x66: say(V(a[0])); break;
    case 0x67: case 0x68: {
        int row = op == 0x67 ? a[0] : V(a[0]), col = op == 0x67 ? a[1] : V(a[1]);
        int m = op == 0x67 ? a[2] : V(a[2]);
        const char *s = agi_msg(agi_g.cur_logic, m);
        if (s) { static char b[200]; agi_format(s, b, sizeof b); agi_put_text(agi_cv(), col, row, b, agi_g.text_fg, agi_g.text_bg);
                 if (!agi_g.text_mode) agi_ovl_set(row, col, b, agi_g.text_fg, agi_g.text_bg); }
        break; }
    case 0x69: agi_clear_rows(a[0], a[1], a[2] & 15); break;
    case 0x6A: agi_set_text_mode(true); break;
    case 0x6B: agi_set_text_mode(false); agi_gfx_compose(); break;
    case 0x6C: { const char *s = agi_msg(agi_g.cur_logic, a[0]); if (s) agi_g.cursor_char = s[0]; break; }
    case 0x6D: agi_g.text_fg = a[0] & 15; agi_g.text_bg = a[1] & 15; break;
    case 0x6E: agi_shake(a[0]); break;
    case 0x6F: agi_g.pic_row = a[0]; agi_g.input_row = a[1]; agi_g.status_row = a[2]; break;
    case 0x70: agi_g.status_on = true; agi_status_draw(); break;
    case 0x71: agi_g.status_on = false; agi_fill_rect(agi_canvas_gfx, 0, agi_g.status_row * 8, AGI_SCREEN_W, 8, 0); break;
    case 0x72: { const char *s = agi_msg(agi_g.cur_logic, a[1]);
        if (s) { char b[80]; agi_format(s, b, sizeof b); b[AGI_STR_LEN] = 0; strcpy(agi_g.str[a[0] % AGI_STR_COUNT], b); } break; }
    case 0x73: {
        char *s = agi_g.str[a[0] % AGI_STR_COUNT];
        const char *pm = agi_msg(agi_g.cur_logic, a[1]);
        agi_get_line(pm, s, a[4] > AGI_STR_LEN ? AGI_STR_LEN : a[4], a[2], a[3], false);
        break; }
    case 0x74: snprintf(agi_g.str[a[1] % AGI_STR_COUNT], AGI_STR_LEN + 1, "%s", a[0] >= 1 && a[0] <= agi_g.nwords ? agi_g.word_txt[a[0] - 1] : ""); break;
    case 0x75: agi_parse_line(agi_g.str[a[0] % AGI_STR_COUNT]); break;   /* fills the word list and v9 only */
    case 0x76: {
        char buf[8] = "";
        const char *pm = agi_msg(agi_g.cur_logic, a[0]);
        agi_get_line(pm, buf, 5, agi_g.input_row, 0, true);
        V(a[1]) = (uint8_t)atoi(buf);
        break; }
    case 0x77: agi_g.accept_input = false; agi_fill_rect(agi_canvas_gfx, 0, agi_g.input_row * 8, AGI_SCREEN_W, 8, 0); break;
    case 0x78: agi_g.accept_input = true; break;
    case 0x79: if (agi_g.nkeys < AGI_MAX_KEYS) { agi_g.keymap[agi_g.nkeys].ascii = a[0]; agi_g.keymap[agi_g.nkeys].scan = a[1];
                agi_g.keymap[agi_g.nkeys].ctrl = a[2]; agi_g.nkeys++; } break;
    case 0x7A: case 0x7B: {
        int v[7];
        for (int i = 0; i < 7; i++) v[i] = (op == 0x7B) ? V(a[i]) : a[i];
        agi_gfx_add_to_pic(v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
        agi_script_log(SC_ADDPIC, v[0], v[1], v[2], v[3], v[4], v[5]);
        if (agi_g.script_cnt) agi_g.script[agi_g.script_cnt - 1].g = (uint8_t)v[6];
        break; }
    case 0x7C: agi_inventory(); break;
    case 0x7D: do_save(); break;
    case 0x7E: agi_g.restore_req = true; agi_g.exit_logics = true; break;
    case 0x7F: break;
    case 0x80:
        agi_message_box("Press ENTER to restart\nthe game.\nPress ESC to continue\nthis game.", -1, -1, 30);
        if (agi_box_enter) { agi_g.restart_req = true; agi_g.exit_logics = true; }
        break;
    case 0x81: agi_show_obj(a[0]); break;
    case 0x82: V(a[2]) = (uint8_t)agi_rand(a[0], a[1]); break;
    case 0x83: agi_g.player_control = false; break;
    case 0x84: agi_g.player_control = true; break;
    case 0x85: break;
    case 0x86: quit_game(agi_g.ver <= 0x2089 ? 0 : a[0]); break;
    case 0x87: break;
    case 0x88: agi_message_box("      Game paused.\nPress ENTER to continue.", -1, -1, 30); break;
    case 0x89: snprintf(agi_g.in_buf, sizeof agi_g.in_buf, "%s", agi_g.last_line); agi_g.in_len = (int)strlen(agi_g.in_buf); break;
    case 0x8A: agi_g.in_buf[0] = 0; agi_g.in_len = 0; break;
    case 0x8B: case 0x8C: break;
    case 0x8D: { char b[64]; snprintf(b, sizeof b, "Adventure Game Interpreter\nVersion %x.%03x", agi_g.ver >> 12, agi_g.ver & 0xFFF);
        agi_message_box(b, -1, -1, 30); break; }
    case 0x8E: agi_g.script_max = a[0]; break;
    case 0x8F: { const char *s = agi_msg(agi_g.cur_logic, a[0]); if (s) snprintf(agi_g.game_id, sizeof agi_g.game_id, "%s", s); break; }
    case 0x90: case 0x91: case 0x92: break;
    case 0x93: case 0x94: {
        AgiObj *o = OBJ(a[0]);
        o->x = o->old_x = op == 0x93 ? a[1] : V(a[1]); o->y = o->old_y = op == 0x93 ? a[2] : V(a[2]);
        break; }
    case 0x95: case 0x96: break;
    case 0x97: case 0x98: {
        int m = op == 0x97 ? a[0] : V(a[0]);
        const char *s = agi_msg(agi_g.cur_logic, m);
        int w = agi_g.ver < 0x2440 ? 30 : a[3];
        if (s) agi_message_box(s, a[1], a[2], w);
        break; }
    case 0x99: break;
    case 0x9A: {
        int r1 = a[0], c1 = a[1], r2 = a[2], c2 = a[3];
        agi_fill_rect(agi_cv(), c1 * 8, r1 * 8, (c2 - c1 + 1) * 8, (r2 - r1 + 1) * 8, a[4] & 15);
        if (!agi_g.text_mode) agi_ovl_clear(r1, r2);
        agi_g.gfx_dirty = true; break; }
    case 0x9B: break;
    case 0x9C: if (agi_g.nmenus < AGI_MAX_MENUS) {
            AgiMenu *m = &agi_g.menu[agi_g.nmenus++];
            m->name = agi_msg(agi_g.cur_logic, a[0]); if (!m->name) m->name = "?";
            m->nitems = 0; m->mlogic = (uint8_t)agi_g.cur_logic; m->mmsg = a[0];
        } break;
    case 0x9D: if (agi_g.nmenus) {
            AgiMenu *m = &agi_g.menu[agi_g.nmenus - 1];
            if (m->nitems < AGI_MAX_MITEMS) {
                AgiMenuItem *it = &m->items[m->nitems++];
                it->text = agi_msg(agi_g.cur_logic, a[0]); if (!it->text) it->text = "?";
                it->ctrl = a[1]; it->enabled = true; it->mlogic = (uint8_t)agi_g.cur_logic; it->mmsg = a[0];
            }
        } break;
    case 0x9E: agi_g.menu_submitted = true; break;
    case 0x9F: case 0xA0:
        for (int i = 0; i < agi_g.nmenus; i++)
            for (int k = 0; k < agi_g.menu[i].nitems; k++)
                if (agi_g.menu[i].items[k].ctrl == a[0]) agi_g.menu[i].items[k].enabled = (op == 0x9F);
        break;
    case 0xA1: agi_menu_input(); break;
    case 0xA2: agi_show_obj(V(a[0])); break;
    case 0xA3: case 0xA4: case 0xA9: break;
    case 0xA5: V(a[0]) = (uint8_t)(V(a[0]) * a[1]); break;
    case 0xA6: V(a[0]) = (uint8_t)(V(a[0]) * V(a[1])); break;
    case 0xA7: if (a[1]) V(a[0]) = (uint8_t)(V(a[0]) / a[1]); break;
    case 0xA8: if (V(a[1])) V(a[0]) = (uint8_t)(V(a[0]) / V(a[1])); break;
    default: break;
    }
}

int agi_run_logic(int n)
{
    if (agi_g.logic_depth > 9) return 1;
    if (!agi_logic_load(n)) return 1;
    AgiLogic *L = &agi_g.logic[n];
    const uint8_t *code = L->code;
    int len = L->code_len, ip = 0;
    int saved = agi_g.cur_logic;
    agi_g.cur_logic = n;
    agi_g.logic_depth++;
    while (ip < len && !agi_g.exit_logics && !agi_g.quit) {
        uint8_t op = code[ip++];
        if (op == 0) break;
        if (op == 0xFF) {
            bool res = eval_if(code, len, &ip);
            int off = rd16(code + ip);
            ip += 2;
            if (!res) ip += off;
            continue;
        }
        if (op == 0xFE) { int16_t off = (int16_t)rd16(code + ip); ip += 2; ip += off; continue; }
        int na = cmd_args(op);
        if (ip + na > len + 1) break;
        exec_cmd(op, code + ip);
        ip += na;
        if (!agi_g.logic[n].loaded) break;     /* flushed by new.room */
    }
    agi_g.logic_depth--;
    agi_g.cur_logic = saved;
    return 1;
}

/* ------------------------------------------------------------------ */
/* input + cycle                                                       */
/* ------------------------------------------------------------------ */
static void submit_line(void)
{
    if (agi_g.in_len == 0) return;
    snprintf(agi_g.last_line, sizeof agi_g.last_line, "%s", agi_g.in_buf);
    agi_parse_line(agi_g.in_buf);
    agi_g.flag[F_CMDENTERED] = 1;
    agi_g.flag[F_SAIDOK] = 0;
    agi_g.in_buf[0] = 0; agi_g.in_len = 0;
}

static void process_keys(void)
{
    uint8_t a, s;
    int maxin = agi_g.var[V_MAXINPUT] ? agi_g.var[V_MAXINPUT] : 38;
    if (maxin > AGI_STR_LEN - 2) maxin = AGI_STR_LEN - 2;
    while (agi_key_pop(&a, &s)) {
        agi_g.cycle_key = 1;
        bool matched = false;
        for (int i = 0; i < agi_g.nkeys; i++) {
            AgiKeyMap *k = &agi_g.keymap[i];
            if ((k->ascii && a == k->ascii) || (!k->ascii && k->scan && !a && s == k->scan)) {
                agi_g.ctrl[k->ctrl] = 1; matched = true;
            }
        }
        if (matched) continue;
        agi_g.var[V_KEY] = a;
        if (!a) continue;
        if (!agi_g.accept_input) continue;
        if (a == AGI_KEY_ENTER) submit_line();
        else if (a == AGI_KEY_BS) { if (agi_g.in_len > 0) agi_g.in_buf[--agi_g.in_len] = 0; }
        else if (a >= 32 && a < 127 && agi_g.in_len < maxin) { agi_g.in_buf[agi_g.in_len++] = (char)a; agi_g.in_buf[agi_g.in_len] = 0; }
    }
}

static void run_clock(void)
{
    uint32_t now = agi_plat_millis();
    if (now - agi_g.last_sec_ms > 5000) agi_g.last_sec_ms = now;      /* resumed after a pause/menu */
    while (now - agi_g.last_sec_ms >= 1000) {
        agi_g.last_sec_ms += 1000;
        if (++agi_g.var[V_SEC] >= 60) { agi_g.var[V_SEC] = 0;
            if (++agi_g.var[V_MIN] >= 60) { agi_g.var[V_MIN] = 0;
                if (++agi_g.var[V_HOUR] >= 24) { agi_g.var[V_HOUR] = 0; agi_g.var[V_DAY]++; } } }
    }
}

void agi_reset_game(bool keep_ui)
{
    memset(agi_g.var, 0, sizeof agi_g.var);
    memset(agi_g.flag, 0, sizeof agi_g.flag);
    memset(agi_g.str, 0, sizeof agi_g.str);
    memset(agi_g.ctrl, 0, sizeof agi_g.ctrl);
    memset(agi_g.obj, 0, sizeof agi_g.obj);
    agi_items_reset();
    if (!keep_ui) { agi_g.nkeys = 0; agi_g.nmenus = 0; agi_g.menu_submitted = false; }
    agi_g.var[V_DELAY] = 2;
    agi_g.var[V_FREEPAGES] = 200;
    agi_g.var[V_MAXINPUT] = 38;
    agi_g.var[V_MONITOR] = 3;
    agi_g.var[V_COMPUTER] = 0;
    agi_g.var[V_SOUNDTYPE] = 1;
    agi_g.var[V_VOLUME] = 15;
    agi_g.flag[F_FIRSTRUN] = 1;
    agi_g.flag[F_SOUNDON] = 1;          /* the interpreter reports working sound hardware */
    agi_g.horizon = 36;
    agi_g.pic_row = 1; agi_g.input_row = 23; agi_g.status_row = 0;
    agi_g.status_on = false; agi_g.player_control = false; agi_g.accept_input = false;
    agi_g.text_fg = 15; agi_g.text_bg = 0; agi_g.cursor_char = '_';
    agi_g.text_mode = false; agi_g.pic_shown = false; agi_g.block_on = false;
    agi_g.in_len = 0; agi_g.in_buf[0] = 0; agi_g.last_line[0] = 0;
    agi_g.nwords = 0; agi_g.script_cnt = 0; agi_g.script_max = 0;
    agi_g.exit_logics = false; agi_g.logic_depth = 0;
    memset(agi_canvas_gfx, 0, sizeof agi_canvas_gfx);
    memset(agi_canvas_txt, 0, sizeof agi_canvas_txt);
    agi_pic_clear();
    agi_snd_stop();
    agi_res_flush();
    agi_logic_load(0);
}

void agi_init(void)
{
    agi_g.rng = agi_plat_millis() * 2654435761u + 12345u;
    agi_reset_game(false);
    agi_g.last_sec_ms = agi_plat_millis();
    agi_g.next_cycle_ms = agi_g.last_sec_ms;
    agi_g.quit = false;
}

void agi_cycle(void)
{
    agi_plat_frame();
    if (agi_g.quit) return;
    uint32_t period = agi_g.var[V_DELAY] == 0 ? AGI_CYCLE_MS_FAST
                                              : (uint32_t)agi_g.var[V_DELAY] * AGI_CYCLE_MS_PER_DELAY;
    uint32_t now = agi_plat_millis();
    while ((int32_t)(now - agi_g.next_cycle_ms) < 0) {
        agi_plat_frame();
        if (agi_g.quit) return;
        now = agi_plat_millis();
    }
    agi_g.next_cycle_ms += period;
    if ((int32_t)(now - agi_g.next_cycle_ms) > (int32_t)(period * 3)) agi_g.next_cycle_ms = now + period;

    agi_g.cycle_key = 0;
    memset(agi_g.ctrl, 0, sizeof agi_g.ctrl);
    agi_g.text_wanted = agi_g.accept_input ? 1 : 0;
    process_keys();
    run_clock();

    if (agi_g.player_control) { agi_g.obj[0].direction = agi_g.joy_dir; agi_g.var[V_EGODIR] = agi_g.joy_dir; }
    else agi_g.obj[0].direction = agi_g.var[V_EGODIR];

    do {
        agi_g.exit_logics = false;
        agi_run_logic(0);
        if (agi_g.quit) return;
        if (agi_g.restart_req) {
            agi_g.restart_req = false;
            agi_reset_game(true);
            agi_g.flag[F_RESTART] = 1;
            agi_g.exit_logics = true;
        } else if (agi_g.restore_req) {
            static uint8_t lbuf[8192];
            agi_g.restore_req = false;
            size_t n = agi_plat_load(lbuf, sizeof lbuf);
            if (n && agi_state_load(lbuf, n)) agi_g.flag[F_RESTORED] = 1;
            else agi_message_box("No saved game found.", -1, -1, 30);
            agi_g.exit_logics = true;
        }
    } while (agi_g.exit_logics && !agi_g.quit);

    agi_g.var[V_EGOEDGE] = 0;
    agi_g.var[V_OBJEDGEOBJ] = 0;
    agi_g.var[V_OBJEDGE] = 0;
    agi_update_objects();
    agi_gfx_compose();
    agi_status_draw();
    agi_input_draw();
    agi_g.flag[F_CMDENTERED] = 0;
    agi_g.flag[F_SAIDOK] = 0;
    agi_g.flag[F_NEWROOM] = 0;
    agi_g.flag[F_RESTORED] = 0;
}
