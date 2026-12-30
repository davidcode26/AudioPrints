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
    while (slices_end(s, out + B * (size_t)blocks)) blocks++;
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

/* The two kinds that are meant to stay: 20 Hz and 160 Hz, thinned to the bits */
static void thinned(void)
{
    enum { TSECS = 40, N = TSECS * SLICES_RATE, THEARD = 10 * SLICES_RATE };
    static const int WANT[][2] = { { 20, 10 }, { 20, 20 }, { 20, 40 }, { 160, 40 }, { 160, 80 }, { 160, 160 }, { 160, 320 } };
    int16_t *pcm[3];
    for (int i = 0; i < 3; i++) { pcm[i] = malloc(sizeof(int16_t) * (size_t)N); CHECK(pcm[i]); song(700 + (unsigned)i, pcm[i], N); }
    { slices_plan_t p; CHECK(!slices_plan_thin(&p, 40, 40) && !slices_plan_thin(&p, 20, 1) && slices_plan_thin(&p, 20, 1000) && p.keep == 1 && slices_bits(p) <= 44);
      p.keep = 3; CHECK(!slices_create(p, 0, 0) && !slices_heard_create(p) && !slices_scan_create(p, true)); }     /* 20 a second are no whole number of threes */
    float before = 0;
    for (unsigned t = 0; t < sizeof WANT / sizeof WANT[0]; t++) {
        slices_plan_t plan;
        CHECK(slices_plan_thin(&plan, WANT[t][0], WANT[t][1] + 6));
        CHECK(SLICES_RATE / plan.every == WANT[t][0] && 2 * WANT[t][0] / plan.keep == WANT[t][1] && slices_bits(plan) <= WANT[t][1] + 6 && plan.slices == 1);
        const size_t R = slices_record(plan);
        uint8_t *print[3]; int blocks[3];
        for (int i = 0; i < 3; i++) { print[i] = malloc(R * (TSECS / SLICES_BLOCK + 2)); CHECK(print[i]); blocks[i] = print_of(plan, 0, 0, pcm[i], N, print[i]); CHECK(blocks[i] == TSECS / SLICES_BLOCK); }
        /* song 1 from an odd sample on, so that the kept samples fall between those of what is heard, with noise as loud */
        const long from = 13 * SLICES_RATE + 1237;
        int16_t *clip = malloc(sizeof(int16_t) * (THEARD + 8 * 1600)); CHECK(clip);
        unsigned seed = 99;
        for (int i = 0; i < THEARD + 8 * 1600; i++) clip[i] = (int16_t)(pcm[1][from + i] / 2 + (int)(rnd(&seed) % 6001) - 3000);
        slices_heard_t *h = slices_heard_create(plan); CHECK(h);
        slices_heard_put(h, clip, THEARD + 8 * (size_t)plan.every);
        float fit[3]; long at = 0;
        for (int i = 0; i < 3; i++) fit[i] = slices_fit(h, print[i], NULL, blocks[i], i == 1 ? &at : NULL);
        printf("thinned: %3d Hz, every %2d. sample, %3d bits a second: the song %.1f at %ld (it is at %ld), the others %.1f and %.1f\n", WANT[t][0], plan.keep, slices_bits(plan), fit[1], at, from, fit[0], fit[2]);
        CHECK(fit[1] > 1.5f * fit[0] && fit[1] > 1.5f * fit[2] && labs(at - from) <= 2 * plan.every);
        if (t && WANT[t][0] == WANT[t - 1][0]) CHECK(fit[1] > before);            /* more bits, a better fit */
        before = fit[1];
        slices_heard_destroy(h); free(clip);
        for (int i = 0; i < 3; i++) free(print[i]);
    }
    for (int i = 0; i < 3; i++) free(pcm[i]);
}

int main(void)
{
    thinned();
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
                CHECK(hz > 0);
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
    /* which song of many: a budget gives a plan that keeps within it, and a noisy clip names its song, or none if its song isn't there */
    {
        enum { SONGS = 6 };
        long before = 0;
        for (long bytes = 1000; bytes <= 400000; bytes += 1000) {
            const slices_plan_t p = slices_plan_for(bytes);
            CHECK(slices_bytes_an_hour(p, 2) == slices_bytes_an_hour(p, 0) + slices_bytes_an_hour(p, 1));
            CHECK(slices_bytes_an_hour(p, 2) >= before && (p.slices > 1) == (slices_bytes_an_hour(p, 1) > 0));
            before = slices_bytes_an_hour(p, 2);
        }
        CHECK(!slices_find_create(3000, 3020, 80000));             /* no room for a slice there */
        int16_t *all[SONGS + 1];
        for (int i = 0; i <= SONGS; i++) { all[i] = malloc(sizeof(int16_t) * (size_t)N); CHECK(all[i]); song(300 + (unsigned)i, all[i], N); }
        static const long BUDGET[] = { 20000, 80000, 150000 };
        for (int t = 0; t < 3; t++) {
            slices_find_t *f = slices_find_create(0, 0, BUDGET[t]);
            CHECK(f);
            const slices_plan_t plan = slices_find_plan(f);
            const size_t R = slices_record(plan), B = slices_block(plan);
            CHECK(slices_bytes_an_hour(plan, 2) <= BUDGET[t]);
            uint8_t *first[SONGS], *rest[SONGS], *print = malloc(B * (SECS / SLICES_BLOCK + 2));
            int blocks[SONGS];
            CHECK(print);
            for (int i = 0; i < SONGS; i++) {                      /* the last made-up song is in no library */
                slices_t *m = slices_find_maker(f);
                const int16_t *q = all[i]; size_t left = (size_t)N;
                CHECK(m);
                blocks[i] = 0;
                while (slices_put(m, &q, &left, print + B * (size_t)blocks[i])) blocks[i]++;
                while (slices_end(m, print + B * (size_t)blocks[i])) blocks[i]++;
                slices_destroy(m);
                first[i] = malloc(R * (size_t)blocks[i]); rest[i] = malloc(B * (size_t)blocks[i]);
                CHECK(first[i] && rest[i]);
                split(plan, print, blocks[i], first[i], rest[i]);
            }
            printf("%6ld bytes an hour: %ld in the file every search reads, %ld in the other;", BUDGET[t], slices_bytes_an_hour(plan, 0), slices_bytes_an_hour(plan, 1));
            for (int which = 0; which < 2; which++) {              /* a song of the library, and one that isn't in it */
                const int from_song = which ? SONGS : 2;
                const long from = 31 * SLICES_RATE + 777;
                unsigned seed = 11;
                slices_find_start(f);
                CHECK(!slices_find_part(f));                       /* nothing heard yet */
                for (int i = 0; i < HEARD * SLICES_RATE; i++) room[i] = (int16_t)(all[from_song][from + i] / 2 + (int)(rnd(&seed) % 6001) - 3000);
                slices_find_heard(f, room, 12345);
                slices_find_heard(f, room + 12345, HEARD * SLICES_RATE - 12345);
                CHECK(slices_find_seconds(f) == HEARD && slices_find_part(f));
                for (int i = 0; i < SONGS; i++) slices_find_song(f, (uint32_t)i + 100, first[i], blocks[i]);
                uint32_t few[SLICES_FEW];
                const int n = slices_find_few(f, few);
                CHECK(n == (plan.slices > 1 ? SONGS : 0));
                for (int i = 0; i < n; i++) slices_find_whole(f, few[i], first[few[i] - 100], rest[few[i] - 100], blocks[few[i] - 100]);
                slices_hit_t best[SLICES_BEST], hit; float sure;
                CHECK(slices_find_best(f, best, &sure, NULL, NULL) == SONGS);
                printf(" %s: the first is worth %.1f, the next %.1f, sure by %.1f;", which ? "a song that isn't there" : "its song", best[0].worth, best[1].worth, sure);
                if (which) CHECK(!slices_find_answer(f, &hit, NULL, NULL));
                else CHECK(slices_find_answer(f, &hit, NULL, NULL) && hit.song == 102 && labs(hit.at - from) <= 2 * plan.every);
            }
            printf("\n");
            for (int i = 0; i < SONGS; i++) { free(first[i]); free(rest[i]); }
            free(print);
            slices_find_destroy(f);
        }
        for (int i = 0; i <= SONGS; i++) free(all[i]);
    }
    /* a scan: the blocks of six songs in the order of their places, and a noisy clip of one of them; with numbers and with signs */
    {
        enum { SONGS = 6, MOST = SONGS * (SECS / SLICES_BLOCK + 1) };
        slices_plan_t plan, two;
        CHECK(slices_plan_make(&plan, 400, 1, 0) && slices_plan_make(&two, 400, 2, 0));
        CHECK(!slices_scan_create(two, false) && !slices_scan_create(slices_plan(4000), true));
        const size_t R = slices_record(plan);
        struct { int song, block, hz; uint8_t *rec; } row[MOST], swap;
        int rows = 0;
        int16_t *all[SONGS];
        uint8_t *print = malloc(R * (SECS / SLICES_BLOCK + 2));
        CHECK(print);
        for (int i = 0; i < SONGS; i++) {
            all[i] = malloc(sizeof(int16_t) * (size_t)N); CHECK(all[i]); song(500 + (unsigned)i, all[i], N);
            const int nb = print_of(plan, 0, 0, all[i], (size_t)N, print);
            for (int b = 0; b < nb; b++) { row[rows].song = i; row[rows].block = b; row[rows].hz = slices_hz(print + R * (size_t)b); row[rows].rec = malloc(R); CHECK(row[rows].rec); memcpy(row[rows].rec, print + R * (size_t)b, R); rows++; }
        }
        for (int i = 1; i < rows; i++) for (int j = i; j > 0 && row[j - 1].hz > row[j].hz; j--) { swap = row[j]; row[j] = row[j - 1]; row[j - 1] = swap; }
        const long from = 22 * SLICES_RATE + 4321;
        const int heard = SLICES_SCAN * SLICES_RATE + 8 * plan.every;
        int16_t *clip = malloc(sizeof(int16_t) * (size_t)heard);
        unsigned seed = 3;
        CHECK(clip);
        for (int i = 0; i < heard; i++) clip[i] = (int16_t)(all[4][from + i] / 2 + (int)(rnd(&seed) % 4001) - 2000);
        for (int bits = 0; bits < 2; bits++) {
            slices_scan_t *sc = slices_scan_create(plan, bits);
            slices_hit_t hit[SLICES_BEST];
            CHECK(sc);
            slices_scan_start(sc);
            slices_scan_heard(sc, clip, 5000);
            CHECK(!slices_scan_part(sc));
            slices_scan_heard(sc, clip + 5000, (size_t)heard - 5000);
            CHECK(slices_scan_part(sc));
            for (int i = 0; i < rows; i++) slices_scan_block(sc, 100 + (uint32_t)row[i].song, row[i].block, row[i].rec);
            const int n = slices_scan_best(sc, hit, NULL, NULL);
            CHECK(n == SONGS);
            printf("a scan with %s: the song is worth %.1f, the next %.1f\n", bits ? "signs" : "numbers", hit[0].worth, hit[1].worth);
            CHECK(hit[0].song == 104 && labs(hit[0].at - from) <= 2 * plan.every && hit[0].worth > hit[1].worth + (bits ? 1 : 3));       /* signs alone say less, and these made-up songs are thin */
            for (int i = 1; i < n; i++) CHECK(hit[i].song != hit[0].song && hit[i].like <= hit[i - 1].like);
            slices_scan_destroy(sc);
        }
        for (int i = 0; i < rows; i++) free(row[i].rec);
        for (int i = 0; i < SONGS; i++) free(all[i]);
        free(clip); free(print);
    }
    for (int i = 0; i < 3; i++) free(pcm[i]);
    free(room);
    printf("slices OK\n");
    return 0;
}
