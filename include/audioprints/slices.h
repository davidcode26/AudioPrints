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
 *     if (slices_end(s, out)) write out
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
typedef struct { uint16_t every; uint8_t slices, levels; } slices_plan_t;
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
/* The song is over. True: its last block is in out, the end of it silent. */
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

/* What adds up, for tests and for telling: 0 plain C, 1 Apple's Accelerate, 2 the ESP32-S31's SIMD (on its core 1 only, and only
 * after it has given what plain C gives) */
int    slices_sums(void);
