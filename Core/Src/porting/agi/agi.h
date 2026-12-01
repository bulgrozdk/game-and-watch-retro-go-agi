/*
 * Sierra AGI (Adventure Game Interpreter) - portable core.
 *
 * Targets AGI v2.x interpreters (King's Quest 1-3, Space Quest 1-2, ...) and
 * v3.x (King's Quest 4, ...). Written for small systems: no malloc, resources
 * are read in place from a read-only game bundle (see tools/pack_agi.py).
 *
 * This header is platform independent. A platform (see main_agi.c for the
 * Game & Watch port, agi_host.c for the PC test harness) implements the
 * agi_plat_* functions at the bottom.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define AGI_SCREEN_W   320
#define AGI_SCREEN_H   200
#define AGI_PIC_W      160
#define AGI_PIC_H      168
#define AGI_TEXT_COLS  40
#define AGI_TEXT_ROWS  25

#define AGI_MAX_OBJS   96         /* animated object slots (ego = 0)      */
#define AGI_MAX_ITEMS  256        /* inventory objects                    */
#define AGI_MAX_KEYS   96         /* set.key bindings                     */
#define AGI_MAX_MENUS  12
#define AGI_MAX_MITEMS 12
#define AGI_STR_COUNT  12
#define AGI_STR_LEN    40
#define AGI_SCRIPT_MAX 160        /* script (restore) log entries         */

#define AGI_AUDIO_RATE 48000

/* Interpreter cycle pacing. AGI's delay variable (v10) counts 1/20 s ticks:
 * "Normal" (v10 = 2) is 10 cycles per second, "Slow" (4) is 5. v10 = 0 means
 * "as fast as the machine allows"; use a fixed ~30 cycles per second there.
 * Tune these two if the game feels too fast or too slow on your taste. */
#define AGI_CYCLE_MS_PER_DELAY 50
#define AGI_CYCLE_MS_FAST      33

enum { AGI_LOGIC = 0, AGI_PIC = 1, AGI_VIEW = 2, AGI_SOUND = 3 };

/* Key codes: ascii is the ASCII value (0 if none), scan the DOS scan code. */
#define AGI_KEY_ENTER  13
#define AGI_KEY_ESC    27
#define AGI_KEY_BS     8
#define AGI_KEY_TAB    9
#define AGI_SC_UP      0x48
#define AGI_SC_DOWN    0x50
#define AGI_SC_LEFT    0x4B
#define AGI_SC_RIGHT   0x4D
#define AGI_SC_F1      0x3B       /* F1..F10 = 0x3B..0x44 */

/* Object flags */
enum {
    OF_DRAWN       = 0x0001,
    OF_IGNOREBLK   = 0x0002,
    OF_FIXEDPRI    = 0x0004,
    OF_IGNOREHOR   = 0x0008,
    OF_UPDATE      = 0x0010,
    OF_CYCLING     = 0x0020,
    OF_ANIMATED    = 0x0040,
    OF_MOTION      = 0x0080,
    OF_ONWATER     = 0x0100,
    OF_IGNOREOBJS  = 0x0200,
    OF_ONLAND      = 0x0800,
    OF_FIXLOOP     = 0x2000,
};

enum { MOT_NORMAL = 0, MOT_WANDER, MOT_FOLLOW, MOT_MOVEOBJ };
enum { CYC_NORMAL = 0, CYC_ENDLOOP, CYC_REVLOOP, CYC_REVCYCLE };

/* Standard AGI variables / flags */
enum {
    V_ROOM = 0, V_PREVROOM = 1, V_EGOEDGE = 2, V_SCORE = 3, V_OBJEDGEOBJ = 4,
    V_OBJEDGE = 5, V_EGODIR = 6, V_MAXSCORE = 7, V_FREEPAGES = 8,
    V_UNKWORD = 9, V_DELAY = 10, V_SEC = 11, V_MIN = 12, V_HOUR = 13,
    V_DAY = 14, V_JOY = 15, V_EGOVIEW = 16, V_ERRCODE = 17, V_ERRINFO = 18,
    V_KEY = 19, V_COMPUTER = 20, V_WINTIME = 21, V_SOUNDTYPE = 22,
    V_VOLUME = 23, V_MAXINPUT = 24, V_SELITEM = 25, V_MONITOR = 26,
};
enum {
    F_EGOWATER = 0, F_EGOHIDDEN = 1, F_CMDENTERED = 2, F_EGOSIGNAL = 3,
    F_SAIDOK = 4, F_NEWROOM = 5, F_RESTART = 6, F_NOSCRIPT = 7, F_JOYSENS = 8,
    F_SOUNDON = 9, F_TRACE = 10, F_FIRSTRUN = 11, F_RESTORED = 12,
    F_SELITEMS = 13, F_MENUS = 14, F_PRINTMODE = 15, F_AUTOSAVE = 16,
};

typedef struct {
    uint16_t flags;
    int16_t  x, y;              /* bottom-left of current cel */
    int16_t  old_x, old_y;
    uint8_t  view, loop, cel;
    uint8_t  nloops, ncels;
    int16_t  w, h;              /* size of current cel */
    uint8_t  priority;
    uint8_t  direction;
    uint8_t  motion, cycle;
    uint8_t  step_size, step_time, step_count;
    uint8_t  cycle_time, cycle_count;
    int16_t  mx, my;            /* move.obj target */
    uint8_t  m_step, m_oldstep, m_flag;
    uint8_t  f_step, f_flag, f_count;   /* follow.ego */
    uint8_t  wander_count;
    uint8_t  cyc_flag;          /* end.of.loop / reverse.loop flag */
    uint8_t  moved;
} AgiObj;

typedef struct {
    const uint8_t *code;
    uint16_t       code_len;
    uint8_t       *msgs;        /* decrypted message block (arena) */
    uint16_t       msgs_len;
    uint8_t        nmsg;
    bool           loaded;
} AgiLogic;

typedef struct { const uint8_t *data; uint16_t len; } AgiRes;

typedef struct {
    uint8_t  ascii, scan, ctrl;
} AgiKeyMap;

typedef struct {
    const char *text;
    uint8_t     ctrl;
    bool        enabled;
    uint8_t     mlogic, mmsg;
} AgiMenuItem;

typedef struct {
    const char *name;
    uint8_t     nitems;
    uint8_t     mlogic, mmsg;
    AgiMenuItem items[AGI_MAX_MITEMS];
} AgiMenu;

typedef struct { uint8_t type, a, b, c, d, e, f, g; } AgiScriptEnt;

typedef struct AgiState {
    /* ---- game data ---- */
    const uint8_t *bundle;
    size_t         bundle_len;
    uint16_t       ver;               /* e.g. 0x2917 */
    bool           v3;
    char           title[24];
    uint32_t       dir[4][256];       /* (vol<<20)|off, 0xFFFFFFFF = absent */
    const uint8_t *words;             /* WORDS.TOK */
    uint32_t       words_len;

    /* ---- interpreter state ---- */
    uint8_t  var[256];
    uint8_t  flag[256];
    char     str[AGI_STR_COUNT][AGI_STR_LEN + 1];
    uint8_t  ctrl[256];               /* controller fired this cycle */
    AgiKeyMap keymap[AGI_MAX_KEYS];
    int      nkeys;
    AgiMenu  menu[AGI_MAX_MENUS];
    int      nmenus;
    bool     menu_submitted;
    uint8_t  item_room[AGI_MAX_ITEMS];
    const char *item_name[AGI_MAX_ITEMS];
    int      nitems;
    uint8_t  max_anim;
    AgiObj   obj[AGI_MAX_OBJS];
    AgiLogic logic[256];
    bool     exit_logics;             /* new.room / quit unwinding */
    bool     quit;
    int      new_room_pending;

    /* ---- picture / views ---- */
    uint8_t  pic_vis[AGI_PIC_H * AGI_PIC_W];
    uint8_t  pic_pri[AGI_PIC_H * AGI_PIC_W];
    bool     pic_shown;
    int      horizon;
    bool     block_on;
    int      bx1, by1, bx2, by2;
    int      pic_row;                 /* first text row of the playfield */
    int      input_row, status_row;
    bool     status_on;
    bool     player_control;
    bool     accept_input;
    uint8_t  text_fg, text_bg;
    char     cursor_char;
    bool     text_mode;
    bool     gfx_dirty;

    /* ---- input ---- */
    char     in_buf[AGI_STR_LEN + 2];
    int      in_len;
    char     last_line[AGI_STR_LEN + 2];
    int      cycle_key;               /* any key seen this cycle */
    uint8_t  key_q[64][2];
    int      key_head, key_tail;
    uint8_t  joy_dir;                 /* held direction 0..8 (platform) */
    int      nwords;                  /* parsed input words */
    uint16_t word_num[24];
    char     word_txt[24][20];
    int      text_wanted;             /* 0 no, 1 prompt, 2 modal edit */
    int      modal;                   /* >0 while a modal wait is active */

    /* ---- misc ---- */
    uint32_t next_cycle_ms;
    uint32_t last_sec_ms;
    uint32_t rng;
    int      script_cnt;
    AgiScriptEnt script[AGI_SCRIPT_MAX];
    int      script_max;
    uint8_t  snd_flag;
    bool     snd_playing;
    int      shake_dx, shake_dy;
    int      logic_depth;
    int      cur_logic;
    char     game_id[8];
    bool     restart_req;
    bool     restore_req;
} AgiState;

extern AgiState agi_g;

/* The two canvases (320x200, one byte per pixel, EGA colour 0..15). */
extern uint8_t agi_canvas_gfx[AGI_SCREEN_W * AGI_SCREEN_H];
extern uint8_t agi_canvas_txt[AGI_SCREEN_W * AGI_SCREEN_H];
const uint8_t *agi_canvas(void);          /* canvas that should be shown now */
extern const uint16_t agi_palette565[16];

/* ---- core API ---- */
bool agi_open(const uint8_t *bundle, size_t len);   /* map a game bundle  */
void agi_init(void);                                /* (re)start the game */
void agi_cycle(void);                               /* one interpreter cycle */
void agi_key_push(uint8_t ascii, uint8_t scan);
bool agi_key_pop(uint8_t *ascii, uint8_t *scan);
size_t agi_state_save(uint8_t *buf, size_t cap);
bool   agi_state_load(const uint8_t *buf, size_t len);

/* ---- sound ---- */
void agi_snd_start(const uint8_t *data, size_t len, uint8_t flag_no);
void agi_snd_stop(void);
void agi_snd_render(int16_t *out, int n);          /* mono, AGI_AUDIO_RATE */
bool agi_snd_busy(void);

/* ---- helpers shared between core files ---- */
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint16_t rd16be(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

const uint8_t *agi_bundle_file(const char *name, uint32_t *size);
bool     agi_res_get(int type, int n, AgiRes *out);
void     agi_res_flush(void);                       /* free per-room resources */
uint8_t *agi_arena_alloc(size_t n);
bool     agi_logic_load(int n);
const char *agi_msg(int logic, int n);
int      agi_format(const char *src, char *dst, int cap);
int      agi_rand(int lo, int hi);

/* dictionary */
typedef struct { const uint8_t *p; char prev[32]; } AgiDictIter;
void agi_dict_begin(AgiDictIter *it);
bool agi_dict_next(AgiDictIter *it, char *word, uint16_t *num);
void agi_parse_line(const char *text);

/* picture */
void agi_pic_draw(int n, bool clear);
void agi_pic_clear(void);

/* views */
typedef struct { const uint8_t *rle; int w, h; uint8_t trans; bool mirror; } AgiCel;
bool agi_view_cel(int view, int loop, int cel, AgiCel *c);
int  agi_view_nloops(int view);
int  agi_view_ncels(int view, int loop);
const char *agi_view_desc(int view);
void agi_obj_setcel(AgiObj *o);
void agi_gfx_compose(void);
void agi_gfx_add_to_pic(int view, int loop, int cel, int x, int y, int pri, int margin);
int  agi_prio_from_y(int y);
void agi_draw_cel_canvas(uint8_t *cv, const AgiCel *c, int cx, int cy);
extern bool agi_box_enter;

/* text / windows / menus */
uint8_t *agi_cv(void);
void agi_put_char(uint8_t *cv, int col, int row, int ch, int fg, int bg);
void agi_put_text(uint8_t *cv, int col, int row, const char *s, int fg, int bg);
void agi_fill_rect(uint8_t *cv, int x, int y, int w, int h, int color);
void agi_clear_rows(int r0, int r1, int color);
void agi_ovl_set(int row, int col, const char *s, int fg, int bg);   /* text kept on top of the picture */
void agi_ovl_clear(int r0, int r1);
void agi_message_box(const char *text, int row, int col, int width);
void agi_status_draw(void);
void agi_input_draw(void);
void agi_menu_input(void);
void agi_inventory(void);
void agi_show_obj(int view);
void agi_get_line(const char *prompt, char *buf, int maxlen, int row, int col, bool digits);
void agi_wait_key(uint8_t *ascii, uint8_t *scan);
bool agi_wait_enter_esc(void);          /* true = Enter, false = Esc */
void agi_set_text_mode(bool on);
void agi_show_pri_screen(void);
void agi_shake(int n);

/* ---- logic ---- */
int  agi_run_logic(int n);
void agi_new_room(int n);
void agi_update_objects(void);
void agi_reset_game(bool keep_ui);
int  agi_script_log(int type, int a, int b, int c, int d, int e, int f);
enum { SC_LOGIC = 1, SC_VIEW, SC_PIC, SC_SOUND, SC_DRAWPIC, SC_OVERLAY, SC_ADDPIC };

/* ---- platform interface (implemented by the port) ---- */
uint32_t agi_plat_millis(void);
void     agi_plat_frame(void);          /* poll input, mix audio, present, pace */
const uint8_t *agi_plat_font(void);     /* 128 glyphs x 8 bytes, bit0 = left  */
bool     agi_plat_save(const uint8_t *data, size_t len);
size_t   agi_plat_load(uint8_t *data, size_t cap);
void     agi_plat_quit(void);
void     agi_plat_log(const char *s);
