/* Slices: narrow ranges of the sound, moved to 0 Hz and kept as signs. See slices.h. */
#include "audioprints/slices.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) && !defined(AUDIOPRINTS_PLAIN)
#include <arm_neon.h>
#define NEON                                 /* ARM's SIMD, for what is whole numbers: the sums below, and a scan */
#endif
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "soc/soc_caps.h"
#endif

#define RATE    SLICES_RATE
#define HEAD    16                           /* bits before a record's samples: four that are 0, and the middle in 12 */
#define AROUND  20000                        /* samples before and after a block that its slice is chosen with: 2.5 s */
#define TRIED   16                           /* places of a block that are tried */

/* ---- lanes ----
 *
 * Making a print does the same steps with many numbers that have nothing to do with each other: a sample of every slice, then the next; a place that is
 * tried, then the next. So each step is done with LANES of them at once. They are written once, for any number of lanes, with what gcc and clang have for
 * it on every processor; the arithmetic is the same and in the same order, so the prints are, too. The chip's SIMD knows no such numbers: one lane. */
#if defined(ESP_PLATFORM) || defined(AUDIOPRINTS_PLAIN) || !defined(__GNUC__)
#define LANES 1
typedef float num_t;
#define LANE(x, l) (x)
static inline num_t where(num_t a, num_t b, num_t v, num_t w) { return a > b ? v : w; }
#else
#define LANES 4
typedef float num_t __attribute__((vector_size(4 * LANES)));
typedef int32_t yes_t __attribute__((vector_size(4 * LANES)));
#define LANE(x, l) ((x)[l])
static inline num_t where(num_t a, num_t b, num_t v, num_t w) { const yes_t is = (yes_t)(a > b); return (num_t)(((yes_t)v & is) | ((yes_t)w & ~is)); }      /* lane by lane: v where a > b, else w */
#endif
static inline num_t all(float x) { return x - (num_t){ 0 }; }

/* ---- plans ---- */

static int keep_of(slices_plan_t p) { return p.keep ? p.keep : 1; }
static bool plan_fits(slices_plan_t p)
{
    /* the narrow slice is for a scan, where a thinned one is found much less often than its bits are worth: never thinned */
    if (p.every == RATE / SLICES_SCAN_WIDTH) return keep_of(p) == 1;
    return p.every == RATE / SLICES_CONFIRM_WIDTH && RATE / p.every % keep_of(p) == 0;
}
static int samples(slices_plan_t p) { return SLICES_BLOCK * RATE / p.every / keep_of(p); }          /* of a block's slice that are written down */
static int span(slices_plan_t p) { return SLICES_BLOCK * RATE / p.every; }                          /* and that it has */
size_t slices_record(slices_plan_t p) { return (size_t)(HEAD + 2 * samples(p) + 7) / 8; }
int slices_bits(slices_plan_t p) { return (int)((slices_record(p) * 8 + SLICES_BLOCK - 1) / SLICES_BLOCK); }
int slices_hz(const uint8_t *r) { return (r[0] & 15) << 8 | r[1]; }
bool slices_plan_make(slices_plan_t *plan, int width, int keep)
{
    if (width != SLICES_SCAN_WIDTH && width != SLICES_CONFIRM_WIDTH) return false;
    const slices_plan_t p = { .every = (uint16_t)(RATE / width), .keep = (uint8_t)keep };
    if (keep < 1 || keep > width || !plan_fits(p)) return false;
    *plan = p;
    return true;
}
bool slices_plan(slices_plan_t *plan, int width, int bits)
{
    for (int keep = 1; keep <= width; keep++) {
        slices_plan_t p;
        if (slices_plan_make(&p, width, keep) && slices_bits(p) <= bits) { *plan = p; return true; }
    }
    return false;
}

/* ---- sums of products of whole numbers: most of the work, here and where a print is compared ---- */

/* Memory at an address that 16 divides, with 32 bytes behind it that may be read: the S31's SIMD loads 16 bytes at a time, from
 * such addresses only, so the last load of a row of numbers that lies anywhere reaches past its end. */
static void *room(size_t bytes)
{
    bytes = (bytes + 32 + 15) & ~(size_t)15;
#ifdef ESP_PLATFORM
    /* outside the chip (PSRAM), as all of this: see inside() */
    void *p = heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_8BIT);
#else
    return aligned_alloc(16, bytes);
#endif
}

/* On the chip, which memory: what the sums go over, again and again, lies inside it where there is plenty; what is only
 * kept and read once in a while, every place of what was heard above all, lies outside it (PSRAM). Elsewhere both are malloc.
 * Plenty: 96 KB stay free. The memory inside is what the radio, the sound's drivers and every small block need and can't
 * have from elsewhere, and a block outside that fits the chip's cache is read as fast (measured on an ESP32-S31). */
static void *inside(size_t bytes)
{
#ifdef ESP_PLATFORM
    /* Not "where there is plenty" any more: a song that began to be listened to while nothing played took 54 KB of the 139 that
     * were free, and the sound output, which begins a moment later and can have its 35 KB nowhere else, was left with next to nothing. */
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
#endif
    return malloc(bytes);
}
static void *outside(size_t bytes)
{
#ifdef ESP_PLATFORM
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
#endif
    return malloc(bytes);
}

static int64_t sum16_plain(const int16_t *a, const int16_t *b, int n)
{
    int64_t s = 0;
    for (int i = 0; i < n; i++) s += (int32_t)a[i] * b[i];
    return s;
}

#if defined(ESP_PLATFORM) && SOC_CPU_HAS_PIE
/* The S31's SIMD multiplies and adds 8 of them at a time, into a sum of 40 bits, on core 1 only. a lies at an address that 16
 * divides. b lies anywhere: it is loaded in whole 16 bytes from below it and put together from two loads (usar, src.q).
 * n32: how many times 16 numbers */
static int64_t sum16_simd(const int16_t *a, const int16_t *b, int n32)
{
    register const int16_t *pa __asm__("a0") = a;
    register const int16_t *pb __asm__("a1") = b;
    register int left __asm__("a2") = n32;
    register uint32_t lo __asm__("a3");
    register int32_t hi __asm__("a4");
    __asm__ volatile(
        "esp.zero.xacc\n"
        "esp.ld.128.usar.ip q0, a1, 16\n"
        "1:\n"
        "esp.ld.128.usar.ip q1, a1, 16\n"
        "esp.src.q q2, q0, q1\n"
        "esp.vld.128.ip q3, a0, 16\n"
        "esp.vmulas.s16.xacc q2, q3\n"
        "esp.ld.128.usar.ip q0, a1, 16\n"
        "esp.src.q q2, q1, q0\n"
        "esp.vld.128.ip q3, a0, 16\n"
        "esp.vmulas.s16.xacc q2, q3\n"
        "addi a2, a2, -1\n"
        "bnez a2, 1b\n"
        "esp.movx.r.xacc.l a3\n"
        "esp.movx.r.xacc.h a4\n"
        : "+r"(pa), "+r"(pb), "+r"(left), "=r"(lo), "=r"(hi) : : "memory");
    return (int64_t)((uint64_t)(int64_t)(int8_t)hi << 32 | lo);
}

/* -1: not known yet. Used only if it gives what plain C gives: wherever the second row lies, and for sums past 32 bits of
 * either sign */
static int s_simd = -1;
static bool simd(void)
{
    if (xPortGetCoreID() != 1) return false;
    if (s_simd < 0) {
        static _Alignas(16) int16_t a[64], b[64 + 24];
        unsigned x = 7;
        bool same = true;
        for (int i = 0; i < 64; i++) { x = x * 1103515245u + 12345u; a[i] = (int16_t)(x >> 16); }
        for (int i = 0; i < 88; i++) { x = x * 1103515245u + 12345u; b[i] = (int16_t)(x >> 16); }
        for (int o = 0; o < 8; o++) same = same && sum16_simd(a, b + o, 4) == sum16_plain(a, b + o, 64) && sum16_simd(a, b + o, 1) == sum16_plain(a, b + o, 16);
        for (int i = 0; i < 64; i++) a[i] = b[i] = 32767;
        same = same && sum16_simd(a, b, 4) == sum16_plain(a, b, 64);
        for (int i = 0; i < 64; i++) b[i] = -32768;
        same = same && sum16_simd(a, b, 4) == sum16_plain(a, b, 64);
        s_simd = same;
        ESP_LOGI("slices", "adding up with %s", same ? "SIMD" : "plain C: SIMD gives something else");
    }
    return s_simd;
}
#endif

/* The sum of the n products of a and b; a at an address that 16 divides */
static int64_t sum16(const int16_t *a, const int16_t *b, int n)
{
#if defined(ESP_PLATFORM) && SOC_CPU_HAS_PIE
    if (n >= 32 && simd()) { const int most = n / 16; return sum16_simd(a, b, most) + sum16_plain(a + 16 * most, b + 16 * most, n - 16 * most); }
#endif
#ifdef NEON
    int64x2_t s = vdupq_n_s64(0), t = s;
    int i = 0;
    for (; i + 16 <= n; i += 16) {
        const int16x8_t a0 = vld1q_s16(a + i), b0 = vld1q_s16(b + i), a1 = vld1q_s16(a + i + 8), b1 = vld1q_s16(b + i + 8);
        s = vpadalq_s32(vpadalq_s32(s, vmull_s16(vget_low_s16(a0), vget_low_s16(b0))), vmull_high_s16(a0, b0));
        t = vpadalq_s32(vpadalq_s32(t, vmull_s16(vget_low_s16(a1), vget_low_s16(b1))), vmull_high_s16(a1, b1));
    }
    return vaddvq_s64(vaddq_s64(s, t)) + sum16_plain(a + i, b + i, n - i);
#else
    return sum16_plain(a, b, n);
#endif
}
/* The same where either of the two may be the one at such an address */
static int64_t sums(const int16_t *a, const int16_t *b, int n)
{
    if (!((uintptr_t)a & 15)) return sum16(a, b, n);
    if (!((uintptr_t)b & 15)) return sum16(b, a, n);
    return sum16_plain(a, b, n);
}
int64_t slices_dot(const int16_t *a, const int16_t *b, int n) { return sum16(a, b, n); }
void *slices_room(size_t bytes) { return room(bytes); }
int slices_sums(void)
{
#if defined(ESP_PLATFORM) && SOC_CPU_HAS_PIE
    if (simd()) return 2;
#endif
    return LANES > 1;
}

/* ---- every place at once ----
 *
 * The slices of one width lie side by side, their middles one width apart, so one low-pass and one small spectrum give a sample
 * of all of them together: the sound under the low-pass, turned to the lowest middle, is folded onto as many numbers as there
 * are samples of sound in a sample of a slice, and their spectrum is the slices, the lowest first. One by one, each with the
 * low-pass turned to its own middle, they took a hundred times the work.
 *
 * The low-pass has 8 * every + 1 taps. A sample of the slice around hz, from the sound x that begins at sample `at` of all:
 *
 *     sum over i of  h[i] x[i] e^(-2 pi j hz (at + i) / RATE)
 */
typedef struct { float re, im; } cpx_t;
typedef struct { num_t re, im; } cpxs_t;                     /* LANES of them */
typedef struct {
    int every, taps, low, chans;             /* low: the middle of the lowest slice */
    float *hc, *hs;                          /* the low-pass turned to it */
    float *turn;                             /* a turn in RATE steps */
    cpx_t *tw; cpxs_t *in, *out;             /* a turn in every steps; what is folded, and its spectrum */
} bank_t;

static void bank_free(bank_t *b)
{
    free(b->hc); free(b->hs); free(b->turn); free(b->tw); free(b->in); free(b->out); memset(b, 0, sizeof *b);
}
/* The places are the same for everybody: side by side from SLICES_LOW up. False: no memory */
static bool bank_make(bank_t *b, int every)
{
    const int taps = 8 * every + 1, wide = RATE / every;
    memset(b, 0, sizeof *b);
    b->every = every; b->taps = taps; b->low = SLICES_LOW + wide / 2; b->chans = (SLICES_HIGH - SLICES_LOW) / wide;
    b->hc = inside(sizeof(float) * (size_t)taps); b->hs = inside(sizeof(float) * (size_t)taps); b->turn = malloc(sizeof(float) * RATE);
    b->tw = inside(sizeof(cpx_t) * (size_t)every); b->in = inside(sizeof(cpxs_t) * (size_t)every); b->out = inside(sizeof(cpxs_t) * (size_t)every);
    if (!b->hc || !b->hs || !b->turn || !b->tw || !b->in || !b->out) { bank_free(b); return false; }
    for (int i = 0; i < RATE; i++) b->turn[i] = (float)cos(2 * M_PI * i / RATE);
    for (int i = 0; i < every; i++) b->tw[i] = (cpx_t){ (float)cos(2 * M_PI * i / every), (float)-sin(2 * M_PI * i / every) };
    double sum = 0;
    for (int k = 0; k < taps; k++) {
        const double u = k - (taps - 1) / 2.0, x = M_PI * u * 0.9 / every;
        const double w = 0.42 - 0.5 * cos(2 * M_PI * k / (taps - 1)) + 0.08 * cos(4 * M_PI * k / (taps - 1));
        b->hc[k] = (float)(w * (u == 0 ? 1 : sin(x) / x));
        sum += b->hc[k];
    }
    unsigned ph = 0;
    for (int k = 0; k < taps; k++) {
        const float h = (float)(b->hc[k] / sum);
        b->hc[k] = h * b->turn[ph]; b->hs[k] = h * b->turn[(ph + 3 * RATE / 4) % RATE];      /* the sine: a quarter turn behind */
        ph = (ph + (unsigned)b->low) % RATE;
    }
    return true;
}
/* The spectrum of n numbers, every `step`-th of in: n is a product of 2s and 5s (400, 50, 200, 1600).
 * tw: a turn in `all` steps, which n divides */
static void spectrum(const cpx_t *tw, int all, const cpxs_t *in, cpxs_t *out, int n, int step)
{
    const int p = n & 1 ? 5 : 2, m = n / p, turn = all / n;
    if (m == 1) for (int q = 0; q < p; q++) out[q] = in[q * step];
    else for (int q = 0; q < p; q++) spectrum(tw, all, in + q * step, out + q * m, m, step * p);
    if (p == 2) {
        for (int k = 0, at = 0; k < m; k++, at += turn) {
            const cpx_t w = tw[at]; const cpxs_t a = out[k], b = out[m + k];
            const num_t re = b.re * w.re - b.im * w.im, im = b.re * w.im + b.im * w.re;
            out[k] = (cpxs_t){ a.re + re, a.im + im }; out[m + k] = (cpxs_t){ a.re - re, a.im - im };
        }
        return;
    }
    /* five at a time: each turned to its place, then the five-cornered sums, which are the same numbers for all */
    static const float C1 = 0.30901699f, C2 = -0.80901699f, S1 = 0.95105652f, S2 = 0.58778525f;
    cpxs_t *o0 = out, *o1 = out + m, *o2 = out + 2 * m, *o3 = out + 3 * m, *o4 = out + 4 * m;
    for (int k = 0, at = 0; k < m; k++, at += turn) {
        const cpx_t w1 = tw[at], w2 = tw[2 * at], w3 = tw[3 * at], w4 = tw[4 * at];      /* 4 * at < all: k < n / 5 */
        const cpxs_t a0 = o0[k];
        const cpxs_t a1 = { o1[k].re * w1.re - o1[k].im * w1.im, o1[k].re * w1.im + o1[k].im * w1.re };
        const cpxs_t a2 = { o2[k].re * w2.re - o2[k].im * w2.im, o2[k].re * w2.im + o2[k].im * w2.re };
        const cpxs_t a3 = { o3[k].re * w3.re - o3[k].im * w3.im, o3[k].re * w3.im + o3[k].im * w3.re };
        const cpxs_t a4 = { o4[k].re * w4.re - o4[k].im * w4.im, o4[k].re * w4.im + o4[k].im * w4.re };
        const cpxs_t s1 = { a1.re + a4.re, a1.im + a4.im }, d1 = { a1.re - a4.re, a1.im - a4.im };
        const cpxs_t s2 = { a2.re + a3.re, a2.im + a3.im }, d2 = { a2.re - a3.re, a2.im - a3.im };
        const cpxs_t e1 = { a0.re + C1 * s1.re + C2 * s2.re, a0.im + C1 * s1.im + C2 * s2.im }, f1 = { S1 * d1.im + S2 * d2.im, -(S1 * d1.re + S2 * d2.re) };
        const cpxs_t e2 = { a0.re + C2 * s1.re + C1 * s2.re, a0.im + C2 * s1.im + C1 * s2.im }, f2 = { S2 * d1.im - S1 * d2.im, -(S2 * d1.re - S1 * d2.re) };
        o0[k] = (cpxs_t){ a0.re + s1.re + s2.re, a0.im + s1.im + s2.im };
        o1[k] = (cpxs_t){ e1.re + f1.re, e1.im + f1.im }; o4[k] = (cpxs_t){ e1.re - f1.re, e1.im - f1.im };
        o2[k] = (cpxs_t){ e2.re + f2.re, e2.im + f2.im }; o3[k] = (cpxs_t){ e2.re - f2.re, e2.im - f2.im };
    }
}
/* `made` samples of every slice, LANES at most: the first from the taps samples of sound at x, the first of which is sample `at` of all (as far as RATE
 * divides it), each other from the sound `every` samples on. Slice c goes to re[c * apart], im[c * apart] and those behind them. */
static void bank_run(bank_t *b, const int16_t *x, unsigned at, int made, float *re, float *im, size_t apart)
{
    const int L = b->every;
#if LANES == 1
    (void)made;
    for (int r = 0; r < L; r++) {
        float a = 0, s = 0;
        for (int i = r; i < b->taps; i += L) { a += b->hc[i] * x[i]; s += b->hs[i] * x[i]; }
        b->in[r] = (cpxs_t){ a, -s };
    }
#else
    for (int l = 0; l < LANES; l++) {        /* row by row of the low-pass: eight of L, and one tap more */
        const int16_t *y = x + (l < made ? l : 0) * L;
        float a[RATE / SLICES_SCAN_WIDTH] = { 0 }, s[RATE / SLICES_SCAN_WIDTH] = { 0 };
        for (int j = 0; j < 8 * L; j += L) for (int r = 0; r < L; r++) { const float v = y[j + r]; a[r] += b->hc[j + r] * v; s[r] += b->hs[j + r] * v; }
        a[0] += b->hc[8 * L] * y[8 * L]; s[0] += b->hs[8 * L] * y[8 * L];
        for (int r = 0; r < L; r++) { b->in[r].re[l] = a[r]; b->in[r].im[l] = -s[r]; }
    }
#endif
    spectrum(b->tw, L, b->in, b->out, L, 1);
    /* Back by as much as the sound has gone on. `at` is a whole number of samples of a slice, in which the middles of all slices, a width apart, turn as far */
    num_t c0 = all(0), s0 = all(0);
    for (int l = 0; l < LANES; l++) {
        const unsigned ph = (unsigned)((uint64_t)(at + (unsigned)(l * L)) * (unsigned)b->low % RATE);
        LANE(c0, l) = b->turn[ph]; LANE(s0, l) = b->turn[(ph + 3 * RATE / 4) % RATE];
    }
    for (int c = 0; c < b->chans; c++) {
        const num_t zr = c0 * b->out[c].re + s0 * b->out[c].im, zi = c0 * b->out[c].im - s0 * b->out[c].re;
        if (made == LANES) { memcpy(re + (size_t)c * apart, &zr, sizeof zr); memcpy(im + (size_t)c * apart, &zi, sizeof zi); }
        else for (int l = 0; l < made; l++) { re[(size_t)c * apart + (size_t)l] = LANE(zr, l); im[(size_t)c * apart + (size_t)l] = LANE(zi, l); }
    }
}

/* Sound as it comes, in pieces of any length: the samples that a slice's next sample still needs are kept here, so nobody has
 * to hand over old sound again. */
typedef struct { bank_t bank; int16_t *held; int have; uint64_t at; } stream_t;       /* at: the sample of all that held[0] is */
static void stream_free(stream_t *s) { bank_free(&s->bank); free(s->held); s->held = NULL; }
static bool stream_make(stream_t *s, int every)
{
    memset(s, 0, sizeof *s);
    if (!bank_make(&s->bank, every)) return false;
    s->held = room(sizeof(int16_t) * (size_t)(s->bank.taps + (LANES - 1) * every));
    if (!s->held) { bank_free(&s->bank); return false; }
    return true;
}
/* Sample m of a slice is of the sound around its sample m * every: before the first there is silence, half the low-pass long */
static void stream_start(stream_t *s)
{
    const int before = (s->bank.taps - 1) / 2;
    memset(s->held, 0, sizeof(int16_t) * (size_t)before);
    s->have = before; s->at = (uint64_t)(RATE - before % RATE);
}
/* Takes sound until samples of every slice are made, and says how many: `most` at most, which is one or more. pcm and n are what is left. 0: all was taken.
 * patient: nobody waits for them, so sound is held until there is enough for LANES, or for `most` */
static int stream_next(stream_t *s, const int16_t **pcm, size_t *n, float *re, float *im, size_t apart, int most, bool patient)
{
    const int taps = s->bank.taps, every = s->bank.every;
    if (most > LANES) most = LANES;
    size_t take = (size_t)(taps + (most - 1) * every - s->have);
    if (take > *n) take = *n;
    memcpy(s->held + s->have, *pcm, sizeof(int16_t) * take);
    s->have += (int)take; *pcm += take; *n -= take;
    const int made = s->have < taps ? 0 : (s->have - taps) / every + 1;
    if (!made || (patient && made < most)) return 0;
    bank_run(&s->bank, s->held, (unsigned)(s->at % RATE), made, re, im, apart);
    s->have -= made * every; s->at += (uint64_t)(made * every);
    memmove(s->held, s->held + made * every, sizeof(int16_t) * (size_t)s->have);
    return made;
}

/* ---- a song ---- */

struct slices {
    slices_plan_t plan;
    stream_t in;
    int first, last;                         /* the places a slice may lie at: the range that was asked for */
    int n, around, all;                      /* samples of a slice: in a block, in the 2.5 s on each side of it, and in both */
    int have;                                /* of them that are here; the first `around` are of the block before */
    float *re, *im;                          /* every place, `all` samples each */
    long fed, made;                          /* samples of sound taken, and that the blocks made so far hold */
    float *loud, *good;                      /* how much sound each place has in the block, and how good it is for a slice */
    cpx_t *tw; cpxs_t *ya;                   /* for trying places: a turn in `all` steps, and LANES places as they were heard */
    cpxs_t *pz;                              /* their spectra two seconds at a time, and room for three more as long */
    num_t *ef, *fits;                        /* the sound of each stretch of a second, and how the place fits itself at every place */
};

slices_t *slices_create(slices_plan_t plan, int low, int high)
{
    if (!plan_fits(plan)) return NULL;
    slices_t *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->plan = plan; s->n = span(plan); s->around = AROUND / plan.every; s->all = s->n + 2 * s->around;
    if (!stream_make(&s->in, plan.every)) { free(s); return NULL; }
    const int wide = RATE / plan.every;
    if (!low && !high) { low = SLICES_LOW; high = SLICES_HIGH; }
    s->first = low <= SLICES_LOW ? 0 : (low - SLICES_LOW + wide - 1) / wide;
    s->last = (high >= SLICES_HIGH ? SLICES_HIGH - SLICES_LOW : high - SLICES_LOW) / wide - 1;
    if (s->last >= s->in.bank.chans) s->last = s->in.bank.chans - 1;
    if (s->last < s->first) { slices_destroy(s); return NULL; }
    const size_t places = (size_t)s->in.bank.chans;
    s->re = outside(sizeof(float) * places * (size_t)s->all); s->im = outside(sizeof(float) * places * (size_t)s->all);
    const size_t sec = (size_t)(RATE / plan.every), two = 2 * sec;
    s->loud = inside(sizeof(float) * places); s->good = inside(sizeof(float) * places); s->tw = inside(sizeof(cpx_t) * (size_t)s->all); s->ya = inside(sizeof(cpxs_t) * (size_t)s->all);
    s->pz = inside(sizeof(cpxs_t) * ((size_t)s->all / sec + 2) * two); s->ef = inside(sizeof(num_t) * (size_t)(2 * s->all + 2)); s->fits = inside(sizeof(num_t) * (size_t)s->all);
    if (!s->re || !s->im || !s->loud || !s->good || !s->tw || !s->ya || !s->pz || !s->ef || !s->fits) { slices_destroy(s); return NULL; }
    for (int i = 0; i < s->all; i++) s->tw[i] = (cpx_t){ (float)cos(2 * M_PI * i / s->all), (float)-sin(2 * M_PI * i / s->all) };
    slices_start(s);
    return s;
}
void slices_destroy(slices_t *s)
{
    if (!s) return;
    stream_free(&s->in); free(s->re); free(s->im); free(s->loud); free(s->good); free(s->tw); free(s->ya); free(s->pz); free(s->ef); free(s->fits); free(s);
}
void slices_start(slices_t *s)
{
    stream_start(&s->in);
    s->fed = s->made = 0;
    /* before a song there is silence */
    s->have = s->around;
    for (int c = 0; c < s->in.bank.chans; c++) for (int m = 0; m < s->around; m++) s->re[(size_t)c * (size_t)s->all + m] = s->im[(size_t)c * (size_t)s->all + m] = 0;
}

/* WHERE THE SLICE GOES was found with 239 songs of every kind of sound in a library of 38,000, and tried on 240 others by other
 * artists, under one kind of noise: as loud at every pitch as hearing takes it. Whoever reads a print follows what each record
 * says, so a better rule needs no change there, and prints made by this one stay readable.
 *
 * It goes where it will be found again. That takes sound, and sound that is not like itself a little earlier or later: a held
 * tone fits anywhere, a tune fits in one place. And sound that does not come and go, further up rather than further down. So
 * the loudest places are looked at as they would be heard, with the 2.5 seconds on each side of the block, and each is laid on
 * itself everywhere else in those 10 seconds:
 *
 *     sound x root of Hz x (1 - the best fit elsewhere, as a share of the fit in place) ^ 3 / how much its loudness varies
 *
 * The place this chooses stands 10.0 spreads above the wrong places where the loudest place stands 7.9 (20 Hz wide under noise
 * as loud as the music), and no more is gained by trying more than the 16 loudest. A block that is silent everywhere has no
 * slice: its record says 0 Hz. */
static void block(slices_t *s, uint8_t *out)
{
    const bank_t *b = &s->in.bank;
    const int o0 = s->around, sec = RATE / s->plan.every, wide = sec, keep = keep_of(s->plan);
    float *loud = s->loud, *good = s->good;
    for (int c = 0; c < b->chans; c++) {
        const float *zr = s->re + (size_t)c * (size_t)s->all + o0, *zi = s->im + (size_t)c * (size_t)s->all + o0;
        float e = 0;
        for (int m = 0; m < s->n; m++) e += zr[m] * zr[m] + zi[m] * zi[m];
        loud[c] = c >= s->first && c <= s->last ? e : 0; good[c] = -1;
    }
    /* the loudest places, LANES of them at a time */
    for (int tried = 0; tried < TRIED; tried += LANES) {
        int at[LANES], got = 0;
        for (; got < LANES; got++) {
            int c = -1;
            for (int i = 0; i < b->chans; i++) if (good[i] == -1 && loud[i] > 0 && (c < 0 || loud[i] > loud[c])) c = i;
            if (c < 0) break;
            at[got] = c; good[c] = 0;
        }
        if (!got) break;
        const size_t all_of = (size_t)s->all;
        for (int l = 0; l < LANES; l++) {
            const float *zr = s->re + (size_t)at[l < got ? l : 0] * all_of, *zi = s->im + (size_t)at[l < got ? l : 0] * all_of;
            for (int m = 0; m < s->all; m++) { LANE(s->ya[m].re, l) = zr[m]; LANE(s->ya[m].im, l) = zi[m]; }
        }
        const cpxs_t *z = s->ya;
        /* Its bits, second by second, laid on it at every place of the 10 seconds: the spectrum of the one times that of the
         * other, turned back, is what the bits and the sound have together at each place. Place by place, sample by sample,
         * it took five times as long for the wide slice, and twice as long with the S31's SIMD on whole numbers.
         *
         * A second's bits are `sec` long, so laid on two seconds of the sound they give the fit at the first second's places
         * and one more, with nothing coming round. So the spectra are two seconds long: the sound's, each beginning a second
         * after the last (9, which all five seconds of bits share), and for each second of bits its own and five ways back.
         * 39 spectra of two seconds do what 11 of all ten seconds did, in two thirds of the time on the S31. */
        const int N = s->all, last = N - s->n, M = 2 * sec, pieces = N / sec - 1;
        num_t am = all(0), am2 = all(0), whole_sound = all(0);
        for (int m = 0; m < s->n; m++) {
            const num_t g2 = z[o0 + m].re * z[o0 + m].re + z[o0 + m].im * z[o0 + m].im; num_t g = g2;
            for (int l = 0; l < LANES; l++) LANE(g, l) = sqrtf(LANE(g2, l));
            am += g; am2 += g2;
        }
        /* How much sound each stretch of a second holds (ef), without doubles, which the chip works out by hand and which took
         * a third of all this: the sums run within one second each (pre), and a stretch is the rest of its second and the
         * start of the next. */
        num_t *pre = s->ef + N + 1, run = all(0);
        for (int m = 0; m < N; m++) {
            if (m % sec == 0) { whole_sound += run; run = all(0); }
            pre[m] = run; run += z[m].re * z[m].re + z[m].im * z[m].im;
            if (m % sec == sec - 1) s->ef[m - (sec - 1)] = run;                  /* a whole second, for now */
        }
        whole_sound += run;
        for (int j = 0; j + sec <= N; j++) if (j % sec) { const int c0 = j - j % sec; s->ef[j] = (s->ef[c0] - pre[j]) + pre[j + sec]; }
        const num_t still = 1e-9f * whole_sound;   /* a second with less sound than this has none */
        for (int o = 0; o <= last; o++) s->fits[o] = all(0);
        cpxs_t *kb = s->pz + (size_t)pieces * (size_t)M, *yb = kb + M, *xb = yb + M;
        const float by = 1 / ((float)M * (float)M);
        for (int j = 0; j < pieces; j++) spectrum(s->tw, N, s->ya + j * sec, s->pz + (size_t)j * (size_t)M, M, 1);
        for (int t = 0; (t + 1) * sec <= s->n; t++) {
            const int s0 = t * sec;
            for (int m = 0; m < M; m++) yb[m] = m < sec ? (cpxs_t){ where(z[o0 + s0 + m].re, all(0), all(1), all(-1)), where(z[o0 + s0 + m].im, all(0), all(1), all(-1)) } : (cpxs_t){ all(0), all(0) };
            spectrum(s->tw, N, yb, kb, M, 1);
            for (int q = 0; q * sec < last && q + t < pieces; q++) {
                /* the sound's times the bits' mirrored, and mirrored once more for the way back */
                const cpxs_t *zb = s->pz + (size_t)(q + t) * (size_t)M;
                for (int m = 0; m < M; m++) { const cpxs_t y = zb[m], k = kb[m]; yb[m] = (cpxs_t){ y.re * k.re + y.im * k.im, -(y.im * k.re - y.re * k.im) }; }
                spectrum(s->tw, N, yb, xb, M, 1);
                const num_t *e = s->ef + s0 + q * sec;
                const int upto = (q + 1) * sec >= last ? last - q * sec : sec - 1;       /* the last piece: its one place more */
                for (int r = 0; r <= upto; r++) s->fits[q * sec + r] += where(e[r], still, (xb[r].re * xb[r].re + xb[r].im * xb[r].im) * by / e[r], all(0));
            }
        }
        num_t other = all(0);
        for (int o = 0; o <= last; o++) if (abs(o - o0) >= 3) other = where(s->fits[o], other, s->fits[o], other);
        for (int l = 0; l < got; l++) {
            const float a = LANE(am, l), a2 = LANE(am2, l), own = LANE(s->fits[o0], l);
            const double varies = a > 0 ? fmax((double)a2 * s->n / ((double)a * a) - 1, 1e-3) : 1e-3;
            const double unlike = own > 0 ? fmax(1 - LANE(other, l) / own, 0.01) : 0.01;
            good[at[l]] = (float)(loud[at[l]] * sqrt((double)(b->low + at[l] * wide)) * unlike * unlike * unlike / varies);
        }
    }
    int best = -1;
    for (int c = 0; c < b->chans; c++) if (good[c] > 0 && (best < 0 || good[c] > good[best])) best = c;
    if (best < 0) for (int c = 0; c < b->chans; c++) if (loud[c] > 0 && (best < 0 || loud[c] > loud[best])) best = c;
    memset(out, 0, slices_record(s->plan));
    if (best >= 0) {
        const int hz = b->low + best * wide;
        const float *zr = s->re + (size_t)best * (size_t)s->all + o0, *zi = s->im + (size_t)best * (size_t)s->all + o0;
        out[0] = (uint8_t)(hz >> 8); out[1] = (uint8_t)hz;
        for (int m = 0; m * keep < s->n; m++) {
            if (zr[m * keep] > 0) out[(HEAD + 2 * m) >> 3] |= (uint8_t)(0x80 >> ((HEAD + 2 * m) & 7));
            if (zi[m * keep] > 0) out[(HEAD + 2 * m + 1) >> 3] |= (uint8_t)(0x80 >> ((HEAD + 2 * m + 1) & 7));
        }
    }
    /* the next block: what came after this one is what comes before that one */
    for (int c = 0; c < b->chans; c++) {
        memmove(s->re + (size_t)c * (size_t)s->all, s->re + (size_t)c * (size_t)s->all + s->n, sizeof(float) * (size_t)(s->all - s->n));
        memmove(s->im + (size_t)c * (size_t)s->all, s->im + (size_t)c * (size_t)s->all + s->n, sizeof(float) * (size_t)(s->all - s->n));
    }
    s->have -= s->n; s->made += (long)SLICES_BLOCK * RATE;
}
static bool take(slices_t *s, const int16_t **pcm, size_t *n, uint8_t *out)
{
    for (;;) {
        const int made = stream_next(&s->in, pcm, n, s->re + s->have, s->im + s->have, (size_t)s->all, s->all - s->have, true);
        if (!made) return false;
        if ((s->have += made) == s->all) { block(s, out); return true; }
    }
}
bool slices_put(slices_t *s, const int16_t **pcm, size_t *n, uint8_t *out)
{
    const size_t before = *n;
    const bool made = take(s, pcm, n, out);
    s->fed += (long)(before - *n);
    return made;
}
bool slices_end(slices_t *s, uint8_t *out)
{
    static const int16_t silence[512];
    if (s->made >= s->fed) { slices_start(s); return false; }      /* every sample is in a block */
    for (;;) {
        const int16_t *p = silence; size_t n = sizeof silence / sizeof silence[0];
        if (take(s, &p, &n, out)) return true;
    }
}

/* ---- what is heard ---- */

/* Every place of the last so many samples, as whole numbers, each place a row; filled as the sound comes */
typedef struct {
    stream_t in;
    int kept, room, count;                   /* samples of a place that are wanted, that there is room for, and that are here */
    float *r, *i;
    long long fed, made;                     /* samples of sound that came, and samples of a place made of them */
} store_t;
static void store_start(store_t *s) { stream_start(&s->in); s->count = 0; s->fed = s->made = 0; }
/* How far the sound has come past the middle of the n-th last sample of a place */
static long store_since(const store_t *s, int n) { return (long)(s->fed - (s->made - n) * s->in.bank.every); }
static void store_free(store_t *s) { stream_free(&s->in); free(s->r); free(s->i); memset(s, 0, sizeof *s); }
static bool store_make(store_t *s, int every, int kept)
{
    memset(s, 0, sizeof *s);
    if (!stream_make(&s->in, every)) return false;
    const size_t places = (size_t)s->in.bank.chans;
    s->kept = kept; s->room = kept + kept / 4 + 1;
    s->r = outside(sizeof(float) * places * (size_t)s->room); s->i = outside(sizeof(float) * places * (size_t)s->room);
    if (!s->r || !s->i) { store_free(s); return false; }
    store_start(s);
    return true;
}
static void store_put(store_t *s, const int16_t *pcm, size_t n)
{
    const int places = s->in.bank.chans;
    s->fed += (long long)n;
    for (;;) {
        if (s->count == s->room) {           /* full: the oldest go */
            const int drop = s->room - s->kept;
            for (int c = 0; c < places; c++) {
                memmove(s->r + (size_t)c * (size_t)s->room, s->r + (size_t)c * (size_t)s->room + drop, sizeof(float) * (size_t)s->kept);
                memmove(s->i + (size_t)c * (size_t)s->room, s->i + (size_t)c * (size_t)s->room + drop, sizeof(float) * (size_t)s->kept);
            }
            s->count = s->kept;
        }
        const int made = stream_next(&s->in, &pcm, &n, s->r + s->count, s->i + s->count, (size_t)s->room, s->room - s->count, false);
        if (!made) return;
        s->count += made; s->made += made;
    }
}
/* Which row the slice around hz is; -1: none */
static int store_place(const store_t *s, int hz)
{
    const int wide = RATE / s->in.bank.every, c = (hz - s->in.bank.low) / wide;
    return hz >= s->in.bank.low && c < s->in.bank.chans && (hz - s->in.bank.low) % wide == 0 ? c : -1;
}

/* A place as slices_fit wants it: for a print that holds every keep-th sample, what was heard sorted into keep rows, each every
 * keep-th sample from one of the first keep on, `row` long, with its squares added up beside it. Whatever sample of the sound a
 * kept sample of the song falls on, those that follow it lie in one row, side by side, for the sums. */
typedef struct { int hz, row; int16_t *qr, *qi; double *sum; } kept_t;
struct slices_heard {
    slices_plan_t plan;
    store_t heard;
    int n;                                   /* samples of a place that are compared: whole seconds; 0: not worked out */
    int most;                                /* no more of them than this; 0: all that is kept */
    int back;                                /* and not the last so many: older sound */
    kept_t **kept; int room, nkept;          /* every place that a song asked for since sound came last */
};

slices_heard_t *slices_heard_create(slices_plan_t plan)
{
    if (!plan_fits(plan)) return NULL;
    slices_heard_t *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->plan = plan;
    if (!store_make(&h->heard, plan.every, SLICES_LONG * RATE / plan.every)) { free(h); return NULL; }
    return h;
}
static void forget(slices_heard_t *h)
{
    for (int i = 0; i < h->nkept; i++) { free(h->kept[i]->qr); free(h->kept[i]->qi); free(h->kept[i]->sum); free(h->kept[i]); }
    h->nkept = 0; h->n = 0;
}
void slices_heard_destroy(slices_heard_t *h)
{
    if (!h) return;
    forget(h);
    store_free(&h->heard); free(h->kept); free(h);
}
void slices_heard_start(slices_heard_t *h) { forget(h); store_start(&h->heard); }
void slices_heard_put(slices_heard_t *h, const int16_t *pcm, size_t n) { forget(h); store_put(&h->heard, pcm, n); }

/* The slice of what was heard around hz; NULL: no memory, or there is none there */
static const kept_t *heard(slices_heard_t *h, int hz)
{
    for (int i = 0; i < h->nkept; i++) if (h->kept[i]->hz == hz) return h->kept[i];
    const int c = store_place(&h->heard, hz), keep = keep_of(h->plan), n = h->n, row = (n + keep - 1) / keep;
    if (c < 0) return NULL;
    if (h->nkept == h->room) {
        kept_t **more = realloc(h->kept, sizeof *more * (size_t)(h->room + 64));
        if (!more) return NULL;
        h->kept = more; h->room += 64;
    }
    kept_t *k = calloc(1, sizeof *k);
    if (!k) return NULL;
    k->hz = hz; k->row = row;
    k->qr = room(sizeof(int16_t) * (size_t)(keep * row)); k->qi = room(sizeof(int16_t) * (size_t)(keep * row));
    k->sum = inside(sizeof(double) * (size_t)(keep * (row + 1)));
    if (!k->qr || !k->qi || !k->sum) { free(k->qr); free(k->qi); free(k->sum); free(k); return NULL; }
    /* the last n that came, as whole numbers as large as 16 bits hold: a copy inside the chip, of this place only */
    const float *sr = h->heard.r + (size_t)c * (size_t)h->heard.room + (h->heard.count - h->back - n), *si = h->heard.i + (size_t)c * (size_t)h->heard.room + (h->heard.count - h->back - n);
    float most = 0;
    for (int m = 0; m < n; m++) { if (fabsf(sr[m]) > most) most = fabsf(sr[m]); if (fabsf(si[m]) > most) most = fabsf(si[m]); }
    const float g = most > 0 ? 32767 / most : 0;
    for (int r = 0; r < keep; r++) {
        double *s = k->sum + (size_t)r * (size_t)(row + 1);
        s[0] = 0;
        for (int j = 0; j < row; j++) {
            const int m = r + j * keep;
            const int16_t a = m < n ? (int16_t)lrintf(sr[m] * g) : 0, b = m < n ? (int16_t)lrintf(si[m] * g) : 0;
            k->qr[r * row + j] = a; k->qi[r * row + j] = b; s[j + 1] = s[j] + (double)a * a + (double)b * b;
        }
    }
    h->kept[h->nkept++] = k;
    return k;
}

/* How many samples of a place are compared: the whole seconds that came last */
static int heard_n(slices_heard_t *h)
{
    const int sec = RATE / h->plan.every;
    if (!h->n) { int c = (h->heard.count < h->heard.kept ? h->heard.count : h->heard.kept) - h->back; if (c < 0) c = 0; if (h->most && c > h->most) c = h->most; h->n = c / sec * sec; }
    return h->n;
}
/* What was heard, laid on a song wherever its first sample falls on one of the song's samples from..to, counted from the
 * song's beginning. print: the records of `blocks` blocks from block `first` on; seconds of other blocks don't count, and a
 * place counts if `least` seconds do. all: what each place has, 0 for one that doesn't count; NULL: nobody wants that */
static float fit(slices_heard_t *h, const uint8_t *print, int first, int blocks, long from, long to, int least, long *at, float *all)
{
    const slices_plan_t p = h->plan;
    const int per = samples(p), sec = RATE / p.every, keep = keep_of(p), ks = sec / keep, n = heard_n(h);
    const size_t R = slices_record(p);
    if (n < SLICES_LEAST * sec || to < from || blocks < 1) return 0;

    /* the song's bits as 1 and -1, and for each of its blocks the slice of what was heard that goes with it. Every second of
     * the song has a row of its own that begins at an address 16 divides, so that the sums below always have one such: the
     * two signs of a sample in two rows. */
    const int secs = blocks * SLICES_BLOCK, row = (ks + 7) & ~7;
    const size_t rows = (size_t)secs * (size_t)row;
    int16_t *bits = room(sizeof(int16_t) * 2 * rows);
    const kept_t **with = malloc(sizeof *with * (size_t)blocks);
    float best = 0;
    if (!bits || !with) goto out;
    memset(bits, 0, sizeof(int16_t) * 2 * rows);
    for (int b = 0; b < blocks; b++) {
        const uint8_t *r = print + R * (size_t)b;
        const int hz = slices_hz(r);
        int16_t *a = bits + (size_t)b * SLICES_BLOCK * (size_t)row;
        with[b] = hz ? heard(h, hz) : NULL;
        for (int m = 0; m < 2 * per; m++)
            a[(m & 1 ? rows : 0) + (size_t)(m / 2 / ks * row + m / 2 % ks)] = r[(HEAD + m) >> 3] & (0x80 >> ((HEAD + m) & 7)) ? 1 : -1;
    }
    for (long l = from; l <= to; l++) {
        double score = 0; int pieces = 0;
        for (int m = l < 0 ? (int)-l : 0; m < n; ) {                           /* second by second of the song */
            const long second = (l + m) / sec; const int q = (int)(second - (long)first * SLICES_BLOCK);
            const int end = (second + 1) * sec - l < n ? (int)((second + 1) * sec - l) : n;
            /* the first sample of this second that the print holds, and how many of them were heard */
            const int o = (int)(l + m - second * sec), m1 = m + (keep - o % keep) % keep, c = m1 < end ? (end - m1 + keep - 1) / keep : 0;
            m = end;
            if (q < 0 || q >= secs || !c) continue;
            const kept_t *w = with[q / SLICES_BLOCK];
            if (!w) continue;
            const int j = m1 / keep;
            const int16_t *ar = bits + (size_t)q * (size_t)row + (size_t)((l + m1 - second * sec) / keep), *ai = ar + rows;
            const int16_t *hr = w->qr + (size_t)(m1 % keep) * (size_t)w->row + j, *hi = w->qi + (size_t)(m1 % keep) * (size_t)w->row + j;
            const double *sq = w->sum + (size_t)(m1 % keep) * (size_t)(w->row + 1) + j;
            const double e = sq[c] - sq[0];
            const double xr = (double)(sums(hr, ar, c) + sums(hi, ai, c));
            const double xi = (double)(sums(hi, ar, c) - sums(hr, ai, c));
            if (e > 0) { score += (xr * xr + xi * xi) / e / 2; pieces++; }
        }
        if (all) all[l - from] = 0;
        if (pieces < least) continue;
        score /= pieces;
        if (all) all[l - from] = (float)score;
        if (score > best) { best = (float)score; if (at) *at = l * p.every + store_since(&h->heard, n + h->back); }
    }
out:
    free(bits); free(with);
    return best;
}
float slices_fit(slices_heard_t *h, const uint8_t *print, int blocks, long *at)
{
    return fit(h, print, 0, blocks, 0, (long)blocks * span(h->plan) - heard_n(h), 1, at, NULL);
}
static long down(long a, long b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
void slices_near(slices_heard_t *h, long at, long around, int *first, int *blocks)
{
    const long since = store_since(&h->heard, heard_n(h) + h->back), block = (long)SLICES_BLOCK * RATE;
    long a = down(at - around - since, block), b = down(at + around - since + (long)heard_n(h) * h->plan.every, block);
    if (a < 0) a = 0;
    *first = (int)a; *blocks = b < a ? 0 : (int)(b - a + 1);
}
float slices_fit_near(slices_heard_t *h, const uint8_t *records, int first, int blocks, long at, long around, long *found)
{
    const long since = store_since(&h->heard, heard_n(h) + h->back), every = h->plan.every;
    return fit(h, records, first, blocks, down(at - around - since, every), down(at + around - since + every - 1, every), SLICES_LEAST, found, NULL);
}

/* ---- a scan: every block of a library, layer by layer, each with the blocks of its song around it ---- */

#define SCAN_SEC   (RATE / (RATE / SLICES_SCAN_WIDTH))       /* samples of a slice in a second: 20, two signs each */
#define SCAN_N     (SLICES_SCAN * SCAN_SEC)                  /* samples heard that a scan lays blocks on */
#define SCAN_PER   (SLICES_BLOCK * SCAN_SEC)
#define SCAN_REC   (HEAD / 8 + SLICES_BLOCK * SCAN_SEC / 4)  /* bytes of a record: 27 */
#define SCAN_FIRST 1                                         /* the seconds of a block that are laid on every place: this and the next */
#define SCAN_HANDS 4
/* What is held of a track: its two blocks before, the best places of the later one, and the best that was found */
typedef struct { uint8_t rec[2][SCAN_REC]; int16_t m[SLICES_SCAN_TOPS]; uint16_t block; uint8_t have, told; int32_t best, at; } scan_track_t;
struct slices_scan_hand {
    slices_scan_t *sc;
    uint32_t *wr, *wi;                       /* the place of the block in hand, copied inside the chip */
    double all, squares; long counted;       /* what a block with its neighbours has at a place it was tried at */
};
struct slices_scan {
    slices_plan_t plan; uint32_t tracks;
    store_t heard;                           /* every place of the last SLICES_SCAN seconds and a little more */
    long since;                              /* how far the sound had come past their beginning */
    bool part;
    int places;
    uint32_t *wr, *wi;                       /* their signs, place by place: word m holds the second that ends with sample m, the
                                              * earliest lowest. Outside the chip; a hand copies the place it needs */
#ifdef NEON
    uint64_t *pair;                          /* the same signs as a record has them, two words for each m: see scan_sec */
#endif
    scan_track_t *track;                     /* outside the chip, too */
    slices_scan_hand_t hand[SCAN_HANDS]; int hands;
};
static uint8_t scan_even[256], scan_odd[256];                /* of a byte of a record: its 4 first signs, its 4 second signs */

static bool scan_hand_make(slices_scan_t *sc, slices_scan_hand_t *h)
{
    h->sc = sc; h->wr = inside(sizeof(uint32_t) * SCAN_N); h->wi = inside(sizeof(uint32_t) * SCAN_N);
    return h->wr && h->wi;
}
slices_scan_t *slices_scan_create(slices_plan_t plan, uint32_t tracks)
{
    if (!plan_fits(plan) || plan.every != RATE / SLICES_SCAN_WIDTH || keep_of(plan) != 1 || !tracks) return NULL;
    slices_scan_t *sc = calloc(1, sizeof *sc);
    if (!sc) return NULL;
    for (int b = 0; b < 256; b++) {
        scan_even[b] = (uint8_t)((b >> 7 & 1) | (b >> 5 & 1) << 1 | (b >> 3 & 1) << 2 | (b >> 1 & 1) << 3);
        scan_odd[b] = (uint8_t)((b >> 6 & 1) | (b >> 4 & 1) << 1 | (b >> 2 & 1) << 2 | (b & 1) << 3);
    }
    sc->plan = plan; sc->tracks = tracks;
    if (!store_make(&sc->heard, plan.every, SCAN_N)) { slices_scan_destroy(sc); return NULL; }
    sc->places = sc->heard.in.bank.chans;
    sc->wr = outside(sizeof(uint32_t) * SCAN_N * (size_t)sc->places); sc->wi = outside(sizeof(uint32_t) * SCAN_N * (size_t)sc->places);
    sc->track = outside(sizeof(scan_track_t) * tracks);
#ifdef NEON
    if (!(sc->pair = malloc(sizeof(uint64_t) * 2 * SCAN_N * (size_t)sc->places))) { slices_scan_destroy(sc); return NULL; }
#endif
    sc->hands = 1;
    if (!sc->wr || !sc->wi || !sc->track || !scan_hand_make(sc, &sc->hand[0])) { slices_scan_destroy(sc); return NULL; }
    return sc;
}
slices_scan_hand_t *slices_scan_hand(slices_scan_t *sc)
{
    if (sc->hands == SCAN_HANDS || !scan_hand_make(sc, &sc->hand[sc->hands])) return NULL;
    return &sc->hand[sc->hands++];
}
void slices_scan_destroy(slices_scan_t *sc)
{
    if (!sc) return;
    for (int i = 0; i < SCAN_HANDS; i++) { free(sc->hand[i].wr); free(sc->hand[i].wi); }
#ifdef NEON
    free(sc->pair);
#endif
    store_free(&sc->heard); free(sc->wr); free(sc->wi); free(sc->track); free(sc);
}
void slices_scan_start(slices_scan_t *sc) { store_start(&sc->heard); sc->part = false; }
void slices_scan_heard(slices_scan_t *sc, const int16_t *pcm, size_t n)
{
    store_put(&sc->heard, pcm, n);           /* what a scan is going through stays what it was when it began */
}
bool slices_scan_part(slices_scan_t *sc)
{
    if (sc->heard.count < SCAN_N) return false;
    const int from = sc->heard.count - SCAN_N;
    sc->since = store_since(&sc->heard, SCAN_N);
    for (int c = 0; c < sc->places; c++) {
        const float *re = sc->heard.r + (size_t)c * (size_t)sc->heard.room + from, *im = sc->heard.i + (size_t)c * (size_t)sc->heard.room + from;
        uint32_t *wr = sc->wr + (size_t)c * SCAN_N, *wi = sc->wi + (size_t)c * SCAN_N, r = 0, i = 0;
        for (int m = 0; m < SCAN_N; m++) {
            r >>= 1; i >>= 1;
            if (re[m] > 0) r |= 1u << (SCAN_SEC - 1);
            if (im[m] > 0) i |= 1u << (SCAN_SEC - 1);
            wr[m] = r; wi[m] = i;
        }
#ifdef NEON
        uint64_t *pair = sc->pair + (size_t)c * 2 * SCAN_N, as = 0, turned = 0;
        const uint64_t second = ((uint64_t)1 << 2 * SCAN_SEC) - 1;
        for (int m = 0; m < SCAN_N; m++) {
            const unsigned a = re[m] > 0, b = im[m] > 0;
            as = (as << 2 | a << 1 | b) & second; turned = (turned << 2 | (b ^ 1) << 1 | a) & second;
            pair[2 * m] = __builtin_bswap64(as << (64 - 2 * SCAN_SEC)); pair[2 * m + 1] = __builtin_bswap64(turned << (64 - 2 * SCAN_SEC));
        }
#endif
    }
    memset(sc->track, 0, sizeof(scan_track_t) * sc->tracks);
    for (int i = 0; i < sc->hands; i++) { sc->hand[i].all = sc->hand[i].squares = 0; sc->hand[i].counted = 0; }
    sc->part = true;
    return true;
}
/* A second of a block on a second heard, signs on signs: a few XORs and counts of ones */
static inline int scan_sec(uint32_t wr, uint32_t wi, uint32_t br, uint32_t bi)
{
    const int xr = SCAN_SEC - __builtin_popcount(wr ^ br) - __builtin_popcount(wi ^ bi), xi = __builtin_popcount(wr ^ bi) - __builtin_popcount(wi ^ br);
    return xr * xr + xi * xi;
}
/* Second k of a record, a word of its first signs and one of its second ones; no dividing, the chip is slow at it */
static inline void scan_words(const uint8_t *rec, int k, uint32_t *br, uint32_t *bi)
{
    const uint8_t *p = rec + HEAD / 8 + k * (SCAN_SEC / 4);
    uint32_t r = 0, i = 0;
    for (int j = 0; j < SCAN_SEC / 4; j++) { r |= (uint32_t)scan_even[p[j]] << (4 * j); i |= (uint32_t)scan_odd[p[j]] << (4 * j); }
    *br = r; *bi = i;
}
#ifdef NEON
/* With SIMD a second of a record stays as it is, 5 bytes of both signs in turn. What was heard has them so as well, and once more a quarter turn on
 * (the second signs the other way round, then the first): the signs that differ from the one say the real part, from the other the imaginary one. */
static inline uint64_t scan_second(const uint8_t *rec, int k) { uint64_t w = 0; memcpy(&w, rec + HEAD / 8 + k * (SCAN_SEC / 4), SCAN_SEC / 4); return w; }
typedef struct { const uint64_t *wr; uint64_t w[SLICES_BLOCK]; } scan_block_t;
static bool scan_open(const slices_scan_t *sc, const uint8_t *rec, scan_block_t *o)
{
    const int hz = slices_hz(rec), c = hz ? store_place(&sc->heard, hz) : -1;
    if (c < 0) { o->wr = NULL; return false; }
    o->wr = sc->pair + (size_t)c * 2 * SCAN_N;
    for (int k = 0; k < SLICES_BLOCK; k++) o->w[k] = scan_second(rec, k);
    return true;
}
/* Every second of block number b that was heard, when sample `first` of the song is the first that was heard */
static inline int scan_whole(const scan_block_t *o, int b, int first)
{
    int32x4_t s = vdupq_n_s32(0);
    if (!o->wr) return 0;
    for (int k = 0, m = b * SCAN_PER + SCAN_SEC - 1 - first; k < SLICES_BLOCK; k++, m += SCAN_SEC) {
        if (m < SCAN_SEC - 1 || m >= SCAN_N) continue;
        const uint8x16_t differ = vcntq_u8(vreinterpretq_u8_u64(veorq_u64(vld1q_u64(o->wr + 2 * m), vdupq_n_u64(o->w[k]))));
        const int32x4_t x = vreinterpretq_s32_u64(vpaddlq_u32(vpaddlq_u16(vpaddlq_u8(differ))));
        const int32x4_t d = vsubq_s32(x, vreinterpretq_s32_u64(vdupq_n_u64(SCAN_SEC)));
        s = vmlaq_s32(s, d, d);
    }
    return vgetq_lane_s32(s, 0) + vgetq_lane_s32(s, 2);
}
/* Two seconds of a block, one on the seconds that end with the 16 samples from m on, the other on those a second later: as scan_sec has it, 16 at once.
 * A word's 4 bytes come apart as it is read, and the signs of 20 samples are in three of them. */
static inline int8x16_t scan_differ(const uint8x16x4_t *w, uint32_t b)
{
    return vreinterpretq_s8_u8(vaddq_u8(vaddq_u8(vcntq_u8(veorq_u8(w->val[0], vdupq_n_u8((uint8_t)b))), vcntq_u8(veorq_u8(w->val[1], vdupq_n_u8((uint8_t)(b >> 8))))),
        vcntq_u8(veorq_u8(w->val[2], vdupq_n_u8((uint8_t)(b >> 16))))));
}
static inline void scan_16(const uint32_t *wr, const uint32_t *wi, const uint32_t br[2], const uint32_t bi[2], uint16_t s[16])
{
    int16x8_t lo = vdupq_n_s16(0), hi = lo;
    for (int k = 0; k < 2; k++) {
        const uint8x16x4_t r = vld4q_u8((const uint8_t *)(wr + k * SCAN_SEC)), i = vld4q_u8((const uint8_t *)(wi + k * SCAN_SEC));
        const int8x16_t xr = vsubq_s8(vsubq_s8(vdupq_n_s8(SCAN_SEC), scan_differ(&r, br[k])), scan_differ(&i, bi[k])), xi = vsubq_s8(scan_differ(&r, bi[k]), scan_differ(&i, br[k]));
        lo = vmlal_s8(vmlal_s8(lo, vget_low_s8(xr), vget_low_s8(xr)), vget_low_s8(xi), vget_low_s8(xi));
        hi = vmlal_s8(vmlal_s8(hi, vget_high_s8(xr), vget_high_s8(xr)), vget_high_s8(xi), vget_high_s8(xi));
    }
    vst1q_u16(s, vreinterpretq_u16_s16(lo)); vst1q_u16(s + 8, vreinterpretq_u16_s16(hi));
}
#else
typedef struct { const uint32_t *wr, *wi; uint32_t br[SLICES_BLOCK], bi[SLICES_BLOCK]; } scan_block_t;
static bool scan_open(const slices_scan_t *sc, const uint8_t *rec, scan_block_t *o)
{
    const int hz = slices_hz(rec), c = hz ? store_place(&sc->heard, hz) : -1;
    if (c < 0) { o->wr = NULL; return false; }
    o->wr = sc->wr + (size_t)c * SCAN_N; o->wi = sc->wi + (size_t)c * SCAN_N;
    for (int k = 0; k < SLICES_BLOCK; k++) scan_words(rec, k, &o->br[k], &o->bi[k]);
    return true;
}
/* Every second of block number b that was heard, when sample `first` of the song is the first that was heard */
static inline int scan_whole(const scan_block_t *o, int b, int first)
{
    int s = 0;
    if (!o->wr) return 0;
    for (int k = 0, m = b * SCAN_PER + SCAN_SEC - 1 - first; k < SLICES_BLOCK; k++, m += SCAN_SEC)
        if (m >= SCAN_SEC - 1 && m < SCAN_N) s += scan_sec(o->wr[m], o->wi[m], o->br[k], o->bi[k]);
    return s;
}
#endif
/* The later block that is held of a track, at its best places, give or take a sample: every second of it, of the block before
 * and of the block after that was heard. after: NULL where the track ends. */
static void scan_expand(const slices_scan_t *sc, slices_scan_hand_t *h, scan_track_t *t, const uint8_t *after)
{
    scan_block_t own, before, next;
    bool any = false;
    for (int i = 0; i < SLICES_SCAN_TOPS; i++) any |= t->m[i] >= 0;
    if (!any) return;
    scan_open(sc, t->rec[1], &own);
    before.wr = next.wr = NULL;
    if (t->have > 1) scan_open(sc, t->rec[0], &before);
    if (after) scan_open(sc, after, &next);
    const int b = t->block;
    for (int i = 0; i < SLICES_SCAN_TOPS; i++) {
        if (t->m[i] < 0) continue;
        const int at = b * SCAN_PER + (SCAN_FIRST + 1) * SCAN_SEC - 1 - t->m[i];
        for (int first = at - 1; first <= at + 1; first++) {
            const int s = scan_whole(&own, b, first) + scan_whole(&before, b - 1, first) + scan_whole(&next, b + 1, first);
            h->all += s; h->squares += (double)s * s; h->counted++;
            if (s > t->best) { t->best = s; t->at = first; }
        }
    }
}
/* One more place, m, that has s: is it among the best? */
static inline void scan_top(int top[SLICES_SCAN_TOPS], int16_t at[SLICES_SCAN_TOPS], int s, int m)
{
    if (s <= top[SLICES_SCAN_TOPS - 1]) return;
    int i = SLICES_SCAN_TOPS - 1;
    for (; i > 0 && s > top[i - 1]; i--) { top[i] = top[i - 1]; at[i] = at[i - 1]; }
    top[i] = s; at[i] = (int16_t)m;
}
void slices_scan_hand_block(slices_scan_hand_t *h, uint32_t song, int block, const uint8_t *record)
{
    slices_scan_t *sc = h->sc;
    if (!sc->part || song >= sc->tracks || block < 0 || block > 0xffff) return;
    scan_track_t *t = &sc->track[song];
    if (t->have && block != t->block + 1) {  /* not the next one: what is held has no block after it */
        if (!t->told) scan_expand(sc, h, t, NULL);
        t->have = 0;
    }
    if (t->have) scan_expand(sc, h, t, record);
    /* this block: two of its seconds on every place they lie wholly within what was heard; its best places are held until the
     * block after it comes */
    int top[SLICES_SCAN_TOPS] = { 0 }; int16_t m3[SLICES_SCAN_TOPS];
    for (int i = 0; i < SLICES_SCAN_TOPS; i++) m3[i] = -1;
    const int hz = slices_hz(record), c = hz ? store_place(&sc->heard, hz) : -1;
    if (c >= 0) {
#ifdef NEON
        const uint32_t *wr = sc->wr + (size_t)c * SCAN_N, *wi = sc->wi + (size_t)c * SCAN_N;
#else
        memcpy(h->wr, sc->wr + (size_t)c * SCAN_N, sizeof(uint32_t) * SCAN_N); memcpy(h->wi, sc->wi + (size_t)c * SCAN_N, sizeof(uint32_t) * SCAN_N);
        const uint32_t *wr = h->wr, *wi = h->wi;
#endif
        uint32_t br0, bi0, br1, bi1;
        scan_words(record, SCAN_FIRST, &br0, &bi0); scan_words(record, SCAN_FIRST + 1, &br1, &bi1);
        int m = SCAN_SEC - 1;
#ifdef NEON
        const uint32_t br[2] = { br0, br1 }, bi[2] = { bi0, bi1 };
        for (; m + 15 + SCAN_SEC < SCAN_N; m += 16) {
            uint16_t s[16];
            scan_16(wr + m, wi + m, br, bi, s);
            if (vmaxvq_u16(vmaxq_u16(vld1q_u16(s), vld1q_u16(s + 8))) <= top[SLICES_SCAN_TOPS - 1]) continue;
            for (int l = 0; l < 16; l++) scan_top(top, m3, s[l], m + l);
        }
#endif
        for (; m + SCAN_SEC < SCAN_N; m++) scan_top(top, m3, scan_sec(wr[m], wi[m], br0, bi0) + scan_sec(wr[m + SCAN_SEC], wi[m + SCAN_SEC], br1, bi1), m);
    }
    memcpy(t->rec[0], t->rec[1], SCAN_REC); memcpy(t->rec[1], record, SCAN_REC); memcpy(t->m, m3, sizeof m3);
    t->block = (uint16_t)block; t->told = 0;
    if (t->have < 2) t->have++;
}
void slices_scan_block(slices_scan_t *sc, uint32_t song, int block, const uint8_t *record) { slices_scan_hand_block(&sc->hand[0], song, block, record); }
int slices_scan_best(slices_scan_t *sc, slices_hit_t out[SLICES_BEST], slices_kin_t kin, void *arg)
{
    if (!sc->part) return 0;
    /* the last block of every track has no block after it */
    for (uint32_t i = 0; i < sc->tracks; i++) if (sc->track[i].have && !sc->track[i].told) { scan_expand(sc, &sc->hand[0], &sc->track[i], NULL); sc->track[i].told = 1; }
    double all = 0, squares = 0; long counted = 0;
    for (int i = 0; i < sc->hands; i++) { all += sc->hand[i].all; squares += sc->hand[i].squares; counted += sc->hand[i].counted; }
    const double mean = counted ? all / counted : 0, spread = counted > 1 ? sqrt(fmax(0, squares / counted - mean * mean)) : 0;
    int n = 0;
    for (; n < SLICES_BEST; n++) {
        const scan_track_t *best = NULL; uint32_t which = 0;
        for (uint32_t k = 0; k < sc->tracks; k++) {
            const scan_track_t *t = &sc->track[k];
            if (t->best <= 0 || (best && t->best <= best->best)) continue;
            bool taken = false;              /* a song once, and its other lengths and copies not at all */
            for (int i = 0; i < n && !taken; i++) taken = out[i].song == k || (kin && kin(arg, out[i].song, k));
            if (!taken) { best = t; which = k; }
        }
        if (!best) break;
        /* a second of signs that has nothing to do with what was heard has 2 * SCAN_SEC */
        out[n] = (slices_hit_t){ .song = which, .like = (float)best->best / (2 * SCAN_SEC * SLICES_SCAN),
            .worth = spread > 0 ? (float)((best->best - mean) / spread) : 0, .at = (long)best->at * sc->plan.every + sc->since };
    }
    return n;
}

/* ---- which song is on, and where in it: scans, the songs they name, and the one that is followed ---- */

#define FIND_KEPT    24                      /* songs with a place that are kept between scans */
#define FIND_AROUND  (RATE / 10)             /* a song is looked for this far either side of where it should be */
#define FIND_SAME    (RATE * 3 / 10)         /* a song that a scan names again this near is the one that is kept */
#define FIND_WIDE    4                       /* blocks of the wide print that a stretch and half a second either side lie in */
#define FIND_TWINS   0.4f                    /* two prints as alike as this where the songs are now: one recording */
#define FIND_BLOCKS  16
/* shift: where the song is, less the sound that has come. born: how much sound had come when the scan that named it began */
/* seen: the shift it was found at last. done: how much sound had come at the end of the last stretch it was laid on; sum,
 * stretches: what those added up to; first: what the scan's own sound counts for. wide: has it a wide print? 1, or -1; 0: not asked yet */
/* from: the sound that counts for it began there */
typedef struct { uint32_t song; int64_t shift, seen, born, done, from; float like, sure, sum, first; int stretches; bool old; int8_t wide; } find_song_t;
struct slices_find {
    slices_plan_t plan;
    slices_plan_t wide; slices_heard_t *big; uint8_t *rec; size_t big_rec;       /* the wide print, when there is one */
    slices_scan_t *scan; slices_heard_t *heard;
    int64_t fed, part;                       /* samples of sound so far; and when the scan began */
    bool scanning;
    find_song_t kept[FIND_KEPT]; int nkept;
    bool on; find_song_t now; int64_t good;  /* the song that is on; and how much sound had come when it fitted last */
    int64_t fresh; float well;               /* and when its last SLICES_NEW_SECONDS alone did; how it has been fitting, -1: not seen yet */
    struct { int64_t shift; float like; } at[SLICES_PLACES]; int places;          /* where in it the sound fits, the best first */
    bool settled; int64_t laid;              /* only one of them is left; and when the whole song was laid on last */
};
slices_find_t *slices_find_create(slices_plan_t plan, slices_plan_t wide, uint32_t tracks)
{
    slices_find_t *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->plan = plan;
    f->scan = slices_scan_create(plan, tracks); f->heard = f->scan ? slices_heard_create(plan) : NULL;
    if (wide.every) { f->wide = wide; f->big_rec = slices_record(wide); f->big = slices_heard_create(wide); f->rec = malloc(FIND_WIDE * f->big_rec); }
    if (!f->scan || !f->heard || slices_record(plan) != SCAN_REC || (wide.every && (!f->big || !f->rec))) { slices_find_destroy(f); return NULL; }
    return f;
}
void slices_find_destroy(slices_find_t *f)
{
    if (!f) return;
    slices_scan_destroy(f->scan); slices_heard_destroy(f->heard); if (f->big) slices_heard_destroy(f->big); free(f->rec); free(f);
}
void slices_find_start(slices_find_t *f)
{
    slices_scan_start(f->scan); slices_heard_start(f->heard); if (f->big) slices_heard_start(f->big);
    f->fed = 0; f->scanning = f->on = false; f->nkept = 0;
}
void slices_find_heard(slices_find_t *f, const int16_t *pcm, size_t n)
{
    slices_scan_heard(f->scan, pcm, n); slices_heard_put(f->heard, pcm, n); if (f->big) slices_heard_put(f->big, pcm, n);
    f->fed += (int64_t)n;
}
bool slices_find_part(slices_find_t *f)
{
    if (f->on || !slices_scan_part(f->scan)) return false;
    f->part = f->fed; f->scanning = true;
    return true;
}
slices_scan_t *slices_find_scan(slices_find_t *f) { return f->scan; }
void slices_find_all(slices_find_t *f)
{
    slices_hit_t hit[SLICES_BEST];
    if (!f->scanning) return;
    f->scanning = false;
    const int n = slices_scan_best(f->scan, hit, NULL, NULL);
    for (int i = 0; i < n; i++) {
        const int64_t shift = (int64_t)hit[i].at - f->part;
        int k = 0, worst = 0;
        for (; k < f->nkept; k++) {
            if (f->kept[k].song == hit[i].song && llabs(f->kept[k].shift - shift) <= FIND_SAME) break;
            if (f->kept[k].like < f->kept[worst].like) worst = k;
        }
        if (k < f->nkept) continue;          /* it is kept, and where it is has been followed since */
        if (f->nkept < FIND_KEPT) k = f->nkept++; else k = worst;
        f->kept[k] = (find_song_t){ .song = hit[i].song, .shift = shift, .seen = shift, .born = f->part, .done = f->part, .from = f->part - (int64_t)SLICES_SCAN * RATE, .like = 0 };      /* not laid on yet */
    }
}
/* How many seconds of what was heard are laid on a song */
static void find_use(slices_find_t *f, int seconds, int64_t before)
{
    const int most = seconds * (RATE / f->plan.every), back = (int)(before / f->plan.every);
    if (f->heard->most != most || f->heard->back != back) { forget(f->heard); f->heard->most = most; f->heard->back = back; }
    if (!f->big) return;
    const int more = seconds * (RATE / f->wide.every), behind = (int)(before / f->wide.every);
    if (f->big->most != more || f->big->back != behind) { forget(f->big); f->big->most = more; f->big->back = behind; }
}
/* A song laid on near where it should be now: how like, and where it is. -1: it has ended, or cannot be read */
static float find_fit(slices_find_t *f, find_song_t *s, slices_read_t read, void *arg)
{
    uint8_t rec[FIND_BLOCKS * SCAN_REC];
    const long at = (long)(s->shift + f->fed);
    int first, blocks;
    slices_near(f->heard, at, FIND_AROUND, &first, &blocks);
    if (blocks > FIND_BLOCKS) blocks = FIND_BLOCKS;
    const int got = blocks > 0 ? read(arg, s->song, first, blocks, rec) : 0;
    if (got <= 0) return -1;
    long found = at;
    const float like = slices_fit_near(f->heard, rec, first, got, at, FIND_AROUND, &found);
    s->seen = like > 0 ? (int64_t)found - f->fed : s->shift;
    return like;
}
/* A song that a scan named, on the stretch of sound that came last: at its place and up to half a second either side of it.
 * What it has at its place, give or take a sample, less what it usually has away from it: a stretch that is aligned adds, one
 * where the song fits as well elsewhere adds nothing, one where it fits better elsewhere takes away. In spreads: what one
 * stretch of a wrong song that a scan named varies by (0.37, of 120,000). One that adds a spread or more is laid on in the
 * wide print as well, whose samples are 6 ms apart and whose slices lie elsewhere: the 0.15 s around its place, less as much
 * beside it, three times on either side, in that print's spreads (0.49). Its place is the scan's, not where the narrow print fits best just now:
 * that is more than 50 ms off in 15 % of the stretches in noise, the scan's in 8 %, and with a tenth of a second the song then lay beside it and
 * counted against itself. Over 75 ms the scan's is off in 3 %. The right song adds 11 and 52 of them at noise
 * as loud as the music. false: it has ended. */
#define FIND_OFF 10                          /* samples of the slice either side: half a second */
#define FIND_BESIDE 3
static bool find_stretch(slices_find_t *f, find_song_t *s, slices_read_t read, slices_read_t wide, void *arg, float *adds)
{
    uint8_t rec[FIND_BLOCKS * SCAN_REC];
    const long at = (long)(s->shift + f->fed), every = f->plan.every;
    int first, blocks;
    slices_near(f->heard, at, (FIND_OFF + 1) * every, &first, &blocks);
    if (blocks > FIND_BLOCKS) blocks = FIND_BLOCKS;
    int got = blocks > 0 ? read(arg, s->song, first, blocks, rec) : 0;
    if (got <= 0) return false;
    float here = 0, away = 0;
    long best = at;                          /* where it fits best */
    for (int o = -FIND_OFF; o <= FIND_OFF; o++) {
        long found = at;
        const float like = slices_fit_near(f->heard, rec, first, got, at + o * every, every / 2 - 1, &found);
        if (o < -1 || o > 1) away += like / (2 * FIND_OFF - 2);
        else if (like > here) { here = like; best = found; }
    }
    float z = (here - away) / 0.37f;
    if (!f->heard->back) { s->like = here; s->seen = (int64_t)best - f->fed; }
    if (wide && f->big) {
        if (z >= 1) {
            const long half = every * 3 / 2, step = 2 * half;
            slices_near(f->big, at, FIND_BESIDE * step + half + 50, &first, &blocks);
            if (blocks > FIND_WIDE) blocks = FIND_WIDE;
            got = blocks > 0 ? wide(arg, s->song, first, blocks, f->rec) : 0;
            if (got > 0) {
                here = away = 0;
                for (int o = -FIND_BESIDE; o <= FIND_BESIDE; o++) {
                    const float like = slices_fit_near(f->big, f->rec, first, got, at + o * step, half - 1, NULL);
                    if (o) away += like / (2 * FIND_BESIDE); else here = like;
                }
                z += (here - away) / 0.49f;
            }
        }
        z *= 0.7071f;                        /* two of them: the spread is one again */
    }
    *adds = z;
    return true;
}
/* A song on all the sound that is kept, the same stretches for every song: what two of them add up to there can be compared,
 * whenever a scan named each */
static float find_whole(slices_find_t *f, const find_song_t *s, slices_read_t read, slices_read_t wide, void *arg)
{
    const int64_t stretch = (int64_t)SLICES_STRETCH * RATE;
    find_song_t copy = *s;
    float sum = 0, adds;
    for (int64_t end = f->fed; end >= stretch && f->fed - (end - stretch) <= (int64_t)(SLICES_LONG - 1) * RATE; end -= stretch) {
        find_use(f, SLICES_STRETCH, f->fed - end);
        if (!find_stretch(f, &copy, read, wide, arg, &adds)) break;
        sum += adds;
    }
    return sum;
}
/* Some songs may have no wide print: they are asked for by their narrow one alone, and have that one's bar. As long as a song is kept it stays as it was */
static slices_read_t find_wide(slices_find_t *f, find_song_t *s, slices_read_t wide, void *arg)
{
    if (!wide || !f->big) return NULL;
    if (!s->wide) s->wide = wide(arg, s->song, 0, 0, f->rec) < 0 ? -1 : 1;
    return s->wide > 0 ? wide : NULL;
}
/* With the wide print, what no wrong song that a scan named had after so many stretches, of 20,000, and an eighth more or better. By the narrow one alone,
 * with what find_first says: of 78,501 wrong songs of a library of 39,198 six came to it in 996 clips, and seven to the bar with the wide print */
static float find_bar(bool wide, int stretches) { return wide ? 6.0f + 6.0f * (float)stretches : 11.0f + (float)stretches; }
/* A song without a wide print: the sound that the scan named it by says something, too. Less than other sound does, since of all songs the scan picks those
 * that fit it: a wrong one adds 5 in its two stretches, one in 100 adds 11, the right one 12 at noise as loud as the music and 19 without any. With that the
 * narrow print alone names a song as soon as both do, and nearly as often */
static float find_first(slices_find_t *f, const find_song_t *s, slices_read_t read, void *arg)
{
    const int64_t stretch = (int64_t)SLICES_STRETCH * RATE;
    find_song_t copy = *s;
    float sum = 0, adds;
    for (int i = 0; i < SLICES_SCAN / SLICES_STRETCH; i++) {
        find_use(f, SLICES_STRETCH, f->fed - (s->born - i * stretch));
        if (find_stretch(f, &copy, read, NULL, arg, &adds)) sum += adds;
    }
    return sum > 8 ? 0.85f * (sum - 8) : 0;
}
/* Where in the song that is on can this be? A refrain, a loop or a beat comes more than once, and ten seconds of it fit as well elsewhere, so the song
 * is laid on everywhere with what was heard of it, up to SLICES_LONG seconds, and every place stays that isn't clearly behind the best one.
 * How far behind the right one can be, of 189 clips of 63 songs under noise half as loud: never below 0.42 of the best one after 10 s, 0.61
 * after 15, 0.67 after 20, 0.76 after 25, 0.85 after 30. The best one was the wrong one in 7.4% after 10 s, and in 1% after 30.
 * false: no memory, or the song can't be read: what was known stays */
#define FIND_FAR     4.0f                    /* no other song has that much anywhere in it with ten seconds heard (3.6) */
static bool find_places(slices_find_t *f, slices_read_t read, void *arg)
{
    const long every = f->plan.every, sec = RATE / every, per = SLICES_BLOCK * sec;
    int secs = (int)((f->fed - f->now.from) / RATE);
    if (secs > SLICES_LONG) secs = SLICES_LONG;
    find_use(f, secs, 0);
    const int n = heard_n(f->heard), least = n / (int)sec / 2 > SLICES_LEAST ? n / (int)sec / 2 : SLICES_LEAST;
    if (n < SLICES_LEAST * sec) return false;
    f->laid = f->fed;
    const long since = store_since(&f->heard->heard, n);
    const long begin = -(n - least * sec), step = FIND_BLOCKS * per - n - per;      /* so many places with the blocks in hand */
    float *like = NULL; long count = 0, room = 0;
    uint8_t rec[FIND_BLOCKS * SCAN_REC];
    for (long l = begin;; l += step) {
        const int first = l < 0 ? 0 : (int)(l / per), want = (int)((l + step + n) / per) - first + 1;
        const int got = read(arg, f->now.song, first, want < FIND_BLOCKS ? want : FIND_BLOCKS, rec);
        if (got <= 0) break;
        if (count + step > room) {
            float *more = outside(sizeof *like * (size_t)(room = room * 2 + 8 * step));
            if (more && count) memcpy(more, like, sizeof *like * (size_t)count);
            free(like);
            if (!(like = more)) return false;
        }
        fit(f->heard, rec, first, got, l, l + step - 1, least, NULL, like + count);
        count += step;
        forget(f->heard);                    /* each block has a slice of its own: no more than these at a time */
        if (got < want) break;
    }
    float best = 0;
    for (long i = 0; i < count; i++) if (like[i] > best) best = like[i];
    const float line = best * (0.2f + 0.02f * (float)(secs > 10 ? secs : 10)), low = line > SLICES_GOES_ON ? line : SLICES_GOES_ON;
    int k = 0, others = 0;
    const long apart = FIND_SAME / every;
    for (long i = 0; i < count; i++) {
        if (like[i] < low && like[i] < best) continue;
        bool top = like[i] > 0;
        for (long j = i - apart < 0 ? 0 : i - apart; j < count && j <= i + apart && top; j++) if (like[j] > like[i] || (like[j] == like[i] && j < i)) top = false;
        if (!top) continue;
        others++;
        int x = k < SLICES_PLACES ? k++ : SLICES_PLACES;
        if (x == SLICES_PLACES && f->at[--x].like >= like[i]) continue;
        for (; x > 0 && f->at[x - 1].like < like[i]; x--) f->at[x] = f->at[x - 1];
        f->at[x].like = like[i];
        f->at[x].shift = (int64_t)(begin + i) * every + since - f->fed;
    }
    free(like);
    if (k) { f->places = k; f->settled = others == 1 && (best >= FIND_FAR || secs >= 20); }
    return k > 0;
}
/* The song that is on, every second: is it where it is thought to be? Until that is settled it is at the best of its places. Then it is looked up now and then,
 * and soon when it doesn't fit there any more: somebody moved it, or it was the wrong place after all */
static void find_where(slices_find_t *f, slices_read_t read, void *arg, bool lost)
{
    const int64_t since = f->fed - f->laid;
    if (since < (int64_t)(!f->settled ? 1 : lost ? SLICES_CHANGED_SECONDS : SLICES_LONG / 2) * RATE) return;
    const int64_t from = f->now.from, was = f->now.shift;
    const bool had = f->settled;
    if (had && lost) f->now.from = f->fed - (int64_t)SLICES_ON_SECONDS * RATE;          /* only what came since */
    if (!find_places(f, read, arg)) { f->now.from = from; return; }
    bool there = false;
    for (int i = 0; i < f->places; i++) there |= llabs(f->at[i].shift - was) <= FIND_SAME;
    if (had && (there || f->at[0].like < FIND_FAR)) { f->now.from = from; f->settled = true; f->places = 1; f->at[0].shift = was; return; }
    f->now.shift = f->now.seen = f->at[0].shift;
    if (had || f->at[0].like >= FIND_FAR) f->good = f->fresh = f->fed;
}
int slices_find_places(const slices_find_t *f, long at[SLICES_PLACES], long *heard, bool *settled)
{
    *settled = f->on && f->settled;
    if (!f->on) return 0;
    const int64_t came = f->fed - f->now.from;
    *heard = came > (int64_t)SLICES_LONG * RATE ? (long)SLICES_LONG * RATE : (long)came;
    if (f->settled || !f->places) { at[0] = (long)(f->now.shift + f->fed); return 1; }
    for (int i = 0; i < f->places; i++) at[i] = (long)(f->at[i].shift + f->fed);
    return f->places;
}
/* Are these two one recording, where they are now? Their prints on each other, signs on signs, the last ten seconds */
static bool find_twins(slices_find_t *f, const find_song_t *a, const find_song_t *b, slices_read_t read, void *arg)
{
    enum { MOST = 4 };
    uint8_t x[MOST * SCAN_REC], y[MOST * SCAN_REC];
    const long pa = (long)(a->seen + f->fed), pb = (long)(b->seen + f->fed), every = f->plan.every;
    const long last = pa / RATE - 1, from = last - 9;                    /* whole seconds of a */
    if (from < 0) return false;
    const int xa = (int)(from / SLICES_BLOCK), na = read(arg, a->song, xa, (int)(last / SLICES_BLOCK) - xa + 1, x);
    const long sb = (from * RATE + (pb - pa)) / every - 1;               /* the sample of b where that begins, and one before */
    if (sb < 0 || na <= 0) return false;
    const int xb = (int)(sb / SCAN_PER), nb = read(arg, b->song, xb, (int)((sb + 10 * SCAN_SEC + 2) / SCAN_PER) - xb + 1 > MOST ? MOST : (int)((sb + 10 * SCAN_SEC + 2) / SCAN_PER) - xb + 1, y);
    if (nb <= 0) return false;
    int sum[3] = { 0 }, count[3] = { 0 };
    for (long sec = from; sec <= last; sec++) {
        const int ba = (int)(sec / SLICES_BLOCK) - xa;
        if (ba >= na) break;
        uint32_t wr, wi;
        const int hz = slices_hz(x + ba * SCAN_REC);
        if (!hz) continue;
        scan_words(x + ba * SCAN_REC, (int)(sec % SLICES_BLOCK), &wr, &wi);
        for (int by = 0; by < 3; by++) {
            uint32_t br = 0, bi = 0; bool whole = true;
            for (int j = 0; j < SCAN_SEC && whole; j++) {
                const long n = sb + (sec - from) * SCAN_SEC + by + j; const int blk = (int)(n / SCAN_PER) - xb, k = (int)(n % SCAN_PER);
                if (blk >= nb || slices_hz(y + blk * SCAN_REC) != hz) { whole = false; break; }
                const uint8_t v = y[blk * SCAN_REC + HEAD / 8 + k / 4];
                br |= (uint32_t)(scan_even[v] >> (k % 4) & 1) << j; bi |= (uint32_t)(scan_odd[v] >> (k % 4) & 1) << j;
            }
            if (whole) { sum[by] += scan_sec(wr, wi, br, bi); count[by]++; }
        }
    }
    for (int by = 0; by < 3; by++) if (count[by] >= 5 && (float)sum[by] >= FIND_TWINS * (float)(count[by] * SCAN_SEC * SCAN_SEC)) return true;
    return false;
}
int slices_find_now(slices_find_t *f, slices_read_t read, slices_read_t wide, void *arg, slices_kin_t kin, void *kin_arg, slices_hit_t *out)
{
    *out = (slices_hit_t){ 0 };
    if (f->on) {
        find_use(f, SLICES_ON_SECONDS, 0);
        find_song_t s = f->now;
        const float like = find_fit(f, &s, read, arg);
        (void)wide; (void)kin; (void)kin_arg;
        /* where it was found is where it is looked for next: clocks drift. Not so before it is named: a place that may
         * wander finds something to fit anywhere */
        if (like >= SLICES_GOES_ON) { f->now = s; f->now.shift = s.seen; f->now.like = like; f->good = f->fed; }
        *out = (slices_hit_t){ .song = f->now.song, .like = like > 0 ? like : 0, .at = (long)(f->now.shift + f->fed) };
        /* Another song has begun: the newest seconds alone, at its place, don't fit any more, while the ten still do for a
         * while, with the old song in them. Sooner than by the ten only where the song had been heard well: in a loud room
         * a few seconds fail now and then though it is on. Of 2.5 hours of 60 songs each: let go 8 s after the next one began
         * (24 s by the ten alone), and no song let go that was on; under noise as loud as the music one every 2.5 hours. */
        find_use(f, SLICES_NEW_SECONDS, 0);
        find_song_t n = f->now;
        if (find_fit(f, &n, read, arg) >= SLICES_GOES_ON) { f->fresh = f->fed; f->well = f->well < 0 ? like : f->well + (like - f->well) / 15; }
        find_where(f, read, arg, like < SLICES_GOES_ON || f->fed - f->fresh >= (int64_t)SLICES_CHANGED_SECONDS * RATE);
        out->at = (long)(f->now.shift + f->fed);
        const bool changed = f->well >= SLICES_WELL && f->fed - f->fresh >= (int64_t)SLICES_CHANGED_SECONDS * RATE;
        if (like < 0 || changed || f->fed - f->good > (int64_t)SLICES_GONE_SECONDS * RATE) { f->on = false; f->nkept = 0; return SLICES_OFF; }
        return SLICES_ON;
    }
    /* Each song that a scan named, on the sound outside that scan's, stretch by stretch. Songs are let go as it goes on: one
     * that adds too little, as the right song does not once in a hundred, and one that has not come to the bar after
     * SLICES_LONG seconds; a scan may name them again. */
    int best = -1;
    const int most = SLICES_LONG / SLICES_STRETCH; const int64_t stretch = (int64_t)SLICES_STRETCH * RATE;
    for (int i = 0; i < f->nkept; ) {
        find_song_t *s = &f->kept[i];
        float adds; bool ended = false, tried = false;
        const slices_read_t big = find_wide(f, s, wide, arg);
        const bool both = big != NULL;
        if (!s->stretches && !s->old) {
            /* the other end, once: the sound that came before the scan's, as far back as it is kept and as it helps this song */
            s->old = true;
            if (!both) s->first = find_first(f, s, read, arg);
            for (int64_t end = s->born - (int64_t)SLICES_SCAN * RATE; s->stretches < most - 2 && end >= stretch && f->fed - (end - stretch) <= (int64_t)(SLICES_LONG - 1) * RATE; end -= stretch) {
                find_use(f, SLICES_STRETCH, f->fed - end);
                if (!find_stretch(f, s, read, big, arg, &adds) || adds < 1.5f) break;
                s->sum += adds; s->stretches++; s->from = end - stretch; tried = true;
            }
        }
        /* and on: what has come since the scan's, or since the last stretch */
        if (f->fed - s->done >= stretch && f->fed - s->born >= stretch) {
            find_use(f, SLICES_STRETCH, 0);
            if (!find_stretch(f, s, read, big, arg, &adds)) ended = true;
            else { s->sum += adds; s->stretches++; s->done = f->fed; tried = true; }
        }
        const float bar = find_bar(both, s->stretches), has = s->sum + s->first;
        if (ended || (tried && s->stretches >= 2 && (s->sum < 0.75f * (float)s->stretches || (s->stretches >= most && has < bar)))) { *s = f->kept[--f->nkept]; continue; }
        if (tried) s->sure = s->stretches ? has / bar : 0;
        i++;
    }
    for (int i = 0; i < f->nkept; i++) if (best < 0 || f->kept[i].sure > f->kept[best].sure || (f->kept[i].sure == f->kept[best].sure && f->kept[i].like > f->kept[best].like)) best = i;
    if (best < 0) return SLICES_SEARCHING;
    *out = (slices_hit_t){ .song = f->kept[best].song, .like = f->kept[best].like, .worth = f->kept[best].sure, .at = (long)(f->kept[best].seen + f->fed) };
    if (f->kept[best].sure < 1) return SLICES_SEARCHING;
    /* Over the bar. Now every other song that still stands, halfway to its own bar, has to go, or no song is named: each is
     * laid on all the sound that is kept, and so is the best one. One that has less than half of what the best has there
     * is let go. One that keeps up may stay if the two are one recording: the caller says so, or their prints do where the
     * songs are now. What a room does to one recording it does to its copy: those two never part. Any other holds the
     * answer up, and is looked at again with the next sound. */
    float mine[2] = { -1, -1 };                /* by the narrow prints, and by both: whichever the two songs have */
    for (int i = 0; i < f->nkept; i++) {
        if (i == best || f->kept[i].song == f->kept[best].song || f->kept[i].sure < 0.5f) continue;
        const slices_read_t big = find_wide(f, &f->kept[best], wide, arg) ? find_wide(f, &f->kept[i], wide, arg) : NULL;
        float *own = &mine[big != NULL];
        if (*own < 0) *own = find_whole(f, &f->kept[best], read, big, arg);
        if (find_whole(f, &f->kept[i], read, big, arg) < 0.5f * *own) {
            mine[0] = mine[1] = -1;
            if (best == f->nkept - 1) best = i;
            f->kept[i--] = f->kept[--f->nkept];
            continue;
        }
        if (kin && kin(kin_arg, f->kept[best].song, f->kept[i].song)) continue;
        if (!find_twins(f, &f->kept[best], &f->kept[i], read, arg)) return SLICES_SEARCHING;
    }
    find_use(f, 0, 0);
    f->on = true; f->now = f->kept[best]; f->now.shift = f->now.seen; f->good = f->fresh = f->fed; f->well = -1; f->nkept = 0; f->scanning = false;
    f->settled = false; f->places = 0;
    find_places(f, read, arg);
    if (f->places) { f->now.shift = f->now.seen = f->at[0].shift; out->at = (long)(f->now.shift + f->fed); }
    return SLICES_ON;
}
