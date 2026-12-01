/*
 * Headless PC test harness for the AGI core.
 *
 *   agi_host game.agi script.txt
 *
 * Script commands (one per line, '#' comments):
 *   cycles N        run N interpreter cycles
 *   key A [S]       push a key (ascii, scancode)
 *   type TEXT       type TEXT and press Enter
 *   enter | esc | tab
 *   dir D           hold joystick direction 0..8
 *   shot FILE.ppm   write the current screen
 *   var N | flag N  print a variable / flag
 *   setvar N V      poke a variable
 *   save FILE | load FILE
 *   audio FILE.raw  record following audio (s16le mono) until 'audio off'
 *   until_room R N  run up to N cycles until v0 == R
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agi.h"
#include "bitmaps/font_basic.h"

static uint32_t now_ms;
static FILE *audio_out;
static int g_dirhold;
static struct { long at; int a, s; char shot[128]; } sched[64];
static int nsched;
static long g_frame;
static int g_fuzz;
static unsigned fz = 12345;
static unsigned frnd(void) { fz = fz * 1103515245u + 12345u; return (fz >> 16) & 0x7fff; }
static void shot(const char *fn);

uint32_t agi_plat_millis(void) { return now_ms; }
const uint8_t *agi_plat_font(void) { return (const uint8_t *)font8x8_basic; }
void agi_plat_log(const char *s) { fprintf(stderr, "[msg] %s\n", s); }
void agi_plat_quit(void) { agi_g.quit = true; }

void agi_plat_frame(void)
{
    static int16_t buf[AGI_AUDIO_RATE / 50];
    now_ms += 20;
    g_frame++;
    for (int i = 0; i < nsched; i++)
        if (sched[i].at >= 0 && sched[i].at <= g_frame) {
            if (sched[i].shot[0]) shot(sched[i].shot); else agi_key_push((uint8_t)sched[i].a, (uint8_t)sched[i].s);
            sched[i].at = -1;
        }
    static long nframes; if (++nframes > 400000) { fprintf(stderr, "frame limit hit (stuck in modal wait?)\n"); exit(2); }
    agi_snd_render(buf, AGI_AUDIO_RATE / 50);
    if (audio_out) fwrite(buf, 2, AGI_AUDIO_RATE / 50, audio_out);
    agi_g.joy_dir = (uint8_t)g_dirhold;
    if (g_fuzz) {
        if (agi_g.modal && frnd() % 6 == 0) {
            unsigned r = frnd() % 10;
            if (r < 6) agi_key_push(13, 0);
            else if (r < 7) agi_key_push(27, 0);
            else if (r == 7) agi_key_push(0, AGI_SC_DOWN);
            else if (r == 8) agi_key_push(0, AGI_SC_RIGHT);
            else agi_key_push(0, AGI_SC_UP);
        }
        if (!agi_g.modal && frnd() % 40 == 0) g_dirhold = frnd() % 9;
        if (!agi_g.modal && frnd() % 90 == 0) {
            static const char *w[] = { "look", "get", "open", "north", "look at tree", "get carrot", "swim", "climb", "inventory",
                "open door", "jump", "xyzzy", "look at moat", "get dagger", "talk to gnome", "eat", "push rock", "ride goat" };
            const char *s = w[frnd() % (sizeof w / sizeof *w)];
            for (; *s; s++) agi_key_push((uint8_t)*s, 0);
            agi_key_push(13, 0);
        }
        if (!agi_g.modal && frnd() % 150 == 0) { int c = frnd() % 6; agi_key_push(c == 0 ? 9 : c == 1 ? 27 : c == 2 ? 0 : 32, c == 2 ? 0x3D : 0); }
    }
}

static char save_path[256] = "/tmp/agi_save.bin";
bool agi_plat_save(const uint8_t *d, size_t n)
{
    FILE *f = fopen(save_path, "wb");
    if (!f) return false;
    fwrite(d, 1, n, f);
    fclose(f);
    return true;
}
size_t agi_plat_load(uint8_t *d, size_t cap)
{
    FILE *f = fopen(save_path, "rb");
    if (!f) return 0;
    size_t n = fread(d, 1, cap, f);
    fclose(f);
    return n;
}

static void shot(const char *fn)
{
    const uint8_t *cv = agi_canvas();
    FILE *f = fopen(fn, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", AGI_SCREEN_W, AGI_SCREEN_H);
    for (int i = 0; i < AGI_SCREEN_W * AGI_SCREEN_H; i++) {
        uint16_t c = agi_palette565[cv[i] & 15];
        uint8_t px[3] = { (uint8_t)(((c >> 11) & 31) * 255 / 31), (uint8_t)(((c >> 5) & 63) * 255 / 63),
                          (uint8_t)((c & 31) * 255 / 31) };
        fwrite(px, 1, 3, f);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s game.agi script\n", argv[0]); return 1; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *bundle = malloc((size_t)sz);
    if (fread(bundle, 1, (size_t)sz, f) != (size_t)sz) return 1;
    fclose(f);
    if (!agi_open(bundle, (size_t)sz)) { fprintf(stderr, "bad bundle\n"); return 1; }
    agi_init();
    fprintf(stderr, "AGI %x %s\n", agi_g.ver, agi_g.title);

    FILE *sc = fopen(argv[2], "r");
    if (!sc) { perror(argv[2]); return 1; }
    char line[512];
    while (fgets(line, sizeof line, sc)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        char *arg = strchr(line, ' ');
        if (arg) *arg++ = 0;
        if (!strcmp(line, "cycles")) {
            int n = atoi(arg);
            for (int i = 0; i < n && !agi_g.quit; i++) {
                agi_cycle();
                if (getenv("WATCHFLAGS")) {            /* debug: report changes of interesting flags */
                    static uint8_t prev[256]; static int first = 1;
                    for (int f = 0; f < 256; f++)
                        if (!first && agi_g.flag[f] != prev[f] && (f < 30 || f == 63))
                            printf("cycle %d: f%d %d->%d  (room %d, ego %d,%d dir %d)\n", i, f, prev[f], agi_g.flag[f], agi_g.var[0], agi_g.obj[0].x, agi_g.obj[0].y, agi_g.obj[0].direction);
                    memcpy(prev, agi_g.flag, 256); first = 0;
                }
            }
        } else if (!strcmp(line, "until_room")) {
            int r, n;
            sscanf(arg, "%d %d", &r, &n);
            for (int i = 0; i < n && agi_g.var[0] != r && !agi_g.quit; i++) agi_cycle();
        } else if (!strcmp(line, "fuzz")) {
            sscanf(arg, "%d %u", &g_fuzz, &fz);
        } else if (!strcmp(line, "delayed")) {   /* delayed ASCII FRAMES [SCAN] */
            int a, d, s = 0;
            sscanf(arg, "%d %d %d", &a, &d, &s);
            if (nsched < 64) { sched[nsched].at = g_frame + d; sched[nsched].a = a; sched[nsched].s = s; sched[nsched].shot[0] = 0; nsched++; }
        } else if (!strcmp(line, "delayed_shot")) {   /* delayed_shot FRAMES FILE */
            int d; char fn[128];
            sscanf(arg, "%d %127s", &d, fn);
            if (nsched < 64) { sched[nsched].at = g_frame + d; sched[nsched].shot[0] = 1; strcpy(sched[nsched].shot, fn); nsched++; }
        } else if (!strcmp(line, "pri")) {
            FILE *o = fopen(arg, "wb");
            fprintf(o, "P6\n160 168\n255\n");
            for (int i = 0; i < 160 * 168; i++) {
                uint16_t c = agi_palette565[agi_g.pic_pri[i] & 15];
                uint8_t px[3] = { (uint8_t)(((c >> 11) & 31) * 255 / 31), (uint8_t)(((c >> 5) & 63) * 255 / 63), (uint8_t)((c & 31) * 255 / 31) };
                fwrite(px, 1, 3, o);
            }
            fclose(o);
        } else if (!strcmp(line, "key")) {
            int a = 0, s = 0;
            sscanf(arg, "%d %d", &a, &s);
            agi_key_push((uint8_t)a, (uint8_t)s);
        } else if (!strcmp(line, "type")) {
            for (char *p = arg; *p; p++) agi_key_push((uint8_t)*p, 0);
            agi_key_push(13, 0);
        } else if (!strcmp(line, "enter")) agi_key_push(13, 0);
        else if (!strcmp(line, "esc")) agi_key_push(27, 0);
        else if (!strcmp(line, "tab")) agi_key_push(9, 0);
        else if (!strcmp(line, "dir")) g_dirhold = atoi(arg);
        else if (!strcmp(line, "time")) printf("t = %u ms\n", now_ms);
        else if (!strcmp(line, "shot")) shot(arg);
        else if (!strcmp(line, "var")) printf("v%d = %d\n", atoi(arg), agi_g.var[atoi(arg) & 255]);
        else if (!strcmp(line, "flag")) printf("f%d = %d\n", atoi(arg), agi_g.flag[atoi(arg) & 255]);
        else if (!strcmp(line, "setvar")) { int n, v; sscanf(arg, "%d %d", &n, &v); agi_g.var[n & 255] = (uint8_t)v; }
        else if (!strcmp(line, "setflag")) { int n, v; sscanf(arg, "%d %d", &n, &v); agi_g.flag[n & 255] = (uint8_t)v; }
        else if (!strcmp(line, "obj")) {
            int n = atoi(arg);
            AgiObj *o = &agi_g.obj[n];
            printf("obj%d flags=%04x pos=%d,%d view=%d loop=%d cel=%d dir=%d mot=%d step=%d pri=%d wh=%dx%d\n", n,
                   o->flags, o->x, o->y, o->view, o->loop, o->cel, o->direction, o->motion, o->step_size, o->priority, o->w, o->h);
        } else if (!strcmp(line, "save")) { snprintf(save_path, sizeof save_path, "%s", arg); agi_plat_save(NULL, 0); }
        else if (!strcmp(line, "audio")) {
            if (audio_out) { fclose(audio_out); audio_out = NULL; }
            if (strcmp(arg, "off")) audio_out = fopen(arg, "wb");
        } else if (!strcmp(line, "snapshot")) {
            static uint8_t sb[8192];
            size_t n = agi_state_save(sb, sizeof sb);
            FILE *o = fopen(arg, "wb"); fwrite(sb, 1, n, o); fclose(o);
            printf("state %zu bytes\n", n);
        } else if (!strcmp(line, "restore")) {
            static uint8_t sb[8192];
            FILE *o = fopen(arg, "rb"); size_t n = fread(sb, 1, sizeof sb, o); fclose(o);
            printf("restore %s\n", agi_state_load(sb, n) ? "ok" : "FAILED");
        } else fprintf(stderr, "unknown script cmd: %s\n", line);
    }
    return 0;
}
