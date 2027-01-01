/* Two songs laid on each other by their slices alone: copies that begin later or run through a noisy line are one recording, another song isn't */
#include "audioprints/slices.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define SECS 90
#define MOST (SECS / 5 + 2)

static unsigned rnd(unsigned *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

/* three voices that each go around four notes, other ones every 9 seconds, and no two as loud: as in music, the strip that is kept of a block is no toss-up */
static void song(unsigned seed, int16_t *o, int n)
{
    double f[3][4], loud[3][4], ph[3] = { 0 }, is[3] = { 0 };
    for (int i = 0; i < n; i++) {
        double x = 0;
        if (i % (9 * SLICES_RATE) == 0) for (int v = 0; v < 3; v++) for (int k = 0; k < 4; k++) {
            f[v][k] = 320 * (v + 1) * pow(2, (rnd(&seed) % 1000) / 1000.0);
            loud[v][k] = 0.05 + pow((rnd(&seed) % 1000) / 1000.0, 3);
        }
        for (int v = 0; v < 3; v++) {
            const int k = i / (2400 * (v + 1)) % 4;
            is[v] += (loud[v][k] - is[v]) * 0.002;
            ph[v] += 2 * M_PI * f[v][k] / SLICES_RATE;
            x += sin(ph[v]) * is[v];
        }
        o[i] = (int16_t)(x * 9000 + (double)(rnd(&seed) % 1201) - 600);        /* and hiss */
    }
}

static slices_plan_t s_plan[2];
typedef struct { uint8_t print[2][MOST * 256], line[MOST]; int blocks; } is_t;
static void print_of(const int16_t *pcm, int n, is_t *o)
{
    for (int w = 0; w < 2; w++) {
        slices_t *s = slices_create(s_plan[w], 300, 3500);
        const size_t R = slices_record(s_plan[w]); size_t left = (size_t)n; const int16_t *q = pcm; int k = 0;
        CHECK(s && R <= 256);
        while (slices_put(s, &q, &left, o->print[w] + R * (size_t)k)) k++;
        while (slices_end(s, o->print[w] + R * (size_t)k)) k++;
        slices_destroy(s);
        o->blocks = k;
    }
    slices_outline(s_plan[0], o->print[0], o->blocks, o->line);
}
static float same(const is_t *a, const is_t *b)
{
    const slices_song_t s[4] = { { a->print[0], a->blocks, slices_record(s_plan[0]) }, { a->print[1], a->blocks, slices_record(s_plan[1]) },
                                 { b->print[0], b->blocks, slices_record(s_plan[0]) }, { b->print[1], b->blocks, slices_record(s_plan[1]) } };
    return slices_same(&s[0], &s[1], &s[2], &s[3]);
}
int main(void)
{
    const int N = SECS * SLICES_RATE;
    int16_t *pcm = malloc((size_t)N * 2), *c = malloc((size_t)N * 2); is_t *a = calloc(3, sizeof *a), *b = a + 1, *z = a + 2;
    CHECK(pcm && c && a && slices_plan_make(&s_plan[0], SLICES_SCAN_WIDTH, 1) && slices_plan_make(&s_plan[1], SLICES_CONFIRM_WIDTH, 1));
    song(7, pcm, N); print_of(pcm, N, a);
    song(8, c, N); print_of(c, N, z);
    CHECK(slices_outlines(a->line, a->blocks, a->line, a->blocks) == 1 && same(a, a) == 1);
    CHECK(same(a, z) < 0.3f);
    static const int LATER[] = { 0, 1, 777, 8000, 20000, 29600, 40000, 55555 };
    for (int i = 0; i < 8; i++) {
        unsigned seed = 5;
        for (int k = 0; k < N; k++) c[k] = (int16_t)((k >= LATER[i] ? pcm[k - LATER[i]] * 2 / 3 : 0) + (int)(rnd(&seed) % 401) - 200);
        print_of(c, N, b);
        const float line = slices_outlines(a->line, a->blocks, b->line, b->blocks), is = same(a, b), back = same(b, a);
        printf("%.1f s later: %.2f, %.2f and %.2f\n", LATER[i] / 8000.0, line, is, back);
        CHECK(line >= SLICES_MAYBE && is >= SLICES_SAME && back >= SLICES_SAME);
    }
    a->blocks = 4; CHECK(same(a, b) == 0);                   /* too little to say */
    a->blocks = 0; CHECK(same(a, b) == 0 && slices_outlines(a->line, 0, b->line, b->blocks) == 0);
    free(a); free(c); free(pcm);
    printf("same OK\n");
    return 0;
}
