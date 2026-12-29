#pragma once
/*
 * A second kind of print, for rooms where people talk louder than the music. It stands beside the first kind (print.h), which
 * is unchanged.
 *
 * Of a song only its strongest tones are kept: up to 8 of the 96 tones between 880 and 3520 Hz (48 an octave, no octave laid on
 * another), 4 times a second. That is 5 bytes a moment, 20 bytes a second, 4.7 KB for 4 minutes, and every moment can be read by
 * itself.
 *
 * What is heard in the room is never reduced like that: talk would be its strongest tones. All of its tones are kept, 16 times a
 * second, each against the tone beside it, and they are laid on the song's few tones over time. Where the song has a tone, the room
 * has to have more of it than of the tone below.
 *
 * So far: making both sides, and comparing what was heard with one song. Not yet: a search over a library that needn't read all of
 * it, and anything smaller than tables of 1.6 MB for the tones, which the S31 will need.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PEAKS_RATE   8000
#define PEAKS_TONES  96
#define PEAKS_LEVELS (PEAKS_TONES + 1)       /* a tone is what one level has more than the next */
#define PEAKS_LOOK   2048                    /* 256 ms */
#define PEAKS_SONG   2048                    /* samples from one look to the next: of a song, 4 a second */
#define PEAKS_ROOM   512                     /* and of what is heard, 16 a second */
#define PEAKS_EVERY  (PEAKS_SONG / PEAKS_ROOM)
#define PEAKS_MOST   8
#define PEAKS_STEP   5                       /* bytes a moment of a song */

typedef struct peaks peaks_t;
peaks_t *peaks_create(int hop);              /* PEAKS_SONG or PEAKS_ROOM; NULL: no memory */
void     peaks_destroy(peaks_t *p);
void     peaks_start(peaks_t *p);            /* a new sound begins */
/* Takes sound, mono at PEAKS_RATE, up to the end of the next look. True: there is one, level[] is how loud each tone is in it
 * (a logarithm), and pcm and n are what is left to give. False: all was taken. */
bool     peaks_put(peaks_t *p, const int16_t **pcm, size_t *n, float level[PEAKS_LEVELS]);

/* A moment of a song */
void peaks_pack(const float level[PEAKS_LEVELS], uint8_t out[PEAKS_STEP]);
/* Its tones, lowest first; how many. A tone t is level t against level t - 1 */
int  peaks_unpack(const uint8_t in[PEAKS_STEP], uint8_t tone[PEAKS_MOST]);

/* A look of what is heard: each level against the next, by how much that usually changes there */
typedef struct { float usual[PEAKS_TONES]; } peaks_room_t;
void peaks_room_start(peaks_room_t *r);
void peaks_room(peaks_room_t *r, const float level[PEAKS_LEVELS], float out[PEAKS_TONES]);

/* How well what was heard (looks of peaks_room, one after the other) fits a song, at the best place in it: 1 would be the same,
 * unrelated songs have around 0. at: the look of the song, in looks of the room, at which the listening began. Only places where
 * all that was heard lies within the song. Returns 0 if there is none, or no memory. */
float peaks_fit(const float (*heard)[PEAKS_TONES], int looks, const uint8_t *song, int steps, int *at);
