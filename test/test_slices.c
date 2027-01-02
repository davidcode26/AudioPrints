/* The third kind of print: the two widths and their thinning, sound handed over in pieces, the range the encoder is held to,
 * a made-up song found again at the right place under noise as loud as it, and a scan of several. */
#include "audioprints/slices.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define SECS 40
#define HEARD (10 * SLICES_RATE)

static unsigned rnd(unsigned *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

/* a bass line and two voices above it, each a new tone every 0.4 s or slower, and a little hiss */
static void song(unsigned seed, int16_t *o, int n)
{
    double f[3] = { 0 }, ph[3] = { 0 };
    for (int i = 0; i < n; i++) {
        double x = 0;
        for (int v = 0; v < 3; v++) {
            if (i % (3200 * (v + 1)) == 0) f[v] = (v == 0 ? 55 : 300 * v) * pow(2, (rnd(&seed) % 1000) / 1000.0);
            ph[v] += 2 * M_PI * f[v] / SLICES_RATE;
            x += sin(ph[v]) * (v == 0 ? 1.5 : 1);
        }
        o[i] = (int16_t)(x * 2500 + (double)(rnd(&seed) % 601) - 300);
    }
    /* drums: on some eighths of a second a burst of hiss that dies away in a twentieth */
    for (int i = 0, last = 0; i < n; i++) {
        static double loud, was;
        if (i == 0) loud = was = 0;
        if (i % 1000 == 0 && rnd(&seed) % 3 == 0) loud = 6000;
        const double hiss = (double)(rnd(&seed) % 2001) - 1000;
        const int v = o[i] + (int)(loud * (hiss - was) / 1000);           /* the difference: more of it high up */
        was = hiss; loud *= 0.9975; (void)last;
        o[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

/* piece: samples handed over at a time; 0: odd lengths */
static int print_of(slices_plan_t plan, int low, int high, const int16_t *pcm, size_t n, uint8_t *out, size_t piece)
{
    slices_t *s = slices_create(plan, low, high);
    const size_t R = slices_record(plan);
    int blocks = 0;
    CHECK(s);
    while (n) {
        size_t take = piece ? piece : 1000 + (size_t)blocks * 777 % 5000;
        if (take > n) take = n;
        const int16_t *q = pcm; size_t left = take;
        while (slices_put(s, &q, &left, out + R * (size_t)blocks)) blocks++;
        pcm += take; n -= take;
    }
    while (slices_end(s, out + R * (size_t)blocks)) blocks++;
    slices_destroy(s);
    return blocks;
}

typedef struct { size_t R; uint8_t *print[8]; int nb[8]; size_t W; uint8_t *big[8]; int kin; } find_lib_t;
static int find_read(void *arg, uint32_t song, int first, int n, uint8_t *out)
{
    const find_lib_t *l = arg; int got = 0;
    for (; got < n && first + got < l->nb[song]; got++) memcpy(out + l->R * (size_t)got, l->print[song] + l->R * (size_t)(first + got), l->R);
    return got;
}
static int find_wide(void *arg, uint32_t song, int first, int n, uint8_t *out)
{
    const find_lib_t *l = arg; int got = 0;
    for (; got < n && first + got < l->nb[song]; got++) memcpy(out + l->W * (size_t)got, l->big[song] + l->W * (size_t)(first + got), l->W);
    return got;
}
static int find_some(void *arg, uint32_t song, int first, int n, uint8_t *out) { return song == 3 ? -1 : find_wide(arg, song, first, n, out); }
static bool find_kin(void *arg, uint32_t a, uint32_t b) { const find_lib_t *l = arg; return l->kin && ((a == 3 && b == 5) || (a == 5 && b == 3)); }
int main(void)
{
    enum { N = SECS * SLICES_RATE, BLOCKS = SECS / SLICES_BLOCK };
    static const int WANT[][2] = { { 20, 40 }, { 160, 40 }, { 160, 80 }, { 160, 160 }, { 160, 320 } };
    int16_t *pcm[3];
    for (int i = 0; i < 3; i++) { pcm[i] = malloc(sizeof(int16_t) * (size_t)N); CHECK(pcm[i]); song(700 + (unsigned)i, pcm[i], N); }

    /* plans: two widths; never more bits than asked, and more bits never give fewer */
    {
        slices_plan_t p;
        CHECK(!slices_plan(&p, 40, 40) && !slices_plan(&p, 20, 43) && slices_plan(&p, 20, 1000) && p.keep == 1 && slices_bits(p) == 44);
        CHECK(!slices_plan_make(&p, 20, 2) && !slices_plan_make(&p, 160, 3) && !slices_plan_make(&p, 20, 0) && !slices_plan_make(&p, 80, 1) && slices_plan_make(&p, 160, 32));
        p.keep = 3; CHECK(!slices_create(p, 0, 0) && !slices_heard_create(p) && !slices_scan_create(p, true));
        CHECK(slices_plan(&p, 160, 7) && p.keep == 160 && !slices_plan(&p, 160, 6));
        for (int w = 20; w <= 160; w += 140) for (int bits = 1, before = 0; bits <= 400; bits++) if (slices_plan(&p, w, bits)) {
            CHECK(slices_bits(p) <= bits && slices_bits(p) >= before && SLICES_RATE / p.every == w);
            before = slices_bits(p);
        }
        CHECK(slices_plan(&p, 160, 400) && !slices_create(p, 300, 400));       /* no room for 160 Hz there */
    }
    float before = 0;
    for (unsigned t = 0; t < sizeof WANT / sizeof WANT[0]; t++) {
        slices_plan_t plan;
        CHECK(slices_plan(&plan, WANT[t][0], WANT[t][1] + 6));
        CHECK(SLICES_RATE / plan.every == WANT[t][0] && 2 * WANT[t][0] / plan.keep == WANT[t][1]);
        const size_t R = slices_record(plan);
        const int wide = WANT[t][0];
        uint8_t *print[3], *again = malloc(R * (BLOCKS + 2)); int blocks[3];
        CHECK(again);
        for (int i = 0; i < 3; i++) {
            print[i] = malloc(R * (BLOCKS + 2)); CHECK(print[i]);
            blocks[i] = print_of(plan, 0, 0, pcm[i], N, print[i], 0);
            CHECK(blocks[i] == BLOCKS);
            for (int b = 0; b < BLOCKS; b++) { const int hz = slices_hz(print[i] + R * (size_t)b); CHECK(hz >= SLICES_LOW + wide / 2 && hz <= SLICES_HIGH - wide / 2 && (hz - SLICES_LOW - wide / 2) % wide == 0); }
        }
        /* however the sound is handed over, the print is the same: 5 seconds at a time, or a sample */
        CHECK(print_of(plan, 0, 0, pcm[1], N, again, 5 * SLICES_RATE) == BLOCKS && !memcmp(again, print[1], R * BLOCKS));
        if (t == 0 || t == 2) CHECK(print_of(plan, 0, 0, pcm[1], N, again, 1) == BLOCKS && !memcmp(again, print[1], R * BLOCKS));
        /* half the bits: every second sample of the print with all of them */
        if (plan.keep > 1) {
            slices_plan_t full; CHECK(slices_plan_make(&full, wide, plan.keep / 2));
            uint8_t *more = malloc(slices_record(full) * (BLOCKS + 2)); CHECK(more);
            CHECK(print_of(full, 0, 0, pcm[1], N, more, 0) == BLOCKS);
            for (int b = 0; b < BLOCKS; b++) {
                const uint8_t *x = print[1] + R * (size_t)b, *y = more + slices_record(full) * (size_t)b;
                CHECK(slices_hz(x) == slices_hz(y));
                for (int m = 0; m < 2 * SLICES_BLOCK * wide / plan.keep; m++) {
                    const int i = 16 + m, j = 16 + 2 * (m & ~1) + (m & 1);
                    CHECK(!(x[i >> 3] & (0x80 >> (i & 7))) == !(y[j >> 3] & (0x80 >> (j & 7))));
                }
            }
            free(more);
        }
        /* held to 300..2000 Hz: no slice reaches outside */
        const int nb = print_of(plan, 300, 2000, pcm[1], N, again, 0);
        for (int b = 0; b < nb; b++) { const int hz = slices_hz(again + R * (size_t)b); CHECK(hz > 0 && hz - wide / 2 >= 300 && hz + wide / 2 <= 2000); }

        /* song 1 from an odd sample on, so that the kept samples fall between those of what is heard, with noise as loud */
        const long from = 13 * SLICES_RATE + 1237;
        int16_t *clip = malloc(sizeof(int16_t) * HEARD); CHECK(clip);
        unsigned seed = 99;
        for (int i = 0; i < HEARD; i++) clip[i] = (int16_t)(pcm[1][from + i] / 2 + (int)(rnd(&seed) % 6001) - 3000);
        slices_heard_t *h = slices_heard_create(plan); CHECK(h);
        slices_heard_put(h, clip, SLICES_RATE);
        CHECK(slices_fit(h, print[1], blocks[1], NULL) == 0);                 /* too little heard */
        for (int i = SLICES_RATE; i < HEARD; i += 1777) slices_heard_put(h, clip + i, HEARD - i < 1777 ? (size_t)(HEARD - i) : 1777);
        float fit[3]; long at = 0;
        for (int i = 0; i < 3; i++) fit[i] = slices_fit(h, print[i], blocks[i], i == 1 ? &at : NULL);
        CHECK(slices_fit(h, print[1], 1, NULL) == 0);                         /* a song shorter than what was heard */
        {   /* the place about known: the same fit from a few blocks, and nothing like it a second away */
            int first, nb; long found = 0;
            slices_near(h, at + 300, 800, &first, &nb);
            CHECK(first >= 1 && nb >= 2 && nb <= 4 && first + nb <= blocks[1]);
            const float near = slices_fit_near(h, print[1] + R * (size_t)first, first, nb, at + 300, 800, &found);
            CHECK(near == fit[1] && found == at && slices_fit_near(h, print[1], 0, blocks[1], at, 0, &found) == fit[1] && found == at);
            CHECK(slices_fit_near(h, print[1], 0, blocks[1], at + 8000, 400, NULL) < 0.6f * fit[1]);
            CHECK(slices_fit_near(h, print[1], 0, blocks[1], 3 * SLICES_RATE, 0, NULL) > 0);          /* the song began after the listening did: 3 of its seconds count */
            CHECK(slices_fit_near(h, print[1], 0, blocks[1], 2 * SLICES_RATE, 0, NULL) == 0);
        }
        printf("%3d Hz, every %2d. sample, %3d bits a second: the song %.1f, now at %ld (it is at %ld), the others %.1f and %.1f\n", wide, plan.keep, slices_bits(plan), fit[1], at, from + HEARD, fit[0], fit[2]);
        CHECK(fit[1] > 1.5f * fit[0] && fit[1] > 1.5f * fit[2] && labs(at - from - HEARD) <= 2 * plan.every);
        if (t && WANT[t][0] == WANT[t - 1][0]) CHECK(fit[1] > before);         /* more bits, a better fit */
        before = fit[1];
        /* it goes on listening: the same again once more has come, and a new listening knows nothing of the old */
        slices_heard_start(h);
        CHECK(slices_fit(h, print[1], blocks[1], NULL) == 0);
        slices_heard_put(h, pcm[0] + 7777, 3 * SLICES_RATE + 555);
        slices_heard_put(h, clip, HEARD);
        long later = 0;
        CHECK(slices_fit(h, print[1], blocks[1], &later) > 1.2f * slices_fit(h, print[2], blocks[2], NULL) && labs(later - from - HEARD) <= 2 * plan.every);      /* 3 of the 13 seconds are of another song */
        slices_heard_destroy(h); free(clip); free(again);
        for (int i = 0; i < 3; i++) free(print[i]);
    }
    /* silence: no slice anywhere */
    {
        slices_plan_t plan; CHECK(slices_plan(&plan, 20, 44));
        int16_t *x = calloc((size_t)N, sizeof(int16_t));
        uint8_t *print = malloc(slices_record(plan) * (BLOCKS + 2));
        CHECK(x && print);
        const int nb = print_of(plan, 0, 0, x, N, print, 0);
        CHECK(nb == BLOCKS);
        for (int b = 0; b < nb; b++) CHECK(slices_hz(print + slices_record(plan) * (size_t)b) == 0);
        free(x); free(print);
    }
    /* a scan: the blocks of six songs in layers, front to back, and a noisy clip of one of them */
    {
        enum { SONGS = 6 };
        slices_plan_t plan, wide;
        CHECK(slices_plan_make(&plan, 20, 1) && slices_plan_make(&wide, 160, 4) && !slices_scan_create(wide, SONGS) && !slices_scan_create(plan, 0));
        const size_t R = slices_record(plan);
        int16_t *all[SONGS]; uint8_t *print[SONGS]; int nb[SONGS], layers = 0;
        for (int i = 0; i < SONGS; i++) {
            const int len = N - i * 3 * SLICES_RATE;                     /* of different lengths */
            all[i] = malloc(sizeof(int16_t) * (size_t)N); print[i] = malloc(R * (BLOCKS + 2)); CHECK(all[i] && print[i]); song(500 + (unsigned)i, all[i], N);
            nb[i] = print_of(plan, 0, 0, all[i], len, print[i], 0);
            if (nb[i] > layers) layers = nb[i];
        }
        const int heard = SLICES_SCAN * SLICES_RATE + 8 * plan.every;
        int16_t *clip = malloc(sizeof(int16_t) * (size_t)heard);
        CHECK(clip);
        /* in the middle of a song, near its beginning, and at its end */
        const long FROM[] = { 22 * SLICES_RATE + 4321, 1234, (long)nb[4] * SLICES_BLOCK * SLICES_RATE - heard - 5 * SLICES_RATE - 777 };
        for (int w = 0; w < 3; w++) {
            const long from = FROM[w];
            unsigned seed = 3;
            for (int i = 0; i < heard; i++) clip[i] = (int16_t)(all[4][from + i] / 2 + (int)(rnd(&seed) % 4001) - 2000);
            slices_scan_t *sc = slices_scan_create(plan, SONGS);
            slices_hit_t hit[SLICES_BEST];
            CHECK(sc);
            slices_scan_start(sc);
            slices_scan_heard(sc, clip, 5000);
            CHECK(!slices_scan_part(sc) && slices_scan_best(sc, hit, NULL, NULL) == 0);
            slices_scan_heard(sc, clip + 5000, (size_t)heard - 5000);
            CHECK(slices_scan_part(sc));
            for (int L = 0; L < layers; L++) for (int i = 0; i < SONGS; i++) if (L < nb[i]) slices_scan_block(sc, (uint32_t)i, L, print[i] + R * (size_t)L);
            const int n = slices_scan_best(sc, hit, NULL, NULL);
            CHECK(n == SONGS);
            printf("a scan: the song is like %.2f, worth %.1f, now at %ld (it is at %ld); the next like %.2f, worth %.1f\n", hit[0].like, hit[0].worth, hit[0].at, from + heard, hit[1].like, hit[1].worth);
            CHECK(hit[0].song == 4 && labs(hit[0].at - from - heard) <= 2 * plan.every);
            CHECK(hit[0].like > 1.15f * hit[1].like && hit[0].worth > hit[1].worth + 1);     /* signs alone, and these made-up songs are thin */
            for (int i = 1; i < n; i++) CHECK(hit[i].song != hit[0].song && hit[i].like <= hit[i - 1].like);
            /* asked again: the same */
            slices_hit_t again[SLICES_BEST];
            CHECK(slices_scan_best(sc, again, NULL, NULL) == n && !memcmp(again, hit, sizeof hit[0] * (size_t)n));
            /* with two hands that take turns, and the last song as one that came later, after all the layers: the same */
            slices_scan_hand_t *other = slices_scan_hand(sc);
            CHECK(other && slices_scan_hand(sc) && slices_scan_hand(sc) && !slices_scan_hand(sc));
            CHECK(slices_scan_part(sc));
            for (int L = 0, turn = 0; L < layers; L++) for (int i = 0; i < SONGS - 1; i++) if (L < nb[i]) {
                if (turn++ & 1) slices_scan_hand_block(other, (uint32_t)i, L, print[i] + R * (size_t)L); else slices_scan_block(sc, (uint32_t)i, L, print[i] + R * (size_t)L);
            }
            for (int L = 0; L < nb[SONGS - 1]; L++) slices_scan_hand_block(other, SONGS - 1, L, print[SONGS - 1] + R * (size_t)L);
            slices_scan_block(sc, SONGS, 0, print[0]);                   /* no such song: nothing */
            CHECK(slices_scan_best(sc, again, NULL, NULL) == n);
            for (int i = 0; i < n; i++) CHECK(again[i].song == hit[i].song && again[i].at == hit[i].at && again[i].like == hit[i].like && fabsf(again[i].worth - hit[i].worth) <= 1e-3f * fabsf(hit[i].worth) + 1e-3f);
            /* more sound: the scan stays one of what had been heard when it began */
            slices_scan_heard(sc, clip, 400);
            CHECK(slices_scan_best(sc, again, NULL, NULL) == n && again[0].song == hit[0].song && again[0].at == hit[0].at);
            slices_scan_destroy(sc);
        }
        for (int i = 0; i < SONGS; i++) { free(all[i]); free(print[i]); }
        free(clip);
    }
    /* sound that keeps coming: a song is named, followed to its end though the clocks drift apart, and then the next one */
    {
        enum { SONGS = 5 };
        slices_plan_t plan, wide;
        CHECK(slices_plan_make(&plan, 20, 1) && slices_plan_make(&wide, 160, 4) && !slices_find_create(wide, wide, SONGS) && slices_plan_make(&wide, 160, 1));
        const size_t R = slices_record(plan);
        const size_t W = slices_record(wide);
        int16_t *all[SONGS]; find_lib_t lib = { .R = R, .W = W };
        for (int i = 0; i < SONGS; i++) {
            all[i] = malloc(sizeof(int16_t) * (size_t)N); lib.print[i] = malloc(R * (BLOCKS + 2)); lib.big[i] = malloc(W * (BLOCKS + 2)); CHECK(all[i] && lib.print[i] && lib.big[i]); song(700 + (unsigned)i, all[i], N);
            lib.nb[i] = print_of(plan, 0, 0, all[i], N, lib.print[i], 0); CHECK(print_of(wide, 0, 0, all[i], N, lib.big[i], 0) == lib.nb[i]);
        }
        for (int drift = -1; drift <= 4; drift++) {                      /* 200 millionths slow, right, fast; and with the first scan late */
            const int late = drift == 2 ? 24 : 0; const slices_read_t big = drift == 3 ? NULL : drift == 4 ? find_some : find_wide;    /* without the wide print; and with one of every song but the first that is played */
            const double step = 1 + (drift >= 2 ? 0 : drift) * 200e-6;
            slices_find_t *f = slices_find_create(plan, wide, SONGS);
            slices_hit_t hit;
            CHECK(f);
            slices_find_start(f);
            CHECK(!slices_find_part(f) && slices_find_now(f, find_read, big, &lib, NULL, NULL, &hit) == SLICES_SEARCHING && hit.like == 0);
            unsigned seed = 9;
            int16_t piece[SLICES_RATE];
            int named = -1, off = -1, again = -1, state = SLICES_SEARCHING; double worst = 0;
            /* song 3 from 4 s in to its end, then song 1 from 2 s in */
            const double from[2] = { 4.0 * SLICES_RATE + 321, 2.0 * SLICES_RATE + 55 };
            const int first = (int)((N - from[0]) / step / SLICES_RATE) - 1, total = first + 40;
            for (int sec = 0; sec < total; sec++) {
                const int which = sec < first ? 3 : 1; const double base = from[sec < first ? 0 : 1] - (sec < first ? 0 : first) * (double)SLICES_RATE * step;
                for (int i = 0; i < SLICES_RATE; i++) {
                    const double at = base + ((double)sec * SLICES_RATE + i) * step; const int i0 = (int)at;
                    const double x = i0 + 1 < N ? all[which][i0] + (at - i0) * (all[which][i0 + 1] - all[which][i0]) : 0;
                    piece[i] = (int16_t)(x / 2 + (int)(rnd(&seed) % 2001) - 1000);
                }
                slices_find_heard(f, piece, SLICES_RATE);
                if (state != SLICES_ON && sec % 5 == 4 && sec >= late && slices_find_part(f)) {
                    for (int L = 0; L < BLOCKS + 2; L++) for (int i = 0; i < SONGS; i++) if (L < lib.nb[i]) slices_scan_block(slices_find_scan(f), (uint32_t)i, L, lib.print[i] + R * (size_t)L);
                    slices_find_all(f);
                }
                const int now = slices_find_now(f, find_read, big, &lib, NULL, NULL, &hit);
                if (now == SLICES_ON) {
                    CHECK(hit.song == (sec < first + SLICES_ON_SECONDS + SLICES_GONE_SECONDS && off < 0 ? 3u : 1u));
                    if (hit.song == 3 && named < 0) named = sec + 1;
                    if (hit.song == 1 && again < 0) again = sec + 1 - first;
                    const double truth = base + (double)(sec + 1) * SLICES_RATE * step;
                    if (hit.song == (unsigned)which && fabs(hit.at - truth) > worst) worst = fabs(hit.at - truth);
                    CHECK(!(state == SLICES_ON) || !slices_find_part(f));        /* no scan while a song is on */
                }
                if (now == SLICES_OFF) { CHECK(state == SLICES_ON && off < 0 && sec >= first); off = sec + 1 - first; }
                CHECK(!(named >= 0 && sec < first) || now == SLICES_ON);         /* once named it stays on until it ends */
                state = now;
            }
            printf("%sclocks %+d millionths apart: named after %d s, followed for %d s to within %.0f ms; off %d s after it ended, the next song named %d s after it began\n", late ? "the first scan after 25 s, " : !big ? "without the wide print, " : drift == 4 ? "only the other songs have a wide print, " : "", drift >= 2 ? 0 : drift * 200, named, first - named, worst / 8, off, again);
            CHECK(named >= 0 && named <= 25 && (!late || named == late + 1) && worst <= 2 * plan.every && off >= 0 && off <= SLICES_NEW_SECONDS + SLICES_CHANGED_SECONDS + 2 && again >= 0 && state == SLICES_ON);
            slices_find_destroy(f);
        }
        /* as the first kind of print has it: a copy in the library; another transfer of the same tape, which nobody said is one;
         * a remix, half as much alike, which is let go once both are laid on all that was heard: the song itself is named */
        int soon = 0;
        lib.print[5] = malloc(R * (BLOCKS + 2)); lib.big[5] = malloc(W * (BLOCKS + 2)); lib.nb[5] = lib.nb[3]; CHECK(lib.print[5] && lib.big[5]);
        for (int kind = 0; kind < 4; kind++) {
            unsigned seed = 31; memcpy(lib.print[5], lib.print[3], R * (size_t)lib.nb[3]);
            const unsigned odds = kind == 0 ? 0 : kind == 1 ? 26 : 110;
            for (int b = 0; b < lib.nb[3]; b++) for (size_t i = 2; i < R; i++) if (rnd(&seed) % 256 < odds) lib.print[5][R * (size_t)b + i] = (uint8_t)rnd(&seed);
            memcpy(lib.big[5], lib.big[3], W * (size_t)lib.nb[3]);               /* and its wide print as much alike */
            for (int b = 0; b < lib.nb[3]; b++) for (size_t i = 2; i < W; i++) if (rnd(&seed) % 256 < odds) lib.big[5][W * (size_t)b + i] = (uint8_t)rnd(&seed);
            lib.kin = kind == 3;
            slices_find_t *f = slices_find_create(plan, wide, 6); slices_hit_t hit; int16_t piece[SLICES_RATE]; int named = -1; uint32_t who = 0;
            CHECK(f); slices_find_start(f);
            for (int sec = 0; sec < 45 && named < 0; sec++) {
                for (int i = 0; i < SLICES_RATE; i++) piece[i] = (int16_t)(all[3][4 * SLICES_RATE + 321 + sec * SLICES_RATE + i] / 2 + (int)(rnd(&seed) % 2001) - 1000);
                slices_find_heard(f, piece, SLICES_RATE);
                if (sec % 5 == 4 && slices_find_part(f)) {
                    for (int L = 0; L < BLOCKS + 2; L++) for (int i = 0; i < 6; i++) if (L < lib.nb[i]) slices_scan_block(slices_find_scan(f), (uint32_t)i, L, lib.print[i] + R * (size_t)L);
                    slices_find_all(f);
                }
                if (slices_find_now(f, find_read, find_wide, &lib, find_kin, &lib, &hit) == SLICES_ON) { named = sec + 1; who = hit.song; }
            }
            printf("%s: %s", kind == 0 ? "a copy in the library" : kind == 1 ? "another transfer" : kind == 2 ? "a remix" : "a remix that is known to be one", named < 0 ? "undecided\n" : "");
            if (named >= 0) printf("song %u after %d s\n", (unsigned)who, named);
            if (!kind) soon = named;
            CHECK(named == soon && (who == 3 || (kind < 2 && who == 5)));
            slices_find_destroy(f);
        }
        free(lib.print[5]); free(lib.big[5]);
        for (int i = 0; i < SONGS; i++) { free(all[i]); free(lib.print[i]); free(lib.big[i]); }
    }
    /* without any noise or echo, wherever between two samples of the narrow print the listening begins: named as soon as can be. Where the song lay midway, the
     * wide print was once laid on beside it */
    {
        enum { SONGS = 4 };
        slices_plan_t plan, wide;
        CHECK(slices_plan_make(&plan, 20, 1) && slices_plan_make(&wide, 160, 1));
        const size_t R = slices_record(plan), W = slices_record(wide);
        int16_t *all[SONGS]; find_lib_t lib = { .R = R, .W = W };
        for (int i = 0; i < SONGS; i++) {
            all[i] = malloc(sizeof(int16_t) * (size_t)N); lib.print[i] = malloc(R * (BLOCKS + 2)); lib.big[i] = malloc(W * (BLOCKS + 2)); CHECK(all[i] && lib.print[i] && lib.big[i]); song(720 + (unsigned)i, all[i], N);
            lib.nb[i] = print_of(plan, 0, 0, all[i], N, lib.print[i], 0); CHECK(print_of(wide, 0, 0, all[i], N, lib.big[i], 0) == lib.nb[i]);
        }
        for (int which = 0; which < SONGS; which++) for (int phase = 0; phase < plan.every; phase += plan.every / 8) {
            slices_find_t *f = slices_find_create(plan, wide, SONGS); slices_hit_t hit; int named = -1;
            CHECK(f); slices_find_start(f);
            for (int sec = 0; sec < 25 && named < 0; sec++) {
                slices_find_heard(f, all[which] + 4 * SLICES_RATE + phase + sec * SLICES_RATE, SLICES_RATE);
                if (sec % 5 == 4 && slices_find_part(f)) {
                    for (int L = 0; L < BLOCKS + 2; L++) for (int i = 0; i < SONGS; i++) if (L < lib.nb[i]) slices_scan_block(slices_find_scan(f), (uint32_t)i, L, lib.print[i] + R * (size_t)L);
                    slices_find_all(f);
                }
                if (slices_find_now(f, find_read, find_wide, &lib, NULL, NULL, &hit) == SLICES_ON) { named = sec + 1; CHECK(hit.song == (unsigned)which); }
            }
            if (named != 15) printf("song %d, begun %d samples later: named after %d s\n", which, phase, named);
            CHECK(named == 15);
            slices_find_destroy(f);
        }
        printf("clean sound, begun anywhere between two samples: named after 15 s\n");
        for (int i = 0; i < SONGS; i++) { free(all[i]); free(lib.print[i]); free(lib.big[i]); }
    }
    /* a song whose first half minute comes again: both places stay until the sound says which one it was, the right one is always among them, and the
     * wrong one is never settled on. Then somebody moves it, and it is found where it is now */
    {
        enum { AGAIN = 30, IS = 110, L = IS * SLICES_RATE };
        slices_plan_t plan, wide;
        CHECK(slices_plan_make(&plan, 20, 1) && slices_plan_make(&wide, 160, 1));
        const size_t R = slices_record(plan), W = slices_record(wide);
        int16_t *all = malloc(sizeof *all * (size_t)L); find_lib_t lib = { .R = R, .W = W };
        lib.print[0] = malloc(R * (IS / 5 + 2)); lib.big[0] = malloc(W * (IS / 5 + 2)); CHECK(all && lib.print[0] && lib.big[0]);
        song(900, all, L);
        memcpy(all + AGAIN * SLICES_RATE, all, sizeof *all * AGAIN * SLICES_RATE);
        lib.nb[0] = print_of(plan, 0, 0, all, L, lib.print[0], 0); CHECK(print_of(wide, 0, 0, all, L, lib.big[0], 0) == lib.nb[0]);
        for (int begins = 2; begins <= AGAIN + 2; begins += AGAIN) {
            slices_find_t *f = slices_find_create(plan, wide, 1); slices_hit_t hit; int16_t piece[SLICES_RATE]; unsigned seed = 5;
            long at[SLICES_PLACES], heard; bool settled; int two = 0, one = -1, back = -1;
            CHECK(f); slices_find_start(f); CHECK(!slices_find_places(f, at, &heard, &settled) && !settled);
            for (int sec = 0; sec < 75; sec++) {
                const int from = sec < 45 ? begins + sec : (begins > AGAIN ? 62 : 78) + sec - 45;       /* moved: on, or back */
                for (int i = 0; i < SLICES_RATE; i++) piece[i] = (int16_t)(all[from * SLICES_RATE + i] / 2 + (int)(rnd(&seed) % 3001) - 1500);
                slices_find_heard(f, piece, SLICES_RATE);
                if (sec % 5 == 4 && slices_find_part(f)) { for (int k = 0; k < lib.nb[0]; k++) slices_scan_block(slices_find_scan(f), 0, k, lib.print[0] + R * (size_t)k); slices_find_all(f); }
                const int now = slices_find_now(f, find_read, find_wide, &lib, NULL, NULL, &hit), n = slices_find_places(f, at, &heard, &settled);
                CHECK((now == SLICES_ON) == (n > 0) && n <= SLICES_PLACES && (!n || (at[0] == hit.at && heard > 0 && heard <= (long)SLICES_LONG * SLICES_RATE)) && (!settled || n == 1));
                bool among = false;
                for (int i = 0; i < n; i++) among |= labs(at[i] - (long)(from + 1) * SLICES_RATE) <= SLICES_RATE * 3 / 10;
                if (sec < 45 && n) CHECK(among);
                if (sec < 45 && n > 1) { CHECK(one < 0); two++; }
                if (sec < 45 && settled && one < 0) one = sec;
                if (sec >= 45 && settled && among && back < 0) back = sec - 44;
            }
            printf("it comes twice, begun at %d s: %d s at several places, settled after %d s; moved, and found again after %d s\n", begins, two, one + 1, back);
            CHECK(two >= 3 && one > 0 && back > 0 && back <= 25);
            slices_find_destroy(f);
        }
        free(all); free(lib.print[0]); free(lib.big[0]);
    }
    for (int i = 0; i < 3; i++) free(pcm[i]);
    printf("slices OK\n");
    return 0;
}
