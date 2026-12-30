/* The third kind of print: narrow ranges of the sound, moved to 0 Hz and kept as signs. See slices.h. */
#include "audioprints/slices.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "soc/soc_caps.h"
#endif
#ifdef AUDIOPRINTS_ACCELERATE                /* Apple's sums and spectra: define it and link the Accelerate framework */
#include <Accelerate/Accelerate.h>
#endif

#define RATE    SLICES_RATE
#define HEAD    16                           /* bits before a record's samples: the kind, the width, the middle */
#define MOVES   5                            /* places half a level sample apart that what was heard is tried at */
#define AROUND  20000                        /* samples before and after a block that its slices are chosen with: 2.5 s */
#define TRIED   16                           /* places of a block that are tried for a wave slice */
#define BASS    120                          /* a slice with its middle below this is in the bass */

static const uint16_t every_of[] = { 1600, 1000, 800, 500, 400, 320, 250, 200, 160, 125, 100, 80, 64, 50 };
#define EVERYS (int)(sizeof every_of / sizeof every_of[0])

/* ---- plans ---- */

/* Level slices: how wide, by the number in the record. Each is cut with one sample of sound in so many */
static const uint16_t level_every[SLICES_WIDTHS] = { 0, 80, 40, 20, 10, 5 };
int slices_width(int w) { return w > 0 && w < SLICES_WIDTHS ? RATE / level_every[w] : 0; }
/* A level sample is half a wave sample long. A width can be used if at least 5 of its own samples fit into that, and a whole number */
static bool width_fits(int every, int w) { return (every / 2) % level_every[w] == 0 && every / 2 / level_every[w] >= 5; }

int slices_bits(slices_plan_t p);
bool slices_plan_make(slices_plan_t *plan, int every, int slices, int levels)
{
    if (slices < 1 || slices > SLICES_MOST || levels < 0 || levels > slices) return false;
    if (levels && (every % 2 || !width_fits(every, SLICES_WIDTHS - 1))) return false;
    for (int i = 0; i < EVERYS; i++) if (every_of[i] == every) {
        *plan = (slices_plan_t){ .every = (uint16_t)every, .slices = (uint8_t)slices, .levels = (uint8_t)levels };
        return true;
    }
    return false;
}
static int keep_of(slices_plan_t p) { return p.keep ? p.keep : 1; }
static int samples(slices_plan_t p) { return SLICES_BLOCK * RATE / p.every / keep_of(p); }          /* of one slice in a block, that are written down */
static int span(slices_plan_t p) { return SLICES_BLOCK * RATE / p.every; }                          /* and that it has */
/* One wave slice 20 or 160 Hz wide, of which every keep-th sample is written down: the widest spacing that a second holds a
 * whole number of and that stays within the bits. Whoever listens has every sample and lays the kept ones on theirs. */
bool slices_plan_thin(slices_plan_t *plan, int width, int bits)
{
    if (width != SLICES_SCAN_WIDTH && width != SLICES_CONFIRM_WIDTH) return false;
    for (int keep = 1; keep <= width; keep++) {
        if (width % keep) continue;
        slices_plan_t p = { .every = (uint16_t)(RATE / width), .slices = 1, .levels = 0, .keep = (uint8_t)keep };
        if (slices_bits(p) <= bits) { *plan = p; return true; }
    }
    return false;
}
static bool keep_fits(slices_plan_t p) { return p.keep <= 1 || (p.slices == 1 && !p.levels && RATE / p.every % p.keep == 0); }
size_t slices_record(slices_plan_t p) { return (size_t)(HEAD + 2 * samples(p) + 7) / 8; }
size_t slices_block(slices_plan_t p) { return slices_record(p) * p.slices; }
int slices_bits(slices_plan_t p) { return (int)((slices_block(p) * 8 + SLICES_BLOCK - 1) / SLICES_BLOCK); }
int slices_hz(const uint8_t *r) { return (r[0] & 15) << 8 | r[1]; }
int slices_level(const uint8_t *r) { return r[0] & 0x80 ? r[0] >> 4 & 7 : 0; }

/* Which plan for how many bits, the smallest first; between them, the biggest that fits. Measured with 100 songs, 10 s heard, a
 * search of every place in every song, under noise as loud as the music (right song first: 69, 85, 97, 100, 100 %):
 * - a slice under 10 Hz holds too little of a note to be worth its bits, and 20 Hz is much better than 10;
 * - from 80 bits on two slices do better than one of twice the width;
 * - a slice wider than 80 Hz is lost as a whole when another sound lies in it, so it is not made wider than that;
 * - of two slices the second is a level slice: at the right place of 100 clips, a wave and a level slice together stood further
 *   above other songs than two wave slices, with noise from 6 dB below the music to 6 dB above. A FIRST VERSION: that was one
 *   kind of noise and no whole search. */
static const struct { uint16_t every; uint8_t slices, levels; } ladder[] = { { 800, 1, 0 }, { 400, 1, 0 }, { 400, 2, 1 }, { 200, 2, 1 }, { 100, 2, 1 } };
#define LADDER (int)(sizeof ladder / sizeof ladder[0])

slices_plan_t slices_plan(int bits)
{
    slices_plan_t best = { .every = ladder[0].every, .slices = ladder[0].slices, .levels = ladder[0].levels };
    for (int i = 1; i < LADDER; i++) {
        const slices_plan_t p = { .every = ladder[i].every, .slices = ladder[i].slices, .levels = ladder[i].levels };
        if (slices_bits(p) <= bits) best = p;
    }
    return best;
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

/* ---- a slice of sound ---- */

/* The low-pass that leaves a slice: 8 * every + 1 taps, and a turn in 8000 steps.
 * The low-pass turned to the place of the slice that was cut last, around tuned Hz: with Apple's sums as it is (hc, hs; f: the
 * sound as such numbers); everywhere else as whole numbers, gain times as large (tc, ts), which the S31's SIMD adds up and
 * plain C adds up to the same. */
typedef struct {
    int every, taps, tuned; float *h, *turn;
#ifdef AUDIOPRINTS_ACCELERATE
    float *hc, *hs, *f;
#else
    int16_t *tc, *ts; float gain;
#endif
} cut_t;

static bool cut_make(cut_t *c, int every)
{
    const int taps = 8 * every + 1;
    double sum = 0;
    c->every = every; c->taps = taps;
    c->tuned = -1;
    c->h = malloc(sizeof(float) * (size_t)taps); c->turn = malloc(sizeof(float) * RATE);
#ifdef AUDIOPRINTS_ACCELERATE
    c->hc = malloc(sizeof(float) * (size_t)taps); c->hs = malloc(sizeof(float) * (size_t)taps); c->f = malloc(sizeof(float) * (size_t)taps);
    if (!c->h || !c->turn || !c->hc || !c->hs || !c->f) { free(c->h); free(c->turn); free(c->hc); free(c->hs); free(c->f); c->h = c->turn = c->hc = c->hs = c->f = NULL; return false; }
#else
    c->tc = room(sizeof(int16_t) * (size_t)taps); c->ts = room(sizeof(int16_t) * (size_t)taps);
    if (!c->h || !c->turn || !c->tc || !c->ts) { free(c->h); free(c->turn); free(c->tc); free(c->ts); c->h = c->turn = NULL; c->tc = c->ts = NULL; return false; }
#endif
    for (int k = 0; k < taps; k++) {
        const double u = k - (taps - 1) / 2.0, x = M_PI * u * 0.9 / every;
        const double w = 0.42 - 0.5 * cos(2 * M_PI * k / (taps - 1)) + 0.08 * cos(4 * M_PI * k / (taps - 1));
        c->h[k] = (float)(w * (u == 0 ? 1 : sin(x) / x));
        sum += c->h[k];
    }
    for (int k = 0; k < taps; k++) c->h[k] = (float)(c->h[k] / sum);
#ifndef AUDIOPRINTS_ACCELERATE
    /* as large as 16 bits hold, and no larger than leaves the sum of all taps times the loudest sound within 40 bits */
    double most = 0, all = 0;
    for (int k = 0; k < taps; k++) { all += fabs(c->h[k]); if (fabs(c->h[k]) > most) most = fabs(c->h[k]); }
    c->gain = (float)fmin(32767 / most, 8388608 / all);
#endif
    for (int i = 0; i < RATE; i++) c->turn[i] = (float)cos(2 * M_PI * i / RATE);
    return true;
}
static void cut_free(cut_t *c)
{
    free(c->h); free(c->turn);
#ifdef AUDIOPRINTS_ACCELERATE
    free(c->hc); free(c->hs); free(c->f);
#else
    free(c->tc); free(c->ts);
#endif
}

/* n samples of the slice around hz. x[0] is sample `first` of the sound; sample m of the slice is made of x[m * every] and the
 * taps - 1 after it. Up to 16 bytes behind those may be read, too: x is from room(). */
static void cut(cut_t *c, const int16_t *x, uint64_t first, int n, int hz, float *re, float *im)
{
    if (c->tuned != hz) {
        unsigned ph = 0;
        for (int k = 0; k < c->taps; k++) {
            const float hc = c->h[k] * c->turn[ph], hs = c->h[k] * c->turn[(ph + 3 * RATE / 4) % RATE];      /* the sine: a quarter turn behind */
#ifdef AUDIOPRINTS_ACCELERATE
            c->hc[k] = hc; c->hs[k] = hs;
#else
            c->tc[k] = (int16_t)lrintf(hc * c->gain); c->ts[k] = (int16_t)lrintf(hs * c->gain);
#endif
            ph += (unsigned)hz; if (ph >= RATE) ph -= RATE;
        }
        c->tuned = hz;
    }
    for (int m = 0; m < n; m++) {
        const int16_t *q = x + (size_t)m * (size_t)c->every;
        const unsigned ph = (unsigned)((first + (uint64_t)m * (uint64_t)c->every) * (uint64_t)hz % RATE);
        const float c0 = c->turn[ph], s0 = c->turn[(ph + 3 * RATE / 4) % RATE];
        float a = 0, b = 0;
#ifdef AUDIOPRINTS_ACCELERATE
        vDSP_vflt16(q, 1, c->f, 1, (vDSP_Length)c->taps);
        vDSP_dotpr(c->hc, 1, c->f, 1, &a, (vDSP_Length)c->taps); vDSP_dotpr(c->hs, 1, c->f, 1, &b, (vDSP_Length)c->taps);
#else
        a = (float)sum16(c->tc, q, c->taps) / c->gain; b = (float)sum16(c->ts, q, c->taps) / c->gain;
#endif
        re[m] = c0 * a - s0 * b; im[m] = -(s0 * a + c0 * b);                 /* turned on to where this sample is in the song */
    }
}

/* How loud the slice around hz is in `count` stretches of `len` samples of sound, each `hop` after the one before */
static void levels_of(cut_t *c, const int16_t *x, uint64_t first, int hz, int len, int hop, int count, float *out)
{
    float re[80], im[80];
    const int n = len / c->every;
    for (int i = 0; i < count; i++) {
        float e = 0;
        cut(c, x + (size_t)i * (size_t)hop, first + (uint64_t)i * (uint64_t)hop, n, hz, re, im);
        for (int m = 0; m < n; m++) e += re[m] * re[m] + im[m] * im[m];
        out[i] = e;
    }
}

/* ---- how much sound is where: for choosing only; what is written down is cut with the filters above ---- */

typedef struct {
    int lg, n;
    float *c, *s; uint16_t *rev;             /* a turn in n steps, and each place with its bits the other way round */
#ifdef AUDIOPRINTS_ACCELERATE
    FFTSetup setup;
#endif
} fft_t;
static bool fft_make(fft_t *f, int lg)
{
    f->lg = lg; f->n = 1 << lg;
#ifdef AUDIOPRINTS_ACCELERATE
    f->setup = vDSP_create_fftsetup((vDSP_Length)lg, kFFTRadix2);
    return f->setup != NULL;
#else
    f->c = malloc(sizeof(float) * (size_t)f->n / 2 + 4); f->s = malloc(sizeof(float) * (size_t)f->n / 2 + 4); f->rev = malloc(sizeof(uint16_t) * (size_t)f->n);
    if (!f->c || !f->s || !f->rev) return false;
    for (int i = 0; i < f->n / 2; i++) { f->c[i] = (float)cos(2 * M_PI * i / f->n); f->s[i] = (float)-sin(2 * M_PI * i / f->n); }
    for (int i = 0; i < f->n; i++) { int v = 0; for (int b = 0; b < lg; b++) if (i >> b & 1) v |= 1 << (lg - 1 - b); f->rev[i] = (uint16_t)v; }
    return true;
#endif
}
static void fft_free(fft_t *f)
{
#ifdef AUDIOPRINTS_ACCELERATE
    if (f->setup) vDSP_destroy_fftsetup(f->setup);
#else
    free(f->c); free(f->s); free(f->rev);
#endif
}
/* re, im: n numbers, changed into their spectrum */
static void fft_run(const fft_t *f, float *re, float *im)
{
#ifdef AUDIOPRINTS_ACCELERATE
    DSPSplitComplex z = { re, im };
    vDSP_fft_zip(f->setup, &z, 1, (vDSP_Length)f->lg, kFFTDirection_Forward);
#else
    const int n = f->n;
    for (int i = 0; i < n; i++) { const int j = f->rev[i]; if (j > i) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; } }
    for (int half = 1, step = n / 2; half < n; half *= 2, step /= 2)
        for (int a = 0; a < n; a += 2 * half)
            for (int k = 0; k < half; k++) {
                const float c = f->c[k * step], sn = f->s[k * step];
                const float xr = re[a + k + half] * c - im[a + k + half] * sn, xi = re[a + k + half] * sn + im[a + k + half] * c;
                re[a + k + half] = re[a + k] - xr; im[a + k + half] = im[a + k] - xi;
                re[a + k] += xr; im[a + k] += xi;
            }
#endif
}
/* The sound between two frequencies, of a spectrum of n places of power */
static float between(const float *pw, int n, float from, float to)
{
    int a = (int)ceilf(from * (float)n / RATE), b = (int)ceilf(to * (float)n / RATE);
    float e = 0;
    if (a < 1) a = 1;
    if (b > n / 2) b = n / 2;
    for (int i = a; i < b; i++) e += pw[i];
    return e;
}

/* ---- a song ---- */

#define LONG_LG 12
#define LONG (1 << LONG_LG)
struct slices {
    slices_plan_t plan;
    cut_t cut, wide[SLICES_WIDTHS];          /* for wave slices, and for level slices of each width that can be used */
    int low, high;
    float *lv[2];                            /* a level slice's loudness: the best so far, and the one tried */
    int n;                                   /* samples of a slice in a block */
    int need;                                /* sound a block is made of: 5 s and what the filter reaches beyond */
    int have;
    uint64_t at;                             /* the sample of the song that pcm[0] is */
    int16_t *pcm;
    int16_t *all; int pre;                   /* the sound with what came before the block: pcm is pre samples into it. As much after it */
    bool ending;
    float *wr, *wi; int8_t *sign;            /* a place that is tried: its slice of the block and of the sound around it, and its bits */
    int ranges, bass;                        /* where slices may lie, the lowest first; how many of them are in the bass */
    uint16_t *hz;                            /* side by side, so that no sound falls between two */
    float *loud, *good;                      /* how much sound each place has, and how good it is for a wave slice */
    fft_t long_, short_;                     /* for the block's spectrum, and for that of each stretch of a level slice */
    float *win, *swin, *fr, *fi, *pw;        /* what the sound is weighed with before each, the numbers, and the power */
    struct band { uint8_t w, table; uint16_t hz; float was, move; } *band;        /* where a level slice may lie */
    int bands;
    float *re[2], *im[2];                    /* the best slice so far, and the one being tried */
};

slices_t *slices_create(slices_plan_t plan, int low, int high)
{
    slices_plan_t ok;
    if (!slices_plan_make(&ok, plan.every, plan.slices, plan.levels) || !keep_fits(plan)) return NULL;
    ok.keep = plan.keep;
    if (!low && !high) { low = SLICES_LOW; high = SLICES_HIGH; }
    if (low < SLICES_LOW) low = SLICES_LOW;
    if (high > SLICES_HIGH) high = SLICES_HIGH;
    slices_t *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->plan = ok; s->n = span(ok); s->low = low; s->high = high;
    s->need = SLICES_BLOCK * RATE + 8 * ok.every;
    s->pre = AROUND / ok.every * ok.every;
    s->all = room(sizeof(int16_t) * (size_t)(s->need + 2 * s->pre));
    s->wr = malloc(sizeof(float) * (size_t)(s->n + 2 * s->pre / ok.every)); s->wi = malloc(sizeof(float) * (size_t)(s->n + 2 * s->pre / ok.every));
    s->sign = malloc((size_t)(2 * s->n));
    bool good = s->all && s->wr && s->wi && s->sign && cut_make(&s->cut, ok.every);
    if (s->all) s->pcm = s->all + s->pre;
    for (int w = 1; w < SLICES_WIDTHS && ok.levels; w++) if (width_fits(ok.every, w) && !cut_make(&s->wide[w], level_every[w])) good = false;
    for (int k = 0; k < 2; k++) if (!(s->lv[k] = malloc(sizeof(float) * (size_t)(2 * s->n + 1)))) good = false;
    for (int k = 0; k < 2; k++) {
        s->re[k] = malloc(sizeof(float) * (size_t)s->n); s->im[k] = malloc(sizeof(float) * (size_t)s->n);
        if (!s->re[k] || !s->im[k]) good = false;
    }
    if (!good) { slices_destroy(s); return NULL; }
    /* the places: side by side where slices are wide, a quarter of their height apart where they are narrow */
    const double wide = (double)RATE / ok.every;
    const int most = (int)((high - low) / wide);
    s->hz = malloc(sizeof(uint16_t) * (size_t)(most + 1)); s->loud = malloc(sizeof(float) * (size_t)(most + 1)); s->good = malloc(sizeof(float) * (size_t)(most + 1));
    if ((most < 1 && ok.levels < ok.slices) || !s->hz || !s->loud || !s->good) { slices_destroy(s); return NULL; }
    /* for choosing: one spectrum of the block in steps of 2 Hz, and one of each stretch of a level slice and the next */
    int lg = 2;
    while (1 << lg < ok.every) lg++;         /* two stretches */
    s->fr = malloc(sizeof(float) * LONG); s->fi = malloc(sizeof(float) * LONG); s->pw = malloc(sizeof(float) * (LONG / 2 + 1));
    s->win = malloc(sizeof(float) * LONG); s->swin = malloc(sizeof(float) * (size_t)ok.every);
    if (!s->fr || !s->fi || !s->pw || !s->win || !s->swin || !fft_make(&s->long_, LONG_LG) || (ok.levels && !fft_make(&s->short_, lg))) { slices_destroy(s); return NULL; }
    for (int i = 0; i < LONG; i++) s->win[i] = (float)(0.5 - 0.5 * cos(2 * M_PI * (i + 0.5) / LONG));
    for (int i = 0; i < ok.every; i++) s->swin[i] = (float)(0.5 - 0.5 * cos(2 * M_PI * (i + 0.5) / ok.every));
    /* level slices: from a table of bands spaced by ratio, as hearing is: each width from the bottom of the range (from 20 Hz:
     * to 120, 220, 420, 820, 1620) and as the next band above that (120 to 220, 220 to 420 ... 1620 to 3220). On 100 songs
     * the rule chose as well from these ten as from every place half a width apart. Those are kept for a range that holds
     * none of the ten. */
    for (int pass = 0; pass < 2 && ok.levels; pass++) {
        int n = 0;
        for (int w = 1; w < SLICES_WIDTHS; w++) {
            const int wd = slices_width(w);
            if (!s->wide[w].h) continue;
            for (int c = low + wd / 2; c + wd / 2 <= high; c += wd / 2, n++)
                if (pass) s->band[n] = (struct band){ .w = (uint8_t)w, .hz = (uint16_t)c, .table = c - wd / 2 == low || c - wd / 2 == low + wd };
        }
        if (!pass && !(s->band = malloc(sizeof *s->band * (size_t)(n + 1)))) { slices_destroy(s); return NULL; }
        s->bands = n;
    }
    for (int i = 0; i < most; i++) {
        const double c = low + wide * (i + 0.5);
        s->hz[s->ranges] = (uint16_t)(c + 0.5);
        if (c < BASS) s->bass = s->ranges + 1;
        s->ranges++;
    }
    slices_start(s);
    return s;
}
void slices_destroy(slices_t *s)
{
    if (!s) return;
    for (int k = 0; k < 2; k++) { free(s->re[k]); free(s->im[k]); }
    for (int w = 0; w < SLICES_WIDTHS; w++) cut_free(&s->wide[w]);
    free(s->lv[0]); free(s->lv[1]);
    fft_free(&s->long_); fft_free(&s->short_); free(s->win); free(s->swin); free(s->fr); free(s->fi); free(s->pw); free(s->band);
    cut_free(&s->cut); free(s->all); free(s->wr); free(s->wi); free(s->sign); free(s->hz); free(s->loud); free(s->good); free(s);
}
void slices_start(slices_t *s) { s->have = 0; s->at = 0; s->ending = false; memset(s->all, 0, sizeof(int16_t) * (size_t)s->pre); }

static void head(const slices_t *s, int level, int hz, uint8_t *out)
{
    memset(out, 0, slices_record(s->plan));
    out[0] = (uint8_t)((level ? 0x80 | level << 4 : 0) | hz >> 8); out[1] = (uint8_t)hz;
}
static void bit(uint8_t *out, int i) { out[(HEAD + i) >> 3] |= (uint8_t)(0x80 >> ((HEAD + i) & 7)); }
/* A wave slice: the signs of its two parts */
static void record(const slices_t *s, int hz, const float *re, const float *im, uint8_t *out)
{
    head(s, 0, hz, out);
    if (!hz) return;
    const int keep = keep_of(s->plan);
    for (int m = 0; m * keep < s->n; m++) { if (re[m * keep] > 0) bit(out, 2 * m); if (im[m * keep] > 0) bit(out, 2 * m + 1); }
}
/* A level slice: whether it gets louder from each stretch to the next */
static void record_level(const slices_t *s, int width, int hz, const float *lv, uint8_t *out)
{
    head(s, width, hz, out);
    for (int j = 0; j < 2 * s->n; j++) if (lv[j + 1] > lv[j]) bit(out, j);
}


/* WHERE THE SLICES GO IS A FIRST VERSION, from 100 songs and one kind of noise; a run over a chosen cross-section of real music
 * is still to come. For a level slice eight rules were tried on what the song alone tells: the one here, how much its loudness
 * moves over the root of its width, chose places nearly as good as the best there were, and better than any one fixed place.
 * Rules that go by how much the loudness moves for how loud it is chose badly: quiet ranges move most. A wide slice low down,
 * bass and middle together, is chosen most often. Whoever reads a print follows what
 * each record says, so better rules need no change there, and prints made by these stay readable.
 *
 * The block that pcm holds. Two slices: where the bass is loudest, and where the rest is. One: where the block is loudest.
 * No slice is spent on a place with nothing in it: if the bass has under a hundredth of what the loudest place has, the first
 * slice goes there too. Only a block that is silent everywhere has none. */
static void block(slices_t *s, uint8_t *out)
{
    const int K = s->plan.slices - s->plan.levels, all = s->plan.slices;
    const size_t R = slices_record(s->plan);
    float *loud = s->loud;
    int most = 0, taken = -1;
    float lo[SLICES_MOST], hi[SLICES_MOST];  /* what the slices of this block cover */
    int used = 0;
    /* How much sound each place has is read from the block's spectrum: every place at once, where cutting each out with its
     * filter took fifty times the work. The spectrum is the mean of those of pieces half a second long, each begun a quarter
     * of a second after the one before. */
    if (K) {
        const float wide = (float)RATE / s->plan.every;
        memset(s->pw, 0, sizeof(float) * (LONG / 2 + 1));
        for (int at = 0; at + LONG <= s->need; at += LONG / 2) {
            for (int i = 0; i < LONG; i++) { s->fr[i] = s->pcm[at + i] * s->win[i]; s->fi[i] = 0; }
            fft_run(&s->long_, s->fr, s->fi);
            for (int i = 1; i < LONG / 2; i++) s->pw[i] += s->fr[i] * s->fr[i] + s->fi[i] * s->fi[i];
        }
        for (int c = 0; c < s->ranges; c++) {
            loud[c] = between(s->pw, LONG, s->hz[c] - wide / 2, s->hz[c] + wide / 2);
            if (loud[c] > loud[most]) most = c;
        }
    }
    /* A wave slice goes where it will be found again. That takes sound, and sound that is not like itself a little earlier
     * or later: a held tone fits anywhere, a tune fits in one place. And sound that does not come and go, further up rather
     * than further down. So the loudest places are cut out, with the 2.5 seconds on each side of the block, as they would
     * be heard, and each is laid on itself everywhere else in those 10 seconds:
     *
     *     sound x root of Hz x (1 - the best fit elsewhere, as a share of the fit in place) ^ 3 / how much its loudness varies
     *
     * Found with 239 songs of every kind in a library of 38,000, and tried on 240 others by other artists: the place this
     * chooses stands 10.0 spreads above the wrong places where the loudest place stands 7.9 (a slice 20 Hz wide under noise
     * as loud as the music; 14.2 and 10.8 for 40 Hz), and no more is gained by trying more than the 16 loudest. */
    const int o0 = s->pre / s->plan.every, span = s->n + 2 * o0, sec = RATE / s->plan.every;
    for (int c = 0; c < s->ranges && K; c++) s->good[c] = -1;
    for (int tried = 0; tried < TRIED && K; tried++) {
        int c = -1;
        for (int i = 0; i < s->ranges; i++) if (s->good[i] == -1 && loud[i] > 0 && (c < 0 || loud[i] > loud[c])) c = i;
        if (c < 0) break;
        cut(&s->cut, s->all, 0, span, s->hz[c], s->wr, s->wi);
        const float *zr = s->wr, *zi = s->wi;
        double am = 0, am2 = 0;
        for (int m = 0; m < s->n; m++) {
            const double g = sqrt((double)zr[o0 + m] * zr[o0 + m] + (double)zi[o0 + m] * zi[o0 + m]);
            am += g; am2 += g * g;
            s->sign[2 * m] = zr[o0 + m] > 0 ? 1 : -1; s->sign[2 * m + 1] = zi[o0 + m] > 0 ? 1 : -1;
        }
        float own = 0, other = 0;
        for (int o = 0; o + s->n <= span; o++) {
            if (abs(o - o0) < 3 && o != o0) continue;
            float sum = 0;
            for (int s0 = 0; s0 + sec <= s->n; s0 += sec) {
                float xr = 0, xi = 0, e = 0;
                for (int m = s0; m < s0 + sec; m++) {
                    const float re = zr[m + o], im = zi[m + o];
                    xr += re * s->sign[2 * m] + im * s->sign[2 * m + 1]; xi += im * s->sign[2 * m] - re * s->sign[2 * m + 1]; e += re * re + im * im;
                }
                if (e > 0) sum += (xr * xr + xi * xi) / e;
            }
            if (o == o0) own = sum; else if (sum > other) other = sum;
        }
        const double varies = am > 0 ? fmax(am2 * s->n / (am * am) - 1, 1e-3) : 1e-3;
        const double unlike = own > 0 ? fmax(1 - other / own, 0.01) : 0.01;
        s->good[c] = (float)(loud[c] * sqrt((double)s->hz[c]) * unlike * unlike * unlike / varies);
    }
    const float *good = s->good;
    for (int k = 0; k < K; k++) {
        int best = -1;
        for (int c = 0; c < s->ranges; c++) if (c != taken && good[c] > 0 && (best < 0 || good[c] > good[best])) best = c;
        if (best < 0) for (int c = 0; c < s->ranges; c++) if (c != taken && loud[c] > 0 && (best < 0 || loud[c] > loud[best])) best = c;
        if (best < 0 || loud[best] <= 0) { record(s, 0, NULL, NULL, out + R * (size_t)k); continue; }
        cut(&s->cut, s->pcm, s->at, s->n, s->hz[best], s->re[0], s->im[0]);
        record(s, s->hz[best], s->re[0], s->im[0], out + R * (size_t)k);
        taken = best;
        lo[used] = s->hz[best] - 0.5f * RATE / s->plan.every; hi[used++] = s->hz[best] + 0.5f * RATE / s->plan.every;
    }
    /* A level slice goes to the band whose loudness moves most for its width: of the table, or where the range holds none
     * of it, of every place half a width apart. How loud every band is in each stretch is read from one spectrum of that
     * stretch and the next. It may lie on a wave slice, which says something else about the same sound, but not on another
     * level slice. */
    used = 0;
    const int len = s->plan.every / 2, count = 2 * s->n + 1;
    if (all > K) {
        const int N = s->short_.n;
        for (int b = 0; b < s->bands; b++) s->band[b].move = 0;
        for (int j = 0; j < count; j++) {
            const int16_t *x = s->pcm + (size_t)j * (size_t)len;
            for (int i = 0; i < N; i++) { s->fr[i] = i < 2 * len ? x[i] * s->swin[i] : 0; s->fi[i] = 0; }
            fft_run(&s->short_, s->fr, s->fi);
            /* the power up to each place, so that a band is one taken from another */
            s->pw[0] = s->pw[1] = 0;
            for (int i = 1; i < N / 2; i++) s->pw[i + 1] = s->pw[i] + s->fr[i] * s->fr[i] + s->fi[i] * s->fi[i];
            for (int b = 0; b < s->bands; b++) {
                struct band *d = &s->band[b];
                const int wd = slices_width(d->w);
                int from = (int)ceilf((d->hz - wd / 2) * (float)N / RATE), to = (int)ceilf((d->hz + wd / 2) * (float)N / RATE);
                if (from < 1) from = 1;
                if (to > N / 2) to = N / 2;
                const float e = to > from ? s->pw[to] - s->pw[from] : 0;
                if (j) d->move += fabsf(e - d->was);
                d->was = e;
            }
        }
        for (int b = 0; b < s->bands; b++) s->band[b].move /= sqrtf((float)slices_width(s->band[b].w));
    }
    for (int k = K; k < all; k++) {
        const struct band *best = NULL;
        for (int table = 1; table >= 0 && !best; table--)
            for (int b = 0; b < s->bands; b++) {
                const struct band *d = &s->band[b];
                const float wd = (float)slices_width(d->w);
                bool free_ = d->table >= table && d->move > 0;
                for (int u = 0; u < used; u++) if (d->hz - wd / 2 < hi[u] && d->hz + wd / 2 > lo[u]) free_ = false;
                if (free_ && (!best || d->move > best->move)) best = d;
            }
        if (!best) { head(s, 0, 0, out + R * (size_t)k); continue; }
        levels_of(&s->wide[best->w], s->pcm, s->at, best->hz, len, len, count, s->lv[0]);
        record_level(s, best->w, best->hz, s->lv[0], out + R * (size_t)k);
        lo[used] = best->hz - 0.5f * slices_width(best->w); hi[used++] = best->hz + 0.5f * slices_width(best->w);
    }
    const int step = SLICES_BLOCK * RATE;
    memmove(s->all, s->all + step, sizeof(int16_t) * (size_t)(s->need + 2 * s->pre - step));
    s->have -= step; s->at += (uint64_t)step;
}

bool slices_put(slices_t *s, const int16_t **pcm, size_t *n, uint8_t *out)
{
    size_t take = (size_t)(s->need + s->pre - s->have);        /* a block, and the sound after it that it is chosen with */
    if (take > *n) take = *n;
    memcpy(s->pcm + s->have, *pcm, sizeof(int16_t) * take);
    s->have += (int)take; *pcm += take; *n -= take;
    if (s->have < s->need + s->pre) return false;
    block(s, out);
    return true;
}
bool slices_end(slices_t *s, uint8_t *out)
{
    if (s->have <= 0) { slices_start(s); return false; }      /* what is left after a block is sound that no block holds yet */
    memset(s->pcm + s->have, 0, sizeof(int16_t) * (size_t)(s->need + s->pre - s->have));
    block(s, out);
    return true;
}

/* ---- what is heard ---- */

/* A slice of what was heard, as whole numbers as large as 16 bits hold: how large does not matter, a fit is a share.
 * A wave slice: its two parts (qr, qi), n samples; sum[m] is how loud it was up to sample m.
 * A level slice (level: its width): how much louder the stretch that begins a whole level sample after half-sample i is than
 * the one that begins at it, n of them: those of even i in qr and those of odd i in qi, each a row of its own for the sums;
 * sum and sum2: their squares up to each. */
typedef struct { int hz, level, n; int16_t *qr, *qi; double *sum, *sum2; int row; } kept_t;      /* row: see thin() */
static bool thin(kept_t *k, int keep);
/* v as whole numbers into out, every `step`-th from `from` on; and their squares added up, if wanted */
static void whole(const float *v, int from, int step, int n, float most, int16_t *out, double *sum)
{
    const float g = most > 0 ? 32767 / most : 0;
    if (sum) sum[0] = 0;
    for (int i = 0; i < n; i++) {
        out[i] = (int16_t)lrintf(v[from + i * step] * g);
        if (sum) sum[i + 1] = sum[i] + (double)out[i] * out[i];
    }
}
struct slices_heard {
    slices_plan_t plan;
    cut_t cut, wide[SLICES_WIDTHS];
    int most, have;                          /* sound */
    int16_t *pcm;
    int n;                                   /* samples of a slice that the sound gives; 0: not worked out */
    kept_t **kept; int room;                 /* every place that a song asked for so far: each is cut once */
    int nkept;
};

slices_heard_t *slices_heard_create(slices_plan_t plan)
{
    slices_plan_t ok;
    if (!slices_plan_make(&ok, plan.every, plan.slices, plan.levels) || !keep_fits(plan)) return NULL;
    ok.keep = plan.keep;
    slices_heard_t *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->plan = ok; h->most = SLICES_LONG * RATE + 8 * ok.every;
    h->pcm = room(sizeof(int16_t) * (size_t)h->most);
    if (!h->pcm || !cut_make(&h->cut, ok.every)) { free(h->pcm); free(h); return NULL; }
    return h;
}
static void forget(slices_heard_t *h)
{
    for (int i = 0; i < h->nkept; i++) { free(h->kept[i]->qr); free(h->kept[i]->qi); free(h->kept[i]->sum); free(h->kept[i]->sum2); free(h->kept[i]); }
    h->nkept = 0; h->n = 0;
}
void slices_heard_destroy(slices_heard_t *h)
{
    if (!h) return;
    forget(h);
    for (int w = 0; w < SLICES_WIDTHS; w++) cut_free(&h->wide[w]);
    cut_free(&h->cut); free(h->pcm); free(h->kept); free(h);
}
void slices_heard_start(slices_heard_t *h) { forget(h); h->have = 0; }
void slices_heard_put(slices_heard_t *h, const int16_t *pcm, size_t n)
{
    forget(h);
    if (n >= (size_t)h->most) { pcm += n - (size_t)h->most; n = (size_t)h->most; h->have = 0; }
    else if ((size_t)h->have + n > (size_t)h->most) {
        const int drop = h->have + (int)n - h->most;
        memmove(h->pcm, h->pcm + drop, sizeof(int16_t) * (size_t)(h->have - drop));
        h->have -= drop;
    }
    memcpy(h->pcm + h->have, pcm, sizeof(int16_t) * n);
    h->have += (int)n;
}

/* The slice of what was heard around hz; NULL: no memory, or more places than are kept */
static const kept_t *heard(slices_heard_t *h, int hz, int level)
{
    for (int i = 0; i < h->nkept; i++) if (h->kept[i]->hz == hz && h->kept[i]->level == level) return h->kept[i];
    if (h->nkept == h->room) {
        kept_t **more = realloc(h->kept, sizeof *more * (size_t)(h->room + 64));
        if (!more) return NULL;
        h->kept = more; h->room += 64;
    }
    kept_t *k = calloc(1, sizeof *k);
    if (!k) return NULL;
    const int len = h->plan.every / 2, count = level ? (h->have - len - 8 * level_every[level]) / (len / 2) : 0;
    if (level && (level >= SLICES_WIDTHS || !width_fits(h->plan.every, level) || count < 3)) { free(k); return NULL; }
    if (level && !h->wide[level].h && !cut_make(&h->wide[level], level_every[level])) { free(k); return NULL; }
    k->hz = hz; k->level = level; k->n = level ? count - 2 : h->n;
    const int even = level ? (k->n + 1) / 2 : k->n, odd = level ? k->n / 2 : k->n;
    float *re = malloc(sizeof(float) * (size_t)(level ? count : k->n)), *im = level ? NULL : malloc(sizeof(float) * (size_t)k->n);
    k->qr = room(sizeof(int16_t) * (size_t)even); k->qi = room(sizeof(int16_t) * (size_t)odd);
    k->sum = malloc(sizeof(double) * (size_t)(even + 1)); k->sum2 = level ? malloc(sizeof(double) * (size_t)(odd + 1)) : NULL;
    if (!re || (!level && !im) || !k->qr || !k->qi || !k->sum || (level && !k->sum2)) { free(re); free(im); free(k->qr); free(k->qi); free(k->sum); free(k->sum2); free(k); return NULL; }
    float most = 0;
    if (level) {
        levels_of(&h->wide[level], h->pcm, 0, hz, len, len / 2, count, re);
        for (int i = 0; i < k->n; i++) { re[i] = re[i + 2] - re[i]; if (fabsf(re[i]) > most) most = fabsf(re[i]); }
        whole(re, 0, 2, even, most, k->qr, k->sum); whole(re, 1, 2, odd, most, k->qi, k->sum2);
    } else {
        cut(&h->cut, h->pcm, 0, k->n, hz, re, im);
        for (int m = 0; m < k->n; m++) { if (fabsf(re[m]) > most) most = fabsf(re[m]); if (fabsf(im[m]) > most) most = fabsf(im[m]); }
        whole(re, 0, 1, k->n, most, k->qr, NULL); whole(im, 0, 1, k->n, most, k->qi, NULL);
        k->sum[0] = 0;
        for (int m = 0; m < k->n; m++) k->sum[m + 1] = k->sum[m] + (double)k->qr[m] * k->qr[m] + (double)k->qi[m] * k->qi[m];
        k->row = k->n;
        if (keep_of(h->plan) > 1 && !thin(k, keep_of(h->plan))) { free(re); free(im); free(k->qr); free(k->qi); free(k->sum); free(k); return NULL; }
    }
    free(re); free(im);
    h->kept[h->nkept++] = k;
    return k;
}

/* For a print that holds every keep-th sample: what was heard, sorted into keep rows, each every keep-th sample from one of the
 * first keep on, `row` long, with its squares added up beside it. Whatever sample of the sound a kept sample of the song falls
 * on, those that follow it lie in one row, side by side, for the sums. */
static bool thin(kept_t *k, int keep)
{
    const int row = (k->n + keep - 1) / keep;
    int16_t *qr = room(sizeof(int16_t) * (size_t)(keep * row)), *qi = room(sizeof(int16_t) * (size_t)(keep * row));
    double *sum = malloc(sizeof(double) * (size_t)(keep * (row + 1)));
    if (!qr || !qi || !sum) { free(qr); free(qi); free(sum); return false; }
    for (int r = 0; r < keep; r++) {
        double *s = sum + (size_t)r * (size_t)(row + 1);
        s[0] = 0;
        for (int j = 0; j < row; j++) {
            const int m = r + j * keep;
            const int16_t a = m < k->n ? k->qr[m] : 0, b = m < k->n ? k->qi[m] : 0;
            qr[r * row + j] = a; qi[r * row + j] = b; s[j + 1] = s[j] + (double)a * a + (double)b * b;
        }
    }
    free(k->qr); free(k->qi); free(k->sum);
    k->qr = qr; k->qi = qi; k->sum = sum; k->row = row;
    return true;
}

/* slices_fit, and what the places of the song have between them: how many there were, their mean and how far they spread */
static float fit(slices_heard_t *h, const uint8_t *first, const uint8_t *rest, int blocks, long *at, int *places, double *mean, double *spread)
{
    double all = 0, squares = 0; int counted = 0;
    const slices_plan_t p = h->plan;
    const int K = rest ? p.slices : 1, per = samples(p), sec = RATE / p.every, total = blocks * span(p), keep = keep_of(p), ks = sec / keep;
    const size_t R = slices_record(p);
    if (!h->n) h->n = (h->have - 8 * p.every) / p.every / sec * sec;        /* whole seconds */
    const int n = h->n;
    if (n < SLICES_LEAST * sec || total < n) return 0;

    /* the song's bits as 1 and -1, and for each of its blocks the slices of what was heard that go with it. Every second of
     * the song has a row of its own that begins at an address 16 divides, so that the sums below always have one such: a
     * wave slice's two signs a sample in two rows, a level slice's bits, two in the same time, in the first. */
    const int secs = blocks * SLICES_BLOCK, row = (2 * sec + 7) & ~7;
    const size_t rows = (size_t)secs * (size_t)row;
    int16_t *bits = room(sizeof(int16_t) * (size_t)K * 2 * rows);
    const kept_t **with = malloc(sizeof *with * (size_t)K * (size_t)blocks);
    float best = 0;
    if (!bits || !with) goto out;
    memset(bits, 0, sizeof(int16_t) * (size_t)K * 2 * rows);
    for (int b = 0; b < blocks; b++) for (int k = 0; k < K; k++) {
        const uint8_t *r = k == 0 ? first + R * (size_t)b : rest + R * ((size_t)b * (size_t)(p.slices - 1) + (size_t)(k - 1));
        const int hz = slices_hz(r), level = slices_level(r);
        int16_t *a = bits + (size_t)k * 2 * rows + (size_t)b * SLICES_BLOCK * (size_t)row;
        with[k * blocks + b] = hz ? heard(h, hz, level) : NULL;
        for (int m = 0; m < 2 * per; m++) {
            const int16_t v = r[(HEAD + m) >> 3] & (0x80 >> ((HEAD + m) & 7)) ? 1 : -1;
            if (level) a[m / (2 * sec) * row + m % (2 * sec)] = v;
            else a[(m & 1 ? rows : 0) + (size_t)(m / 2 / ks * row + m / 2 % ks)] = v;
        }
    }
    for (int l = 0; l + n <= total; l++) {
        double score = 0; int pieces = 0;
        for (int k = 0; k < K; k++) {
            const int16_t *a = bits + (size_t)k * 2 * rows;
            double moved[MOVES] = { 0 }; int seconds = 0;
            for (int m = 0; m < n; ) {                                        /* second by second of the song */
                const int q = (l + m) / sec, end = (q + 1) * sec - l < n ? (q + 1) * sec - l : n;
                const kept_t *w = with[k * blocks + q / SLICES_BLOCK];
                if (!w) { m = end; continue; }
                if (!w->level) {
                    /* the first sample of this second that the print holds, and how many of them were heard */
                    const int o = l + m - q * sec, m1 = m + (keep - o % keep) % keep, c = m1 < end ? (end - m1 + keep - 1) / keep : 0;
                    const int j = m1 / keep;
                    const int16_t *ar = a + (size_t)q * (size_t)row + (size_t)((l + m1 - q * sec) / keep), *ai = ar + rows;
                    const int16_t *hr = w->qr + (size_t)(m1 % keep) * (size_t)w->row + j, *hi = w->qi + (size_t)(m1 % keep) * (size_t)w->row + j;
                    const double *sq = w->sum + (size_t)(m1 % keep) * (size_t)(w->row + 1) + j;
                    m = end;
                    if (!c) continue;
                    const double e = sq[c] - sq[0];
                    const double xr = (double)(sums(hr, ar, c) + sums(hi, ai, c));
                    const double xi = (double)(sums(hi, ar, c) - sums(hr, ai, c));
                    if (e > 0) { score += (xr * xr + xi * xi) / e / 2; pieces++; }
                    continue;
                }
                /* a level slice: its bit j of what was heard against how the loudness moved there, at the same place and up
                 * to a whole level sample before and after, since what was heard began anywhere between two samples */
                for (int v = 0; v < MOVES; v++) {
                    /* bit j goes with move 2 * j + v - MOVES / 2 of what was heard, where there is one */
                    int from = 2 * m, to = 2 * end;
                    if (from < (MOVES / 2 - v + 1) / 2) from = (MOVES / 2 - v + 1) / 2;
                    if (to > (w->n - v + MOVES / 2 + 1) / 2) to = (w->n - v + MOVES / 2 + 1) / 2;
                    if (to <= from) continue;
                    /* those moves are every second one from there on: a row of their own, the even ones or the odd ones */
                    const int odd = v & 1, o = (v - MOVES / 2 - odd) / 2;
                    const double x = (double)sums((odd ? w->qi : w->qr) + from + o, a + (size_t)q * (size_t)row + (size_t)(2 * l + from - 2 * q * sec), to - from);
                    const double e = (odd ? w->sum2 : w->sum)[to + o] - (odd ? w->sum2 : w->sum)[from + o];
                    if (e > 0) moved[v] += x / sqrt(e);
                }
                seconds++;
                m = end;
            }
            if (!seconds) continue;
            /* all its seconds together count as one piece: they agree or they don't, whichever way, and added up before the
             * square, a little agreement in each of many seconds shows */
            double most = moved[0];
            for (int v = 1; v < MOVES; v++) if (moved[v] > most) most = moved[v];
            score += most * fabs(most) / seconds + 1; pieces++;
        }
        if (!pieces) continue;
        score /= pieces;
        all += score; squares += score * score; counted++;
        if (score > best) { best = (float)score; if (at) *at = (long)l * p.every; }
    }
out:
    free(bits); free(with);
    if (places) {
        *places = counted;
        *mean = counted ? all / counted : 0;
        *spread = counted > 1 ? sqrt(fmax(0, squares / counted - *mean * *mean)) : 0;
    }
    return best;
}
float slices_fit(slices_heard_t *h, const uint8_t *first, const uint8_t *rest, int blocks, long *at)
{
    return fit(h, first, rest, blocks, at, NULL, NULL, NULL);
}

/* ---- which song of many ---- */

typedef struct { uint32_t song; float like[2]; long at; bool whole; } spot_t;       /* [0]: with the first slice, [1]: with all */
struct slices_find {
    slices_plan_t plan; int low, high;
    slices_heard_t *h;
    int16_t *wait; int waiting, most;        /* sound that came since the last part began */
    long heard;                              /* samples in h */
    bool part;
    spot_t few[SLICES_FEW]; int n;           /* the best first, by like[0] */
    uint32_t songs;
    double mean[2], var[2]; int pooled[2];   /* what the places of all songs of this part have between them, song by song */
};

slices_plan_t slices_plan_for(long bytes_an_hour)
{
    const long bits = bytes_an_hour * 8 / 3600;
    return slices_plan(bits > 100000 ? 100000 : bits < 1 ? 1 : (int)bits);
}
long slices_bytes_an_hour(slices_plan_t plan, int file)
{
    const long blocks = 3600 / SLICES_BLOCK, record = (long)slices_record(plan);
    return file == 0 ? record * blocks : file == 1 ? record * (plan.slices - 1) * blocks : record * plan.slices * blocks;
}

slices_find_t *slices_find_create(int low, int high, long bytes_an_hour) { return slices_find_create_with(low, high, slices_plan_for(bytes_an_hour)); }
slices_find_t *slices_find_create_with(int low, int high, slices_plan_t plan)
{
    const uint8_t keep = plan.keep;
    slices_find_t *f = keep_fits(plan) && slices_plan_make(&plan, plan.every, plan.slices, plan.levels) ? calloc(1, sizeof *f) : NULL;
    plan.keep = keep;
    if (!f) return NULL;
    f->plan = plan; f->low = low; f->high = high;
    f->most = SLICES_LONG * RATE;
    f->h = slices_heard_create(f->plan); f->wait = malloc(sizeof(int16_t) * (size_t)f->most);
    slices_t *tried = slices_create(f->plan, low, high);       /* is there room for a slice in that range */
    if (!f->h || !f->wait || !tried) { slices_destroy(tried); slices_find_destroy(f); return NULL; }
    slices_destroy(tried);
    return f;
}
void slices_find_destroy(slices_find_t *f)
{
    if (!f) return;
    slices_heard_destroy(f->h); free(f->wait); free(f);
}
slices_plan_t slices_find_plan(const slices_find_t *f) { return f->plan; }
slices_t *slices_find_maker(const slices_find_t *f) { return slices_create(f->plan, f->low, f->high); }
void slices_find_start(slices_find_t *f)
{
    slices_heard_start(f->h);
    f->waiting = 0; f->heard = 0; f->part = false; f->n = 0; f->songs = 0;
}
void slices_find_heard(slices_find_t *f, const int16_t *pcm, size_t n)
{
    if (n >= (size_t)f->most) { pcm += n - (size_t)f->most; n = (size_t)f->most; f->waiting = 0; }
    else if ((size_t)f->waiting + n > (size_t)f->most) {
        const int drop = f->waiting + (int)n - f->most;
        memmove(f->wait, f->wait + drop, sizeof(int16_t) * (size_t)(f->waiting - drop));
        f->waiting -= drop;
    }
    memcpy(f->wait + f->waiting, pcm, sizeof(int16_t) * n);
    f->waiting += (int)n;
}
float slices_find_seconds(const slices_find_t *f)
{
    const long all = f->heard + f->waiting;
    return (float)(all > f->most ? f->most : all) / RATE;
}
bool slices_find_part(slices_find_t *f)
{
    if (f->heard + f->waiting < (long)SLICES_LEAST * RATE + 8 * f->plan.every) return false;
    if (f->waiting) slices_heard_put(f->h, f->wait, (size_t)f->waiting);
    f->heard = f->heard + f->waiting > f->most ? f->most : f->heard + f->waiting;
    f->waiting = 0;
    f->part = true; f->n = 0; f->songs = 0;
    for (int k = 0; k < 2; k++) { f->mean[k] = f->var[k] = 0; f->pooled[k] = 0; }
    return true;
}
/* All songs are measured by the same: what any place of any song of this part has. Tried by each song's own places instead,
 * with 80 songs: a song whose places are all much alike then stands out by nothing, and the right song was first in 23 of 100
 * instead of 56. */
static void pool(slices_find_t *f, int k, int places, double mean, double spread)
{
    if (places > 1) { f->mean[k] += mean; f->var[k] += spread * spread; f->pooled[k]++; }
}
static float worth_of(const slices_find_t *f, int k, float like)
{
    if (!f->pooled[k] || f->var[k] <= 0) return 0;
    return (float)((like - f->mean[k] / f->pooled[k]) / sqrt(f->var[k] / f->pooled[k]));
}
void slices_find_song(slices_find_t *f, uint32_t song, const uint8_t *first, int blocks)
{
    if (!f->part) return;
    int places; double mean, spread; long at = 0;
    const float like = fit(f->h, first, NULL, blocks, &at, &places, &mean, &spread);
    f->songs++;
    if (like <= 0) return;
    pool(f, 0, places, mean, spread);
    int i = f->n;
    if (i == SLICES_FEW) { if (like <= f->few[i - 1].like[0]) return; i--; } else f->n++;
    for (; i > 0 && f->few[i - 1].like[0] < like; i--) f->few[i] = f->few[i - 1];
    f->few[i] = (spot_t){ .song = song, .like = { like, 0 }, .at = at };
}
int slices_find_few(const slices_find_t *f, uint32_t songs[SLICES_FEW])
{
    if (!f->part || f->plan.slices < 2) return 0;
    for (int i = 0; i < f->n; i++) songs[i] = f->few[i].song;
    return f->n;
}
void slices_find_whole(slices_find_t *f, uint32_t song, const uint8_t *first, const uint8_t *rest, int blocks)
{
    if (!f->part || f->plan.slices < 2) return;
    for (int i = 0; i < f->n; i++) if (f->few[i].song == song) {
        int places; double mean, spread; long at = 0;
        const float like = fit(f->h, first, rest, blocks, &at, &places, &mean, &spread);
        if (like <= 0) return;
        pool(f, 1, places, mean, spread);
        f->few[i].like[1] = like; f->few[i].at = at; f->few[i].whole = true;
        return;
    }
}
int slices_find_best(const slices_find_t *f, slices_hit_t out[SLICES_BEST], float *sure, slices_kin_t kin, void *arg)
{
    /* those compared with all their slices come first, if there are any: the first slice alone says less */
    bool whole = false, taken[SLICES_FEW] = { false };
    int n = 0;
    for (int i = 0; i < f->n; i++) whole = whole || f->few[i].whole;
    const int k = whole ? 1 : 0;
    while (n < SLICES_BEST) {
        int best = -1;
        for (int i = 0; i < f->n; i++) if (!taken[i] && f->few[i].whole == whole && (best < 0 || f->few[i].like[k] > f->few[best].like[k])) best = i;
        if (best < 0) break;
        taken[best] = true;
        out[n++] = (slices_hit_t){ .song = f->few[best].song, .like = f->few[best].like[k], .worth = worth_of(f, k, f->few[best].like[k]), .at = f->few[best].at };
    }
    if (sure) {
        /* ahead of the best song that is another recording, or of what the best of very many unrelated places has */
        float other = SLICES_CHANCE;
        for (int i = 1; i < n; i++) if (!kin || !kin(arg, out[0].song, out[i].song)) { if (out[i].worth > other) other = out[i].worth; break; }
        *sure = n ? out[0].worth - other : 0;
    }
    return n;
}
bool slices_find_answer(const slices_find_t *f, slices_hit_t *out, slices_kin_t kin, void *arg)
{
    slices_hit_t best[SLICES_BEST]; float sure;
    if (!slices_find_best(f, best, &sure, kin, arg) || sure < SLICES_SURE) return false;
    *out = best[0];
    return true;
}

/* ---- a scan: every block of a library by itself, in the order of the places of their slices ---- */

#define SPOTS 4096                           /* places of songs that are kept: a power of 2 */
typedef struct { uint32_t song; int32_t at; float sum; uint16_t blocks; bool used; } scan_spot_t;
struct slices_scan {
    slices_plan_t plan; bool bits;
    cut_t cut;
    int16_t *pcm; int have, need;            /* the last SLICES_SCAN seconds, and what the low-pass needs behind them */
    bool part;
    int hz, n;                               /* the place what was heard is cut at just now; samples of it */
    float *re, *im;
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
    const uint8_t keep = (uint8_t)keep_of(plan);
    if (plan.slices != 1 || plan.levels || !keep_fits(plan) || !slices_plan_make(&plan, plan.every, 1, 0) || (bits && RATE / plan.every / keep > 64)) return NULL;
    plan.keep = keep;
    slices_scan_t *sc = calloc(1, sizeof *sc);
    if (!sc) return NULL;
    sc->plan = plan; sc->bits = bits;
    sc->n = SLICES_SCAN * RATE / plan.every; sc->need = SLICES_SCAN * RATE + 8 * plan.every;
    sc->pcm = room(sizeof(int16_t) * (size_t)sc->need);
    sc->re = malloc(sizeof(float) * (size_t)sc->n); sc->im = malloc(sizeof(float) * (size_t)sc->n);
    const size_t sec = (size_t)(RATE / plan.every), places = (size_t)sc->n + SLICES_BLOCK * sec;
    sc->wr = calloc((size_t)sc->n + sec, sizeof(uint64_t)); sc->wi = calloc((size_t)sc->n + sec, sizeof(uint64_t)); sc->wm = calloc((size_t)sc->n + sec, sizeof(uint64_t));
    sc->whole = malloc(sizeof(int32_t) * places); sc->edge = malloc(sizeof(float) * places);
    for (int i = 1; i <= 64; i++) sc->inv[i] = 1.0f / (float)i;
    if (!sc->pcm || !sc->re || !sc->im || !sc->wr || !sc->wi || !sc->wm || !sc->whole || !sc->edge || !cut_make(&sc->cut, plan.every)) { slices_scan_destroy(sc); return NULL; }
    return sc;
}
void slices_scan_destroy(slices_scan_t *sc)
{
    if (!sc) return;
    cut_free(&sc->cut); free(sc->pcm); free(sc->re); free(sc->im); free(sc->wr); free(sc->wi); free(sc->wm); free(sc->whole); free(sc->edge); free(sc);
}
void slices_scan_start(slices_scan_t *sc) { sc->have = 0; sc->part = false; sc->spots = 0; }
void slices_scan_heard(slices_scan_t *sc, const int16_t *pcm, size_t n)
{
    if (n >= (size_t)sc->need) { pcm += n - (size_t)sc->need; n = (size_t)sc->need; sc->have = 0; }
    else if ((size_t)sc->have + n > (size_t)sc->need) {
        const int drop = sc->have + (int)n - sc->need;
        memmove(sc->pcm, sc->pcm + drop, sizeof(int16_t) * (size_t)(sc->have - drop));
        sc->have -= drop;
    }
    memcpy(sc->pcm + sc->have, pcm, sizeof(int16_t) * n);
    sc->have += (int)n;
    sc->part = false;                        /* what was cut is of other sound now */
}
bool slices_scan_part(slices_scan_t *sc)
{
    if (sc->have < sc->need) return false;
    sc->part = true; sc->hz = 0; sc->spots = 0; sc->floor = 0;
    sc->all = sc->squares = 0; sc->counted = 0;
    memset(sc->spot, 0, sizeof sc->spot);
    return true;
}
/* A place of a song goes into the table; the same place from another block of the song adds up */
static void scan_keep(slices_scan_t *sc, uint32_t song, int32_t at, float sum)
{
    if (sum <= sc->floor) return;
    for (int round = 0; round < 2; round++) {
        uint32_t i = (song * 2654435761u ^ (uint32_t)at * 40503u) & (SPOTS - 1);
        for (int tried = 0; tried < SPOTS; tried++, i = (i + 1) & (SPOTS - 1)) {
            scan_spot_t *t = &sc->spot[i];
            if (t->used && t->song == song && t->at == at) { t->sum += sum; t->blocks++; return; }
            if (!t->used) {
                if (sc->spots >= SPOTS * 3 / 4) break;
                *t = (scan_spot_t){ .song = song, .at = at, .sum = sum, .blocks = 1, .used = true }; sc->spots++;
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
    if (!sc->part || !hz || slices_level(record)) return;
    if (hz != sc->hz) {                      /* a new place: what was heard is cut there, once for all blocks that follow */
        cut(&sc->cut, sc->pcm, 0, n, hz, sc->re, sc->im);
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
    for (int t = 0; t < SLICES_SCAN_TOPS; t++) if (top[t] < n) scan_keep(sc, song, block * per - top[t], worth[t]);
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
            .worth = spread > 0 ? (float)((best->sum - best->blocks * mean) / (spread * sqrt(best->blocks))) : 0, .at = (long)best->at * sc->plan.every };
    }
    return n;
}
