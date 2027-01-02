/* Two songs' slices laid on each other: are they one recording? See slices.h. No sound is needed, and no memory. */
#include "audioprints/slices.h"
#include <stdlib.h>

#define HEAD       2                         /* bytes of a record before its samples */
#define SEC        5                         /* seconds of a block */
#define LAGS       3                         /* blocks that one may begin later than the other */
#define BLOCKS     5                         /* in common, or nothing is said */
#define FITS       0.25f                     /* of 1: what blocks of other songs seldom reach */
#define PART       0.45f                     /* of the blocks in common go together, or nothing is said. In one copy of 100 no more than this kept the same place */

void slices_outline(slices_plan_t plan, const uint8_t *print, int blocks, uint8_t *out)
{
    const size_t size = slices_record(plan);
    for (int i = 0; i < blocks; i++) out[i] = (uint8_t)(slices_hz(print + (size_t)i * size) / SLICES_SCAN_WIDTH);
}
/* A block of a lies on two of b, unless they begin together: either will do */
float slices_outlines(const uint8_t *a, int na, const uint8_t *b, int nb)
{
    float best = 0;
    for (int d = -LAGS; d < LAGS; d++) {
        int both = 0, same = 0;
        for (int i = d < 0 ? -d : 0; i < na && i + d < nb; i++) {
            if (!a[i]) continue;
            const uint8_t x = b[i + d], y = i + d + 1 < nb ? b[i + d + 1] : 0;
            both += x || y;
            same += a[i] == x || a[i] == y;
        }
        if (both >= BLOCKS && (float)same > best * (float)both) best = (float)same / (float)both;
    }
    return best;
}

static inline int sign(const uint8_t *rec, int bit) { return (rec[HEAD + (bit >> 3)] >> (7 - (bit & 7)) & 1) * 2 - 1; }
/* Sample t of the one is t + off of the other. How much the seconds they share go together, whatever phase each has: 0 to 1 */
static float laid(const uint8_t *a, const uint8_t *b, int off, int per)
{
    const int from = off < 0 ? -off : 0, to = off > 0 ? per - off : per, sec = per / SEC;
    float sum = 0;
    int n = 0;
    for (int t = from; t + sec <= to; t += sec, n++) {
        int r = 0, i = 0;
        for (int k = t; k < t + sec; k++) {
            const int ar = sign(a, 2 * k), ai = sign(a, 2 * k + 1), br = sign(b, 2 * (k + off)), bi = sign(b, 2 * (k + off) + 1);
            r += ar * br + ai * bi;
            i += ar * bi - ai * br;
        }
        sum += (float)r * (float)r + (float)i * (float)i;
    }
    return n ? sum / ((float)n * 4.0f * (float)sec * (float)sec) : 0;
}
/* Block i of a on the two of b that lie under it when b is `at` samples later: the best of them. -1: they kept other places, or there are none */
static float on(const slices_song_t *a, const slices_song_t *b, int i, int at, int per)
{
    const uint8_t *x = a->print + (size_t)i * a->size;
    const int hz = slices_hz(x), first = i + (at >= 0 ? at / per : -((per - 1 - at) / per));
    float best = -1;
    for (int j = first; hz && j < first + 2; j++) {
        const int off = (i - j) * per + at;
        if (j < 0 || j >= b->blocks || abs(off) > per * 3 / 5) continue;
        const uint8_t *y = b->print + (size_t)j * b->size;
        if (slices_hz(y) != hz) continue;
        const float v = laid(x, y, off, per);
        if (v > best) best = v;
    }
    return best;
}
float slices_same(const slices_song_t *a, const slices_song_t *b)
{
    const int per = SLICES_SCAN_WIDTH * SEC;
    /* where b lies: there the most goes together, by far more than chance. At every sample: the outlines don't say where, and the two rarely begin together */
    float top = 0;
    int at = 0;
    for (int s = -LAGS * per; s <= LAGS * per; s++) {
        float sum = 0;
        for (int i = 0; i < a->blocks; i++) { const float v = on(a, b, i, s, per); if (v > 0.1f) sum += v - 0.1f; }
        if (sum > top) { top = sum; at = s; }
    }
    /* then block by block, give or take 0.1 s: two files of one recording may drift apart by a few hundredths of a second */
    int all = 0, both = 0, same = 0;
    const int d = at >= 0 ? (at + per / 2) / per : -((per / 2 - at) / per);
    for (int i = 0; i < a->blocks; i++) {
        if (i + d < 0 || i + d >= b->blocks || !slices_hz(a->print + (size_t)i * a->size)) continue;
        float best = -1;
        for (int s = at - 2; s <= at + 2; s++) { const float v = on(a, b, i, s, per); if (v > best) best = v; }
        all++;
        both += best >= 0;
        same += best >= FITS;
    }
    return same >= BLOCKS && (float)same >= PART * (float)all ? (float)same / (float)both : 0;
}
