#include "audioprints/peaks.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FIRST  880.0
#define OCTAVE 48
#define LOW    2                                 /* a strongest tone has two levels on either side */
#define PLACES (PEAKS_LEVELS - 2 * LOW)          /* where one can be: 93 */
#define NONE   255

struct peaks {
    float  *c, *s;                               /* PEAKS_LEVELS waves of PEAKS_LOOK samples each, under one window */
    float   x[PEAKS_LOOK];
    int     have, hop;
};

peaks_t *peaks_create(int hop)
{
    peaks_t *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->hop = hop;
    p->c = malloc(sizeof(float) * PEAKS_LEVELS * PEAKS_LOOK);
    p->s = malloc(sizeof(float) * PEAKS_LEVELS * PEAKS_LOOK);
    if (!p->c || !p->s) { peaks_destroy(p); return NULL; }
    for (int b = 0; b < PEAKS_LEVELS; b++) {
        const double f = FIRST * pow(2, (double)b / OCTAVE);
        for (int i = 0; i < PEAKS_LOOK; i++) {
            const double w = (0.5 - 0.5 * cos(2 * M_PI * (i + 0.5) / PEAKS_LOOK)) / 2, ph = 2 * M_PI * fmod(f * i / PEAKS_RATE, 1);
            p->c[b * PEAKS_LOOK + i] = (float)(w * cos(ph));
            p->s[b * PEAKS_LOOK + i] = (float)(w * sin(ph));
        }
    }
    return p;
}

void peaks_destroy(peaks_t *p) { if (p) { free(p->c); free(p->s); free(p); } }

void peaks_start(peaks_t *p) { p->have = 0; }

bool peaks_put(peaks_t *p, const int16_t **pcm, size_t *n, float level[PEAKS_LEVELS])
{
    while (*n && p->have < PEAKS_LOOK) { p->x[p->have++] = (float)*(*pcm)++; --*n; }
    if (p->have < PEAKS_LOOK) return false;
    for (int b = 0; b < PEAKS_LEVELS; b++) {
        const float *c = p->c + b * PEAKS_LOOK, *s = p->s + b * PEAKS_LOOK;
        float re = 0, im = 0;
        for (int i = 0; i < PEAKS_LOOK; i++) { re += p->x[i] * c[i]; im += p->x[i] * s[i]; }
        level[b] = logf(re * re + im * im + 1e4f);
    }
    p->have = PEAKS_LOOK - p->hop;
    memmove(p->x, p->x + p->hop, sizeof(float) * (size_t)p->have);
    return true;
}

/* ---- a moment of a song: which of the 93 places have a tone, as one number ----
 * So many sets of up to 8 places there are, fewer than 2^40. A set is numbered among those of its size, lowest places first. */

static uint64_t choose(int n, int k)
{
    uint64_t c = 1;                              /* n (n - 1) ... / (1 2 ...): whole at every step */
    if (k > n) return 0;
    for (int i = 1; i <= k; i++) c = c * (uint64_t)(n - k + i) / (uint64_t)i;
    return c;
}

void peaks_pack(const float level[PEAKS_LEVELS], uint8_t out[PEAKS_STEP])
{
    bool took[PEAKS_LEVELS] = { false };
    int k = 0;
    for (; k < PEAKS_MOST; k++) {
        int best = -1;
        for (int b = LOW; b < PEAKS_LEVELS - LOW; b++)
            if (!took[b] && level[b] >= level[b - 1] && level[b] >= level[b + 1] && level[b] >= level[b - 2] && level[b] >= level[b + 2] && (best < 0 || level[b] > level[best])) best = b;
        if (best < 0) break;
        took[best] = true;
    }
    uint64_t v = 0;
    for (int m = 0; m < k; m++) v += choose(PLACES, m);
    for (int b = LOW, i = 0; b < PEAKS_LEVELS - LOW; b++) if (took[b]) v += choose(b - LOW, ++i);
    for (int i = 0; i < PEAKS_STEP; i++) out[i] = (uint8_t)(v >> (8 * i));
}

int peaks_unpack(const uint8_t in[PEAKS_STEP], uint8_t tone[PEAKS_MOST])
{
    uint64_t v = 0;
    int k = 0;
    for (int i = 0; i < PEAKS_STEP; i++) v |= (uint64_t)in[i] << (8 * i);
    while (k < PEAKS_MOST && v >= choose(PLACES, k)) v -= choose(PLACES, k++);
    if (v >= choose(PLACES, k)) return 0;                    /* not a moment */
    for (int i = k, c = PLACES - 1; i > 0; i--) {
        while (choose(c, i) > v) c--;
        v -= choose(c, i);
        tone[i - 1] = (uint8_t)(c + LOW);
        c--;
    }
    return k;
}

/* ---- what is heard ---- */

void peaks_room_start(peaks_room_t *r) { for (int b = 0; b < PEAKS_TONES; b++) r->usual[b] = 4; }

void peaks_room(peaks_room_t *r, const float level[PEAKS_LEVELS], float out[PEAKS_TONES])
{
    for (int b = 0; b < PEAKS_TONES; b++) {
        const float d = level[b] - level[b + 1];
        r->usual[b] += 0.04f * (d * d - r->usual[b]);
        out[b] = d * 2 / sqrtf(r->usual[b] + 0.5f);
    }
}

/* A tone t of the song is +1 at level t against the next and -1 at level t - 1 against the next: the room has to have more at t
 * than just below. What each tone of the room has on average over the listening is taken out first: the room and the speaker put it there. */
float peaks_fit(const float (*heard)[PEAKS_TONES], int looks, const uint8_t *song, int steps, int *at)
{
    const int last = steps * PEAKS_EVERY - looks;
    if (looks < PEAKS_EVERY || last < 0) return 0;
    float *up = malloc(sizeof(float) * (size_t)looks * PEAKS_TONES);
    uint8_t *tone = malloc((size_t)steps * PEAKS_MOST);
    if (!up || !tone) { free(up); free(tone); return 0; }
    double all = 0;
    float mean[PEAKS_TONES] = { 0 };
    for (int t = 0; t < looks; t++) for (int b = 0; b < PEAKS_TONES; b++) mean[b] += heard[t][b] / (float)looks;
    for (int t = 0; t < looks; t++) {
        float x[PEAKS_TONES];
        for (int b = 0; b < PEAKS_TONES; b++) { x[b] = heard[t][b] - mean[b]; all += x[b] * x[b]; }
        up[t * PEAKS_TONES] = 0;
        for (int b = 1; b < PEAKS_TONES; b++) up[t * PEAKS_TONES + b] = x[b] - x[b - 1];
    }
    for (int s = 0; s < steps; s++) {
        const int k = peaks_unpack(song + s * PEAKS_STEP, tone + s * PEAKS_MOST);
        for (int i = k; i < PEAKS_MOST; i++) tone[s * PEAKS_MOST + i] = NONE;
    }
    float best = 0;
    for (int a = 0; a <= last; a++) {
        float sum = 0;
        int tones = 0;
        for (int s = (a + PEAKS_EVERY - 1) / PEAKS_EVERY; s * PEAKS_EVERY - a < looks; s++) {
            const float *u = up + (s * PEAKS_EVERY - a) * PEAKS_TONES;
            const uint8_t *o = tone + s * PEAKS_MOST;
            for (int i = 0; i < PEAKS_MOST && o[i] != NONE; i++, tones++) sum += u[o[i]];
        }
        const float like = tones && all > 0 ? sum / sqrtf((float)all * 2 * (float)tones) : 0;
        if (like > best) { best = like; if (at) *at = a; }
    }
    free(up);
    free(tone);
    return best;
}
