/*
 * Game & Watch port of the Sierra AGI interpreter.
 *
 * Controls (game):
 *   D-pad    walk (hold)           A      open the text keyboard / confirm
 *   B        ESC (AGI menu)        START  TAB (inventory)
 *   SELECT   F3 (repeat last command)
 * Controls (keyboard):
 *   D-pad    move                  A      type key
 *   B        backspace             START  ENTER (submit)
 *   SELECT   close keyboard
 * "WORDS" on the keyboard opens a picker built from the game's own
 * vocabulary (WORDS.TOK), so commands can be entered without typing.
 */
#include <odroid_system.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>

#include "main.h"
#include "gw_lcd.h"
#include "gw_linker.h"
#include "gw_buttons.h"
#include "appid.h"
#include "stm32h7xx_hal.h"
#include "common.h"
#include "rom_manager.h"

#include "agi.h"
#include "main_agi.h"

#ifdef GW_LCD_MODE_LUT8
#error "The AGI core only supports the RGB565 framebuffer"
#endif

/* 8x8 font shared with the retro-go overlay (bit 0 = leftmost pixel) */
extern const char font8x8_basic[128][8];

#define SAVE_MAGIC   0x56534741u      /* "AGSV" */
#define SAVE_MAX     (16 * 1024)
#define SCREEN_Y     20               /* 200 lines centred on a 240 line LCD */

static odroid_gamepad_state_t joystick;
static uint8_t save_buf[SAVE_MAX];

/* ------------------------------------------------------------------ */
/* platform services                                                   */
/* ------------------------------------------------------------------ */
uint32_t agi_plat_millis(void) { return HAL_GetTick(); }
const uint8_t *agi_plat_font(void) { return (const uint8_t *)font8x8_basic; }
void agi_plat_log(const char *s) { (void)s; }
void agi_plat_quit(void) { odroid_system_switch_app(0); }

bool agi_plat_save(const uint8_t *data, size_t len)
{
    if (len + 8 > SAVE_MAX || !ACTIVE_FILE) return false;
    memset(save_buf, 0xFF, 8);
    memcpy(save_buf, &(uint32_t){ SAVE_MAGIC }, 4);
    memcpy(save_buf + 4, &(uint32_t){ (uint32_t)len }, 4);
    memcpy(save_buf + 8, data, len);
    store_save(ACTIVE_FILE->save_address, save_buf, (len + 8 + 3) & ~3u);
    return true;
}

size_t agi_plat_load(uint8_t *data, size_t cap)
{
    if (!ACTIVE_FILE) return 0;
    const uint8_t *p = ACTIVE_FILE->save_address;
    uint32_t magic, len;
    memcpy(&magic, p, 4);
    memcpy(&len, p + 4, 4);
    if (magic != SAVE_MAGIC || len == 0 || len > cap || len + 8 > SAVE_MAX) return 0;
    memcpy(data, p + 8, len);
    return len;
}

/* retro-go quick save / load (PAUSE+B / PAUSE+A, or the in-game menu) */
static bool agi_SaveState(char *pathName)
{
    static uint8_t tmp[8192];
    (void)pathName;
    if (agi_g.logic_depth != 0) return false;        /* only at a clean cycle boundary */
    size_t n = agi_state_save(tmp, sizeof tmp);
    return n && agi_plat_save(tmp, n);
}

static bool agi_LoadState(char *pathName)
{
    static uint8_t tmp[8192];
    (void)pathName;
    if (agi_g.logic_depth != 0) return false;
    size_t n = agi_plat_load(tmp, sizeof tmp);
    if (!n || !agi_state_load(tmp, n)) return false;
    agi_g.flag[F_RESTORED] = 1;
    return true;
}

/* ------------------------------------------------------------------ */
/* framebuffer drawing                                                 */
/* ------------------------------------------------------------------ */
#define C_PANEL   0x2104
#define C_KEY     0x4A49
#define C_KEYSP   0x0A2F
#define C_SEL     0xFFE0
#define C_TEXT    0xFFFF
#define C_BLACK   0x0000
#define C_HINT    0xB596

static void fb_fill(uint16_t *fb, int x, int y, int w, int h, uint16_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (x + w > GW_LCD_WIDTH) w = GW_LCD_WIDTH - x;
    if (y < 0) { h += y; y = 0; }
    if (y + h > GW_LCD_HEIGHT) h = GW_LCD_HEIGHT - y;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) fb[(y + j) * GW_LCD_WIDTH + x + i] = c;
}

static void fb_text(uint16_t *fb, int x, int y, const char *s, uint16_t fg, uint16_t bg, bool opaque)
{
    for (; *s; s++, x += 8) {
        const char *g = font8x8_basic[*s & 0x7F];
        for (int r = 0; r < 8; r++)
            for (int c = 0; c < 8; c++) {
                if (x + c < 0 || x + c >= GW_LCD_WIDTH || y + r < 0 || y + r >= GW_LCD_HEIGHT) continue;
                if ((g[r] >> c) & 1) fb[(y + r) * GW_LCD_WIDTH + x + c] = fg;
                else if (opaque) fb[(y + r) * GW_LCD_WIDTH + x + c] = bg;
            }
    }
}

static void blit_game(uint16_t *fb)
{
    const uint8_t *cv = agi_canvas();
    uint16_t pal[16];
    memcpy(pal, agi_palette565, sizeof pal);
    int dx = agi_g.shake_dx, oy = SCREEN_Y + agi_g.shake_dy;

    /* black borders above and below the 320x200 picture */
    memset(fb, 0, (size_t)SCREEN_Y * GW_LCD_WIDTH * 2);
    memset(fb + (size_t)(SCREEN_Y + AGI_SCREEN_H) * GW_LCD_WIDTH, 0,
           (size_t)(GW_LCD_HEIGHT - SCREEN_Y - AGI_SCREEN_H) * GW_LCD_WIDTH * 2);

    for (int y = 0; y < AGI_SCREEN_H; y++) {
        int dy = oy + y;
        if (dy < 0 || dy >= GW_LCD_HEIGHT) continue;
        uint16_t *d = &fb[dy * GW_LCD_WIDTH];
        const uint8_t *s = &cv[y * AGI_SCREEN_W];
        if (dx == 0) {
            for (int x = 0; x < AGI_SCREEN_W; x++) d[x] = pal[s[x] & 15];
        } else {
            for (int x = 0; x < AGI_SCREEN_W; x++) {
                int sx = x - dx;
                d[x] = (sx >= 0 && sx < AGI_SCREEN_W) ? pal[s[sx] & 15] : 0;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* on-screen keyboard + word picker                                    */
/* ------------------------------------------------------------------ */
enum { K_BS = -1, K_WORDS = -2, K_CLOSE = -3 };
typedef struct { const char *label; int code; uint8_t w; } Key;

static const Key row0[] = { {"1",'1',1},{"2",'2',1},{"3",'3',1},{"4",'4',1},{"5",'5',1},{"6",'6',1},{"7",'7',1},{"8",'8',1},{"9",'9',1},{"0",'0',1},{"BS",K_BS,1} };
static const Key row1[] = { {"q",'q',1},{"w",'w',1},{"e",'e',1},{"r",'r',1},{"t",'t',1},{"y",'y',1},{"u",'u',1},{"i",'i',1},{"o",'o',1},{"p",'p',1},{"'",'\'',1} };
static const Key row2[] = { {"a",'a',1},{"s",'s',1},{"d",'d',1},{"f",'f',1},{"g",'g',1},{"h",'h',1},{"j",'j',1},{"k",'k',1},{"l",'l',1},{",",',',1},{".",'.',1} };
static const Key row3[] = { {"z",'z',1},{"x",'x',1},{"c",'c',1},{"v",'v',1},{"b",'b',1},{"n",'n',1},{"m",'m',1},{"-",'-',1},{"=",'=',1},{"?",'?',1},{"!",'!',1} };
static const Key row4[] = { {"SPACE",' ',4},{"WORDS",K_WORDS,2},{"ENTER",13,3},{"CLOSE",K_CLOSE,2} };
static const struct { const Key *k; int n; } rows[5] = {
    { row0, 11 }, { row1, 11 }, { row2, 11 }, { row3, 11 }, { row4, 4 },
};

#define KEY_W 28
#define KEY_H 14
#define PANEL_Y 150

static struct {
    bool open;
    int row, idx;           /* cursor in the key grid */
    int mode;               /* 0 keys, 1 letters, 2 words */
    int letter;             /* 0..25 cursor in letter grid */
    int sel;                /* selected word */
    int nwords;
    char words[160][16];
} kb;

static int key_col(int row, int idx)
{
    int c = 0;
    for (int i = 0; i < idx; i++) c += rows[row].k[i].w;
    return c;
}

static int key_at_col(int row, int col)
{
    int c = 0;
    for (int i = 0; i < rows[row].n; i++) {
        if (col < c + rows[row].k[i].w) return i;
        c += rows[row].k[i].w;
    }
    return rows[row].n - 1;
}

static void type_char(int ch) { agi_key_push((uint8_t)ch, 0); }

static void picker_collect(int letter)
{
    AgiDictIter it;
    char w[32];
    uint16_t num;
    kb.nwords = 0;
    agi_dict_begin(&it);
    while (agi_dict_next(&it, w, &num) && kb.nwords < 160) {
        if (num < 2 || w[0] != 'a' + letter) continue;
        bool dup = false;
        for (int i = 0; i < kb.nwords; i++)
            if (strncmp(kb.words[i], w, 15) == 0) { dup = true; break; }
        if (dup) continue;
        strncpy(kb.words[kb.nwords], w, 15);
        kb.words[kb.nwords][15] = 0;
        kb.nwords++;
    }
    kb.sel = 0;
}

static void kb_open(void)
{
    kb.open = true;
    kb.mode = 0;
    kb.row = 1; kb.idx = 0;
}

static void kb_draw(uint16_t *fb)
{
    fb_fill(fb, 0, PANEL_Y, GW_LCD_WIDTH, GW_LCD_HEIGHT - PANEL_Y, C_PANEL);
    char line[48];
    snprintf(line, sizeof line, ">%.36s_", agi_g.in_buf);
    fb_text(fb, 6, PANEL_Y + 3, line, C_TEXT, C_PANEL, false);

    if (kb.mode == 0) {
        for (int r = 0; r < 5; r++) {
            int c = 0;
            for (int i = 0; i < rows[r].n; i++) {
                const Key *k = &rows[r].k[i];
                int x = 6 + c * KEY_W, y = PANEL_Y + 14 + r * (KEY_H + 1);
                bool sel = (r == kb.row && i == kb.idx);
                uint16_t bg = sel ? C_SEL : (k->code < 0 || k->w > 1 ? C_KEYSP : C_KEY);
                fb_fill(fb, x, y, k->w * KEY_W - 2, KEY_H, bg);
                int tw = (int)strlen(k->label) * 8;
                fb_text(fb, x + (k->w * KEY_W - 2 - tw) / 2, y + 3, k->label, sel ? C_BLACK : C_TEXT, bg, false);
                c += k->w;
            }
        }
    } else if (kb.mode == 1) {
        fb_text(fb, 6, PANEL_Y + 14, "Pick the first letter of a word:", C_HINT, C_PANEL, false);
        for (int i = 0; i < 26; i++) {
            int x = 6 + (i % 13) * 24, y = PANEL_Y + 28 + (i / 13) * 22;
            bool sel = i == kb.letter;
            fb_fill(fb, x, y, 22, 20, sel ? C_SEL : C_KEY);
            char s[2] = { (char)('A' + i), 0 };
            fb_text(fb, x + 7, y + 6, s, sel ? C_BLACK : C_TEXT, C_KEY, false);
        }
        fb_text(fb, 6, PANEL_Y + 76, "A=choose  B=back", C_HINT, C_PANEL, false);
    } else {
        int page = kb.sel / 10, base = page * 10;
        for (int i = 0; i < 10 && base + i < kb.nwords; i++) {
            int x = 6 + (i / 5) * 154, y = PANEL_Y + 14 + (i % 5) * 15;
            bool sel = base + i == kb.sel;
            fb_fill(fb, x, y, 150, 14, sel ? C_SEL : C_KEY);
            fb_text(fb, x + 3, y + 3, kb.words[base + i], sel ? C_BLACK : C_TEXT, C_KEY, false);
        }
        if (kb.nwords == 0) fb_text(fb, 6, PANEL_Y + 20, "(no words)", C_HINT, C_PANEL, false);
        snprintf(line, sizeof line, "%d/%d  A=add word  B=back", kb.sel + 1, kb.nwords);
        fb_text(fb, 6, PANEL_Y + 14 + 5 * 15, line, C_HINT, C_PANEL, false);
    }
}

/* ------------------------------------------------------------------ */
/* input mapping                                                       */
/* ------------------------------------------------------------------ */
static bool held[ODROID_INPUT_MAX];
static uint32_t rep_at[ODROID_INPUT_MAX];

static bool edge(int b)
{
    bool now = joystick.values[b] != 0;
    bool e = now && !held[b];
    return e;
}

static bool nav(int b, uint32_t t)
{
    bool now = joystick.values[b] != 0;
    if (!now) return false;
    if (!held[b]) { rep_at[b] = t + 350; return true; }
    if ((int32_t)(t - rep_at[b]) >= 0) { rep_at[b] = t + 90; return true; }
    return false;
}

static void kb_input(uint32_t t)
{
    bool l = nav(ODROID_INPUT_LEFT, t), r = nav(ODROID_INPUT_RIGHT, t);
    bool u = nav(ODROID_INPUT_UP, t), d = nav(ODROID_INPUT_DOWN, t);

    if (kb.mode == 0) {
        int col = key_col(kb.row, kb.idx);
        if (l) kb.idx = (kb.idx + rows[kb.row].n - 1) % rows[kb.row].n;
        if (r) kb.idx = (kb.idx + 1) % rows[kb.row].n;
        if (u) { kb.row = (kb.row + 4) % 5; kb.idx = key_at_col(kb.row, col); }
        if (d) { kb.row = (kb.row + 1) % 5; kb.idx = key_at_col(kb.row, col); }
        if (edge(ODROID_INPUT_A)) {
            int code = rows[kb.row].k[kb.idx].code;
            if (code == K_WORDS) { kb.mode = 1; }
            else if (code == K_CLOSE) kb.open = false;
            else if (code == K_BS) type_char(AGI_KEY_BS);
            else if (code == 13) { type_char(13); kb.open = false; }
            else type_char(code);
        }
        if (edge(ODROID_INPUT_B)) type_char(AGI_KEY_BS);
        if (edge(ODROID_INPUT_START)) { type_char(13); kb.open = false; }
        if (edge(ODROID_INPUT_SELECT)) kb.open = false;
    } else if (kb.mode == 1) {
        if (l) kb.letter = (kb.letter + 25) % 26;
        if (r) kb.letter = (kb.letter + 1) % 26;
        if (u) kb.letter = (kb.letter + 13) % 26;
        if (d) kb.letter = (kb.letter + 13) % 26;
        if (edge(ODROID_INPUT_A)) { picker_collect(kb.letter); kb.mode = 2; }
        if (edge(ODROID_INPUT_B) || edge(ODROID_INPUT_SELECT)) kb.mode = 0;
        if (edge(ODROID_INPUT_START)) { type_char(13); kb.open = false; }
    } else {
        if (kb.nwords) {
            if (u || l) kb.sel = (kb.sel + kb.nwords - 1) % kb.nwords;
            if (d || r) kb.sel = (kb.sel + 1) % kb.nwords;
        }
        if (edge(ODROID_INPUT_A) && kb.nwords) {
            for (const char *p = kb.words[kb.sel]; *p; p++) type_char(*p);
            type_char(' ');
            kb.mode = 0;
        }
        if (edge(ODROID_INPUT_B) || edge(ODROID_INPUT_SELECT)) kb.mode = 1;
        if (edge(ODROID_INPUT_START)) { type_char(13); kb.open = false; kb.mode = 0; }
    }
}

static void game_input(uint32_t t)
{
    /* held direction -> ego movement */
    int dx = joystick.values[ODROID_INPUT_RIGHT] - joystick.values[ODROID_INPUT_LEFT];
    int dy = joystick.values[ODROID_INPUT_DOWN] - joystick.values[ODROID_INPUT_UP];
    static const uint8_t dir_tbl[3][3] = { /* [dy+1][dx+1] */
        { 8, 1, 2 },
        { 7, 0, 3 },
        { 6, 5, 4 },
    };
    agi_g.joy_dir = dir_tbl[dy + 1][dx + 1];

    /* discrete arrow keys for menus / inventory / windows */
    if (agi_g.modal) {
        if (nav(ODROID_INPUT_UP, t))    agi_key_push(0, AGI_SC_UP);
        if (nav(ODROID_INPUT_DOWN, t))  agi_key_push(0, AGI_SC_DOWN);
        if (nav(ODROID_INPUT_LEFT, t))  agi_key_push(0, AGI_SC_LEFT);
        if (nav(ODROID_INPUT_RIGHT, t)) agi_key_push(0, AGI_SC_RIGHT);
    }

    if (edge(ODROID_INPUT_A)) {
        if (!agi_g.modal && agi_g.text_wanted) kb_open();
        else agi_key_push(AGI_KEY_ENTER, 0);
    }
    if (edge(ODROID_INPUT_B))      agi_key_push(AGI_KEY_ESC, 0);
    if (edge(ODROID_INPUT_START))  agi_key_push(AGI_KEY_TAB, 0);
    if (edge(ODROID_INPUT_SELECT)) agi_key_push(0, 0x3D);          /* F3 */
}

static void map_input(void)
{
    uint32_t t = HAL_GetTick();

    /* typed prompts (get.string / get.num) always get the keyboard */
    static bool auto_opened;
    if (agi_g.text_wanted == 2 && !auto_opened) { kb_open(); auto_opened = true; }
    if (agi_g.text_wanted != 2) auto_opened = false;
    if (!agi_g.text_wanted) kb.open = false;

    if (kb.open) {
        agi_g.joy_dir = 0;
        kb_input(t);
    } else {
        game_input(t);
    }
    for (int b = 0; b < ODROID_INPUT_MAX; b++) held[b] = joystick.values[b] != 0;
}

/* ------------------------------------------------------------------ */
/* audio / frame pacing                                                */
/* ------------------------------------------------------------------ */
static void audio_submit(void)
{
    static int16_t tmp[AUDIO_BUFFER_LENGTH];
    uint8_t volume = odroid_audio_volume_get();
    int32_t factor = volume_tbl[volume];
    size_t offset = (dma_state == DMA_TRANSFER_STATE_HF) ? 0 : AUDIO_BUFFER_LENGTH;

    agi_snd_render(tmp, AUDIO_BUFFER_LENGTH);
    if (audio_mute || volume == ODROID_AUDIO_VOLUME_MIN) {
        for (int i = 0; i < AUDIO_BUFFER_LENGTH; i++) audiobuffer_dma[i + offset] = 0;
    } else {
        for (int i = 0; i < AUDIO_BUFFER_LENGTH; i++)
            audiobuffer_dma[i + offset] = (int16_t)((tmp[i] * factor) >> 8);
    }
}

void agi_plat_frame(void)
{
    wdog_refresh();

    odroid_input_read_gamepad(&joystick);
    odroid_dialog_choice_t options[] = { ODROID_DIALOG_CHOICE_LAST };
    common_emu_input_loop(&joystick, options);
    bool drawFrame = common_emu_frame_loop();

    map_input();

    if (!is_lcd_swap_pending() && drawFrame) {
        uint16_t *fb = lcd_get_active_buffer();
        blit_game(fb);
        if (kb.open) kb_draw(fb);
        common_ingame_overlay();
        lcd_swap();
    }

    if (drawFrame) audio_submit();

    if (!common_emu_state.skip_frames) {
        for (uint8_t p = 0; p < common_emu_state.pause_frames + 1; p++) {
            static dma_transfer_state_t last_dma_state = DMA_TRANSFER_STATE_HF;
            while (dma_state == last_dma_state) cpumon_sleep();
            last_dma_state = dma_state;
        }
    }
}

/* ------------------------------------------------------------------ */
/* entry point                                                         */
/* ------------------------------------------------------------------ */
int app_main_agi(uint8_t load_state)
{
    odroid_system_init(APPID_AGI, AGI_AUDIO_RATE);
    odroid_system_emu_init(&agi_LoadState, &agi_SaveState, NULL);
    common_emu_state.frame_time_10us = 2000;           /* 50 Hz frame/audio pacing */

    memset(framebuffer1, 0, sizeof framebuffer1);
    memset(framebuffer2, 0, sizeof framebuffer2);

    if (!agi_open(ROM_DATA, ROM_DATA_LENGTH)) {
        printf("AGI: invalid game bundle\n");
        odroid_system_switch_app(0);
    }

    memset(audiobuffer_dma, 0, sizeof(audiobuffer_dma));
    HAL_SAI_Transmit_DMA(&hsai_BlockA1, (uint8_t *)audiobuffer_dma, AUDIO_BUFFER_LENGTH * 2);

    agi_init();
    if (load_state) agi_LoadState(NULL);

    while (!agi_g.quit) agi_cycle();

    odroid_system_switch_app(0);
    return 0;
}
