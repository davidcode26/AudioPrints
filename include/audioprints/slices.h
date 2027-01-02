#pragma once
/*
 * The kind of print that is worked on. The two before it (print.h, peaks.h) are deprecated: audioprints/old.h.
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
 * Which song of many, from a scan with 20 Hz and a closer look with 160 Hz: slices_find, further down.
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
 * The cheap first look at a whole library, with its 20 Hz prints, signs laid on signs. It wants the library in layers, front to
 * back: block 0 of every song, then block 1 of every song that has one, and so on, so that the blocks of a song come in
 * their order and the scan has a song's two blocks before in hand when the next comes. Of every block two seconds are laid
 * on every place of the last SLICES_SCAN seconds heard, and its best places are kept; when the block after it has come, the
 * whole block, the one before and the one after are laid on at those places, and a song is as good as its best such place.
 * No block has to be read twice and nothing has to be sought. A song near its beginning is reached first.
 *
 * Songs are numbered from 0, below the `tracks` that the scan is made for: it holds 72 bytes of each (in PSRAM on the ESP32,
 * as every place of what was heard; a block's own place is copied into the chip for the two seconds, 13 us). Songs that came
 * to the library later can be in a file of their own, in the same layers, and be given after the others or between them.
 *
 *     slices_scan_t *sc = slices_scan_create(plan, tracks);
 *     slices_scan_heard(sc, pcm, n);                  // whenever there is sound
 *     if (slices_scan_part(sc)) {
 *         for each layer, for each song in it: slices_scan_block(sc, song, block, record);
 *         n = slices_scan_best(sc, hits, NULL, NULL); // the songs to look at closely: slices_fit_near
 *     }
 * Sound may go on coming while the library is gone through: a scan stays one of what had been heard when it began, and at is
 * where the song was then.
 *
 * On more than one core: each takes a hand, and whichever is free takes the next few songs of the layer with it. No two may
 * have the same song at once, and a layer is finished before the next begins.
 */
#define SLICES_SCAN      10                  /* seconds */
#define SLICES_SCAN_TOPS 3                   /* places of a block that are kept */
typedef struct slices_scan slices_scan_t;
typedef struct slices_scan_hand slices_scan_hand_t;
/* plan: the narrow slice. NULL: no memory, or another plan. About 0.7 MB and 72 bytes for each track */
slices_scan_t *slices_scan_create(slices_plan_t plan, uint32_t tracks);
void   slices_scan_destroy(slices_scan_t *sc);
void   slices_scan_start(slices_scan_t *sc);
void   slices_scan_heard(slices_scan_t *sc, const int16_t *pcm, size_t n);
bool   slices_scan_part(slices_scan_t *sc);                            /* false: fewer than SLICES_SCAN seconds were heard */
void   slices_scan_block(slices_scan_t *sc, uint32_t song, int block, const uint8_t *record);
/* Another hand, for another core; they go with the scan. NULL: there are 4 at most, or no memory */
slices_scan_hand_t *slices_scan_hand(slices_scan_t *sc);
void   slices_scan_hand_block(slices_scan_hand_t *hand, uint32_t song, int block, const uint8_t *record);
/* The best songs, the best first; how many. Not while a hand is at work. like: as slices_fit's, of the blocks around its best
 * place: 1 is what sound that has nothing to do with the song has. worth: how far above what a block with its neighbours has
 * at any place it was tried at, in their spreads; at: as slices_fit's */
int    slices_scan_best(slices_scan_t *sc, slices_hit_t out[SLICES_BEST], slices_kin_t kin, void *arg);

/* ---- which song is on, and where in it ----
 *
 * All of the above together, for sound that keeps coming. While no song is on: a scan of the library now and then, with the
 * last SLICES_SCAN seconds; the songs it names are kept with their places, and whenever asked, each is laid on again as numbers
 * on the sound outside that scan's, in stretches of SLICES_STRETCH seconds: at its place, and up to half a second either side
 * of it. A stretch that is aligned adds, one where the song fits better elsewhere takes away: stretches of the song that is on
 * all lie at one place, to a sample of the slice (50 ms), and a held note or a loop that other songs share lies anywhere. A
 * stretch that adds is laid on in the wide print as well, when there is one: other slices, and samples 6 ms apart. Without one the
 * scan's own sound counts a little, too, and a song is named nearly as often and as soon. The sound
 * that came before the scan's counts too, as far back as it is kept and helps the song. Songs are let go as the listening
 * goes on, as the first kind of print's search does it. A song is named when it has added up to what no wrong song had (of
 * 20,000 that scans named, with the song that was on in the library and without), and no other song still stands halfway
 * there. Such a one is laid on all the sound that is kept, as the best one is, and let go if it has less than half of what
 * that one has; one that keeps up holds the answer up, unless the two are one recording: kin says so, or their prints do
 * where the songs are now. Then it is on, and no
 * scan is needed: the last seconds are laid on it near where
 * it should be, and where it is found is where it is looked for next, so clocks that drift apart are followed. It is off when it
 * has ended, or when nothing has fitted for SLICES_GONE_SECONDS. And sooner when another song has begun: when the newest
 * SLICES_NEW_SECONDS alone haven't fitted for SLICES_CHANGED_SECONDS, if the song had been fitting at SLICES_WELL or more;
 * one that is hardly heard is given the longer time.
 *
 *     slices_find_t *f = slices_find_create(plan, wide, tracks);
 *     slices_find_heard(f, pcm, n);                           // all sound, always
 *     if (slices_find_part(f)) {                              // a scan, while no song is on
 *         slices_scan_block(slices_find_scan(f), ...);        // the library in its layers; sound may go on coming meanwhile
 *         slices_find_all(f);
 *     }
 *     switch (slices_find_now(f, read, wide, arg, kin, arg, &hit)) {      // every second or so
 *     case SLICES_ON: ...                                     // hit.song at hit.at
 *     case SLICES_OFF: ...                                    // it was on until now
 *     case SLICES_SEARCHING: ...                              // hit: the best so far, if hit.like is above 0
 *     }
 */
#define SLICES_STRETCH      5                /* seconds: sound after a scan, in such stretches, for the songs it named */
#define SLICES_ON_SECONDS   10               /* of sound that are laid on the song that is on */
#define SLICES_GOES_ON      2.5f             /* it is still that song: another song has that much there once in 100 times */
#define SLICES_GONE_SECONDS 15
#define SLICES_NEW_SECONDS  4                /* the newest sound, laid on the song that is on by itself */
#define SLICES_CHANGED_SECONDS 5             /* so long without those fitting: another song is on */
#define SLICES_WELL         6.0f             /* a song heard this well, on average, is let go that soon */
enum { SLICES_SEARCHING, SLICES_ON, SLICES_OFF };
typedef struct slices_find slices_find_t;
/* `n` blocks of a song's 20 Hz print from block `first` on; how many there were, 0 past its end */
typedef int (*slices_read_t)(void *arg, uint32_t song, int first, int n, uint8_t *out);
/* plan: the narrow slice. NULL: no memory, or another plan. A scan's memory and 0.9 MB, and as much again for a wide print.
 * What a song must add up to was found with a wide print that keeps every place (slices_plan_make(&wide, 160, 1)). */
slices_find_t *slices_find_create(slices_plan_t plan, slices_plan_t wide, uint32_t tracks);   /* wide.every 0: no wide print */
void   slices_find_destroy(slices_find_t *f);
void   slices_find_start(slices_find_t *f);
void   slices_find_heard(slices_find_t *f, const int16_t *pcm, size_t n);
bool   slices_find_part(slices_find_t *f);                 /* false: a song is on, or fewer than SLICES_SCAN seconds were heard */
slices_scan_t *slices_find_scan(slices_find_t *f);
void   slices_find_all(slices_find_t *f);                  /* every block was given: the songs the scan names are kept */
/* read gives blocks of the narrow print, wide those of the wide one (NULL: there is none; a song then needs two stretches).
 * Songs may have none while others do: wide is first asked for 0 blocks of a song, and -1 says that there is none of it; such a song needs two stretches.
 * hit: like as slices_fit's; worth, while searching: 1 and more is over the bar; at: as slices_fit's. */
int    slices_find_now(slices_find_t *f, slices_read_t read, slices_read_t wide, void *arg, slices_kin_t kin, void *kin_arg, slices_hit_t *out);
/* Where in the song that is on the sound may be now, the best first, which is hit.at: a refrain or a loop comes more than once, and a song is often named
 * before it is clear which one this is. Returns how many places; 0: no song is on. settled: only one is left. That may end again later, when the song was
 * moved or the place was wrong after all. heard: how much of it was heard, in samples */
#define SLICES_PLACES 8
int    slices_find_places(const slices_find_t *f, long at[SLICES_PLACES], long *heard, bool *settled);

/* ---- two songs: are they one recording? (slices_same.c) ----
 * Without their sound, from their prints alone, made over the same range with every place kept. First their outlines: one byte a block, of the 20 Hz print.
 * slices_outlines says in how many of the blocks they have in common both kept the same place, wherever b begins, up to 15 seconds sooner or later. Of 100,000
 * pairs of songs that had nothing to do with each other one in 100 came to SLICES_MAYBE, and no copy was below 0.45. Then the prints themselves:
 * slices_same lays b on a at each of those places, sign on sign. Two copies often keep other places of a block, and that says nothing against them: what it says is which
 * part of the blocks where both kept the same place go together. 0: fewer than 5 do, or fewer than 45 in 100 of all they have in common.
 * In a library of 39,198 songs 5,253 pairs were the same by this that the whole sound could be asked about: 5,200 are one recording, 37 in part, 16 are probably not. Mixes of
 * a song that share much of its sound come to it, too: where the titles say that they are different versions, ask for 0.95. */
#define SLICES_MAYBE 0.42f
#define SLICES_SAME  0.90f
typedef struct { const uint8_t *print; int blocks; size_t size; } slices_song_t;      /* size: slices_record */
void  slices_outline(slices_plan_t plan, const uint8_t *print, int blocks, uint8_t *out);
float slices_outlines(const uint8_t *a, int na, const uint8_t *b, int nb);
/* Both in 20 Hz. Some 1 ms on a computer */
float slices_same(const slices_song_t *a, const slices_song_t *b);

/* The sum of the n products of a and b, with the chip's SIMD where it has one (core 1 of the S31; n from 32 on). a lies at an
 * address that 16 divides, b anywhere with 32 bytes behind its end that may be read: slices_room gives such memory, which
 * free() gives back. For others that add up the same way, as the step down to 8 kHz before the slices. */
int64_t slices_dot(const int16_t *a, const int16_t *b, int n);
void  *slices_room(size_t bytes);

/* What adds up, for tests and for telling: 0 plain C, 1 SIMD of an ARM or Intel processor, 2 the ESP32-S31's SIMD (on its core 1 only, and only
 * after it has given what plain C gives) */
int    slices_sums(void);
