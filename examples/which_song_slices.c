/*
 * Which of these songs is in this clip, with slices?    which_song_slices clip.wav song1.wav song2.wav ...
 *
 * Makes the two prints of each song (20 Hz wide for a scan, 160 Hz wide for a closer look), then listens to the clip as a
 * microphone would deliver it, a second at a time, and says which song it is and where in it the clip begins. A clip wants
 * to be 30 seconds or longer: a scan takes 10, and a song is named only once more sound has agreed with it.
 * WAV files with 16 bits, any rate from 8 kHz and any number of channels.
 *
 *     cc -std=c11 -O2 -Iinclude src/slices.c examples/which_song_slices.c -lm -o which_song_slices
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audioprints/slices.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct { uint8_t *rec[2]; int blocks; } song_t;      /* a song's two prints: records of s_size[0] and s_size[1] bytes */
static song_t *s_songs;
static size_t s_size[2];

static uint32_t le(const uint8_t *p, int n) { uint32_t v = 0; while (n--) v = v << 8 | p[n]; return v; }

/* the samples of a WAV file */
static int16_t *wav(const char *path, uint32_t *rate, int *channels, size_t *frames)
{
    FILE *f = fopen(path, "rb");
    uint8_t h[12], c[8], fmt[16];
    int16_t *pcm = NULL;
    *rate = 0;
    if (!f || fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) goto out;
    while (fread(c, 1, 8, f) == 8) {
        const uint32_t size = le(c + 4, 4);
        if (!memcmp(c, "fmt ", 4) && size >= 16) {
            if (fread(fmt, 1, 16, f) != 16 || le(fmt + 14, 2) != 16) goto out;
            *channels = (int)le(fmt + 2, 2);
            *rate = le(fmt + 4, 4);
            fseek(f, (long)(size - 16 + (size & 1)), SEEK_CUR);
        } else if (!memcmp(c, "data", 4) && *rate && *channels > 0) {
            *frames = size / 2 / (size_t)*channels;
            if ((pcm = malloc(*frames * (size_t)*channels * 2 + 2))) *frames = fread(pcm, (size_t)*channels * 2, *frames, f);
            break;
        } else fseek(f, (long)(size + (size & 1)), SEEK_CUR);
    }
out:
    if (f) fclose(f);
    if (!pcm) fprintf(stderr, "%s: not a WAV file with 16 bits\n", path);
    return pcm;
}

/* Slices take one channel at SLICES_RATE, and bringing sound to that is the caller's. Here: the channels added up, everything
 * above half the new rate taken out, and a sample taken wherever the new rate wants one. */
static int16_t *sound(const char *path, size_t *n)
{
    uint32_t rate;
    int ch;
    size_t frames;
    int16_t *pcm = wav(path, &rate, &ch, &frames);
    if (!pcm) return NULL;
    if (rate < SLICES_RATE) { fprintf(stderr, "%s: under 8 kHz\n", path); free(pcm); return NULL; }
    float *mono = malloc(sizeof(float) * (frames + 1));
    *n = (size_t)((double)frames * SLICES_RATE / rate);
    int16_t *out = malloc(sizeof(int16_t) * (*n + 1));
    if (!mono || !out) { free(pcm); free(mono); free(out); return NULL; }
    for (size_t i = 0; i < frames; i++) { long v = 0; for (int c = 0; c < ch; c++) v += pcm[i * (size_t)ch + (size_t)c]; mono[i] = (float)v / (float)ch; }
    free(pcm);
    const double step = (double)rate / SLICES_RATE, cut = 0.92 / step;     /* of the old rate's half: a little under the new one's */
    const int half = (int)(16 * step);
    for (size_t k = 0; k < *n; k++) {
        const double p = (double)k * step;
        const long mid = (long)p;
        double sum = 0, all = 0;
        if (rate == SLICES_RATE) { out[k] = (int16_t)mono[k]; continue; }
        for (long j = mid - half; j <= mid + half + 1; j++) {
            const double u = (double)j - p, x = M_PI * u * cut;
            const double w = (0.5 + 0.5 * cos(M_PI * u / (half + 1))) * (x == 0 ? 1 : sin(x) / x);
            all += w;
            if (j >= 0 && (size_t)j < frames) sum += w * mono[j];
        }
        sum /= all;
        out[k] = (int16_t)(sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum);
    }
    free(mono);
    return out;
}

/* One print of a song: a record for every 5 seconds */
static bool print(slices_plan_t plan, const int16_t *pcm, size_t n, uint8_t **rec, int *blocks)
{
    const size_t size = slices_record(plan), room = n / ((size_t)SLICES_BLOCK * SLICES_RATE) + 3;
    slices_t *s = slices_create(plan, 0, 0);                 /* slices anywhere between SLICES_LOW and SLICES_HIGH */
    *rec = malloc(room * size);
    *blocks = 0;
    if (!s || !*rec) { slices_destroy(s); return false; }
    while (slices_put(s, &pcm, &n, *rec + (size_t)*blocks * size)) ++*blocks;      /* in a device: in pieces, as the decoder gives them */
    while ((size_t)*blocks < room && slices_end(s, *rec + (size_t)*blocks * size)) ++*blocks;
    slices_destroy(s);
    return true;
}

/* the search asks for blocks of a print again; here they are in memory, in Tape Deck on the card */
static int read_blocks(int k, uint32_t song, int first, int n, uint8_t *out)
{
    const song_t *s = &s_songs[song];
    if (first >= s->blocks) return 0;
    if (n > s->blocks - first) n = s->blocks - first;
    memcpy(out, s->rec[k] + (size_t)first * s_size[k], (size_t)n * s_size[k]);
    return n;
}
static int read_narrow(void *arg, uint32_t song, int first, int n, uint8_t *out) { (void)arg; return read_blocks(0, song, first, n, out); }
static int read_wide(void *arg, uint32_t song, int first, int n, uint8_t *out) { (void)arg; return read_blocks(1, song, first, n, out); }

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s clip.wav song.wav ...\n", argv[0]); return 2; }
    const int songs = argc - 2;
    slices_plan_t plan[2];
    size_t n;
    int16_t *pcm;
    if (!slices_plan_make(&plan[0], SLICES_SCAN_WIDTH, 1) || !slices_plan_make(&plan[1], SLICES_CONFIRM_WIDTH, 1)) return 1;
    s_size[0] = slices_record(plan[0]); s_size[1] = slices_record(plan[1]);
    if (!(s_songs = calloc((size_t)songs, sizeof *s_songs))) return 1;

    int most = 0;
    for (int i = 0; i < songs; i++) {                        /* 1. the two prints of each song: once, and kept */
        song_t *s = &s_songs[i];
        int wide;
        if (!(pcm = sound(argv[i + 2], &n))) return 1;
        if (!print(plan[0], pcm, n, &s->rec[0], &s->blocks) || !print(plan[1], pcm, n, &s->rec[1], &wide)) return 1;
        if (wide < s->blocks) s->blocks = wide;
        if (s->blocks > most) most = s->blocks;
        free(pcm);
        printf("%s: %d blocks, %zu and %zu bytes\n", argv[i + 2], s->blocks, (size_t)s->blocks * s_size[0], (size_t)s->blocks * s_size[1]);
    }

    if (!(pcm = sound(argv[1], &n))) return 1;
    slices_find_t *f = slices_find_create(plan[0], plan[1], (uint32_t)songs);
    if (!f) return 1;
    slices_find_start(f);
    slices_hit_t hit;
    bool found = false;
    for (size_t at = 0; at < n && !found; at += SLICES_RATE) {                    /* 2. the clip, a second at a time */
        const size_t now = n - at < SLICES_RATE ? n - at : SLICES_RATE;
        slices_find_heard(f, pcm + at, now);
        if (slices_find_part(f)) {                           /* 3. a scan is due: the library's narrow prints, in layers */
            slices_scan_t *sc = slices_find_scan(f);
            for (int b = 0; b < most; b++)                   /* block 0 of every song, then block 1 of every song that has one ... */
                for (int i = 0; i < songs; i++)
                    if (b < s_songs[i].blocks) slices_scan_block(sc, (uint32_t)i, b, s_songs[i].rec[0] + (size_t)b * s_size[0]);
            slices_find_all(f);
        }
        if (slices_find_now(f, read_narrow, read_wide, NULL, NULL, NULL, &hit) != SLICES_ON) continue;      /* 4. only when one has added up */
        found = true;
        /* hit.at is the song's sample that the next sound would be, and at + now samples of the clip were heard */
        printf("after %.1f s: %s, the clip begins %.1f s into it (like %.1f)\n", (double)(at + now) / SLICES_RATE, argv[hit.song + 2],
               (double)(hit.at - (long)(at + now)) / SLICES_RATE, (double)hit.like);
    }
    if (!found) printf("none of them for certain\n");
    slices_find_destroy(f);
    free(pcm);
    for (int i = 0; i < songs; i++) { free(s_songs[i].rec[0]); free(s_songs[i].rec[1]); }
    free(s_songs);
    return found ? 0 : 1;
}
