# AudioPrints

**Knows a recording by its sound, on a microcontroller, with no internet.**

AudioPrints tells which song of your own library is playing in the room, and where in the song it is. It is plain C with no dependencies, made for an ESP32-S31 with a microphone and an SD card, and it runs the same on a Mac or an iPhone.

| ![A cassette deck's screen, stopped. The cassette's label shows a song's title, artist and cover with a small microphone beside them, and the display says: Heard nearby](docs/heard.png)<br>A song that plays in the room, named from the deck's own library | ![The same screen with lyrics in place of the cassette, the line that is being sung large and bright](docs/lyrics.png)<br>Its lyrics, in time with the room |
|---|---|

*Screens of [Tape Deck](https://github.com/davidcode26/TapeDeck), the cassette deck firmware AudioPrints was made for. The song is made up.*

| ![An iPhone's lock screen. A bar near the bottom shows a small cover, the song's title and artist, a progress bar and a microphone](docs/live-activity-lock.png) | ![The top of an iPhone's home screen. The Dynamic Island is open and shows the same: cover, title, artist, progress bar, microphone](docs/live-activity-island.png)<br>**On an iPhone, a Live Activity.** The phone in your pocket hears the song in the room. Its lock screen and the Dynamic Island show which one, and how far into it the room is. The song is made up, and so it has no cover of its own. |
|---|---|

It is not a service that knows every song in the world. It knows the songs you give it, and for those it needs nothing but itself.

> **How far it is.** A song's print is now made of **slices** ([slices.h](include/audioprints/slices.h)), and this page describes those. The two older kinds of print are [deprecated](#the-older-prints-are-deprecated): their code is still here and still works, and [a comparison](#against-the-older-prints) says what slices do better and what they don't. Tape Deck uses slices. The figures below come from real songs with computed noise, on a Mac and in an ESP32-S31 emulator. **Nothing here has been measured on a real board or in a real room yet.**

## What you can do with it

- **Name the song that is playing nearby, offline.** A record player, a radio, a friend's speaker: if the song is in your library, the device shows its title and cover. Tape Deck counts it as a play and writes it into its listening history.
- **Lyrics in time with the room.** AudioPrints says where in the song the sound is, to a sample of the slice (50 ms), and keeps following it, also when the two clocks drift apart. Tape Deck uses that to light up the right line of the song's lyrics while somebody else's speaker plays it.
- **Notice that the song has changed.** A song that is on is let go about 8 s after another one begins, and the search starts again.
- **Recognize songs you don't have here.** A device that holds only the prints can still name the songs: the print a scan needs is about 1.3 KB for a song of 4 minutes.
- **Tell that two files are one recording,** from their prints alone.

## How a slice is made

![How a slice is made. A song's sound, mono at 8,000 samples a second, is split into narrow ranges side by side from 20 to 3,600 Hz: each is turned down to 0 Hz with a cosine and a sine, low-passed, and kept at as many samples a second as it is Hz wide. Each block of 5 seconds tries its 16 loudest places, lays each on itself in the 10 seconds around, and keeps the one that is loud, high, unlike itself elsewhere and steady. Of that place only the signs of the two parts are written down, 2 bits a sample, after 4 zero bits and the middle in Hz in 12 bits: 27 bytes a block at 20 Hz, 202 at 160 Hz](docs/how-a-slice-is-made.svg)

1. **The sound becomes narrow ranges.** A range of the sound is turned down to 0 Hz the way a radio tunes to a station, by a cosine and a sine of its middle, which gives two parts. A low-pass leaves only that range, and then it needs only as many samples a second as it is Hz wide. This is done for all places at once; they lie side by side from 20 Hz to 3,600 Hz. There are two widths: **20 Hz** (179 places) for a scan of a whole library, and **160 Hz** (22 places) for a closer look at the songs a scan names.
2. **Each block of 5 seconds chooses one place.** The 16 loudest places of the block are tried as they would be heard: the signs of each are laid on its own sound everywhere in the block and the 2.5 s on each side. The place wins that is loud, high, steady, and fits nowhere else as well as in its place. So a slice goes where it will be found again, not where it is loudest.
3. **Only the signs are kept.** A block's record is 4 bits that are 0, the middle of its slice in Hz in 12 bits, and 2 bits a sample: whether each of the two parts is above 0. All records of a library have one length, so any block can be read by itself. The wide slice may be thinned: only every 2nd, 4th or 8th sample is written down, and a print can be thinned later without the song.

What the microphone hears is never reduced like that. Every place of it is kept whole for the last 30 s, and the place a block names is laid on that block's bits.

## How a song is found

1. **A scan, while no song is on.** With the last 10 s heard, the library's 20 Hz prints are gone through in layers: block 0 of every song, then block 1, and so on. Two seconds of each block are laid on every place of what was heard, signs on signs; its best places are then tried with the whole block and its neighbours. No block is read twice and nothing is sought on the card. The scan names up to 12 songs, each with a place.
2. **Those songs are laid on the sound that follows,** in stretches of 5 s, at their place and up to half a second either side. A stretch that is aligned adds; one where the song fits better elsewhere takes away. A stretch that adds is laid on in the 160 Hz print as well, when there is one. When there is none, the 10 s of the scan count, too, but for less: the scan picked the songs that fit them.
3. **A song is named when it has added up to what no wrong song had,** and no other song still stands halfway there, unless the two are one recording.
4. **Then it is on, and followed without a scan.** The last 10 s are laid on it near where it should be, and where it is found is where it is looked for next. A refrain or a loop comes more than once, so at first all that was heard, up to 30 s, is laid on the whole song, and every place that isn't clearly behind the best one stays: `slices_find_places` tells them until one is left. That is looked up again every 15 s, and sooner when the song no longer fits where it was.
5. **It is off** when it has ended, when nothing has fitted for 15 s, or sooner when another song has begun: when the newest 4 s alone haven't fitted for 5 s, if the song had been heard well. A song that is hardly heard is given the longer time.

| | |
|---|---|
| A song's 20 Hz print | 27 bytes for each 5 s: about 1.3 KB for 4 minutes, 65 MB for 50,000 such songs |
| A song's 160 Hz print, whole | 202 bytes for each 5 s: about 9.7 KB for 4 minutes. Thinned to every 4th sample: 52 bytes, 2.5 KB |
| Memory while listening | about 0.7 MB for the scan (0.5 MB more on phones and ARM Macs, for its SIMD) and 72 bytes for each song, 0.9 MB for what was heard, and 0.9 MB more with a wide print. On the ESP32 most of it lies in PSRAM |
| Memory while a print is made | about 0.3 MB |
| Sound in | 16-bit samples, one channel, 8,000 a second: bringing sound to that is yours |
| Needs | a C11 compiler and `libm`, nothing else. Build it with `-O3`: that is what makes use of the processor's SIMD. `-DAUDIOPRINTS_PLAIN` does without SIMD; the prints stay the same |

## How well it does

Measured with real songs and computed noise; each line says with how many.

| | |
|---|---|
| A scan of 10 s has the right song first, of 240 songs, with noise half as loud as the music / as loud / twice / four times as loud | 219 / 194 / 144 / 65 |
| A song is named within 70 s, of 130 sessions, at the same four levels of noise | 130 / 125 / 118 / 64, after 23 to 38 s |
| With both prints, the right song is over the bar after one stretch of 5 s, noise as loud as the music | 132 of 133 clips; of 20,000 wrong songs that scans named, none |
| A song is let go after another one begins (60 songs, no noise to noise twice as loud) | half of them within 8 s; before this rule, 24 s |
| The next song is named after it begins (the same 60 songs) | half of them within 20 s |
| A song that is still on is let go by mistake, in an hour, with no noise / noise as loud / twice as loud (simulated) | 0 / 0.4 / 2.0 times |
| One block of a scan on the S31 (emulator) | 0.072 ms on one core, 0.039 ms on both |
| Making a print on the S31 (emulator), for a second of music | 15 ms at 20 Hz, 56 ms at 160 Hz |

The limits were chosen with songs of the same library, so another library may do a little worse.

### Against the older prints

Slices took the place of the [tones prints](#the-older-prints-are-deprecated) in Tape Deck, and since January 2027 it makes only those of 20 Hz. Both versions of its listening code were given the same sound: 240 real songs, each from a random place for 70 s and then another song, in a simulated room with echo, with steady noise or recorded computer voices. How many of the 240 were named, and after how long (the median of those that were):

| In the room | Tones, within 20 s | 20 Hz slices, within 20 s | Tones, within 70 s | 20 Hz slices, within 70 s | Tones, named after | 20 Hz slices, named after |
|---|---|---|---|---|---|---|
| no noise | **239** | 230 | 239 | 240 | **9 s** | 16 s |
| steady noise, as loud as the music | **181** | 145 | 226 | 220 | **12 s** | 16 s |
| steady noise, twice as loud | **96** | 72 | 183 | **193** | **18 s** | 21 s |
| steady noise, four times as loud | 15 | **22** | 88 | **111** | 35 s | 31 s |
| one voice, twice as loud | 105 | 109 | 203 | **228** | 18 s | 21 s |
| one voice, four times as loud | 26 | **62** | 143 | **201** | 35 s | **21 s** |
| ten voices, twice as loud | 55 | 63 | 161 | **182** | 24 s | 21 s |
| ten voices, four times as loud | 2 | **18** | 44 | **115** | 59 s | **31 s** |

**With a seventh of the bytes, slices name more songs in a loud room, above all where people talk.** In a quiet one the older prints are as good and answer sooner: slices scan 10 s of sound and then want more that agrees, so they never answered before 16 s.

| | Tones | 20 Hz slices |
|---|---|---|
| How far the right song stands above the average wrong one, in spreads of the wrong ones (50 clips of 10 s on 80 songs, no noise / steady noise twice as loud / ten voices twice as loud) | **20 / 12 / 7** | 15 / 8 / 5 |
| The place in the song, once one is settled on | off by 36 ms; **never the wrong one** of 2,077 | off by **14 ms**; the wrong one 19 times of 2,357 |
| The last song is let go after the next one begins, no noise / steady noise twice as loud | 13 s / **12 s** | **8 s** / 20 s |
| Songs that aren't in the library, but one was named (2,868 sessions of 90 s) | **4** | 8 |
| Making a print, for a second of music, on a Mac | 0.07 ms | **0.03 ms** |

**What a search reads from the disk.** Counted in the same listening code with a library of 50,000 songs of 4 minutes, in the same rooms (medians). Slices can be used in two ways: a phone or a Mac keeps them all in memory while it listens, and a small board reads them from its card, laid out so that a scan goes through one file from front to back:

| | Tones | 20 Hz slices, in memory | 20 Hz slices, from the card |
|---|---|---|---|
| Read once, when the listening begins | next to nothing | 67 MB | 1.2 MB |
| The first look through the library | 16.5 MB in 740 reads | **nothing** | 65 MB in 4,000 reads |
| Until a song is named | 49 MB in 3,500 reads | **nothing** | 65 MB in 4,000 reads |
| 60 s of a song that it doesn't have | 285 MB in 31,000 reads | **nothing** | 650 MB in 40,000 reads |
| How it reads | the thinnest prints in pieces of 64 KB, then single songs all over two other files | | one file in order, 16 KB at a time; hardly a jump |
| Memory for the library | 0.5 MB | 69 MB | 4 MB |

Tones read less where nothing is kept in memory: they look at a thin print of every song first, 0.3 KB, and read only the promising ones whole. The price is the jumping about, and files that take eight times the room. 20 Hz slices are small enough to keep them all in memory, and then a search reads nothing. (The tones are counted as phones and Macs used them. A small board looked at fewer songs before it gave up, and read less.)

**Size.**

| | A song of 4 minutes | 50,000 such songs |
|---|---|---|
| Tones, the whole print: there is no naming a song without it | 9.0 KB | 450 MB |
| Tones, with the rough and the thin print that pick the songs worth reading whole | 10.1 KB | 505 MB |
| 20 Hz slices | **1.3 KB** | **65 MB** |
| Slices, both prints, 20 and 160 Hz | 11.0 KB | 550 MB |
| Slices, both prints, the wide one thinned to every 4th sample | 3.8 KB | 190 MB |

Everything in this comparison was computed, on a Mac that had every answer at once: no real room, microphone or board. 240 songs are a small library, and in a larger one wrong names are likelier.

### The 20 Hz print alone

Since January 2027 the search names songs nearly as well without the 160 Hz prints, and Tape Deck no longer makes any. In the comparison above both prints together named 2,430 of 2,880 songs within 70 s, 20 Hz alone 2,426 and the older prints 2,211. With both, the name came within 20 s more often, 1,686 times instead of 1,421. Then both ways were given the same sound and the same scans of a real library of 39,198 songs: 36 of its songs that the rules weren't chosen with, 42 s from a random place, in each of 12 rooms, from no noise to four times as loud as the music.

| | 20 Hz alone | Both prints |
|---|---|---|
| Named within 16 s / 21 s / 26 s | 37 / 47 / 52 % | **44 / 50 / 55 %** |
| Named within 42 s, of 432 sessions | 66.0 % | 66.9 % |
| Another song named | 0 | 0 |
| The song taken out of the library, and another one named, of 425 | 1 | 1 |
| A song of 4 minutes | **1.3 KB** | 11.0 KB |
| Memory for what is heard | **0.9 MB** | 1.8 MB |

**Limits that are part of the design:**

- Only songs whose prints it has. It is no catalog of the world's music.
- Only at the speed the song was recorded.
- A scan needs 10 s of sound, and a song is named only after more sound has agreed with it.
- Slices lie between 20 and 3,600 Hz. You can narrow that when a print is made, as Tape Deck does (300 to 3,500 Hz), for small speakers and microphones.
- A block that is silent everywhere has no slice.

## Put it into your project

**ESP-IDF or PlatformIO:** copy this folder into your project's `components/` and include `audioprints/slices.h`. **Anything else:** compile `src/slices.c` with `-Iinclude`; it needs none of the other files.

The folder also has the files the two registries ask for, `idf_component.yml` for Espressif's and `library.json` for PlatformIO's. **It isn't published in either yet.** Until then PlatformIO can take it straight from here: `lib_deps = https://github.com/davidcode26/AudioPrints.git`. It has been built with ESP-IDF 6.1 only.

The two prints of each song, made once and kept wherever you like:

```c
#include "audioprints/slices.h"

slices_plan_t narrow, wide;
slices_plan_make(&narrow, SLICES_SCAN_WIDTH, 1);        /* 20 Hz: 27 bytes a block */
slices_plan_make(&wide, SLICES_CONFIRM_WIDTH, 1);       /* 160 Hz: 202 bytes a block; 4 in place of 1 keeps every 4th sample */

slices_t *s = slices_create(narrow, 0, 0);              /* slices anywhere; or say a range in Hz */
uint8_t record[27];                                     /* slices_record(narrow) bytes */
/* pcm: n samples of the song, one channel, 8,000 a second, in pieces of any length */
while (slices_put(s, &pcm, &n, record)) keep(record);
/* the song is over */
while (slices_end(s, record)) keep(record);
slices_destroy(s);
```

Then the search, while the microphone listens:

```c
slices_find_t *f = slices_find_create(narrow, wide, songs);    /* songs are numbered from 0 */
slices_find_start(f);

slices_find_heard(f, pcm, n);                           /* all sound, always */
if (slices_find_part(f)) {                              /* a scan is due: no song is on, and 10 s were heard */
    /* the 20 Hz prints in layers: block 0 of every song, then block 1 of every song that has one ... */
    slices_scan_block(slices_find_scan(f), song, block, record);
    slices_find_all(f);
}
slices_hit_t hit;
switch (slices_find_now(f, read_narrow, read_wide, NULL, NULL, NULL, &hit)) {     /* every second or so */
case SLICES_ON:        /* hit.song is on; hit.at: its sample that the next sound would be */ break;
case SLICES_OFF:       /* it was on until now */ break;
case SLICES_SEARCHING: break;
}
```

`read_narrow` and `read_wide` are your functions: the search calls them when it wants some blocks of a song's print again. Without wide prints, which are hardly missed, give `(slices_plan_t){ 0 }` and `NULL`.

**Two files, one recording?** Their prints alone can tell, without the sound (`src/slices_same.c`): `slices_outlines` first, a few microseconds a pair, then `slices_same`, about a millisecond. The 20 Hz prints are enough for it. One may begin up to 15 seconds later than the other.

[examples/which_song_slices.c](examples/which_song_slices.c) is all of that as a small program for WAV files of any rate; it also shows one way to bring sound to one channel at 8,000 samples a second:

```bash
cc -std=c11 -O2 -Iinclude src/slices.c examples/which_song_slices.c -lm -o which_song_slices
```

```bash
./which_song_slices clip.wav song1.wav song2.wav song3.wav
```

It answers with a line like `after 16.0 s: song2.wav, the clip begins 21.2 s into it`. Give it a clip of 30 s or more.

For the other uses, [slices.h](include/audioprints/slices.h) has:

| To | Use |
|---|---|
| Say how many bits a second a print may take | `slices_plan`, `slices_bits`, `slices_record` |
| Lay what was heard on one song, anywhere in it | `slices_heard_put`, `slices_fit` |
| The same near a place that is about known | `slices_near`, `slices_fit_near` |
| Scan a library without the rest | `slices_scan_create`, `slices_scan_block`, `slices_scan_best` |
| Scan on more than one core | `slices_scan_hand`, `slices_scan_hand_block` |

What AudioPrints leaves to you: decoding the songs, bringing sound to one channel at 8,000 samples a second, the microphone, and where the prints are kept. In Tape Deck those are [`src/work/slicer`](https://github.com/davidcode26/TapeDeck/tree/main/src/work) (prints made in the background, one file on the card) and [`src/audio/ear`](https://github.com/davidcode26/TapeDeck/tree/main/src/audio) (when to listen and what to do with an answer).

## What to expect

- **It would rather say nothing than something wrong.** A song is named only when it has added up to more than any wrong song did, and no rival still stands.
- **Nothing has a deadline.** A scan stays one of what had been heard when it began; a slow card means a later answer, not a wrong one.
- **Only at the speed it was recorded.** A record that turns too fast or a sped-up remix isn't recognized.
- **Remixes, edits and live versions are songs of their own.** Two transfers of one tape count as one recording.
- **On the ESP32-S31** its SIMD instructions do the sums, on core 1 only, and only if a check at the start shows that they give what plain C gives.
- **On ARM and Intel processors** (phones, Macs, PCs) a print is made with SIMD, four samples or four places at a time, and on ARM a scan goes over 16 places at a time. Plain C gives the same, bit for bit.

## The older prints are deprecated

Two kinds of print came before slices. Their code is unchanged, and they are still compiled and tested. Tape Deck used the first until slices took its place; [how the two compare](#against-the-older-prints):

| Kind | Headers | What it keeps |
|---|---|---|
| Tones | [print.h](include/audioprints/print.h), [tones.h](include/audioprints/tones.h), [rough.h](include/audioprints/rough.h) | 36 tones an octave, 18 bytes every 0.48 s; rough and thin prints pick the songs worth reading whole. [Its diagram](docs/how-it-works.svg) |
| Strongest tones | [peaks.h](include/audioprints/peaks.h) | up to 8 of 96 tones, 4 times a second |

Every function of theirs is marked as deprecated, so gcc and clang say so wherever one is called. If you mean to go on using them, say so before the first of those headers, or to the compiler with `-DAUDIOPRINTS_OLD_PRINTS`, and nothing is said:

```c
#define AUDIOPRINTS_OLD_PRINTS
#include "audioprints/print.h"
```

[examples/which_song.c](examples/which_song.c) is the example for the first kind.

## Test

The tests make up songs of their own, find them again in noise, and run the example. They cover slices and both older kinds of print. They need a C compiler and Python 3:

```bash
sh test/run.sh
```

GitHub runs them on Linux for every push, with gcc and with clang.

## Where it lives

AudioPrints was made for [Tape Deck](https://github.com/davidcode26/TapeDeck), which includes this repository as a git submodule in `components/audioprints`. Tape Deck's own tests use it far more than the tests here do.

## License

[Apache License 2.0](LICENSE)
