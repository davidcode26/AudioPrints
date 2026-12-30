#pragma once
/*
 * A third kind of print, beside the other two (print.h, peaks.h), which are unchanged.
 *
 * A slice is a narrow range of the sound, moved down to 0 Hz the way a radio does it, and kept as two bits a sample: the signs of
 * its two parts. A song is cut into blocks of 5 seconds, and a print holds one slice of each block, at the place where that block
 * will be found again best. There are two widths, and the places of each lie side by side from SLICES_LOW up:
 *
 *     20 Hz    179 places: 30, 50, 70 ... Hz    for a scan of a whole library
 *     160 Hz   22 places: 100, 260, 420 ... Hz  for a closer look at the songs a scan names
 *
 * You say the width and how many bits a second you can afford:
 *
 *     slices_plan_t plan;
 *     slices_plan(&plan, SLICES_CONFIRM_WIDTH, 90);
 *
 * A slice has as many samples a second as it is Hz wide, 2 bits each: 40 bits a second at 20 Hz, 320 at 160 Hz. With the 16
 * bits before each record a print comes to 44 and 324.
 * The wide one may have fewer, by thinning: only every keep-th sample of the slice is written down. Whoever listens stores
 * nothing, has every sample, and lays the kept ones on theirs. Where the place in the song is about known, as after a scan,
 * little is lost but the bits not kept: each doubling of the bits raises how far the right place stands above the wrong ones 1.4
 * to 1.6 times (2,283 blocks of 239 songs). The narrow one is never thinned: in a scan every block of a library competes at
 * every place, and there a thinned slice is found much less often than a narrower whole one of the same bits (of 240 songs at 10
 * bits a second, 122 against 147), because each sign kept still carries the noise of the whole width.
 *
 * A block is one record, and all records of a plan have the same length, so any block can be read by itself:
 *
 *     4 bits    0
 *     12 bits   the middle of the slice in Hz; 0: there is none in this block (it was silent)
 *     2 bits for each sample that is kept, the earliest first: the signs of the two parts; a set bit is +
 *     0 bits up to the end of the byte
 *
 * Sound is handed over as it comes, in pieces of any length, and never twice: what a slice still needs of the sound before (the
 * low-pass, and the 2.5 seconds on each side of a block that its place is chosen with) is kept inside.
 *
 *     slices_t *s = slices_create(plan, 0, 0);        // slices anywhere; or say from 300 Hz, for sound from a telephone
 *     while (more sound) while (slices_put(s, &pcm, &n, out)) write out, slices_record(plan) bytes
 *     while (slices_end(s, out)) write out
 *
 * What is heard in the room is never reduced like that. Every place of it is kept whole, and the place a block of a song names
 * is laid on that block's bits second by second.
 *
 *     slices_heard_t *h = slices_heard_create(plan);
 *     slices_heard_put(h, pcm, n);                    // what the microphone gives, whenever it gives some
 *     for each song: slices_fit(h, print, blocks, &at)
 *
 * NOT YET: which song of many, from a scan with 20 Hz and a closer look with 160 Hz.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SLICES_RATE  8000
#define SLICES_BLOCK 5                       /* seconds */
#define SLICES_LONG  30                      /* seconds that are kept of what is heard */
#define SLICES_LEAST 3                       /* seconds that must have been heard */
#define SLICES_LOW   20                      /* Hz: the range slices lie in */
#define SLICES_HIGH  3600                    /* above it the filter that makes sound of 8000 samples a second begins to cut */
#define SLICES_SCAN_WIDTH    20              /* Hz */
#define SLICES_CONFIRM_WIDTH 160

/* every: samples of sound for one sample of a slice, which is SLICES_RATE / every Hz wide. keep: every keep-th of those is
 * written down. Made by one of the two below. */
typedef struct { uint16_t every; uint8_t keep; } slices_plan_t;
/* The plan of that width with the most bits a second that are no more than these. False: no such width, or too few bits: the
 * narrow slice takes 44, the wide one 7 at the least */
bool   slices_plan(slices_plan_t *plan, int width, int bits_a_second);
/* Or say keep yourself: 1 for the narrow slice; for the wide one it has to divide the width. Halving the bits by doubling keep leaves every second sample of what was
 * there, so a print can be thinned later without the song. */
bool   slices_plan_make(slices_plan_t *plan, int width, int keep);
int    slices_bits(slices_plan_t plan);      /* bits a second it comes to, rounded up */
size_t slices_record(slices_plan_t plan);    /* bytes of a block */
int    slices_hz(const uint8_t *record);     /* the middle of a record's slice; 0: none */

/* ---- a song ---- */
typedef struct slices slices_t;
/* low, high: the range of sound, in Hz, in which slices may lie; 0, 0: all of it, which is SLICES_LOW to SLICES_HIGH.
 * NULL: no memory, no such plan, or no room for a slice in that range. About 0.3 MB */
slices_t *slices_create(slices_plan_t plan, int low, int high);
void      slices_destroy(slices_t *s);
void      slices_start(slices_t *s);         /* a new song begins */
/* Takes sound, mono at SLICES_RATE. True: a block is in out, and pcm and n are what is left to give. False: all was taken. */
bool      slices_put(slices_t *s, const int16_t **pcm, size_t *n, uint8_t *out);
/* The song is over. True: a block more is in out, the end of it silent; call it until it says false: a block is only made once
 * the 2.5 seconds after it are known, so one or two are still to come. */
bool      slices_end(slices_t *s, uint8_t *out);

/* ---- what is heard ---- */
typedef struct slices_heard slices_heard_t;
slices_heard_t *slices_heard_create(slices_plan_t plan);                     /* about 0.9 MB */
void   slices_heard_destroy(slices_heard_t *h);
void   slices_heard_start(slices_heard_t *h);                                /* a new listening begins */
void   slices_heard_put(slices_heard_t *h, const int16_t *pcm, size_t n);    /* the last SLICES_LONG seconds are kept */

/* How well what was heard fits a song, at the best place in it: unrelated songs have around 1, and the more was heard, the nearer
 * to 1. print: the song's records, one after the other. at: where the song is now: its sample that the next sound to come
 * would be. Only places where all that was heard lies within the song. Returns 0 if there is none, too little was heard, or no memory. */
float  slices_fit(slices_heard_t *h, const uint8_t *print, int blocks, long *at);

/* The same where the place is about known, as after a scan: only where the song would now be within `around` samples of at. That is
 * a handful of places, and takes only the blocks that what was heard lies on there: slices_near says which, and records are those,
 * `blocks` of them from block `first` on (fewer, where the song ends earlier: then say how many there are). The whole print does
 * as well, with first 0. Seconds heard before the song begins or after the blocks given don't count; 0 if fewer than SLICES_LEAST
 * do. found: where the song is now, as slices_fit's at.
 * On the ESP32 every place of what was heard lies in PSRAM; the place a block names is copied into the chip's own memory once,
 * and laid on the records there. Have the records in the chip's own memory, too. */
void   slices_near(slices_heard_t *h, long at, long around, int *first, int *blocks);
float  slices_fit_near(slices_heard_t *h, const uint8_t *records, int first, int blocks, long at, long around, long *found);

/* like: slices_fit's. worth: how far that is above what any place of any song has, in their spreads. at: as slices_fit's */
typedef struct { uint32_t song; float like, worth; long at; } slices_hit_t;
/* The same recording in another length, or a copy: not a rival. NULL: there are none */
typedef bool (*slices_kin_t)(void *arg, uint32_t a, uint32_t b);
#define SLICES_BEST   12

/* ---- a scan ----
 *
 * The cheap first look at a whole library, with its 20 Hz prints. It wants the blocks of all songs in one row, in the order of
 * the places of their slices (slices_hz), each with its song and its number in the song: then what was heard at a place is
 * made ready once for all the blocks there. Each block is laid on the last SLICES_SCAN seconds heard by itself, wherever it
 * fits best; a song's blocks that agree about where the song is now add up.
 *
 * bits: what was heard is cut down to its signs, too, and signs are compared with signs, a second of a slice in one word. That is
 * some ten times less work, for a small computer, and finds less: with 80 songs under noise as loud as they are, the right
 * song was the first in 66 of 100 clips instead of 75 (from 300 Hz).
 *
 *     slices_scan_t *sc = slices_scan_create(plan, false);
 *     slices_scan_heard(sc, pcm, n);                  // whenever there is sound
 *     if (slices_scan_part(sc)) {
 *         for each block of the row: slices_scan_block(sc, song, block, record);
 *         n = slices_scan_best(sc, hits, NULL, NULL); // the songs to look at closely: slices_fit
 *     }
 */
#define SLICES_SCAN      10                  /* seconds */
#define SLICES_SCAN_TOPS 3                   /* places of a block that are kept */
typedef struct slices_scan slices_scan_t;
/* plan: the narrow slice. NULL: no memory, or another plan. About 0.4 MB */
slices_scan_t *slices_scan_create(slices_plan_t plan, bool bits);
void   slices_scan_destroy(slices_scan_t *sc);
void   slices_scan_start(slices_scan_t *sc);
void   slices_scan_heard(slices_scan_t *sc, const int16_t *pcm, size_t n);
bool   slices_scan_part(slices_scan_t *sc);                            /* false: fewer than SLICES_SCAN seconds were heard */
void   slices_scan_block(slices_scan_t *sc, uint32_t song, int block, const uint8_t *record);
/* The best songs, the best first; how many. like: as slices_fit's, of the blocks that agree; worth: how far above what a block
 * has at any place, in its spreads; at: as slices_fit's */
/* On two cores: two scans are given the same sound, each takes its blocks of the library, and what the other kept comes into
 * this one, as if it had taken them all. Divide the library between two places, so that each has its places' blocks one after
 * the other, as ever. false: they did not hear the same. */
bool   slices_scan_join(slices_scan_t *sc, const slices_scan_t *other);
int    slices_scan_best(const slices_scan_t *sc, slices_hit_t out[SLICES_BEST], slices_kin_t kin, void *arg);

/* What adds up, for tests and for telling: 0 plain C, 1 Apple's Accelerate, 2 the ESP32-S31's SIMD (on its core 1 only, and only
 * after it has given what plain C gives) */
int    slices_sums(void);
