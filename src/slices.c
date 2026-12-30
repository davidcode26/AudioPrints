/* Slices: narrow ranges of the sound, moved to 0 Hz and kept as signs. See slices.h. */
#include "audioprints/slices.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef AUDIOPRINTS_ACCELERATE
#include <Accelerate/Accelerate.h>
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
    /* little pieces in the chip, where memory is faster; big ones outside it */
    void *p = heap_caps_aligned_alloc(16, bytes, (bytes > 32768 ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL) | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_8BIT);
#else
    return aligned_alloc(16, bytes);
#endif
}

/* On the chip, which memory: what the sums go over, again and again, lies inside it, where memory is fast; what is only
 * kept and read once in a while, every place of what was heard above all, lies outside it (PSRAM). Elsewhere both are malloc. */
static void *inside(size_t bytes)
{
#ifdef ESP_PLATFORM
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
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
    return sum16_plain(a, b, n);
}
/* The same where either of the two may be the one at such an address */
static int64_t sums(const int16_t *a, const int16_t *b, int n)
{
    if (!((uintptr_t)a & 15)) return sum16(a, b, n);
    if (!((uintptr_t)b & 15)) return sum16(b, a, n);
    return sum16_plain(a, b, n);
}
int slices_sums(void)
{
#if defined(ESP_PLATFORM) && SOC_CPU_HAS_PIE
    if (simd()) return 2;
#endif
#ifdef AUDIOPRINTS_ACCELERATE
    return 1;
#else
    return 0;
#endif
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
typedef struct {
    int every, taps, low, chans;             /* low: the middle of the lowest slice */
    float *hc, *hs;                          /* the low-pass turned to it */
    float *turn;                             /* a turn in RATE steps */
    cpx_t *tw, *in, *out;                    /* a turn in every steps; what is folded, and its spectrum */
    float *f;                                /* the sound as such numbers, for Apple's sums */
} bank_t;

static void bank_free(bank_t *b) { free(b->hc); free(b->hs); free(b->turn); free(b->tw); free(b->in); free(b->out); free(b->f); memset(b, 0, sizeof *b); }
/* The places are the same for everybody: side by side from SLICES_LOW up. False: no memory */
static bool bank_make(bank_t *b, int every)
{
    const int taps = 8 * every + 1, wide = RATE / every;
    memset(b, 0, sizeof *b);
    b->every = every; b->taps = taps; b->low = SLICES_LOW + wide / 2; b->chans = (SLICES_HIGH - SLICES_LOW) / wide;
    b->hc = inside(sizeof(float) * (size_t)taps); b->hs = inside(sizeof(float) * (size_t)taps); b->turn = malloc(sizeof(float) * RATE);
    b->tw = inside(sizeof(cpx_t) * (size_t)every); b->in = inside(sizeof(cpx_t) * (size_t)every); b->out = inside(sizeof(cpx_t) * (size_t)every);
    b->f = inside(sizeof(float) * (size_t)taps);
    if (!b->hc || !b->hs || !b->turn || !b->tw || !b->in || !b->out || !b->f) { bank_free(b); return false; }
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
static void spectrum(const cpx_t *tw, int all, const cpx_t *in, cpx_t *out, int n, int step)
{
    const int p = n & 1 ? 5 : 2, m = n / p, turn = all / n;
    if (m == 1) for (int q = 0; q < p; q++) out[q] = in[q * step];
    else for (int q = 0; q < p; q++) spectrum(tw, all, in + q * step, out + q * m, m, step * p);
    if (p == 2) {
        for (int k = 0, at = 0; k < m; k++, at += turn) {
            const cpx_t w = tw[at], a = out[k], b = out[m + k];
            const float re = b.re * w.re - b.im * w.im, im = b.re * w.im + b.im * w.re;
            out[k] = (cpx_t){ a.re + re, a.im + im }; out[m + k] = (cpx_t){ a.re - re, a.im - im };
        }
        return;
    }
    /* five at a time: each turned to its place, then the five-cornered sums, which are the same numbers for all */
    static const float C1 = 0.30901699f, C2 = -0.80901699f, S1 = 0.95105652f, S2 = 0.58778525f;
    cpx_t *o0 = out, *o1 = out + m, *o2 = out + 2 * m, *o3 = out + 3 * m, *o4 = out + 4 * m;
    for (int k = 0, at = 0; k < m; k++, at += turn) {
        const cpx_t w1 = tw[at], w2 = tw[2 * at], w3 = tw[3 * at], w4 = tw[4 * at];      /* 4 * at < all: k < n / 5 */
        const cpx_t a0 = o0[k];
        const cpx_t a1 = { o1[k].re * w1.re - o1[k].im * w1.im, o1[k].re * w1.im + o1[k].im * w1.re };
        const cpx_t a2 = { o2[k].re * w2.re - o2[k].im * w2.im, o2[k].re * w2.im + o2[k].im * w2.re };
        const cpx_t a3 = { o3[k].re * w3.re - o3[k].im * w3.im, o3[k].re * w3.im + o3[k].im * w3.re };
        const cpx_t a4 = { o4[k].re * w4.re - o4[k].im * w4.im, o4[k].re * w4.im + o4[k].im * w4.re };
        const cpx_t s1 = { a1.re + a4.re, a1.im + a4.im }, d1 = { a1.re - a4.re, a1.im - a4.im };
        const cpx_t s2 = { a2.re + a3.re, a2.im + a3.im }, d2 = { a2.re - a3.re, a2.im - a3.im };
        const cpx_t e1 = { a0.re + C1 * s1.re + C2 * s2.re, a0.im + C1 * s1.im + C2 * s2.im }, f1 = { S1 * d1.im + S2 * d2.im, -(S1 * d1.re + S2 * d2.re) };
        const cpx_t e2 = { a0.re + C2 * s1.re + C1 * s2.re, a0.im + C2 * s1.im + C1 * s2.im }, f2 = { S2 * d1.im - S1 * d2.im, -(S2 * d1.re - S1 * d2.re) };
        o0[k] = (cpx_t){ a0.re + s1.re + s2.re, a0.im + s1.im + s2.im };
        o1[k] = (cpx_t){ e1.re + f1.re, e1.im + f1.im }; o4[k] = (cpx_t){ e1.re - f1.re, e1.im - f1.im };
        o2[k] = (cpx_t){ e2.re + f2.re, e2.im + f2.im }; o3[k] = (cpx_t){ e2.re - f2.re, e2.im - f2.im };
    }
}
/* One sample of every slice, from the taps samples of sound at x, the first of which is sample `at` of all (as far as RATE
 * divides it). Slice c goes to re[c * apart], im[c * apart]. */
static void bank_run(bank_t *b, const int16_t *x, unsigned at, float *re, float *im, size_t apart)
{
    const int L = b->every, wide = RATE / L;
#ifdef AUDIOPRINTS_ACCELERATE
    vDSP_vflt16(x, 1, b->f, 1, (vDSP_Length)b->taps);
#endif
    for (int r = 0; r < L; r++) {
        float a = 0, s = 0;
#ifdef AUDIOPRINTS_ACCELERATE
        const vDSP_Length n = (vDSP_Length)((b->taps - 1 - r) / L + 1);
        vDSP_dotpr(b->hc + r, L, b->f + r, L, &a, n); vDSP_dotpr(b->hs + r, L, b->f + r, L, &s, n);
#else
        for (int i = r; i < b->taps; i += L) { a += b->hc[i] * x[i]; s += b->hs[i] * x[i]; }
#endif
        b->in[r] = (cpx_t){ a, -s };
    }
    spectrum(b->tw, L, b->in, b->out, L, 1);
    for (int c = 0; c < b->chans; c++) {
        const unsigned ph = (unsigned)((uint64_t)at * (unsigned)(b->low + c * wide) % RATE);
        const float c0 = b->turn[ph], s0 = b->turn[(ph + 3 * RATE / 4) % RATE];
        re[c * apart] = c0 * b->out[c].re + s0 * b->out[c].im; im[c * apart] = c0 * b->out[c].im - s0 * b->out[c].re;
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
    s->held = room(sizeof(int16_t) * (size_t)s->bank.taps);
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
/* Takes sound until a sample of every slice is made: true, and pcm and n are what is left. False: all was taken. */
static bool stream_next(stream_t *s, const int16_t **pcm, size_t *n, float *re, float *im, size_t apart)
{
    const int taps = s->bank.taps, every = s->bank.every;
    size_t take = (size_t)(taps - s->have);
    if (take > *n) take = *n;
    memcpy(s->held + s->have, *pcm, sizeof(int16_t) * take);
    s->have += (int)take; *pcm += take; *n -= take;
    if (s->have < taps) return false;
    bank_run(&s->bank, s->held, (unsigned)(s->at % RATE), re, im, apart);
    memmove(s->held, s->held + every, sizeof(int16_t) * (size_t)(taps - every));
    s->have -= every; s->at += (uint64_t)every;
    return true;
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
    cpx_t *tw, *za, *sa, *ya;                /* for trying a place: a turn in `all` steps, its spectrum, that of a second of its bits, and both laid on each other */
    double *sq; float *fits;                 /* its loudness added up, and how it fits itself at every place */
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
    s->loud = inside(sizeof(float) * places); s->good = inside(sizeof(float) * places); s->tw = inside(sizeof(cpx_t) * (size_t)s->all); s->za = inside(sizeof(cpx_t) * (size_t)s->all); s->sa = inside(sizeof(cpx_t) * (size_t)s->all); s->ya = inside(sizeof(cpx_t) * (size_t)s->all);
    s->sq = inside(sizeof(double) * (size_t)(s->all + 1)); s->fits = inside(sizeof(float) * (size_t)s->all);
    if (!s->re || !s->im || !s->loud || !s->good || !s->tw || !s->za || !s->sa || !s->ya || !s->sq || !s->fits) { slices_destroy(s); return NULL; }
    for (int i = 0; i < s->all; i++) s->tw[i] = (cpx_t){ (float)cos(2 * M_PI * i / s->all), (float)-sin(2 * M_PI * i / s->all) };
    slices_start(s);
    return s;
}
void slices_destroy(slices_t *s)
{
    if (!s) return;
    stream_free(&s->in); free(s->re); free(s->im); free(s->loud); free(s->good); free(s->tw); free(s->za); free(s->sa); free(s->ya); free(s->sq); free(s->fits); free(s);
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
    for (int tried = 0; tried < TRIED; tried++) {
        int c = -1;
        for (int i = 0; i < b->chans; i++) if (good[i] == -1 && loud[i] > 0 && (c < 0 || loud[i] > loud[c])) c = i;
        if (c < 0) break;
        const float *zr = s->re + (size_t)c * (size_t)s->all, *zi = s->im + (size_t)c * (size_t)s->all;
        /* Its bits, second by second, laid on it at every place of the 10 seconds at once: the spectrum of the one times that
         * of the other, turned back, is what the bits and the sound have together at each place. Place by place, sample by
         * sample, it took five times as long for the wide slice. */
        const int N = s->all, last = N - s->n;
        float am = 0, am2 = 0;                 /* no doubles here: the chip has to work them out by hand */
        for (int m = 0; m < s->n; m++) { const float g2 = zr[o0 + m] * zr[o0 + m] + zi[o0 + m] * zi[o0 + m]; am += sqrtf(g2); am2 += g2; }
        s->sq[0] = 0;
        for (int m = 0; m < N; m++) { s->ya[m] = (cpx_t){ zr[m], zi[m] }; s->sq[m + 1] = s->sq[m] + (double)zr[m] * zr[m] + (double)zi[m] * zi[m]; }
        spectrum(s->tw, N, s->ya, s->za, N, 1);
        for (int o = 0; o <= last; o++) s->fits[o] = 0;
        const double still = 1e-9 * s->sq[N];     /* a second with less sound than this has none: what is left of taking one sum from another */
        for (int s0 = 0; s0 + sec <= s->n; s0 += sec) {
            for (int m = 0; m < N; m++) s->ya[m] = m >= s0 && m < s0 + sec ? (cpx_t){ zr[o0 + m] > 0 ? 1 : -1, zi[o0 + m] > 0 ? 1 : -1 } : (cpx_t){ 0, 0 };
            spectrum(s->tw, N, s->ya, s->sa, N, 1);
            /* the sound's times the bits' mirrored, and mirrored once more for the way back */
            for (int m = 0; m < N; m++) { const cpx_t z = s->za[m], b = s->sa[m]; s->ya[m] = (cpx_t){ z.re * b.re + z.im * b.im, -(z.im * b.re - z.re * b.im) }; }
            spectrum(s->tw, N, s->ya, s->sa, N, 1);
            for (int o = 0; o <= last; o++) {
                const double e = s->sq[o + s0 + sec] - s->sq[o + s0];
                const float xr = s->sa[o].re / (float)N, xi = s->sa[o].im / (float)N;
                if (e > still) s->fits[o] += (xr * xr + xi * xi) / (float)e;
            }
        }
        float own = s->fits[o0], other = 0;
        for (int o = 0; o <= last; o++) if (abs(o - o0) >= 3 && s->fits[o] > other) other = s->fits[o];
        const double varies = am > 0 ? fmax((double)am2 * s->n / ((double)am * am) - 1, 1e-3) : 1e-3;
        const double unlike = own > 0 ? fmax(1 - other / own, 0.01) : 0.01;
        good[c] = (float)(loud[c] * sqrt((double)(b->low + c * wide)) * unlike * unlike * unlike / varies);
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
    while (stream_next(&s->in, pcm, n, s->re + s->have, s->im + s->have, (size_t)s->all))
        if (++s->have == s->all) { block(s, out); return true; }
    return false;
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
        if (!stream_next(&s->in, &pcm, &n, s->r + s->count, s->i + s->count, (size_t)s->room)) return;
        s->count++; s->made++;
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
    const float *sr = h->heard.r + (size_t)c * (size_t)h->heard.room + (h->heard.count - n), *si = h->heard.i + (size_t)c * (size_t)h->heard.room + (h->heard.count - n);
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
    if (!h->n) { const int c = h->heard.count < h->heard.kept ? h->heard.count : h->heard.kept; h->n = c / sec * sec; }
    return h->n;
}
/* What was heard, laid on a song wherever its first sample falls on one of the song's samples from..to, counted from the
 * song's beginning. print: the records of `blocks` blocks from block `first` on; seconds of other blocks don't count, and a
 * place counts if `least` seconds do. */
static float fit(slices_heard_t *h, const uint8_t *print, int first, int blocks, long from, long to, int least, long *at)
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
        if (pieces < least) continue;
        score /= pieces;
        if (score > best) { best = (float)score; if (at) *at = l * p.every + store_since(&h->heard, n); }
    }
out:
    free(bits); free(with);
    return best;
}
float slices_fit(slices_heard_t *h, const uint8_t *print, int blocks, long *at)
{
    return fit(h, print, 0, blocks, 0, (long)blocks * span(h->plan) - heard_n(h), 1, at);
}
static long down(long a, long b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
void slices_near(slices_heard_t *h, long at, long around, int *first, int *blocks)
{
    const long since = store_since(&h->heard, heard_n(h)), block = (long)SLICES_BLOCK * RATE;
    long a = down(at - around - since, block), b = down(at + around - since + (long)heard_n(h) * h->plan.every, block);
    if (a < 0) a = 0;
    *first = (int)a; *blocks = b < a ? 0 : (int)(b - a + 1);
}
float slices_fit_near(slices_heard_t *h, const uint8_t *records, int first, int blocks, long at, long around, long *found)
{
    const long since = store_since(&h->heard, heard_n(h)), every = h->plan.every;
    return fit(h, records, first, blocks, down(at - around - since, every), down(at + around - since + every - 1, every), SLICES_LEAST, found);
}

/* ---- a scan: every block of a library by itself, in the order of the places of their slices ---- */

#ifndef SPOTS
#define SPOTS 4096                           /* places of songs that are kept: a power of 2 */
#endif
typedef struct { uint32_t song; int32_t at; float sum; uint16_t blocks; bool used; } scan_spot_t;
struct slices_scan {
    slices_plan_t plan; bool bits;
    store_t heard;                           /* every place of the last SLICES_SCAN seconds and a little more */
    int from;                                /* the sample of each place that those seconds begin with */
    long since;                              /* how far the sound had come past their beginning */
    bool part;
    int hz, n;                               /* the place what was heard is cut at just now; samples of it */
    const float *re, *im; float *cr, *ci;    /* a copy of it inside the chip: every place of what was heard lies outside */
    void *wr, *wi, *wm;                      /* their signs: at every place a second of a block may lie, the second heard there in
                                              * a word, the earliest lowest; of 32 bits when a second fits, else of 64. Of a
                                              * thinned print only every keep-th sample from that place on. And which of the
                                              * word's bits were heard at all */
    int32_t *whole; float *edge;             /* for a block: what its seconds add at every place it may begin, those heard wholly and those cut */
    float inv[65];
    scan_spot_t spot[SPOTS], old[SPOTS]; int spots; float floor;
    double all, squares; long counted;       /* what a block has at a place where it lies wholly within what was heard */
};

slices_scan_t *slices_scan_create(slices_plan_t plan, bool bits)
{
    if (!plan_fits(plan) || plan.every != RATE / SLICES_SCAN_WIDTH) return NULL;
    slices_scan_t *sc = calloc(1, sizeof *sc);
    if (!sc) return NULL;
    sc->plan = plan; sc->bits = bits;
    sc->n = SLICES_SCAN * RATE / plan.every;
    const size_t sec = (size_t)(RATE / plan.every), places = (size_t)sc->n + SLICES_BLOCK * sec;
    const size_t words = sizeof(uint64_t) * ((size_t)sc->n + sec);
    sc->wr = inside(words); sc->wi = inside(words); sc->wm = inside(words);
    sc->whole = inside(sizeof(int32_t) * places); sc->edge = inside(sizeof(float) * places);
    sc->cr = inside(sizeof(float) * (size_t)sc->n); sc->ci = inside(sizeof(float) * (size_t)sc->n);
    for (int i = 1; i <= 64; i++) sc->inv[i] = 1.0f / (float)i;
    if (!sc->wr || !sc->wi || !sc->wm || !sc->cr || !sc->ci || !sc->whole || !sc->edge || !store_make(&sc->heard, plan.every, sc->n)) { slices_scan_destroy(sc); return NULL; }
    memset(sc->wr, 0, words); memset(sc->wi, 0, words); memset(sc->wm, 0, words);
    return sc;
}
void slices_scan_destroy(slices_scan_t *sc)
{
    if (!sc) return;
    store_free(&sc->heard); free(sc->wr); free(sc->wi); free(sc->wm); free(sc->cr); free(sc->ci); free(sc->whole); free(sc->edge); free(sc);
}
void slices_scan_start(slices_scan_t *sc) { store_start(&sc->heard); sc->part = false; sc->spots = 0; }
void slices_scan_heard(slices_scan_t *sc, const int16_t *pcm, size_t n)
{
    store_put(&sc->heard, pcm, n);
    sc->part = false;                        /* what is compared is other sound now */
}
bool slices_scan_part(slices_scan_t *sc)
{
    if (sc->heard.count < sc->n) return false;
    sc->from = sc->heard.count - sc->n; sc->since = store_since(&sc->heard, sc->n);
    sc->part = true; sc->hz = 0; sc->spots = 0; sc->floor = 0;
    sc->all = sc->squares = 0; sc->counted = 0;
    memset(sc->spot, 0, sizeof sc->spot);
    return true;
}
/* A place of a song goes into the table; the same place from another block of the song adds up */
static void scan_keep(slices_scan_t *sc, uint32_t song, int32_t at, float sum, int blocks)
{
    if (sum <= sc->floor) return;
    for (int round = 0; round < 2; round++) {
        uint32_t i = (song * 2654435761u ^ (uint32_t)at * 40503u) & (SPOTS - 1);
        for (int tried = 0; tried < SPOTS; tried++, i = (i + 1) & (SPOTS - 1)) {
            scan_spot_t *t = &sc->spot[i];
            if (t->used && t->song == song && t->at == at) { t->sum += sum; t->blocks = (uint16_t)(t->blocks + blocks); return; }
            if (!t->used) {
                if (sc->spots >= SPOTS * 3 / 4) break;
                *t = (scan_spot_t){ .song = song, .at = at, .sum = sum, .blocks = (uint16_t)blocks, .used = true }; sc->spots++;
                return;
            }
        }
        /* too many: those below the middle go, and nothing as low comes in again */
        double mean = 0;
        for (int k = 0; k < SPOTS; k++) if (sc->spot[k].used) mean += sc->spot[k].sum;
        sc->floor = (float)(mean / sc->spots);
        scan_spot_t *old = sc->old;
        memcpy(old, sc->spot, sizeof sc->old); memset(sc->spot, 0, sizeof sc->spot); sc->spots = 0;
        for (int k = 0; k < SPOTS; k++) if (old[k].used && old[k].sum > sc->floor) {
            uint32_t j = (old[k].song * 2654435761u ^ (uint32_t)old[k].at * 40503u) & (SPOTS - 1);
            while (sc->spot[j].used) j = (j + 1) & (SPOTS - 1);
            sc->spot[j] = old[k]; sc->spots++;
        }
        if (sum <= sc->floor) return;
    }
}
#define SCAN_FIRST 10                        /* the seconds of a block that are counted at every place: the second and the fourth */
#define SCAN_BAR 0.7f                        /* the others only where those do better than at most places, by this much of the spread */
/* The seconds heard, as words: word q holds the second that ends with sample q, of it every keep-th sample from its first on,
 * and nothing where nothing was heard */
#define SCAN_WORDS(T) do { \
    T *wr = sc->wr, *wi = sc->wi, *wm = sc->wm; \
    for (int q = 0; q < n + sec - 1; q++) { \
        T r = 0, i = 0, m = 0; \
        for (int j = 0, at = q - (sec - 1); j < ks; j++, at += keep) if (at >= 0 && at < n) { \
            m |= (T)1 << j; if (sc->re[at] > 0) r |= (T)1 << j; if (sc->im[at] > 0) i |= (T)1 << j; \
        } \
        wr[q] = r; wi[q] = i; wm[q] = m; \
    } \
} while (0)
/* Every second of a block against every second heard: a few XORs and counts of ones each. A second k that lies at word q
 * belongs to the block that begins k seconds before it. */
#define SCAN_SECONDS(T, ONES, WHICH) do { \
    const T *wr = sc->wr, *wi = sc->wi, *wm = sc->wm; \
    for (int k = 0; k < SLICES_BLOCK; k++) { \
        if (!((WHICH) >> k & 1)) continue; \
        const T br = (T)ar[k], bi = (T)ai[k]; \
        int32_t *const a = sc->whole + (SLICES_BLOCK - 1 - k) * sec; \
        float *const e = sc->edge + (SLICES_BLOCK - 1 - k) * sec; \
        for (int q = sec - 1; q < n; q++) { \
            const int xr = ks - ONES(wr[q] ^ br) - ONES(wi[q] ^ bi), xi = ONES(wr[q] ^ bi) - ONES(wi[q] ^ br); \
            a[q] += xr * xr + xi * xi; \
        } \
        /* cut where what was heard begins, and where it ends: only the samples that were heard */ \
        for (int q = 0; q < n + sec - 1; q = q == sec - 2 ? n : q + 1) { \
            const T mask = wm[q]; const int len = ONES(mask); \
            if (!len) continue; \
            const int xr = len - ONES((wr[q] ^ br) & mask) - ONES((wi[q] ^ bi) & mask), xi = ONES((wr[q] ^ bi) & mask) - ONES((wi[q] ^ br) & mask); \
            e[q] += (float)(xr * xr + xi * xi) * sc->inv[len]; \
        } \
    } \
} while (0)
/* The other seconds of a block, at the places where the first ones stood out. Where the block lies wholly within what
 * was heard, no second is cut and nothing has to be asked. */
#define SCAN_REST(T, ONES, WHICH) do { \
    const T *wr = sc->wr, *wi = sc->wi, *wm = sc->wm; \
    T br[SLICES_BLOCK], bi[SLICES_BLOCK]; int back[SLICES_BLOCK], rest = 0; \
    for (int k = 0; k < SLICES_BLOCK; k++) if ((WHICH) >> k & 1) { br[rest] = (T)ar[k]; bi[rest] = (T)ai[k]; back[rest++] = (SLICES_BLOCK - 1 - k) * sec; } \
    for (int i = 0; i < places; i++) { \
        float sum = sc->edge[i]; \
        if (!(sum > bar)) { sc->edge[i] = -sum - 1; continue; }       /* not finished: kept apart, below everything */ \
        int32_t whole = 0; \
        if (i >= per - 1 && i < n) for (int j = 0; j < rest; j++) { \
            const T r = wr[i - back[j]], g = wi[i - back[j]]; \
            const int xr = ks - ONES(r ^ br[j]) - ONES(g ^ bi[j]), xi = ONES(r ^ bi[j]) - ONES(g ^ br[j]); \
            whole += xr * xr + xi * xi; \
        } else for (int j = 0; j < rest; j++) { \
            const int q = i - back[j]; \
            if (q < 0 || q >= n + sec - 1) continue; \
            const T mask = wm[q]; const int len = ONES(mask); \
            if (!len) continue; \
            const int xr = len - ONES((wr[q] ^ br[j]) & mask) - ONES((wi[q] ^ bi[j]) & mask), xi = ONES((wr[q] ^ bi[j]) & mask) - ONES((wi[q] ^ br[j]) & mask); \
            sum += (float)(xr * xr + xi * xi) * sc->inv[len]; \
        } \
        sc->edge[i] = sum + (float)whole * one; \
    } \
} while (0)
void slices_scan_block(slices_scan_t *sc, uint32_t song, int block, const uint8_t *record)
{
    const int FIRST = SCAN_FIRST, REST = ((1 << SLICES_BLOCK) - 1) & ~FIRST; float part = 1;
    const int hz = slices_hz(record), sec = RATE / sc->plan.every, per = SLICES_BLOCK * sec, n = sc->n, places = n + per - 1;
    const int keep = keep_of(sc->plan), ks = sec / keep;         /* of a second of a block, ks samples are written down */
    if (!sc->part || !hz) return;
    if (hz != sc->hz) {                      /* a new place: what was heard there, once for all blocks that follow */
        const int c = store_place(&sc->heard, hz);
        if (c < 0) return;
        memcpy(sc->cr, sc->heard.r + (size_t)c * (size_t)sc->heard.room + sc->from, sizeof(float) * (size_t)n); memcpy(sc->ci, sc->heard.i + (size_t)c * (size_t)sc->heard.room + sc->from, sizeof(float) * (size_t)n);
        sc->re = sc->cr; sc->im = sc->ci;
        sc->hz = hz;
        if (sc->bits) { if (ks <= 32) SCAN_WORDS(uint32_t); else SCAN_WORDS(uint64_t); }
    }
    /* the block begins at sample o of what was heard, before it or within it; second by second of the block, as far as it
     * was heard. Place o is at o + per - 1 of the lists. */
    if (sc->bits) {
        uint64_t ar[SLICES_BLOCK] = { 0 }, ai[SLICES_BLOCK] = { 0 };       /* the block's signs, a second of them in a word */
        for (int k = 0, b = HEAD; k < SLICES_BLOCK; k++) for (int m = 0; m < ks; m++, b += 2) {      /* no dividing: the chip is slow at it */
            if (record[b >> 3] & (0x80 >> (b & 7))) ar[k] |= (uint64_t)1 << m;
            if (record[(b + 1) >> 3] & (0x80 >> ((b + 1) & 7))) ai[k] |= (uint64_t)1 << m;
        }
        memset(sc->whole, 0, sizeof(int32_t) * (size_t)places); memset(sc->edge, 0, sizeof(float) * (size_t)places);
        if (ks <= 32) SCAN_SECONDS(uint32_t, __builtin_popcount, FIRST); else SCAN_SECONDS(uint64_t, __builtin_popcountll, FIRST);
        const float one = sc->inv[ks];
        for (int i = 0; i < places; i++) sc->edge[i] += (float)sc->whole[i] * one;
        if (REST) {
            /* a few seconds were counted everywhere; the rest only where those stand out among the places the block lies
             * wholly within what was heard */
            float a1 = 0, a2 = 0; const int cnt = n - per + 1;
            for (int i = per - 1; i < per - 1 + cnt; i++) { a1 += sc->edge[i]; a2 += sc->edge[i] * sc->edge[i]; }
            a1 /= (float)cnt; a2 = a2 / (float)cnt - a1 * a1;
            const float bar = a1 + SCAN_BAR * sqrtf(a2 > 0 ? a2 : 0);
            part = (float)SLICES_BLOCK / (float)__builtin_popcount((unsigned)FIRST);
            if (ks <= 32) SCAN_REST(uint32_t, __builtin_popcount, REST); else SCAN_REST(uint64_t, __builtin_popcountll, REST);
        }
    } else {
        int8_t sr[SLICES_BLOCK * RATE / 50], si[SLICES_BLOCK * RATE / 50];
        for (int m = 0; m < per / keep; m++) {
            sr[m] = record[(HEAD + 2 * m) >> 3] & (0x80 >> ((HEAD + 2 * m) & 7)) ? 1 : -1;
            si[m] = record[(HEAD + 2 * m + 1) >> 3] & (0x80 >> ((HEAD + 2 * m + 1) & 7)) ? 1 : -1;
        }
        for (int o = -per + 1; o < n; o++) {
            float sum = 0;
            for (int s0 = 0; s0 < per; s0 += sec) {
                const int from = s0 > -o ? s0 : -o, to = s0 + sec < n - o ? s0 + sec : n - o;
                if (to <= from) continue;
                float xr = 0, xi = 0, e = 0;
                for (int m = (from + keep - 1) / keep; m * keep < to; m++) {      /* only the samples that are written down */
                    const float r = sc->re[m * keep + o], g = sc->im[m * keep + o];
                    xr += r * sr[m] + g * si[m]; xi += g * sr[m] - r * si[m]; e += r * r + g * g;
                }
                if (e > 0) sum += (xr * xr + xi * xi) / e / 2;
            }
            sc->edge[o + per - 1] = sum;
        }
    }
    /* its best places are kept; and what a block has where it lies wholly within what was heard is counted */
    int top[SLICES_SCAN_TOPS]; float worth[SLICES_SCAN_TOPS] = { 0 };
    for (int t = 0; t < SLICES_SCAN_TOPS; t++) top[t] = n;
    float all = 0, squares = 0;
    for (int i = 0; i < places; i++) {
        float sum = sc->edge[i]; const int o = i - (per - 1);
        /* what a block has at any place: where it was not finished, as much again for the seconds left out */
        if (o >= 0 && o + per <= n) { if (sum < 0) { const float f = -(sum + 1); all += f * part; squares += f * f * part * part; } else { all += sum; squares += sum * sum; } }
        if (sum < 0) continue;
        if (sum > worth[SLICES_SCAN_TOPS - 1]) for (int t = 0; t < SLICES_SCAN_TOPS; t++) if (sum > worth[t]) {
            for (int u = SLICES_SCAN_TOPS - 1; u > t; u--) { worth[u] = worth[u - 1]; top[u] = top[u - 1]; }
            worth[t] = sum; top[t] = o;
            break;
        }
    }
    sc->all += all; sc->squares += squares; sc->counted += n - per + 1;
    for (int t = 0; t < SLICES_SCAN_TOPS; t++) if (top[t] < n) scan_keep(sc, song, block * per - top[t], worth[t], 1);
}
/* Two scans that heard the same and took different blocks of the library, on two cores for one: what the other kept comes
 * into this one, and the same place of a song adds up as if one scan had taken all the blocks. */
bool slices_scan_join(slices_scan_t *sc, const slices_scan_t *other)
{
    if (!sc->part || !other->part || sc->plan.every != other->plan.every || sc->bits != other->bits || sc->since != other->since) return false;
    for (int k = 0; k < SPOTS; k++) if (other->spot[k].used) scan_keep(sc, other->spot[k].song, other->spot[k].at, other->spot[k].sum, other->spot[k].blocks);
    sc->all += other->all; sc->squares += other->squares; sc->counted += other->counted;
    return true;
}
int slices_scan_best(const slices_scan_t *sc, slices_hit_t out[SLICES_BEST], slices_kin_t kin, void *arg)
{
    /* a block that lies anywhere has `mean`, give or take `spread` */
    const double mean = sc->counted ? sc->all / sc->counted : 0;
    const double spread = sc->counted > 1 ? sqrt(fmax(0, sc->squares / sc->counted - mean * mean)) : 0;
    int n = 0;
    for (;;) {
        const scan_spot_t *best = NULL;
        for (int k = 0; k < SPOTS; k++) {
            const scan_spot_t *t = &sc->spot[k];
            if (!t->used || (best && t->sum <= best->sum)) continue;
            bool taken = false;              /* a song once, and its other lengths and copies not at all */
            for (int i = 0; i < n && !taken; i++) taken = out[i].song == t->song || (kin && kin(arg, out[i].song, t->song));
            if (!taken) best = t;
        }
        if (!best || n == SLICES_BEST) break;
        out[n++] = (slices_hit_t){ .song = best->song, .like = best->sum / SLICES_SCAN,
            .worth = spread > 0 ? (float)((best->sum - best->blocks * mean) / (spread * sqrt(best->blocks))) : 0, .at = (long)best->at * sc->plan.every + sc->since };
    }
    return n;
}
