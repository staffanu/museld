# ac3rf-efm-decode — CLI Reference

`ac3rf-efm-decode` decodes EFM CD audio, AC3-RF surround audio, and the analog FM stereo audio
from laserdisc RF captures.
It is also a reusable C++ library; see `player/src/` for the library source.

For a detailed explanation of how AC3-RF decoding works, see [ac3rf-decoding.md](ac3rf-decoding.md).

## Usage

```
ac3rf-efm-decode [options] <input_file>
```

Multiple input files can be given and are processed in order; each file uses the most recent
input format, sample rate, and output settings, so options can appear between filenames.
Input is read from stdin if no filename is given, or if the filename is `-` (the input format
must then be specified explicitly). An input name may also be an `http://` URL, read with range requests from a web
server that supports them, or `udp://[address]:port` for the live ethadc capture stream (see
the museld reference). Output is written to stdout by default.

`--version` prints the build version (the output of `git describe --always --dirty` at build
time); `--help` lists all options.

## Modes

| Option | Description                                                                       |
|---|-----------------------------------------------------------------------------------|
| `--ac3` | Decode AC3-RF surround audio (the default when no mode option is given)           |
| `--analog` | Decode the analog FM stereo audio from an NTSC RF capture (carriers at 2.3011 and 2.8125 MHz) |
| `--efm` | Decode EFM baseband audio: a CD's RF from a player's test points, or the EFM output of some players. The same 1.7 MHz lowpass as on the RF path precedes the decoder (without it the noise above the EFM band misleads the adaptive equalizer), but no player equalizer |
| `--efm-rf` | Decode EFM from a laserdisc RF capture: a 1.7 MHz lowpass removes the analog audio and video carriers and the player's EFM equalizer (the Sony HIL-C1's) corrects the LD channel before decoding. Not for a CD's RF: that is already equalized, so use `--efm` |
| `--efm-t-values` | Decode EFM T-values from ld-decode (raw run-length encoded EFM symbols; implies u8 input) |
| `--resample <Hz>` | Resample input to the target frequency and write raw u8 output, rescaled from the input's width (no audio decoding; a 4-point interpolator, so mostly a development tool) |

## Input format

| Option | Description |
|---|---|
| `--input-format <fmt>` | Input sample type: `u8`, `s8`, `u16`, `s16`, `u16be`, `s16be`, `lds`, `flac`, `ldf`. Auto-detected from filename extension when omitted. |
| `--sample-freq <Hz>` | Input sample rate in Hz. Default 40 MHz. Write `40e6` or `40000000` — not `40`! |
| `--seek <seconds>` | Skip this many seconds of input before decoding |
| `--duration <seconds>` | Stop after decoding this many seconds of audio |

Format is auto-detected from the filename extension (`.u8`, `.s8`, `.u16`, `.s16`,
`.u16be`, `.s16be`, `.lds`, `.flac`, `.flac.ldf`, `.ldf`, `.oga`, `.ogg`) when no format flag is given.

`lds` and `ldf` are the file formats used by the [ld-decode](https://github.com/happycube/ld-decode)
toolchain: `lds` files contain 10-bit samples packed so that four samples occupy five bytes, and
`ldf` files contain 16-bit samples compressed with FLAC inside an Ogg container. `flac` files
contain 8-, 10- or 16-bit samples in plain FLAC (any width up to 16 bits is read). The extensions are not used consistently in the
wild (plain FLAC `.ldf` files exist), so the container is read from the file's first bytes
whichever of `flac` or `ldf` the name or `--input-format` says; the hint only decides a stream
that starts with neither signature.

Seeking in FLAC input only works if the file contains a seek table in its metadata; one can be
added with the `flac` tool (e.g. `--seekpoint=100x` for 100 evenly spaced seek points).

## Decoding options

| Option | Description |
|---|---|
| `--decimation <n>` | Log₂ of the decimation factor applied before EFM decoding; decimation makes decoding faster. Default: the highest decimation that keeps the sample rate before the fractional resampler above 8 MHz. |
| `--adaptive-filter-size <n>` | Adaptive FIR filter size for the EFM signal. Default 31; 0 disables adaptive filtering. A short filter cannot correct a poorly equalized eye (the EFM of an old player, or a CD's RF, which a laserdisc player's equalizer does not fit), and sizes between about 5 and 23 adapt noisily enough to fail more C1 words than either end on good discs, so use 31 or more, or 3 for the minimum. |
| `--efm-timing <mode>` | Bit rate source of the EFM timing recovery. `sync` (default): the rate is measured from the spacing of the frame sync patterns and the loop's integrator is held within ±1500 ppm of it, so biased timing errors on a noisy or spinning-up input cannot run the clock away. `pll`: the classic second-order loop alone. |
| `--c1-strategy <mode>` | How much the C1 Reed-Solomon stage may correct: `c1` (default; one error or two erasures, otherwise the word is erased for C2), `c2` (also three erasures and two errors), `max` (two errors, no erasure decoding) or `gated` (two errors, accepted only where the slicer was unsure, see `--c1-gate`). Beyond `c1` a wrong correction can slip through to C2. |
| `--c1-gate <n>` | With `--c1-strategy gated`: a two-error correction is accepted only if both corrected symbols rank among the n least reliable of the word's 32 (a single-error correction among the 2n least reliable). Default 8. |
| `--error-concealment <mode>` | Erasure concealment strategy: `none`, `repeat` (repeat previous sample), `li` (linear interpolation), `ar` (autoregressive), `sar` (slower, more advanced autoregressive). Default: `ar`. |
| `--simd` / `--no-simd` | Enable or disable SIMD (AVX/NEON) FIR filtering. Enabled by default on supported hardware. |
| `--cx` | Apply CX noise reduction expansion to the analog audio. There is no video decode here to read the CX flag from the VBI, so choose based on the disc (most discs from the mid-80s on use CX). |

When decoding DTS audio, turn concealment off (`--error-concealment none`): the computed
concealment values are likely worse than the values at erasure positions, which are sometimes
correct.

## Output

| Option | Description                                                                                                     |
|---|-----------------------------------------------------------------------------------------------------------------|
| `--output-filename <file>` | Write decoded audio to this file instead of stdout. Use `-` to select stdout explicitly. |

Output is raw signed 16-bit little-endian stereo PCM at 44.1 kHz (EFM), stereo PCM at
48 kHz (analog), or a 48 kHz AC3 bitstream (after AC3-RF decoding).

The analog decoder squelches a channel whose FM carrier is missing or unreadable — on discs
with AC3-RF the analog right channel is replaced by the AC3 carrier, so only the left
(usually mono or a commentary track) plays.

The analog output level is calibrated 10 dB below the deviation clamp
(`AnalogAudioDemodulator::c_output_level`), which puts the same program at the same
loudness as the disc's EFM track; full ±100 kHz deviation would clip mildly, but real
discs stay well below it.

Output is never written to a terminal: if stdout is a tty, the program refuses to run unless
stdout is forced with `--output-filename -`. When several input files are processed with the same
output file in effect, the output is appended.

## Logging

| Option | Description |
|---|---|
| `--log <level>` | Log verbosity: 0=off, 1=error, 2=warn, 3=info, 4=debug |
| `--log-filename <file>` | Write log output to this file instead of stderr |
| `--reclock-debug-filename <file>` | Write EFM timing recovery debug data to file |
| `--symbol-debug-filename <file>` | Write one 24-float record per EFM symbol slot: the table result, the ML estimate with its runner-up and scores, and the sliced samples, for scoring the symbol decisions against a known stream (`ldstack efmscore`). Slows decoding: the estimate then runs on every symbol. |
| `--concealment-debug-filename <file>` | Write six int16 per output sample: the decoded L/R, the concealed L/R and the erasure flags, to tell concealed samples from decoded ones when scoring the output against a known recording. |
| `--test-noise <sigma>` | Test aid: add white Gaussian noise of this standard deviation (input sample units) before EFM demodulation, to degrade a clean capture reproducibly. |
| `--t-values-output-filename <file>` | Write EFM t-values (run lengths between NRZI transitions) as one unsigned byte per value — the same format as ld-decode `.efm` files. Values are kept in the EFM-legal range 3–11 without changing the total bit count (short runs are merged into the next run, long dropout runs are split into legal chunks), so consumers never lose 588-bit frame alignment. |
| `--circ-debug-filename <file>` | Write the CIRC decoder's frame-by-frame debug dump (data and erasure flags before and after C1 and C2) to a text file. |
| `--subcode-filename <file>` | Write the EFM subcode as text, a line per Q frame and per R-W pack holding something, with a summary at the end (see **Subcode** below). The summary also goes to the log at info level. |
| `--graphics-channels <list>` | Draw only the tile blocks of these CD+G channels (0 to 15, comma separated; all by default). A disc's alternative texts, such as the two languages of an LD-G subtitle track, are each on a channel of their own. |
| `--graphics-filename <prefix>` | Write the CD+G screen drawn by the subcode's graphics packs as `<prefix>-NNNN-<seconds>.png` each time it has changed and stood still for half a second (or kept changing for five seconds), with the list of files in `<prefix>.txt` and an ffconcat script `<prefix>.ffconcat` for ffmpeg to make a movie of them on the audio's timeline (see **Subcode** below). |

The reclock debug file contains binary float triples: the symbol sample used by the Mueller-Müller
timing detector, the computed timing error, and the loop's step adjustment as a fraction of the
nominal step. It can
be plotted with e.g. gnuplot:

```
s=1861950; l=200; plot "reclock.bin" binary format="%float%float%float" every ::s::(s+l) using ($1) with linespoints, \
  "" binary format="%float%float%float" every ::s::(s+l) using ($2*1-1) with points
```

## Subcode

The EFM subcode (IEC 60908 clause 17, one byte per frame in eight channels P to W, 98 frames
to a block) is decoded whenever EFM is, and `--subcode-filename` writes it out. Each line
starts with the time in the EFM stream in seconds. The Q channel gives a line per frame whose
CRC passes:

```
   12.345 Q P ctrl 0000 (audio 2ch no-emphasis copy-prohibited) adr 1 track 03 index 00 time 00:00:74 abs 04:02:38
```

`P` is the P channel's pause flag, `ctrl` the control bits (four channels, data, copy
permitted, pre-emphasis), and the rest depends on ADR: mode 1 is the position (track, index,
time within the track and absolute time, in minutes, seconds and frames of 1/75 s), or in
the lead-in the table of contents, one entry per line (`point a0 first track 01 disc type
00`, `point a1 last track 16`, `point a2 lead-out at 70:22:55`, `track 05 at 18:16:05`);
mode 2 the catalogue number (UPC/EAN); mode 3 the track's ISRC; mode 4, which laserdiscs use
for their digital sound, the same layout as mode 1 with the chapter as the track. An all-zero
Q frame, which the digital sound track of some laserdiscs carries, prints as `Q empty`. The R-W
channels are first deinterleaved as the standard lays them on the disc (a CD drive does this in
its firmware, so CD+G software never sees it): within a pack the symbols 1 and 18, 2 and 5, and 3
and 23 are swapped, and symbol i of a pack is sent i mod 8 packs after its first symbol, so a pack
is whole seven packs after it began. Then one line prints per pack of 24 six-bit symbols that
holds graphics (CD+G and CD+EG, which karaoke discs and the LD-G subtitle track of late laserdiscs
use: the instruction and all 24 symbols), CD-TEXT (the pack's type, track, sequence number and its
twelve text bytes, after its CRC) or another non-zero mode; packs of zeros, of ones (which some
pressings leave the unused channels at) are only counted. Every pack but CD-TEXT's carries the
P parity, a (24,20) Reed-Solomon code over GF(64), which corrects one misread symbol or up to
three the EFM decoder could not read and refuses the rest, so a misread tile is dropped rather
than drawn wrong; the summary counts the packs corrected and those beyond repair. A CD-TEXT pack
is different on both counts: it is not interleaved (it comes whole in its own 24 symbols, which
is how a drive's firmware returns it) and has its own CRC instead of the parity, so it is skipped
when a symbol of it could not be read.

The graphics packs are also drawn. CD+G (the TV graphics of karaoke discs, and of the LD-G
subtitle track on late laserdiscs with digital sound) is a 300 by 216 pixel screen of 4-bit
colour indices into a 16-colour palette, drawn in 6 by 12 pixel tiles with memory and border
presets, two-colour tile blocks (set or exclusive-ored), scrolls by a tile with a fine display
offset, colour table loads and a transparency per colour, 0 opaque to 63 clear, through which
the video shows (a subtitle disc makes everything but the text and its box clear, and the box
half so). Each tile block names a channel, 0 to 15, in the upper bits of its two colour symbols;
a player shows channel 0 and the channels the viewer turns on, which is how a disc offers
alternative texts: Star Trek: Insurrection's LD-G track has its English on channel 1 and its
Japanese on channel 2, nothing on channel 0. `--graphics-channels` picks the channels drawn, and
the summary counts the tile blocks per channel so a disc's channels can be seen before choosing.
`--graphics-filename` writes the screen as a PNG, 300 by 216 RGBA with the alpha from the
transparency table (the border ring included, which a player shows only partly), whenever it has
changed and then stood still for half a second, or has been changing for five seconds, so a
subtitle gives one file and a karaoke picture a few; `<prefix>.txt` lists the files with the
time of each and when the screen last changed. The summary counts the packs drawn and the
packs refused (an unknown instruction or a tile position off the screen, which is what a
misread pack would become without the parity).

### A movie of the screens

To scrub through the graphics against the sound, make a movie of the PNG files. The tool does not
link FFmpeg, so instead of writing the movie it writes `<prefix>.ffconcat`, a script for ffmpeg's
concat demuxer that puts every screen at its time in the stream:

```
ffconcat version 1.0
file 'screen-0000-00000.000.png'
duration 12.586667
file 'screen-0001-00012.587.png'
duration 3.320000
file 'screen-0002-00015.907.png'
duration 4.106667
```

The format is plain text: the header line, then for each file a `file` line with its name and a
`duration` line with the seconds it shows before the next. A PNG is a single frame, so the
duration stretches it over the time until the screen changed again; the first file is always the
blank screen at time zero, so the movie starts with the audio, and the last file's duration runs
to the end of the EFM stream. The names are relative to the script's directory (ffmpeg looks for
them there, and refuses absolute paths unless given `-safe 0`), which is why the PNG files and the
script belong together. The script is the `-i` input of an ffmpeg run, and the decoded audio
(`--output-filename`, 16-bit stereo at 44.1 kHz) the second:

```bash
ac3rf-efm-decode --efm-rf --graphics-filename graphics/screen --output-filename disc.pcm capture.ldf
ffmpeg -i graphics/screen.ffconcat -f s16le -ar 44100 -ac 2 -i disc.pcm -c:v png -c:a flac graphics.mkv
```

`-c:v png` keeps every frame as it is, transparency included, and every frame is a key frame, so
seeking is exact; `-c:a flac` keeps the audio lossless. For a file that plays in a browser, encode
instead with `-c:v libvpx-vp9 -pix_fmt yuva420p -c:a libopus graphics.webm` (VP9 with alpha), or
drop the transparency with `-c:v libx264 -pix_fmt yuv420p -c:a aac graphics.mp4`. The video and
audio come out the same length when the capture was decoded whole; a capture whose EFM track
locks late starts the audio at the lock, as it does the screens, so they stay aligned.

The summary ends the file: the counts of blocks, Q frames read and failed, ADR modes and control
words seen; the table of contents (first and last track, disc type, lead-out, every track's
start and control bits); the tracks seen in the program area with their index range and
absolute time extent; the catalogue number and ISRCs; the CD-TEXT assembled per block from the first good copy of each of its packs, which the lead-in repeats throughout (a `?` marks a character no copy supplied)
(language), type and track; the R-W packs by kind; and the graphics packs by instruction, drawn
and refused.

## Examples

### AC3-RF

Decode AC3-RF from a 40 MHz unsigned 8-bit RF capture, play via a52dec:

```bash
ac3rf-efm-decode capture.u8 | a52dec -o wav | aplay -f S16_LE -r 48000 -c 2
```

Same at 62.5 MHz:

```bash
ac3rf-efm-decode --sample-freq 62500000 capture.u8 | a52dec -o wav | aplay -f S16_LE -r 48000 -c 2
```

Decode AC3-RF from a signed 16-bit lds capture, write the raw AC3 bitstream to a file:

```bash
ac3rf-efm-decode capture.lds --output-filename audio.ac3
```

Decode only 60 seconds starting at 5 minutes in:

```bash
ac3rf-efm-decode --seek 300 --duration 60 capture.u8 | a52dec -o wav > out.wav
```

### EFM

Decode EFM from an RF capture and play immediately (Linux):

```bash
ac3rf-efm-decode --efm-rf capture.u8 | aplay -f S16_LE -r 44100 -c 2
```

Decode EFM from an RF capture and play immediately (macOS):

```bash
ac3rf-efm-decode --efm-rf capture.u8 | ffplay -f s16le -ar 44100 -ch_layout stereo -i pipe:
```

Decode EFM from a FLAC RF capture to a WAV file:

```bash
ac3rf-efm-decode --efm-rf capture.flac | ffmpeg -f s16le -ar 44100 -ch_layout stereo -i pipe: out.wav
```

Decode EFM from a pre-demodulated baseband capture (as captured from a player's EFM output):

```bash
ac3rf-efm-decode --efm capture.s16 | aplay -f S16_LE -r 44100 -c 2
```

Decode EFM-encoded DTS (concealment must be off for DTS):

```bash
ac3rf-efm-decode --efm-rf --error-concealment none video.ldf | ffplay -f dts -i pipe:
```

Try a different error concealment strategy (useful for badly damaged discs):

```bash
ac3rf-efm-decode --efm-rf --error-concealment sar capture.u8 | aplay -f S16_LE -r 44100 -c 2
```

Increase log verbosity to debug EFM timing recovery:

```bash
ac3rf-efm-decode --efm-rf --log 4 capture.u8 > /dev/null
```

Read a CD's or a laserdisc's subcode (table of contents, track positions, CD-TEXT) beside the audio:

```bash
ac3rf-efm-decode --efm-rf --subcode-filename disc.sub --output-filename disc.pcm capture.ldf
```

Draw the graphics of a CD+G disc or a laserdisc's LD-G subtitles as PNG files beside the audio,
then make a movie of them with the audio (see **A movie of the screens** above):

```bash
ac3rf-efm-decode --efm-rf --graphics-filename graphics/screen --output-filename disc.pcm capture.ldf
ffmpeg -i graphics/screen.ffconcat -f s16le -ar 44100 -ac 2 -i disc.pcm -c:v png -c:a flac graphics.mkv
```

Write EFM timing recovery debug data for analysis in Octave/Python:

```bash
ac3rf-efm-decode --efm-rf --reclock-debug-filename reclock.bin capture.u8 > /dev/null
```

### Analog audio

Decode the analog stereo audio from an NTSC RF capture and play it (macOS):

```bash
ac3rf-efm-decode --analog --cx capture.ldf | ffplay -f s16le -ar 48000 -ch_layout stereo -i pipe:
```

### Resampling

Resample a 62.5 MHz capture to 40 MHz (the output is raw u8):

```bash
ac3rf-efm-decode --sample-freq 62500000 --resample 40e6 capture.u8 > resampled.u8
```

## Author and License

Software written by Staffan Ulfberg 2021–2026.

Licensed under the [GNU General Public License](../gpl-3.0.txt), version 3 or (at your option) any later version.
