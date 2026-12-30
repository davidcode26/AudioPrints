#pragma once
/*
 * A third kind of print, beside the other two (print.h, peaks.h), which are unchanged. You say how many bits a second you can
 * afford, and get the best print of that size:
 *
 *     slices_plan_t plan = slices_plan(400);          // 400 bits a second, 50 bytes
 *
 * A print is made of slices. A slice is a narrow range of the sound, moved down to 0 Hz the way a radio does it, and kept as two
 * bits a sample: the signs of its two parts. The narrower the slice, the fewer samples a second it needs. A plan says how wide the
 * slices are and how many there are; a bigger plan has wider slices, or more of them.
 *
 * A song is cut into blocks of 5 seconds. For each block the encoder chooses where its slices lie, within the range of sound you
 * allow it: the first is always in the bass, the others are where that block is loudest. If the range you allow has no bass (say
 * from 300 Hz, for sound that will come from small speakers or through a telephone) all of them are where the block is loudest.
 * A block is one record for each slice, and a record says where its
 * slice lies, so the encoder may choose any place and whoever reads it just follows:
 *
 *     1 bit     the kind: 0 a wave slice, 1 a level slice
 *     3 bits    a level slice's width: which of slices_width(); 0 for a wave slice, whose width the plan gives
 *     12 bits   the middle of the slice in Hz; 0: there is none in this block (it was silent)
 *     for a wave slice, 2 bits a sample, the earliest first: the signs of the two parts; a set bit is +
 *     for a level slice, as many bits in the same time: set where it is louder in the next stretch than in this one
 *     0 bits up to the end of the byte
 *
 * A wave slice suits sound that holds a pitch: a bass note's wave lines up with itself in the room. It has to be narrow, as its
 * bits grow with its width. A level slice suits sound with a sharp start and no pitch, drums and cymbals: only how loud they are
 * repeats. Its bits don't grow with its width, so it may be wide, and the encoder chooses the width for each block.
 *
 * All records of a plan have the same length, so any block can be read by itself. The first record of each block (the bass, if it is
 * allowed) and the others may be kept in two files: a search that makes do with the first needn't read the rest.
 *
 * What is heard in the room is never reduced like that. It is kept whole, the same slices are cut from it at the places the song's
 * blocks name, and they are laid on the song's bits second by second.
 *
 *     slices_t *s = slices_create(plan, 0, 0);        // any range
 *     while (more sound) while (slices_put(s, &pcm, &n, out)) write out, slices_block(plan) bytes
 *     while (slices_end(s, out)) write out
 *
 *     slices_heard_t *h = slices_heard_create(plan);
 *     slices_heard_put(h, pcm, n);                    // what the microphone gives, 10 seconds or more
 *     for each song: slices_fit(h, first, rest, blocks, &at)
 *
 * Not yet: a search that goes on while it listens, slices weighted by how clear they are in the room, and anything that needn't
 * lay what was heard on every place of every song.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SLICES_RATE  8000
#define SLICES_BLOCK 5                       /* seconds */
#define SLICES_MOST  2                       /* slices of a plan */
#define SLICES_LONG  30                      /* seconds that are kept of what is heard */
#define SLICES_LEAST 3                       /* seconds that must have been heard */
#define SLICES_LOW   20                      /* Hz: the range slices may lie in */
#define SLICES_HIGH  3600                    /* above it the filter that makes sound of 8000 samples a second begins to cut */

/* every: samples of sound for one sample of a slice; a slice is SLICES_RATE / every Hz wide. One of slices_every[] */
/* levels: how many of the slices, the last ones, are level slices */
typedef struct { uint16_t every; uint8_t slices, levels, keep; } slices_plan_t;     /* keep: see slices_plan_thin; 0 is 1 */
/* THE TWO KINDS THAT ARE MEANT TO STAY: one wave slice, 20 Hz wide for a scan of a whole library or 160 Hz wide for a closer look
 * at what the scan named, at as many bits a second as wanted: only every keep-th sample of the slice is written down. Whoever
 * listens stores nothing, has every sample, and lays the kept ones on theirs, so nothing is lost but the bits not kept:
 * measured on 2,283 blocks of 239 songs, a slice thinned to 40 bits a second is found as well at 320 Hz as at 20 Hz, and each
 * doubling of the bits raises how far the right place stands above the wrong ones 1.4 to 1.6 times.
 * False: no such width, or not even one sample a second fits the bits. */
#define SLICES_SCAN_WIDTH 20
#define SLICES_CONFIRM_WIDTH 160
bool slices_plan_thin(slices_plan_t *plan, int width, int bits_a_second);
#define SLICES_WIDTHS 6                      /* widths a level slice can have, counted from 1 */

/* The best plan that needs no more than this many bits a second; the smallest there is, if that is too few */
slices_plan_t slices_plan(int bits_a_second);
/* A plan of your own. False: there is none like that */
bool   slices_plan_make(slices_plan_t *plan, int every, int slices, int levels);
int    slices_bits(slices_plan_t plan);      /* bits a second it comes to, rounded up */
size_t slices_record(slices_plan_t plan);    /* bytes of one slice of one block */
size_t slices_block(slices_plan_t plan);     /* bytes of a block: slices records */
int    slices_hz(const uint8_t *record);     /* the middle of a record's slice; 0: none */
int    slices_level(const uint8_t *record);  /* 0: a wave slice; else a level slice, and which width */
int    slices_width(int level);              /* that width in Hz: 100, 200, 400, 800, 1600 */

/* ---- a song ---- */
typedef struct slices slices_t;
/* low, high: the range of sound, in Hz, in which slices may lie; 0, 0: all of it, which is SLICES_LOW to SLICES_HIGH.
 * NULL: no memory, no such plan, or no room for a slice in that range. */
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
slices_heard_t *slices_heard_create(slices_plan_t plan);
void   slices_heard_destroy(slices_heard_t *h);
void   slices_heard_start(slices_heard_t *h);
void   slices_heard_put(slices_heard_t *h, const int16_t *pcm, size_t n);    /* the last SLICES_LONG seconds are kept */

/* How well what was heard fits a song, at the best place in it: unrelated songs have around 1, and the more was heard, the nearer
 * to 1. first: the first record of each block; rest: the other records of each block, one block after the other, or NULL to make
 * do with the first. at: the sample of the song at which what is kept of the listening began. Only places where all that was heard
 * lies within the song. Returns 0 if there is none, too little was heard, or no memory. */
float  slices_fit(slices_heard_t *h, const uint8_t *first, const uint8_t *rest, int blocks, long *at);

/* ---- which song of many ----
 *
 * You say two things: the range of sound to go by, which is handed on to whatever makes the prints, and how many bytes the prints
 * of an hour of music may take. From that it works out the plan, which is how many bits a second go into each of two files:
 *
 *     file 0   the first slice of every block. Every search reads all of it.
 *     file 1   the other slices. Only read for the few songs that the first slices pick.
 *
 * A small budget gives one slice and no second file. A bigger one makes the first file bigger too, and a search slower: a device
 * with more room for prints is taken to have more time for them as well.
 *
 *     slices_find_t *f = slices_find_create(0, 0, 150000);            // any range, 150 KB an hour
 *     slices_t *s = slices_find_maker(f);                             // makes prints that fit it: slices_put, slices_end
 *
 *     slices_find_start(f);
 *     slices_find_heard(f, pcm, n);                                   // whenever there is sound, also during what follows
 *     once about 10 seconds were heard, and again later if no song was named:
 *         slices_find_part(f);
 *         for each song: slices_find_song(f, song, first, blocks);
 *         n = slices_find_few(f, songs);
 *         for each of those: slices_find_whole(f, song, first, rest, blocks);
 *         if (slices_find_answer(f, &hit, NULL, NULL)) ...
 *
 * Each part compares every song again, with all that was heard by then. Not yet: one that only brings the places it kept up to
 * what was heard since. Not for more than one task at a time.
 */
#define SLICES_FEW    60                     /* songs that are compared with all their slices */
#define SLICES_BEST   12
#define SLICES_CHANCE 10.0f                  /* the worth that the best of very many unrelated places has: with 80 songs, 7 to 10 */
#define SLICES_SURE   4.0f                   /* a first value, from 100 songs: to be set again with a whole library */

slices_plan_t slices_plan_for(long bytes_an_hour);                     /* the plan for that budget */
long   slices_bytes_an_hour(slices_plan_t plan, int file);             /* what file 0 or 1 comes to; any other number: both */

/* like: slices_fit's. worth: how far that is above what any place of any song has, in their spreads. at: the sample of the song at
 * which what was heard began */
typedef struct { uint32_t song; float like, worth; long at; } slices_hit_t;
typedef struct slices_find slices_find_t;
/* The same recording in another length, or a copy: not a rival. NULL: there are none */
typedef bool (*slices_kin_t)(void *arg, uint32_t a, uint32_t b);

/* low, high: as for slices_create. NULL: no memory, or no room for a slice in that range. About 1 MB */
slices_find_t *slices_find_create(int low, int high, long bytes_an_hour);
/* With a plan of your own (slices_plan_make): another split between the two files than the budget alone gives */
slices_find_t *slices_find_create_with(int low, int high, slices_plan_t plan);
void   slices_find_destroy(slices_find_t *f);
slices_plan_t slices_find_plan(const slices_find_t *f);
slices_t *slices_find_maker(const slices_find_t *f);                   /* a new one each time; yours to destroy */
void   slices_find_start(slices_find_t *f);                            /* a new listening begins */
void   slices_find_heard(slices_find_t *f, const int16_t *pcm, size_t n);      /* the last SLICES_LONG seconds count */
float  slices_find_seconds(const slices_find_t *f);                    /* how much was heard, of what counts */
/* The songs that follow are compared with all that was heard up to now. False: too little was heard */
bool   slices_find_part(slices_find_t *f);
void   slices_find_song(slices_find_t *f, uint32_t song, const uint8_t *first, int blocks);
/* The songs to give once more with all their slices, the likeliest first; how many. 0 if a plan has one slice */
int    slices_find_few(const slices_find_t *f, uint32_t songs[SLICES_FEW]);
void   slices_find_whole(slices_find_t *f, uint32_t song, const uint8_t *first, const uint8_t *rest, int blocks);
/* The best songs of this part, the best first; how many. sure: how far the first's worth is ahead of the best other recording's,
 * or of SLICES_CHANCE if that is more */
int    slices_find_best(const slices_find_t *f, slices_hit_t out[SLICES_BEST], float *sure, slices_kin_t kin, void *arg);
/* The song, if the first is SLICES_SURE ahead */
bool   slices_find_answer(const slices_find_t *f, slices_hit_t *out, slices_kin_t kin, void *arg);

/* ---- a scan ----
 *
 * The cheap first look at a whole library, for prints of one wave slice. It wants the blocks of all songs in one row, in the
 * order of the places of their slices (slices_hz), each with its song and its number in the song. Then what was heard is cut
 * only once for each place, and never kept for more than one. Each block is laid on the last SLICES_SCAN seconds heard by
 * itself, wherever it fits best; a song's blocks that agree about where the listening began add up.
 *
 * bits: what was heard is cut down to its signs, too, and signs are compared with signs, a second of a slice in one word. That is
 * some ten times less work, for a small computer, and finds less: with 80 songs under noise as loud as they are, the right
 * song was the first in 66 of 100 clips instead of 75 (a slice 20 Hz wide, from 300 Hz). Only for slices up to 64 Hz wide.
 *
 *     slices_scan_t *sc = slices_scan_create(plan, false);
 *     slices_scan_heard(sc, pcm, n);                  // 10 seconds or more
 *     if (slices_scan_part(sc)) {
 *         for each block of the row: slices_scan_block(sc, song, block, record);
 *         n = slices_scan_best(sc, hits, NULL, NULL); // the songs to look at closely: slices_fit, or slices_find_whole
 *     }
 */
#define SLICES_SCAN      10                  /* seconds */
#define SLICES_SCAN_TOPS 3                   /* places of a block that are kept */
typedef struct slices_scan slices_scan_t;
/* plan: one with a single wave slice. NULL: no memory, or no such plan. About 0.3 MB */
slices_scan_t *slices_scan_create(slices_plan_t plan, bool bits);
void   slices_scan_destroy(slices_scan_t *sc);
void   slices_scan_start(slices_scan_t *sc);
void   slices_scan_heard(slices_scan_t *sc, const int16_t *pcm, size_t n);
bool   slices_scan_part(slices_scan_t *sc);                            /* false: fewer than SLICES_SCAN seconds were heard */
void   slices_scan_block(slices_scan_t *sc, uint32_t song, int block, const uint8_t *record);
/* The best songs, the best first; how many. like: as slices_fit's, of the blocks that agree; worth: how far above what a block
 * has at any place, in its spreads; at: the sample of the song at which the last SLICES_SCAN seconds began, before it if < 0 */
int    slices_scan_best(const slices_scan_t *sc, slices_hit_t out[SLICES_BEST], slices_kin_t kin, void *arg);

/* What adds up, for tests and for telling: 0 plain C, 1 Apple's Accelerate, 2 the ESP32-S31's SIMD (on its core 1 only, and only
 * after it has given what plain C gives) */
int    slices_sums(void);
