# AudioPrints

**Knows a recording by its sound, on a microcontroller, with no internet.**

AudioPrints tells which song of your own library is playing in the room, where in the song it is, and which of your files are the same recording. It is plain C with no dependencies, made for an ESP32-S31 with a microphone and an SD card, and it runs the same on a Mac or an iPhone.

| ![A cassette deck's screen, stopped. The cassette's label shows a song's title, artist and cover with a small microphone beside them, and the display says: Heard nearby](docs/heard.png)<br>A song that plays in the room, named from the deck's own library | ![The same screen with lyrics in place of the cassette, the line that is being sung large and bright](docs/lyrics.png)<br>Its lyrics, in time with the room |
|---|---|

*Screens of [Tape Deck](https://github.com/davidcode26/TapeDeck), the cassette deck firmware AudioPrints was made for. The song is made up.*

| ![An iPhone's lock screen. A bar near the bottom shows a small cover, the song's title and artist, a progress bar and a microphone](docs/live-activity-lock.png) | ![The top of an iPhone's home screen. The Dynamic Island is open and shows the same: cover, title, artist, progress bar, microphone](docs/live-activity-island.png)<br>**On an iPhone, a Live Activity.** The phone in your pocket hears the song in the room. Its lock screen and the Dynamic Island show which one, and how far into it the room is. The song is made up, and so it has no cover of its own. |
|---|---|

It is not a service that knows every song in the world. It knows the songs you give it, and for those it needs nothing but itself.

> **How far it is.** AudioPrints runs every day in Tape Deck's Mac and iPhone apps. Its figures below come from simulated rooms and speakers; nobody has measured it with real ones yet. **It hasn't run on a real board yet;** on the ESP32-S31 it has only run in an emulator.

## What you can do with it

- **Name the song that is playing nearby, offline.** A record player, a radio, a friend's speaker: if the song is in your library, the device shows its title and cover. Tape Deck counts it as a play and writes it into its listening history.
- **Lyrics in time with the room.** AudioPrints says where in the song the sound is, to about a tenth of a second, and keeps following it. Tape Deck uses that to light up the right line of the song's lyrics while somebody else's speaker plays it: karaoke without pressing play.
- **Tidy a music library.** Two files are the same recording if their prints fit: the MP3 and the FLAC of one song, the same album in two folders, two transfers of one tape. Tape Deck shows such a song once and picks the best file. Remixes, edits and live versions stay songs of their own.
- **Sync between devices.** File names and tags differ from device to device; the sound doesn't. Tape Deck gives each song an ID that comes from its print, so play counts, history and playlists of a phone, a computer and several decks meet at the same song. A print is small enough to send along: about 9 KB a song.
- **Recognize songs you don't have here.** A device that holds only the prints can still name the songs: 50,000 songs are about 570 MB of prints. Tape Deck does this in a group of devices: each gets the prints of the songs the others hold, and names those songs without having their files.

## How it works

![How AudioPrints finds a song. Every song gets a print once: 36 tones an octave, eight times a second, 18 bytes every 0.48 s. The microphone becomes the same tones. A search narrows down from all songs by thin prints, to the best 200 by rough prints, to the best 30 by whole prints, to places in songs. There is an answer only when every song had its turn and one is clearly ahead; otherwise it listens on. A found song is followed step by step without searching](docs/how-it-works.svg)

1. **Sound becomes tones.** Eight times a second, `tones` measures how strong each of 36 tones an octave is, whatever the octave. No musical scale and no exact tuning is assumed, so it works for any kind of music.
2. **Tones become a print.** Every 0.48 s, `print_pack` squeezes those 36 values into 18 bytes. A song of 4 minutes is about 9 KB. That is made once for each song and kept.
3. **The microphone is compared with the prints.** After 4.8 s of sound the search begins. Every song gets its turn; the search asks you for the prints piece by piece, so they can stay on the card and never have to fit into memory.
4. **It answers only when one song is clearly ahead** of all unrelated ones. Otherwise it listens on, up to 49 s, and then starts again with what it heard last.
5. **A found song is followed.** From then on each new bit of sound only has to fit the song's next step, which costs almost nothing. Talk over the music doesn't end it. A refrain that comes twice leaves two possible places; all of them are followed until one is left.

For large libraries, **rough prints** (3 bytes a second) pick the few songs worth reading whole, so most of the card is never touched.

| | |
|---|---|
| A song's print | 18 bytes for each 0.48 s: about 9 KB for 4 minutes |
| A rough print | 3 bytes for each 0.96 s: about 750 bytes a song |
| Memory while listening | about 40 KB for the tones and 30 KB for the search, and 90 KB that may be slower |
| Sound in | 16-bit samples, 8 to 192 kHz, any number of channels |
| Needs | a C11 compiler and `libm`. No tables in the flash, single precision only |

## How well it does

Measured by Tape Deck's tests on a Mac, with a library of 1,085 songs and clips played through simulated rooms:

| | |
|---|---|
| Songs named, each heard for 30 or 90 s after other music, clear rooms | 1,127 of 1,157 |
| The same in difficult rooms (noise, echo, small speakers) | 916 of 1,157 |
| Wrong names among those 2,314 | 2 |
| Copies of one recording found among 32,566 pairs of about one length | 36 of 36, none wrong |
| The right song among the 30 that rough prints pick, with 57,505 prints, after 20 s | 57 of 58 clips |
| Comparing one song of 4.5 minutes on the S31 (emulator, SIMD) | 1.6 ms whole, 0.3 ms rough. The whole one is from before the song's own average was taken out, too: it takes longer now, not measured yet |

The limits were chosen with the same songs, so another library may do a little worse. All trials, also those that didn't work, are in Tape Deck's [SYNC.md](https://github.com/davidcode26/TapeDeck/blob/main/docs/SYNC.md), section 2a.

## Design targets and limits

**What it was designed for:**

| Target | How |
|---|---|
| **An ESP32-S31 with a microphone and an SD card**, with nothing else to help: no phone, no computer, no internet | Plain C, single precision, no tables in the flash. The S31's SIMD does the comparing |
| **A library of 50,000 songs** | No print is ever held in memory. The prints are about 570 MB on the card; a search reads small "thin" prints of all songs (14 MB for 50,000), then rough prints of the best 200, then whole prints of the best 30 |
| **Little memory**, so the rest stays free for the device | About 160 KB while listening, 90 of it in slower memory. The way Tape Deck keeps the prints adds 2 bytes a song and two buffers of 64 KB |
| **A slow card** | Nothing has a deadline: a slower card means a later answer, never a wrong one. With 1,085 songs a search read 32 to 35 KB a second |
| **Never a wrong name** | An answer only when one song is clearly ahead of all unrelated ones |
| **Listening all the time** | While there is only hiss, hum or a quiet room, neither the card nor the prints are touched |

**How far that has been tried:**

- **On a real ESP32-S31: not at all.** No board has run it yet. What follows is from an S31 emulator and from Macs and iPhones.
- **50,000 songs: with made-up libraries, on a Mac.** Nobody had 50,000 songs to try, so the 1,085 real ones were also used in other keys and backwards: with 49,910 prints the right song was among the 200 picked in 97 of 100 clear clips after 17 s, and in 77 of 100 noisy ones. With 57,505 it was among the best 30 in 57 of 58 clips after 20 s.
- **Speed on the S31: from the emulator.** One song of 4.5 minutes takes 0.15 ms with its thin print, 0.3 ms with its rough one and 1.6 ms whole. By that, going through 50,000 thin prints would take about 8 seconds of computing; how long a real card takes to deliver them is not known.
- **Rooms: nearly all simulated.** Echo, noise and small speakers were computed, not recorded. One real song was measured at a real iPhone: loud, with drums and bass all the way through. It showed that only what changes in a song may count, so that is what is compared since.

**Limits that are part of the design:**

- Only songs whose prints it has. It is no catalog of the world's music.
- Only at the speed the song was recorded.
- It needs about 5 s of sound before it searches, and compares 49 s at most. Half of the songs were named after 9 s with little noise, and after 29 s with much.
- Of a long recording, Tape Deck prints the first 30 minutes.
- Sound that is the same throughout, such as rain or a hum, can't be told apart.
- The files of thin and rough prints for a large library are Tape Deck's (`src/lib/roughs`), not part of this folder; `rough.h` has what makes and compares them.

## Put it into your project

**ESP-IDF or PlatformIO:** copy this folder into your project's `components/` and include `audioprints/print.h`. **Anything else:** compile the three files in `src/` with `-Iinclude`.

The folder also has the files the two registries ask for, `idf_component.yml` for Espressif's and `library.json` for PlatformIO's. **It isn't published in either yet.** Until then PlatformIO can take it straight from here: `lib_deps = https://github.com/davidcode26/AudioPrints.git`. It has been built with ESP-IDF 6.1 only.

A print of each song, made once and kept wherever you like:

```c
#include "audioprints/print.h"

static void to_print(void *arg, uint32_t n, const float v[TONES])
{
    if (n % TONES_STEP == 0) print_pack(v, my_print + n / TONES_STEP * PRINT_STEP);
}

tones_t *t = tones_create(44100, 2, to_print, NULL);    /* rate and channels of the decoded song */
tones_feed(t, pcm, frames);                             /* as often as you like */
tones_destroy(t);
```

Then the search, while the microphone listens:

```c
print_find_t *f = print_find_create();
print_find_start(f);
/* for every value that tones gives for the microphone: */
print_find_heard(f, v);
/* now and then, once 4.8 s were heard: */
if (print_find_part(f, read_steps, NULL)) {
    /* the first time, give it every song, in as many pieces as you read them in */
    print_find_song(f, id);
    print_find_look(f, steps, n);
    print_find_all(f);
    /* then ask */
    print_hit_t hit;
    if (print_find_answer(f, &hit, read_steps, NULL, NULL)) { /* hit.song, and hit.at: where in it */ }
}
```

`read_steps` is your function: the search calls it when it wants part of a song's print again.

[examples/which_song.c](examples/which_song.c) is all of that as a small program for WAV files:

```bash
cc -std=c11 -O2 -Iinclude src/tones.c src/print.c src/rough.c examples/which_song.c -lm -o which_song
```

```bash
./which_song clip.wav song1.wav song2.wav song3.wav
```

It answers with a line like `after 6.0 s: song2.wav, the clip begins 21.6 s into it`.

For the other uses, [print.h](include/audioprints/print.h) has:

| To | Use |
|---|---|
| Follow a song once it is found, through talk | `print_go` |
| Find where in the song it is when a part comes twice | `print_find_places` |
| Tell whether two files are one recording | `print_same`, and `print_whole` with `print_alike` to pick the pairs worth checking |
| Skip the search while there is only hiss, hum or silence | `tones_worth` |
| Pick the few songs of a large library worth comparing | [rough.h](include/audioprints/rough.h) |

What AudioPrints leaves to you: decoding the songs, the microphone, and where the prints are kept. In Tape Deck those are [`src/lib/prints`](https://github.com/davidcode26/TapeDeck/tree/main/src/lib) (one file on the card), [`src/audio/ear`](https://github.com/davidcode26/TapeDeck/tree/main/src/audio) (when to listen and what to do with an answer) and [`src/work/printer`](https://github.com/davidcode26/TapeDeck/tree/main/src/work) (prints made in the background, and copies joined).

## What to expect

- **It would rather say nothing than something wrong.** There is no answer before every song had its turn, and none unless one song is clearly ahead.
- **Nothing has a deadline.** A slow card gets through fewer songs between two blocks of sound; the answer comes later, not wrong.
- **Only at the speed it was recorded.** A record that turns too fast or a sped-up remix isn't recognized.
- **Remixes, edits and live versions are songs of their own.** Two transfers of one tape count as one recording.
- **Steady sound can't be told apart.** Rain or a hum fits everywhere.
- **On the ESP32-S31** its SIMD instructions do the comparing, and only if a check at the start shows that they give what plain C gives. On Apple's chips NEON does it. Everywhere else plain C does.

## Test

The tests make up songs of their own, find them again in noise, and run the example. They need a C compiler and Python 3:

```bash
sh test/run.sh
```

GitHub runs them on Linux for every push, with gcc and with clang.

## Where it lives

AudioPrints was made for [Tape Deck](https://github.com/davidcode26/TapeDeck), which includes this repository as a git submodule in `components/audioprints`. Tape Deck's own tests use it far more than the tests here do.

## License

[Apache License 2.0](LICENSE)
