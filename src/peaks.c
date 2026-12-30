#define AUDIOPRINTS_OLD_PRINTS                /* an older kind of print (audioprints/old.h): this is it, or uses it knowingly */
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

/* ---- which song of many ---- */

#define MOMENTS(len) (((len) + PEAKS_EVERY - 1) / PEAKS_EVERY)       /* of a song under so many looks of the room */
#define WINDOW  (MOMENTS(PEAKS_LONG) + 64)                           /* moments of the song at hand */
#define APART   2                                                    /* places of one song that are kept lie so many looks apart */
#define CHANCE  5.5f                                                 /* the best of very many unrelated places */

/* sum: of the room at the song's tones, as heard; tones: how many; hist: how often each. With these, what the room has on average
 * can be taken out at any time, also after more was heard. */
typedef struct { float like, sum; uint32_t song; int32_t at; uint16_t tones, upto; uint8_t hist[PEAKS_TONES]; } spot_t;

struct peaks_find {
    float  (*heard)[PEAKS_TONES];               /* PEAKS_LONG looks */
    float  (*up)[PEAKS_TONES];                  /* of this part: each tone against the one below, without what is usual there */
    float    usual[PEAKS_TONES], all;           /* what is usual, and how much the room changes around it in all */
    int      looks, len;                        /* heard, and what this part compares */
    bool     open, done;
    uint32_t id;
    uint8_t  win[WINDOW][PEAKS_MOST];
    int      have, from;                        /* moments in win[], and which the first is */
    spot_t   each[PEAKS_EACH];                  /* of the song at hand, best first */
    int      eachs;
    spot_t  *spot;                              /* PEAKS_SPOTS, a heap: the worst is the first */
    int      spots, keep;
};

peaks_find_t *peaks_find_create(void)
{
    peaks_find_t *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->heard = malloc(sizeof *f->heard * PEAKS_LONG);
    f->up = malloc(sizeof *f->up * PEAKS_LONG);
    f->spot = malloc(sizeof *f->spot * PEAKS_SPOTS);
    if (!f->heard || !f->up || !f->spot) { peaks_find_destroy(f); return NULL; }
    peaks_find_start(f);
    return f;
}

void peaks_find_destroy(peaks_find_t *f) { if (f) { free(f->heard); free(f->up); free(f->spot); free(f); } }

void peaks_find_start(peaks_find_t *f)
{
    f->looks = f->len = f->have = f->eachs = f->spots = 0;
    f->open = f->done = false;
    f->keep = PEAKS_SPOTS;
}

void peaks_find_heard(peaks_find_t *f, const float v[PEAKS_TONES]) { if (f->looks < PEAKS_LONG) memcpy(f->heard[f->looks++], v, sizeof f->heard[0]); }

int peaks_find_looks(const peaks_find_t *f) { return f->looks; }

static float like_of(const peaks_find_t *f, const spot_t *s)
{
    float sum = s->sum;
    for (int b = 0; b < PEAKS_TONES; b++) if (s->hist[b]) sum -= (float)s->hist[b] * f->usual[b];
    return s->tones && f->all > 0 ? sum / sqrtf(f->all * 2 * (float)s->tones) : 0;
}

static void put(const peaks_find_t *f, spot_t *s, int look, const uint8_t tone[PEAKS_MOST])
{
    for (int i = 0; i < PEAKS_MOST && tone[i] != NONE; i++) { s->sum += f->up[look][tone[i]] + f->usual[tone[i]]; s->hist[tone[i]]++; s->tones++; }
}

static void sink(spot_t *h, int n, int i)
{
    const spot_t s = h[i];
    for (int c; (c = 2 * i + 1) < n; i = c) {
        if (c + 1 < n && h[c + 1].like < h[c].like) c++;
        if (h[c].like >= s.like) break;
        h[i] = h[c];
    }
    h[i] = s;
}

static void keep(peaks_find_t *f, const spot_t *s)
{
    spot_t *h = f->spot;
    if (f->spots < f->keep) {
        int i = f->spots++;
        for (; i && h[(i - 1) / 2].like > s->like; i = (i - 1) / 2) h[i] = h[(i - 1) / 2];
        h[i] = *s;
    } else if (s->like > h[0].like) {
        h[0] = *s;
        sink(h, f->spots, 0);
    }
}

static int by_place(const void *a, const void *b)
{
    const spot_t *x = a, *y = b;
    return x->song != y->song ? (x->song < y->song ? -1 : 1) : x->at != y->at ? (x->at < y->at ? -1 : 1) : 0;
}

static int by_like(const void *a, const void *b)
{
    const spot_t *x = a, *y = b;
    return x->like != y->like ? (x->like < y->like ? -1 : 1) : by_place(a, b);
}

static void tones_of(uint8_t tone[PEAKS_MOST], const uint8_t *step)
{
    const int k = step ? peaks_unpack(step, tone) : 0;
    for (int i = k; i < PEAKS_MOST; i++) tone[i] = NONE;
}

static void finish(peaks_find_t *f);

bool peaks_find_part(peaks_find_t *f, peaks_read_t read, void *arg)
{
    finish(f);
    const int len = f->looks;
    if (len < PEAKS_FIRST) return false;
    if (len == f->len) return true;
    f->len = len;
    float mean[PEAKS_TONES] = { 0 };
    double all = 0;
    for (int t = 0; t < len; t++) for (int b = 0; b < PEAKS_TONES; b++) mean[b] += f->heard[t][b] / (float)len;
    f->usual[0] = 0;
    for (int b = 1; b < PEAKS_TONES; b++) f->usual[b] = mean[b] - mean[b - 1];
    for (int t = 0; t < len; t++) {
        f->up[t][0] = 0;
        for (int b = 0; b < PEAKS_TONES; b++) { const float x = f->heard[t][b] - mean[b]; all += x * x; if (b) f->up[t][b] = f->heard[t][b] - f->heard[t][b - 1] - f->usual[b]; }
    }
    f->all = (float)all;
    qsort(f->spot, (size_t)f->spots, sizeof *f->spot, by_place);          /* the card is read from front to back */
    for (int i = 0; i < f->spots; i++) {
        spot_t *s = &f->spot[i];
        int step = s->at + s->upto;                                       /* the first moment at or after that look */
        step = step <= 0 ? 0 : (step + PEAKS_EVERY - 1) / PEAKS_EVERY;
        for (;;) {
            uint8_t raw[8 * PEAKS_STEP], tone[PEAKS_MOST];
            int n = MOMENTS(s->at + len) - step;
            if (n <= 0 || !read) break;
            n = read(arg, s->song, step, n < 8 ? n : 8, raw);
            if (n <= 0) break;                                            /* the song is over */
            for (int k = 0; k < n; k++, step++) {
                const int look = step * PEAKS_EVERY - s->at;
                if (look < s->upto || look >= len) continue;
                tones_of(tone, raw + k * PEAKS_STEP);
                put(f, s, look, tone);
            }
        }
        s->upto = (uint16_t)len;
        s->like = like_of(f, s);
    }
    if (f->done) f->keep = f->keep / 2 < PEAKS_FEW ? PEAKS_FEW : f->keep / 2;
    qsort(f->spot, (size_t)f->spots, sizeof *f->spot, by_like);           /* worst first: that is a heap */
    if (f->spots > f->keep) {
        memmove(f->spot, f->spot + f->spots - f->keep, (size_t)f->keep * sizeof *f->spot);
        f->spots = f->keep;
    }
    return true;
}

void peaks_find_all(peaks_find_t *f) { finish(f); f->done = f->len > 0; }

/* the places that lie wholly in win[]: each moment of the song, with the listening begun up to three looks before it */
static void compare(peaks_find_t *f)
{
    const int m = MOMENTS(f->len);
    int s0 = 0;
    for (; s0 + m <= f->have; s0++) {
        for (int ph = 0; ph < PEAKS_EVERY; ph++) {
            float sum = 0;
            int tones = 0;
            for (int k = 0, t = ph; t < f->len; k++, t += PEAKS_EVERY) {
                const uint8_t *o = f->win[s0 + k];
                for (int i = 0; i < PEAKS_MOST && o[i] != NONE; i++, tones++) sum += f->up[t][o[i]];
            }
            if (tones < 2 * PEAKS_LEAST || !(sum > 0)) continue;
            const float like = sum / sqrtf(f->all * 2 * (float)tones);
            const int at = (f->from + s0) * PEAKS_EVERY - ph;
            int near = -1;
            for (int i = 0; i < f->eachs; i++) if (abs(f->each[i].at - at) < APART) near = i;
            if (near >= 0 ? like <= f->each[near].like : f->eachs == PEAKS_EACH && like <= f->each[PEAKS_EACH - 1].like) continue;
            int i = near >= 0 ? near : f->eachs < PEAKS_EACH ? f->eachs++ : PEAKS_EACH - 1;
            for (; i && f->each[i - 1].like < like; i--) f->each[i] = f->each[i - 1];
            spot_t *s = &f->each[i];
            *s = (spot_t){ .like = like, .song = f->id, .at = at, .upto = (uint16_t)f->len };
            for (int k = 0, t = ph; t < f->len; k++, t += PEAKS_EVERY) put(f, s, t, f->win[s0 + k]);
        }
    }
    f->have -= s0;
    f->from += s0;
    memmove(f->win, f->win + s0, (size_t)f->have * sizeof f->win[0]);
}

/* nothing before and after the song: what is heard may hang over its ends */
static void nothing(peaks_find_t *f, int n)
{
    while (n-- > 0) {
        if (f->have == WINDOW) compare(f);
        tones_of(f->win[f->have++], NULL);
    }
}

static void finish(peaks_find_t *f)
{
    if (!f->open) return;
    f->open = false;
    nothing(f, MOMENTS(f->len) - PEAKS_LEAST);
    compare(f);
    for (int i = 0; i < f->eachs; i++) keep(f, &f->each[i]);
}

void peaks_find_song(peaks_find_t *f, uint32_t song)
{
    finish(f);
    if (!f->len) return;
    f->open = true;
    f->id = song;
    int n = 0;                                               /* looked at before, by less: its places are found anew */
    for (int i = 0; i < f->spots; i++) if (f->spot[i].song != song) f->spot[n++] = f->spot[i];
    if (n < f->spots) { f->spots = n; qsort(f->spot, (size_t)n, sizeof *f->spot, by_like); }
    f->eachs = f->have = 0;
    f->from = PEAKS_LEAST - MOMENTS(f->len);
    nothing(f, MOMENTS(f->len) - PEAKS_LEAST);
}

void peaks_find_look(peaks_find_t *f, const uint8_t *steps, size_t n)
{
    if (!f->open) return;
    for (; n; n--, steps += PEAKS_STEP) {
        if (f->have == WINDOW) compare(f);
        tones_of(f->win[f->have++], steps);
    }
}

/* At a place that has nothing to do with what is heard, the sum is chance: its spread is the same for every song, and falls as more
 * is heard: by the root of how many values of the room there are. */
static float worth_of(const peaks_find_t *f, float like) { return like * sqrtf((float)(PEAKS_TONES * f->len)); }

int peaks_find_best(peaks_find_t *f, peaks_hit_t out[PEAKS_BEST], float *sure, peaks_kin_t kin, void *arg)
{
    finish(f);
    int n = 0;
    for (int i = 0; i < f->spots; i++) {
        const spot_t *s = &f->spot[i];
        const float like = s->like;
        int k = 0;
        while (k < n && out[k].song != s->song) k++;
        if (k < n && out[k].like >= like) continue;
        if (k == n) {
            if (n < PEAKS_BEST) n++;
            else if (out[--k].like >= like) continue;
        }
        for (; k && out[k - 1].like < like; k--) out[k] = out[k - 1];
        out[k] = (peaks_hit_t){ s->song, like, worth_of(f, like), s->at };
    }
    if (!sure) return n;
    *sure = 0;
    if (!n) return 0;
    float rival = CHANCE;
    for (int i = 1; i < n; i++)
        if (!kin || !kin(arg, out[0].song, out[i].song)) { if (out[i].worth > rival) rival = out[i].worth; break; }
    *sure = out[0].worth - rival;
    return n;
}

bool peaks_find_answer(peaks_find_t *f, peaks_hit_t *out, peaks_kin_t kin, void *arg)
{
    peaks_hit_t best[PEAKS_BEST];
    float sure;
    if (!f->done || !peaks_find_best(f, best, &sure, kin, arg) || !(sure > PEAKS_SURE)) return false;
    *out = best[0];
    return true;
}
