/*
 * AGI sound: 4-voice (3 square + noise) SN76496 style music resources,
 * rendered as 16-bit mono PCM. Durations are in 1/60 s ticks.
 */
#include <string.h>
#include "agi.h"

typedef struct {
    const uint8_t *p, *end;
    int      ticks_left;
    int      div;          /* 10 bit divider */
    int      att;          /* 0..15 (15 = off) */
    uint32_t phase, step;
    bool     active;
} Voice;

static struct {
    Voice    v[4];
    bool     playing;
    uint8_t  flag;
    int      tick_cnt;     /* samples until next 1/60 tick */
    uint16_t lfsr;
    uint32_t nphase, nstep;
    int      noise_out;
} S;

static int16_t gain[16];
static bool gain_init;

static void init_gain(void)
{
    /* -2 dB per step, 0 = full */
    static const uint16_t g[16] = { 2000, 1589, 1262, 1002, 796, 632, 502, 398, 316, 251, 199, 158, 125, 100, 79, 0 };
    for (int i = 0; i < 16; i++) gain[i] = (int16_t)g[i];
    gain_init = true;
}

static void voice_load(Voice *v)
{
    if (v->p + 5 > v->end) { v->active = false; return; }
    int dur = rd16(v->p);
    if (dur == 0xFFFF) { v->active = false; return; }
    v->ticks_left = dur;
    v->div = ((v->p[2] & 0x3F) << 4) | (v->p[3] & 0x0F);
    v->att = v->p[4] & 0x0F;
    v->p += 5;
}

static void set_steps(int vi)
{
    Voice *v = &S.v[vi];
    if (vi < 3) {
        v->step = v->div ? (uint32_t)(((uint64_t)(111860u / (uint32_t)v->div) << 32) / AGI_AUDIO_RATE) : 0;
    }
}

void agi_snd_stop(void)
{
    bool was = S.playing;
    S.playing = false;
    memset(S.v, 0, sizeof S.v);
    if (was) agi_g.flag[S.flag] = 1;
    agi_g.snd_playing = false;
}

bool agi_snd_busy(void) { return S.playing; }

void agi_snd_start(const uint8_t *data, size_t len, uint8_t flag_no)
{
    if (!gain_init) init_gain();
    agi_snd_stop();
    if (len < 8) { agi_g.flag[flag_no] = 1; return; }
    S.flag = flag_no;
    S.lfsr = 0x4000;
    for (int i = 0; i < 4; i++) {
        Voice *v = &S.v[i];
        int off = rd16(data + 2 * i);
        v->p = data + off;
        v->end = data + len;
        v->active = off < (int)len;
        v->phase = 0;
        if (v->active) { voice_load(v); }
        if (v->active) set_steps(i);
    }
    S.tick_cnt = 0;
    S.playing = true;
    agi_g.snd_playing = true;
}

static void tick(void)
{
    bool any = false;
    for (int i = 0; i < 4; i++) {
        Voice *v = &S.v[i];
        if (!v->active) continue;
        if (--v->ticks_left <= 0) {
            voice_load(v);
            if (v->active) set_steps(i);
        }
        if (v->active) any = true;
    }
    if (!any) {
        S.playing = false;
        agi_g.snd_playing = false;
        agi_g.flag[S.flag] = 1;
    }
}

void agi_snd_render(int16_t *out, int n)
{
    if (!S.playing) { memset(out, 0, (size_t)n * sizeof(int16_t)); return; }
    for (int i = 0; i < n; i++) {
        if (S.tick_cnt <= 0) {
            S.tick_cnt += AGI_AUDIO_RATE / 60;
            tick();
            if (!S.playing) { memset(out + i, 0, (size_t)(n - i) * sizeof(int16_t)); return; }
        }
        S.tick_cnt--;
        int mix = 0;
        for (int vi = 0; vi < 3; vi++) {
            Voice *v = &S.v[vi];
            if (!v->active || v->att == 15 || !v->step) continue;
            v->phase += v->step;
            mix += (v->phase & 0x80000000u) ? gain[v->att] : -gain[v->att];
        }
        Voice *nv = &S.v[3];
        if (nv->active && nv->att != 15) {
            int ctl = nv->p[-5 + 3] & 7;       /* current event's second freq byte */
            uint32_t rate;
            switch (ctl & 3) {
            case 0: rate = 6991; break;
            case 1: rate = 3496; break;
            case 2: rate = 1748; break;
            default: rate = S.v[2].div ? 111860u / (uint32_t)S.v[2].div : 1748; break;
            }
            S.nstep = (uint32_t)(((uint64_t)rate << 32) / AGI_AUDIO_RATE);
            uint32_t prev = S.nphase;
            S.nphase += S.nstep;
            if (S.nphase < prev) {
                uint16_t bit;
                if (ctl & 4) bit = (uint16_t)((S.lfsr ^ (S.lfsr >> 1)) & 1);
                else bit = (uint16_t)(S.lfsr & 1);
                S.lfsr = (uint16_t)((S.lfsr >> 1) | (bit << 14));
                S.noise_out = (S.lfsr & 1) ? 1 : -1;
            }
            mix += S.noise_out * gain[nv->att] / 2;
        }
        if (mix > 32000) mix = 32000;
        if (mix < -32000) mix = -32000;
        out[i] = (int16_t)mix;
    }
}
