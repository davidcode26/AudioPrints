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
 * The search goes on while it listens, as that of the first kind does. With each new piece of sound the places kept so far are
 * compared with the new sound only, and the worst go. Songs not yet looked at are compared with all that was heard so far, each
 * song once; its best places get in if they beat the worst that is kept.
 *
 *     peaks_find_start
 *     while listening: peaks_put, peaks_room, peaks_find_heard, 16 times a second
 *     when peaks_find_looks >= PEAKS_FIRST:  peaks_find_part, then peaks_find_song and peaks_find_look for some of the songs
 *     again with more sound, until no song is left: peaks_find_all
 *     then every few seconds:                peaks_find_part, peaks_find_answer
 *
 * Not yet: anything that needn't read every song's print once, and anything smaller than tables of 1.6 MB for the tones, which the
 * S31 will need.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "audioprints/old.h"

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
AUDIOPRINTS_OLD peaks_t *peaks_create(int hop);              /* PEAKS_SONG or PEAKS_ROOM; NULL: no memory */
AUDIOPRINTS_OLD void     peaks_destroy(peaks_t *p);
AUDIOPRINTS_OLD void     peaks_start(peaks_t *p);            /* a new sound begins */
/* Takes sound, mono at PEAKS_RATE, up to the end of the next look. True: there is one, level[] is how loud each tone is in it
 * (a logarithm), and pcm and n are what is left to give. False: all was taken. */
AUDIOPRINTS_OLD bool     peaks_put(peaks_t *p, const int16_t **pcm, size_t *n, float level[PEAKS_LEVELS]);

/* A moment of a song */
AUDIOPRINTS_OLD void peaks_pack(const float level[PEAKS_LEVELS], uint8_t out[PEAKS_STEP]);
/* Its tones, lowest first; how many. A tone t is level t against level t - 1 */
AUDIOPRINTS_OLD int  peaks_unpack(const uint8_t in[PEAKS_STEP], uint8_t tone[PEAKS_MOST]);

/* A look of what is heard: each level against the next, by how much that usually changes there */
typedef struct { float usual[PEAKS_TONES]; } peaks_room_t;
AUDIOPRINTS_OLD void peaks_room_start(peaks_room_t *r);
AUDIOPRINTS_OLD void peaks_room(peaks_room_t *r, const float level[PEAKS_LEVELS], float out[PEAKS_TONES]);

/* How well what was heard (looks of peaks_room, one after the other) fits a song, at the best place in it: 1 would be the same,
 * unrelated songs have around 0. at: the look of the song, in looks of the room, at which the listening began. Only places where
 * all that was heard lies within the song. Returns 0 if there is none, or no memory. */
AUDIOPRINTS_OLD float peaks_fit(const float (*heard)[PEAKS_TONES], int looks, const uint8_t *song, int steps, int *at);

/* ---- which song of many ---- */

#define PEAKS_FIRST 48                       /* looks heard before the first part: 3 s */
#define PEAKS_LONG  480                      /* and at most: 30 s */
#define PEAKS_LEAST 8                        /* moments of what was heard that must lie within the song: 2 s */
#define PEAKS_SPOTS 1000                     /* places that are kept */
#define PEAKS_FEW   60                       /* and in the end */
#define PEAKS_EACH  12                       /* of one song at most */
#define PEAKS_BEST  12
#define PEAKS_SURE  2.0f                     /* tried with 100 songs under eight voices: no wrong song was named, from 1.5 on */

/* worth: how far above what chance gives at one place, in its spreads; the best of a million unrelated places has about 5.
 * at: the look of the song, in looks of the room, at which the listening began; may lie before the song */
typedef struct { uint32_t song; float like, worth; int at; } peaks_hit_t;
typedef struct peaks_find peaks_find_t;
/* Up to n moments of a song's print; how many there were */
typedef int  (*peaks_read_t)(void *arg, uint32_t song, int step, int n, uint8_t *out);
/* The same recording in another length, or a copy: not a rival. NULL: there are none */
typedef bool (*peaks_kin_t)(void *arg, uint32_t a, uint32_t b);

AUDIOPRINTS_OLD peaks_find_t *peaks_find_create(void);       /* about 0.5 MB */
AUDIOPRINTS_OLD void peaks_find_destroy(peaks_find_t *f);
AUDIOPRINTS_OLD void peaks_find_start(peaks_find_t *f);
AUDIOPRINTS_OLD void peaks_find_heard(peaks_find_t *f, const float v[PEAKS_TONES]);      /* every look peaks_room gives; those after PEAKS_LONG are ignored */
AUDIOPRINTS_OLD int  peaks_find_looks(const peaks_find_t *f);
/* Brings the places kept so far up to what was heard, and lets go of the worst. The songs that follow are compared with just as
 * much. False if it is too early for that. */
AUDIOPRINTS_OLD bool peaks_find_part(peaks_find_t *f, peaks_read_t read, void *arg);
/* A print, in as many pieces as it is read in: whole moments, but any number of them */
AUDIOPRINTS_OLD void peaks_find_song(peaks_find_t *f, uint32_t song);
AUDIOPRINTS_OLD void peaks_find_look(peaks_find_t *f, const uint8_t *steps, size_t n);
AUDIOPRINTS_OLD void peaks_find_all(peaks_find_t *f);        /* every song was compared */
/* The best songs so far, the best first; returns how many. sure: how far the first's worth is ahead of the best unrelated song's,
 * or of what the best of very many unrelated places usually has, if that is more */
AUDIOPRINTS_OLD int  peaks_find_best(peaks_find_t *f, peaks_hit_t out[PEAKS_BEST], float *sure, peaks_kin_t kin, void *arg);
/* The song, once every song was compared and the first is PEAKS_SURE ahead */
AUDIOPRINTS_OLD bool peaks_find_answer(peaks_find_t *f, peaks_hit_t *out, peaks_kin_t kin, void *arg);
