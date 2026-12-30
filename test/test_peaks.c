/* The second kind of print: sets of tones survive packing, and a made-up song is found again, at the right place, under noise louder than it. */
#define AUDIOPRINTS_OLD_PRINTS                /* an older kind of print (audioprints/old.h): this is it, or uses it knowingly */
#include "audioprints/peaks.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define SECS 40
#define HEARD 8

static unsigned rnd(unsigned *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

/* three voices, each a new tone between 880 and 3520 Hz every 0.3 s or slower */
static void song(unsigned seed, int16_t *o, int n)
{
    double f[3] = { 0 }, ph[3] = { 0 };
    for (int i = 0; i < n; i++) {
        double x = 0;
        for (int v = 0; v < 3; v++) {
            if (i % (2400 * (v + 1)) == 0) f[v] = 880 * pow(2, (rnd(&seed) % 2000) / 1000.0);
            ph[v] += 2 * M_PI * f[v] / PEAKS_RATE;
            x += sin(ph[v]);
        }
        o[i] = (int16_t)(x * 2500 + (double)(rnd(&seed) % 601) - 300);         /* a recording is never quite silent between its tones */
    }
}

static int print_of(const int16_t *pcm, size_t n, uint8_t *out)
{
    peaks_t *p = peaks_create(PEAKS_SONG);
    float level[PEAKS_LEVELS];
    int steps = 0;
    CHECK(p);
    while (peaks_put(p, &pcm, &n, level)) peaks_pack(level, out + PEAKS_STEP * steps++);
    peaks_destroy(p);
    return steps;
}

typedef struct { const uint8_t *print[3]; int steps[3]; } lib_t;
static lib_t lib;
static int read_lib(void *arg, uint32_t song, int step, int n, uint8_t *out)
{
    const lib_t *l = arg;
    const int i = (int)song - 10;
    if (step < 0 || step >= l->steps[i]) return 0;
    if (n > l->steps[i] - step) n = l->steps[i] - step;
    memcpy(out, l->print[i] + step * PEAKS_STEP, (size_t)n * PEAKS_STEP);
    return n;
}

int main(void)
{
    unsigned seed = 7;
    for (int round = 0; round < 20000; round++) {                 /* any set of up to 8 places comes back */
        float level[PEAKS_LEVELS];
        uint8_t want[PEAKS_MOST], got[PEAKS_MOST], b[PEAKS_STEP];
        const int k = (int)(rnd(&seed) % (PEAKS_MOST + 1));
        int n = 0;
        for (int i = 0; i < PEAKS_LEVELS; i++) level[i] = 0;
        for (int i = 0; i < k; i++) { const int t = 2 + (int)(rnd(&seed) % 93); if (level[t] == 0 && level[t - 1] == 0 && level[t + 1] == 0 && level[t - 2] == 0 && level[t + 2] == 0) level[t] = 1 + (float)i; }
        for (int i = 0; i < PEAKS_LEVELS; i++) if (level[i] > 0) want[n++] = (uint8_t)i;
        for (int i = 0; i < PEAKS_LEVELS; i++) if (level[i] == 0) level[i] = -1 - 0.01f * (float)i;       /* a slope: nothing else is a top */
        peaks_pack(level, b);
        CHECK(peaks_unpack(b, got) == n);
        CHECK(!memcmp(want, got, (size_t)n));
    }
    { uint8_t top[PEAKS_STEP] = { 255, 255, 255, 255, 255 }, got[PEAKS_MOST]; CHECK(peaks_unpack(top, got) == 0); }

    enum { N = SECS * PEAKS_RATE, H = HEARD * PEAKS_RATE, FROM = 98765 };
    static int16_t pcm[3][N], clip[H];
    static uint8_t print[3][PEAKS_STEP * (N / PEAKS_SONG + 1)];
    int steps[3];
    for (int i = 0; i < 3; i++) { song(100 + (unsigned)i, pcm[i], N); steps[i] = print_of(pcm[i], N, print[i]); }
    CHECK(steps[0] == (N - PEAKS_LOOK) / PEAKS_SONG + 1);
    double music = 0, noise = 0;
    for (int i = 0; i < H; i++) {                                 /* the second one, from its middle, with noise 3 dB louder than it */
        const double x = pcm[1][FROM + i], z = ((double)(rnd(&seed) % 2001) - 1000) * 8.0;
        music += x * x; noise += z * z;
        clip[i] = (int16_t)(x + z);
    }
    CHECK(noise > 2 * music);
    static float heard[HEARD * PEAKS_RATE / PEAKS_ROOM][PEAKS_TONES];
    peaks_t *p = peaks_create(PEAKS_ROOM);
    peaks_room_t room;
    float level[PEAKS_LEVELS], like[3];
    const int16_t *in = clip;
    size_t left = H;
    int looks = 0, at[3] = { 0 };
    CHECK(p);
    peaks_room_start(&room);
    while (peaks_put(p, &in, &left, level)) peaks_room(&room, level, heard[looks++]);
    peaks_destroy(p);
    for (int i = 0; i < 3; i++) like[i] = peaks_fit((const float (*)[PEAKS_TONES])heard, looks, print[i], steps[i], &at[i]);
    printf("heard %d looks; fits %.3f %.3f %.3f; the second at look %d, it was %.1f\n", looks, (double)like[0], (double)like[1], (double)like[2], at[1], (double)FROM / PEAKS_ROOM);
    CHECK(like[1] > 1.8f * like[0] && like[1] > 1.8f * like[2]);
    CHECK(abs(at[1] - FROM / PEAKS_ROOM) <= 3);                  /* within a fifth of a second: its tones last 0.3 s and more */
    CHECK(peaks_fit((const float (*)[PEAKS_TONES])heard, looks, print[1], 3, NULL) == 0);      /* shorter than what was heard */

    /* the search: after 3 s every song is looked at once, then the places kept are brought up to the rest that was heard */
    lib = (lib_t){ { print[0], print[1], print[2] }, { steps[0], steps[1], steps[2] } };
    peaks_find_t *f = peaks_find_create();
    peaks_hit_t best[PEAKS_BEST], hit;
    float sure = 0;
    CHECK(f);
    CHECK(!peaks_find_part(f, read_lib, &lib));
    for (int t = 0; t < PEAKS_FIRST; t++) peaks_find_heard(f, heard[t]);
    CHECK(peaks_find_part(f, read_lib, &lib));
    for (int i = 0; i < 3; i++) {
        peaks_find_song(f, (uint32_t)i + 10);
        for (int k = 0; k < steps[i]; k += 7) peaks_find_look(f, print[i] + k * PEAKS_STEP, (size_t)(steps[i] - k < 7 ? steps[i] - k : 7));
    }
    peaks_find_all(f);
    CHECK(!peaks_find_answer(f, &hit, NULL, NULL) || hit.song == 11);
    for (int t = PEAKS_FIRST; t < looks; t++) peaks_find_heard(f, heard[t]);
    CHECK(peaks_find_part(f, read_lib, &lib));
    const int n = peaks_find_best(f, best, &sure, NULL, NULL);
    CHECK(n >= 1 && best[0].song == 11);
    printf("search: song %u at look %d, like %.3f (comparing with it alone gave %.3f), worth %.1f, ahead by %.1f\n", (unsigned)best[0].song, best[0].at, (double)best[0].like, (double)like[1], (double)best[0].worth, (double)sure);
    CHECK(abs(best[0].at - at[1]) <= 1 && fabsf(best[0].like - like[1]) < 0.02f);
    CHECK(sure > PEAKS_SURE && peaks_find_answer(f, &hit, NULL, NULL) && hit.song == 11);
    /* a clip that begins before the song does: its first 3 s are another sound */
    peaks_find_start(f);
    for (int t = 0; t < looks; t++) peaks_find_heard(f, heard[t]);
    lib.print[1] += 60 * PEAKS_STEP; lib.steps[1] -= 60;                          /* the song now begins 60 moments later than it did */
    CHECK(peaks_find_part(f, read_lib, &lib));
    for (int i = 0; i < 3; i++) { peaks_find_song(f, (uint32_t)i + 10); peaks_find_look(f, lib.print[i], (size_t)lib.steps[i]); }
    peaks_find_all(f);
    CHECK(peaks_find_best(f, best, &sure, NULL, NULL) >= 1 && best[0].song == 11 && abs(best[0].at - (at[1] - 60 * PEAKS_EVERY)) <= 1 && best[0].at < 0);
    peaks_find_destroy(f);
    puts("peaks OK");
    return 0;
}
