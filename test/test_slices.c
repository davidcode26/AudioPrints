/* The third kind of print: a plan for any number of bits, blocks that say where their slices lie, the range the encoder is held
 * to, and a made-up song found again, at the right place, under noise louder than it. */
#include "audioprints/slices.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define SECS 60
#define HEARD 10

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

static int print_of(slices_plan_t plan, int low, int high, const int16_t *pcm, size_t n, uint8_t *out)
{
    slices_t *s = slices_create(plan, low, high);
    const size_t B = slices_block(plan);
    int blocks = 0;
    CHECK(s);
    while (n) {                                                    /* in pieces of odd lengths */
        size_t take = 1000 + (size_t)blocks * 777 % 5000;
        if (take > n) take = n;
        const int16_t *q = pcm; size_t left = take;
        while (slices_put(s, &q, &left, out + B * (size_t)blocks)) blocks++;
        pcm += take; n -= take;
    }
    if (slices_end(s, out + B * (size_t)blocks)) blocks++;
    slices_destroy(s);
    return blocks;
}

/* first: record 0 of each block; rest: the others */
static void split(slices_plan_t plan, const uint8_t *print, int blocks, uint8_t *first, uint8_t *rest)
{
    const size_t R = slices_record(plan), B = slices_block(plan);
    for (int b = 0; b < blocks; b++) {
        memcpy(first + R * (size_t)b, print + B * (size_t)b, R);
        memcpy(rest + (B - R) * (size_t)b, print + B * (size_t)b + R, B - R);
    }
}

int main(void)
{
    /* a plan never needs more than was asked for, and more bits never give a smaller one */
    int before = 0;
    for (int bits = 1; bits <= 4000; bits++) {
        const slices_plan_t p = slices_plan(bits);
        slices_plan_t same;
        CHECK(slices_plan_make(&same, p.every, p.slices, p.levels));
        CHECK(slices_bits(p) <= bits || slices_bits(p) == slices_bits(slices_plan(1)));
        CHECK(slices_bits(p) >= before);
        CHECK(slices_block(p) == slices_record(p) * p.slices);
        before = slices_bits(p);
    }
    { slices_plan_t p; CHECK(!slices_plan_make(&p, 333, 2, 0)); CHECK(!slices_plan_make(&p, 200, 0, 0)); CHECK(!slices_plan_make(&p, 200, SLICES_MOST + 1, 0)); CHECK(!slices_plan_make(&p, 200, 1, 2)); }
    printf("plans: %d bits a second at the least, %d at the most\n", slices_bits(slices_plan(1)), before);

    const int N = SECS * SLICES_RATE;
    int16_t *pcm[3], *room = malloc(sizeof(int16_t) * HEARD * SLICES_RATE);
    for (int i = 0; i < 3; i++) { pcm[i] = malloc(sizeof(int16_t) * (size_t)N); CHECK(pcm[i]); song(100 + (unsigned)i, pcm[i], N); }
    CHECK(room);

    static const int BITS[] = { 25, 50, 100, 170, 330, 0, 0, 0, 0 };
    static const int LEVEL[][3] = { { 400, 1, 1 }, { 400, 2, 0 }, { 400, 2, 2 }, { 200, 2, 0 } };          /* plans of other mixes than slices_plan gives */
    for (int t = 0; t < 9; t++) {
        slices_plan_t plan = slices_plan(BITS[t]);
        if (t >= 5) CHECK(slices_plan_make(&plan, LEVEL[t - 5][0], LEVEL[t - 5][1], LEVEL[t - 5][2]));
        const size_t R = slices_record(plan), B = slices_block(plan);
        uint8_t *print[3], *first[3], *rest[3];
        int blocks[3];
        for (int i = 0; i < 3; i++) {
            print[i] = malloc(B * (SECS / SLICES_BLOCK + 2)); first[i] = malloc(R * (SECS / SLICES_BLOCK + 2)); rest[i] = malloc(B * (SECS / SLICES_BLOCK + 2));
            CHECK(print[i] && first[i] && rest[i]);
            blocks[i] = print_of(plan, 0, 0, pcm[i], (size_t)N, print[i]);
            CHECK(blocks[i] == SECS / SLICES_BLOCK);
            split(plan, print[i], blocks[i], first[i], rest[i]);
            for (int b = 0; b < SECS / SLICES_BLOCK; b++) {
                const int hz = slices_hz(first[i] + R * (size_t)b);
                CHECK(hz > 0 && (plan.slices == 1 || plan.levels == plan.slices || hz < 120));     /* of two, the first is the bass */
                for (int k = 0; k < plan.slices; k++) CHECK((slices_level(print[i] + B * (size_t)b + R * (size_t)k) > 0) == (k >= plan.slices - plan.levels));
                for (int k = 1; k < plan.slices; k++) {            /* the others: somewhere else, each at another place */
                    const int other = slices_hz(print[i] + B * (size_t)b + R * (size_t)k);
                    CHECK(other != hz && other <= SLICES_HIGH);
                    for (int j = 1; j < k; j++) CHECK(other == 0 || other != slices_hz(print[i] + B * (size_t)b + R * (size_t)j));
                }
            }
        }
        /* 10 s from the middle of the second song, not where a block or a sample of a slice begins, under noise 6 dB louder (as loud, for level slices alone) */
        const long from = 23 * SLICES_RATE + 1234;
        unsigned seed = 5;
        double ps = 0, pn = 0;
        float *noise = malloc(sizeof(float) * HEARD * SLICES_RATE);
        CHECK(noise);
        for (int i = 0; i < HEARD * SLICES_RATE; i++) {
            noise[i] = (float)(rnd(&seed) % 2001) - 1000;
            ps += (double)pcm[1][from + i] * pcm[1][from + i]; pn += (double)noise[i] * noise[i];
        }
        /* level slices alone stand noise as loud as the song, not louder: how loud a sound is can't be told from the noise's
         * own ups and downs once the noise is the louder one. A wave slice can. */
        const double g = sqrt(ps / pn) * (plan.levels == plan.slices ? 1 : 2);
        for (int i = 0; i < HEARD * SLICES_RATE; i++) {
            double v = pcm[1][from + i] + g * noise[i];
            room[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        free(noise);
        slices_heard_t *h = slices_heard_create(plan);
        CHECK(h);
        slices_heard_put(h, room, 3000);                           /* in two pieces */
        slices_heard_put(h, room + 3000, HEARD * SLICES_RATE - 3000);
        float fit[3], bass[3]; long at[3] = { 0 }, at_bass = 0;
        for (int i = 0; i < 3; i++) {
            fit[i] = slices_fit(h, first[i], plan.slices > 1 ? rest[i] : NULL, blocks[i], &at[i]);
            bass[i] = slices_fit(h, first[i], NULL, blocks[i], i == 1 ? &at_bass : NULL);
        }
        if (plan.levels) { printf("level slices, block 4 of the song:"); for (int k = plan.slices - plan.levels; k < plan.slices; k++) { const uint8_t *q = print[1] + B * 4 + R * (size_t)k; printf(" %d Hz wide around %d Hz;", slices_width(slices_level(q)), slices_hz(q)); } printf("\n"); }
        printf("%4d bits asked, %4d used: %d slices of %g Hz; the song %.1f, the others %.1f and %.1f; with the first slice only %.1f, %.1f and %.1f\n",
               BITS[t], slices_bits(plan), plan.slices, (double)SLICES_RATE / plan.every, fit[1], fit[0], fit[2], bass[1], bass[0], bass[2]);
        if (plan.every > 400) printf("   10 Hz: too narrow for this made-up song's short tones\n"); else if (getenv("SLICES_SHOW")) printf("   at %ld and %ld, wanted %ld\n", at[1], at_bass, from); else {
        CHECK(fit[1] > 1.5f * fit[0] && fit[1] > 1.5f * fit[2]);
        CHECK(labs(at[1] - from) <= 2 * plan.every);
        CHECK(bass[1] > 1.3f * bass[0] && bass[1] > 1.3f * bass[2]);
        CHECK(labs(at_bass - from) <= 2 * plan.every); }
        CHECK(slices_fit(h, first[0], NULL, 1, NULL) == 0);        /* a song shorter than what was heard */
        slices_heard_start(h);
        slices_heard_put(h, room, SLICES_RATE);
        CHECK(slices_fit(h, first[1], NULL, blocks[1], NULL) == 0);        /* too little heard */
        slices_heard_destroy(h);

        /* held to 300..2000 Hz: no slice reaches outside, and none is the bass */
        const int wide = SLICES_RATE / plan.every;
        uint8_t *held = malloc(B * (SECS / SLICES_BLOCK + 2));
        CHECK(held);
        const int nb = print_of(plan, 300, 2000, pcm[1], (size_t)N, held);
        for (int b = 0; b < nb - 1; b++) for (int k = 0; k < plan.slices; k++) {
            const int hz = slices_hz(held + B * (size_t)b + R * (size_t)k);
            CHECK(hz == 0 || (hz - wide / 2 >= 299 && hz + wide / 2 <= 2001));
            CHECK(k > 0 || hz > 0);
        }
        free(held);
        for (int i = 0; i < 3; i++) { free(print[i]); free(first[i]); free(rest[i]); }
    }
    { slices_plan_t p; CHECK(slices_plan_make(&p, 50, 1, 0)); CHECK(!slices_create(p, 300, 400)); }       /* no room for 160 Hz there */

    /* a song without bass: the first slice goes where there is sound, and none is left empty */
    {
        slices_plan_t plan;
        CHECK(slices_plan_make(&plan, 200, 2, 0));                 /* two wave slices */
        int16_t *high = malloc(sizeof(int16_t) * (size_t)N);
        uint8_t *print = malloc(slices_block(plan) * (SECS / SLICES_BLOCK + 2));
        CHECK(high && print && plan.slices == 2);
        for (int i = 0; i < N; i++) high[i] = (int16_t)(6000 * sin(2 * M_PI * 685 * i / SLICES_RATE) + 3000 * sin(2 * M_PI * 1885 * i / SLICES_RATE));
        const int nb = print_of(plan, 0, 0, high, (size_t)N, print);
        for (int b = 0; b < nb - 1; b++) {
            const int one = slices_hz(print + slices_block(plan) * (size_t)b), two = slices_hz(print + slices_block(plan) * (size_t)b + slices_record(plan));
            CHECK(abs(one - 685) <= 20 && abs(two - 1885) <= 20);
        }
        free(high); free(print);
    }
    /* silence: no slice anywhere */
    {
        const slices_plan_t plan = slices_plan(100);
        int16_t *quiet = calloc((size_t)N, sizeof(int16_t));
        uint8_t *print = malloc(slices_block(plan) * (SECS / SLICES_BLOCK + 2));
        CHECK(quiet && print);
        const int nb = print_of(plan, 0, 0, quiet, (size_t)N, print);
        for (int b = 0; b < nb; b++) for (int k = 0; k < plan.slices; k++) CHECK(slices_hz(print + slices_block(plan) * (size_t)b + slices_record(plan) * (size_t)k) == 0);
        free(quiet); free(print);
    }
    for (int i = 0; i < 3; i++) free(pcm[i]);
    free(room);
    printf("slices OK\n");
    return 0;
}
