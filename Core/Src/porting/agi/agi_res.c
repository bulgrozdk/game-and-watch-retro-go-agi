/*
 * AGI resource layer: game bundle, directories, VOL access (v2 and v3 with
 * LZW), logic loading/message decryption, WORDS.TOK dictionary + parser,
 * OBJECT file, message formatting.
 */
#include <string.h>
#include <stdio.h>
#include "agi.h"

AgiState agi_g;

#define LOGIC_ARENA_SIZE (64 * 1024)
#define RES_ARENA_SIZE   (112 * 1024)

static uint8_t logic_arena[LOGIC_ARENA_SIZE];
static size_t  logic_top, logic_perm;
static uint8_t res_arena[RES_ARENA_SIZE];
static size_t  res_top;
static AgiRes  rcache[4][256];
static uint8_t objdata[6144];

static const char AGI_KEY[] = "Avis Durgan";

/* ------------------------------------------------------------------ */
/* arenas                                                              */
/* ------------------------------------------------------------------ */
static uint8_t *logic_alloc(size_t n)
{
    n = (n + 3) & ~3u;
    if (logic_top + n > LOGIC_ARENA_SIZE) return NULL;
    uint8_t *p = &logic_arena[logic_top];
    logic_top += n;
    return p;
}

static uint8_t *res_alloc(size_t n)
{
    n = (n + 3) & ~3u;
    if (res_top + n > RES_ARENA_SIZE) {
        /* out of space: drop every cached (decompressed) view/pic/sound */
        memset(rcache[1], 0, sizeof(rcache[1]));
        memset(rcache[2], 0, sizeof(rcache[2]));
        memset(rcache[3], 0, sizeof(rcache[3]));
        res_top = 0;
        if (n > RES_ARENA_SIZE) return NULL;
    }
    uint8_t *p = &res_arena[res_top];
    res_top += n;
    return p;
}

uint8_t *agi_arena_alloc(size_t n) { return res_alloc(n); }

void agi_res_flush(void)
{
    /* new room: everything except logic 0 and the object table goes away */
    memset(rcache[1], 0, sizeof(rcache[1]));
    memset(rcache[2], 0, sizeof(rcache[2]));
    memset(rcache[3], 0, sizeof(rcache[3]));
    res_top = 0;
    for (int i = 1; i < 256; i++) agi_g.logic[i].loaded = false;
    logic_top = logic_perm;
}

/* ------------------------------------------------------------------ */
/* bundle                                                              */
/* ------------------------------------------------------------------ */
const uint8_t *agi_bundle_file(const char *name, uint32_t *size)
{
    const uint8_t *b = agi_g.bundle;
    int n = rd16(b + 10);
    for (int i = 0; i < n; i++) {
        const uint8_t *e = b + 32 + i * 20;
        if (strncmp((const char *)e, name, 12) == 0) {
            uint32_t off = e[12] | (e[13] << 8) | (e[14] << 16) | ((uint32_t)e[15] << 24);
            uint32_t sz  = e[16] | (e[17] << 8) | (e[18] << 16) | ((uint32_t)e[19] << 24);
            if ((size_t)off + sz > agi_g.bundle_len) return NULL;
            if (size) *size = sz;
            return b + off;
        }
    }
    return NULL;
}

bool agi_open(const uint8_t *bundle, size_t len)
{
    memset(&agi_g, 0, sizeof(agi_g));
    if (len < 32 || memcmp(bundle, "AGIB", 4) != 0) return false;
    agi_g.bundle = bundle;
    agi_g.bundle_len = len;
    agi_g.ver = rd16(bundle + 6);
    agi_g.v3 = (bundle[8] & 1) != 0;
    memcpy(agi_g.title, bundle + 12, 20);

    static const char *dn[4] = { "LOGDIR", "PICDIR", "VIEWDIR", "SNDDIR" };
    for (int t = 0; t < 4; t++) {
        uint32_t sz = 0;
        const uint8_t *d = agi_bundle_file(dn[t], &sz);
        for (int i = 0; i < 256; i++) {
            agi_g.dir[t][i] = 0xFFFFFFFFu;
            if (d && (uint32_t)(i * 3 + 3) <= sz) {
                const uint8_t *e = d + i * 3;
                if (!(e[0] == 0xFF && e[1] == 0xFF && e[2] == 0xFF))
                    agi_g.dir[t][i] = ((uint32_t)(e[0] >> 4) << 20) |
                                  ((uint32_t)(e[0] & 15) << 16) | (e[1] << 8) | e[2];
            }
        }
        if (!d && t == 0) return false;
    }
    agi_g.words = agi_bundle_file("WORDS.TOK", &agi_g.words_len);

    /* OBJECT: decrypt into RAM */
    uint32_t osz = 0;
    const uint8_t *o = agi_bundle_file("OBJECT", &osz);
    if (!o || osz < 4 || osz > sizeof(objdata)) return false;
    for (uint32_t i = 0; i < osz; i++) objdata[i] = o[i] ^ (uint8_t)AGI_KEY[i % 11];
    /* (some late AGI3 games ship an unencrypted OBJECT; detect by sanity) */
    int first = rd16(objdata);
    if (first % 3 != 0 || first + 3 > (int)osz) {
        memcpy(objdata, o, osz);
        first = rd16(objdata);
    }
    agi_g.nitems = first / 3;
    if (agi_g.nitems > AGI_MAX_ITEMS) agi_g.nitems = AGI_MAX_ITEMS;
    agi_g.max_anim = objdata[2];
    for (int i = 0; i < agi_g.nitems; i++) {
        int off = rd16(objdata + 3 + i * 3);
        agi_g.item_room[i] = objdata[5 + i * 3];
        agi_g.item_name[i] = (3 + off < (int)osz) ? (const char *)objdata + 3 + off : "?";
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* LZW (AGI v3)                                                        */
/* ------------------------------------------------------------------ */
static int lzw_expand(const uint8_t *src, int srclen, uint8_t *dst, int dstlen)
{
    static uint16_t prefix[4096];
    static uint8_t  suffix[4096];
    static uint8_t  stackbuf[4100];
    int bits = 9, next = 258, bitpos = 0, out = 0;
    int prev = -1;
    uint8_t first = 0;
    int total = srclen * 8;

    for (;;) {
        if (bitpos + bits > total) break;
        uint32_t code = 0;
        for (int i = 0; i < bits; i++, bitpos++)
            code |= (uint32_t)((src[bitpos >> 3] >> (bitpos & 7)) & 1) << i;
        if (code == 257) break;
        if (code == 256) { bits = 9; next = 258; prev = -1; continue; }
        int sp = 0;
        int c = (int)code;
        if (prev >= 0 && c >= next) {         /* KwKwK case */
            stackbuf[sp++] = first;
            c = prev;
        } else if (prev < 0 && c >= 256) break;
        while (c >= 256) {
            if (sp >= 4096) return -1;
            stackbuf[sp++] = suffix[c];
            c = prefix[c];
        }
        first = (uint8_t)c;
        stackbuf[sp++] = first;
        while (sp > 0) {
            if (out >= dstlen) return out;
            dst[out++] = stackbuf[--sp];
        }
        if (prev >= 0 && next < 4096) {
            prefix[next] = (uint16_t)prev;
            suffix[next] = first;
            next++;
            if (next == (1 << bits) && bits < 12) bits++;
        }
        prev = (int)code;
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* resources                                                           */
/* ------------------------------------------------------------------ */
bool agi_res_get(int type, int n, AgiRes *out)
{
    if (n < 0 || n > 255) return false;
    if (rcache[type][n].data) { *out = rcache[type][n]; return true; }
    uint32_t e = agi_g.dir[type][n];
    if (e == 0xFFFFFFFFu) return false;
    char vn[12];
    snprintf(vn, sizeof vn, "VOL.%d", (int)(e >> 20));
    uint32_t vsz = 0;
    const uint8_t *v = agi_bundle_file(vn, &vsz);
    uint32_t off = e & 0xFFFFF;
    int hdr = agi_g.v3 ? 7 : 5;
    if (!v || off + hdr > vsz || v[off] != 0x12 || v[off + 1] != 0x34) return false;
    const uint8_t *h = v + off;
    uint32_t unc = rd16(h + 3), comp = agi_g.v3 ? rd16(h + 5) : unc;
    if (off + hdr + comp > vsz) return false;
    AgiRes r;
    const uint8_t *src = h + hdr;
    bool nibble = agi_g.v3 && (h[2] & 0x80) && type == AGI_PIC;
    if (agi_g.v3 && comp != unc && !nibble) {
        uint8_t *dst = (type == AGI_LOGIC) ? logic_alloc(unc + 8) : res_alloc(unc + 8);
        if (!dst) return false;
        int got = lzw_expand(src, (int)comp, dst, (int)unc);
        if (got < 0) return false;
        r.data = dst; r.len = (uint16_t)got;
        if (type == AGI_PIC && false) {}
    } else {
        r.data = src; r.len = (uint16_t)comp;
    }
    if (nibble) {
        /* v3 picture: colour arguments of F0/F2 are 4-bit; expand to bytes */
        uint8_t *dst = res_alloc(comp * 2 + 8);
        if (!dst) return false;
        int o = 0, pos = 0; bool odd = false;
        #define GETB() ({ uint8_t _b; if (!odd) _b = src[pos++]; \
              else { _b = (uint8_t)((src[pos] << 4) | (pos + 1 < (int)comp ? src[pos + 1] >> 4 : 0)); pos++; } _b; })
        while (pos < (int)comp) {
            uint8_t op = GETB();
            dst[o++] = op;
            if (op == 0xFF) break;
            if (op == 0xF0 || op == 0xF2) {
                uint8_t nb;
                if (!odd) { nb = src[pos] >> 4; odd = true; }
                else      { nb = src[pos] & 15; pos++; odd = false; }
                dst[o++] = nb;
            }
        }
        #undef GETB
        r.data = dst; r.len = (uint16_t)o;
    }
    rcache[type][n] = r;
    *out = r;
    return true;
}

/* ------------------------------------------------------------------ */
/* logics                                                              */
/* ------------------------------------------------------------------ */
bool agi_logic_load(int n)
{
    AgiLogic *L = &agi_g.logic[n];
    if (L->loaded) return true;
    AgiRes r;
    if (!agi_res_get(AGI_LOGIC, n, &r) || r.len < 4) return false;
    int cs = rd16(r.data);
    L->code = r.data + 2;
    L->code_len = (uint16_t)cs;
    L->msgs = NULL; L->msgs_len = 0; L->nmsg = 0;
    int m0 = 2 + cs;
    if (m0 < r.len) {
        int nm = r.data[m0];
        int base = m0 + 1;
        int size = r.len - base;
        if (size >= 2 + 2 * nm) {
            uint8_t *buf = logic_alloc(size + 2);
            if (buf) {
                memcpy(buf, r.data + base, size);
                buf[size] = 0; buf[size + 1] = 0;
                int ts = 2 + 2 * nm;
                for (int i = ts, k = 0; i < size; i++, k++)
                    buf[i] ^= (uint8_t)AGI_KEY[k % 11];
                L->msgs = buf; L->msgs_len = (uint16_t)size; L->nmsg = (uint8_t)nm;
            }
        }
    }
    L->loaded = true;
    if (n == 0) logic_perm = logic_top;
    return true;
}

const char *agi_msg(int logic, int n)
{
    if (logic < 0 || logic > 255 || n < 1) return NULL;
    AgiLogic *L = &agi_g.logic[logic];
    if (!L->loaded && !agi_logic_load(logic)) return NULL;
    if (!L->msgs || n > L->nmsg) return NULL;
    int off = rd16(L->msgs + 2 + 2 * (n - 1));
    if (off == 0 || off >= L->msgs_len) return NULL;
    return (const char *)L->msgs + off;
}

/* ------------------------------------------------------------------ */
/* misc                                                                */
/* ------------------------------------------------------------------ */
int agi_rand(int lo, int hi)
{
    if (hi <= lo) return lo;
    agi_g.rng = agi_g.rng * 1664525u + 1013904223u;
    return lo + (int)((agi_g.rng >> 8) % (uint32_t)(hi - lo + 1));
}

/* Expand %v %s %m %g %w escapes and \n; returns length. */
int agi_format(const char *src, char *dst, int cap)
{
    int o = 0;
    #define PUT(c) do { if (o < cap - 1) dst[o++] = (c); } while (0)
    for (const char *p = src; *p; p++) {
        if (*p == '\\' && p[1] == 'n') { PUT('\n'); p++; continue; }
        if (*p == '\\' && p[1] == '"') { PUT('"'); p++; continue; }
        if (*p == '\\' && p[1] == '\\') { PUT('\\'); p++; continue; }
        if (*p != '%' || !p[1]) { PUT(*p); continue; }
        char k = p[1];
        if (k == '%') { PUT('%'); p++; continue; }
        const char *q = p + 2;
        int num = 0, nd = 0;
        while (*q >= '0' && *q <= '9') { num = num * 10 + (*q - '0'); q++; nd++; }
        if (!nd || !(k == 'v' || k == 's' || k == 'm' || k == 'g' || k == 'w')) { PUT(*p); continue; }
        char tmp[48]; const char *rep = NULL;
        if (k == 'v') {
            snprintf(tmp, sizeof tmp, "%d", agi_g.var[num & 255]);
            /* optional |width after %vN */
            if (*q == '|') { int w = 0; q++; while (*q >= '0' && *q <= '9') { w = w * 10 + (*q - '0'); q++; }
                int l = (int)strlen(tmp); char t2[48]; int z = 0;
                for (; z < w - l && z < 40; z++) t2[z] = '0';
                strcpy(t2 + z, tmp); strcpy(tmp, t2); }
            rep = tmp;
        } else if (k == 's') rep = (num < AGI_STR_COUNT) ? agi_g.str[num] : "";
        else if (k == 'm') { rep = agi_msg(agi_g.cur_logic, num); if (!rep) rep = ""; }
        else if (k == 'g') { rep = agi_msg(0, num); if (!rep) rep = ""; }
        else if (k == 'w') rep = (num >= 1 && num <= agi_g.nwords + (agi_g.var[V_UNKWORD] ? 1 : 0) && num <= 24) ? agi_g.word_txt[num - 1] : "";
        if (k == 'm' || k == 'g') {
            char sub[160];
            int save = agi_g.cur_logic;
            if (k == 'g') agi_g.cur_logic = 0;
            agi_format(rep, sub, sizeof sub);
            agi_g.cur_logic = save;
            for (char *s = sub; *s; s++) PUT(*s);
        } else for (const char *s = rep; *s; s++) PUT(*s);
        p = q - 1;
    }
    dst[o] = 0;
    #undef PUT
    return o;
}

/* ------------------------------------------------------------------ */
/* dictionary + parser                                                 */
/* ------------------------------------------------------------------ */
void agi_dict_begin(AgiDictIter *it)
{
    it->p = agi_g.words ? agi_g.words + 52 : NULL;
    it->prev[0] = 0;
}

bool agi_dict_next(AgiDictIter *it, char *word, uint16_t *num)
{
    if (!it->p || it->p + 3 > agi_g.words + agi_g.words_len) return false;
    int k = *it->p++;
    if (k > 30) return false;
    char w[32];
    memcpy(w, it->prev, k);
    int l = k;
    for (;;) {
        if (it->p >= agi_g.words + agi_g.words_len) return false;
        uint8_t c = *it->p++;
        if (l < 30) w[l++] = (char)((c & 0x7F) ^ 0x7F);
        if (c & 0x80) break;
    }
    if (it->p + 2 > agi_g.words + agi_g.words_len) return false;
    *num = rd16be(it->p);
    it->p += 2;
    w[l] = 0;
    memcpy(it->prev, w, l + 1);
    for (int i = 0; i < l; i++) if (w[i] >= 'A' && w[i] <= 'Z') w[i] += 32;
    memcpy(word, w, l + 1);
    return true;
}

static bool is_sep(char c)
{
    return c == ' ' || c == '\t' || c == '.' || c == ',' || c == ';' || c == ':' ||
           c == '\'' || c == '!' || c == '-' || c == '?' || c == '(' || c == ')' ||
           c == '"' || c == '[' || c == ']' || c == '{' || c == '}';
}

void agi_parse_line(const char *text)
{
    char tok[16][20];
    int nt = 0;
    const char *p = text;
    while (*p && nt < 16) {
        while (*p && is_sep(*p)) p++;
        if (!*p) break;
        int l = 0;
        while (*p && !is_sep(*p)) {
            char c = *p++;
            if (c >= 'A' && c <= 'Z') c += 32;
            if (l < 19) tok[nt][l++] = c;
        }
        tok[nt][l] = 0;
        nt++;
    }

    agi_g.nwords = 0;
    agi_g.var[V_UNKWORD] = 0;
    int i = 0;
    while (i < nt) {
        int best = 0, bestn = -1;
        AgiDictIter it; char w[32]; uint16_t num;
        agi_dict_begin(&it);
        while (agi_dict_next(&it, w, &num)) {
            /* match word w (may contain spaces) against tokens from i */
            int ti = i, ok = 1;
            const char *q = w;
            while (*q) {
                if (ti >= nt) { ok = 0; break; }
                const char *t = tok[ti];
                int l = (int)strlen(t);
                if (strncmp(q, t, l) != 0 || (q[l] != 0 && q[l] != ' ')) { ok = 0; break; }
                q += l;
                if (*q == ' ') q++;
                ti++;
            }
            if (ok && ti - i > best) { best = ti - i; bestn = num; }
        }
        if (best == 0) {
            /* unknown word: v9 = (recognised words so far) + 1, and %wN can show what was typed */
            agi_g.var[V_UNKWORD] = (uint8_t)(agi_g.nwords + 1);
            if (agi_g.nwords < 24) snprintf(agi_g.word_txt[agi_g.nwords], sizeof agi_g.word_txt[0], "%s", tok[i]);
            break;
        }
        if (bestn != 0 && agi_g.nwords < 24) {
            agi_g.word_num[agi_g.nwords] = (uint16_t)bestn;
            agi_g.word_txt[agi_g.nwords][0] = 0;
            for (int k = 0; k < best; k++) {
                if (k) strncat(agi_g.word_txt[agi_g.nwords], " ", 19 - strlen(agi_g.word_txt[agi_g.nwords]));
                strncat(agi_g.word_txt[agi_g.nwords], tok[i + k], 19 - strlen(agi_g.word_txt[agi_g.nwords]));
            }
            agi_g.nwords++;
        }
        i += best;
    }
}

void agi_items_reset(void)
{
    for (int i = 0; i < agi_g.nitems; i++) agi_g.item_room[i] = objdata[5 + i * 3];
}
