# museld — Player Reference

## Quick start

Download a sample RF capture and play it:

```console
wget https://madeye.org/ld-captures/public/MUSE-sony-test-disc-makeup-62.5MHz.rf.s16
./player/build-release/src/museld MUSE-sony-test-disc-makeup-62.5MHz.rf.s16
```

![MUSE test picture](../test-picture.png)

## Hardware compatibility

museld needs a GPU with Vulkan support and current drivers (on macOS and tvOS it reaches the GPU
through the bundled MoltenVK).  The decode is bound by the GPU, in the RF demodulation of the
input blocks, and that cost grows with the square of the sample rate: MUSE captures at 62.5 MHz
are the demanding case, and NTSC and PAL captures at 40 MHz take well under half the GPU work.
The CPU side is the input -- decoding FLAC (`.ldf`) is the one expensive part, the raw formats
cost almost nothing -- and the reader's timebase, about a millisecond per frame.

In practice any laptop or desktop of the last few years with a reasonable integrated GPU plays
NTSC and PAL, and MUSE wants an Apple M-series machine, a recent Intel or AMD integrated GPU, or
a discrete GPU of any vintage.  The 2017 Apple TV 4K plays NTSC and PAL with margin and MUSE at
real time, from FLAC as well as raw captures (its libFLAC is patched with a NEON prediction
routine to get there), with a later Apple TV the comfortable choice.

Machines measured on MUSE, where 30 frames per second is real time (`--no-sync` lifts the pacing
and the performance log reports the rate the machine reaches):

| Machine | MUSE performance |
|---|---|
| Apple MacBook Pro M2 (8/10 core) | 40+ fps |
| Apple iMac 27" 2017 (Radeon Pro 580) | 80+ fps |
| Lenovo ThinkPad X1 Carbon Gen 9 (i7-1185G7) | 70+ fps cold, drops near 30 fps when throttling |
| Asus PN51 Mini PC (Ryzen 3 5300U) | real time (the author's playback machine) |
| Apple TV 4K 2017 (A10X) | real time |

Too slow for MUSE: NVIDIA Jetson Nano, Raspberry Pi 5 (1–5 fps).

## Input options

| Option | Description |
|---|---|
| `--input-format <fmt>` | Input sample type: `u8`, `s8`, `u16`, `s16`, `u16be`, `s16be`, `lds`, `flac`, `ldf`. Auto-detected from the filename extension, or failing that from the file contents (or, for a `udp://` stream, from its packets). `flac` is plain FLAC and `ldf` FLAC in an Ogg container, but the two are told apart by the file's first bytes, so a plain FLAC `.ldf` (or an Ogg `.flac`, `.oga` or `.ogg`) plays without a flag. |
| `--input-type <type>` | Input type: `muse-rf`, `ntsc-rf`, `pal-rf`, `muse-16`, `muse-os`, or `auto` (the default): detect the type from the file contents. |
| `--sample-freq <Hz>` | Sets the input sample rate. Measured from the file contents when omitted. |
| `--probe` | Print what content-based detection finds for each following input file (sample format, RF type, sample rate, and a ready-to-paste option line) instead of decoding it. |

The input types:

- `muse-rf` — RF from the disc surface (or a player's RF tap) of a MUSE Hi-Vision laserdisc, typically captured at 62.5 MHz.
- `ntsc-rf` — RF of a standard NTSC laserdisc, typically a DomesDay Duplicator capture at 40 MHz.
- `pal-rf` — RF of a PAL laserdisc, decoded in colour (see the PAL notes below).
- `muse-16` — MUSE baseband resampled to exactly one sample per pixel at 16.2 MHz, phase locked to the line structure (480 samples per line). This is museld's own intermediate format, produced with `--write-muse16` (see below); `--sample-freq` does not apply.
- `muse-os` — MUSE baseband (a player's output, before any resampling) captured at an arbitrary rate, e.g. an oscilloscope capture at 50 MHz. The reader's timebase locks to it like to RF, but skips the FM demodulation.

By default museld detects everything the options leave open and plays the file with whatever it
finds: the input type, the sample rate (unless `--sample-freq` was given -- and with an explicit
`--input-type` the rate is measured under that type, which works even for captures the classifier
finds ambiguous), and the sample format (when the extension is not recognized). Files whose
measurements are ambiguous are refused rather than guessed at; `--probe` shows the numbers behind
the verdict. The three are independent: whatever `--input-type`, `--sample-freq` and
`--input-format` (or the extension) give is used as given and never measured, and only the rest
is detected.

Detection works on live input too (a pipe, a fifo, the `udp://` stream): the samples are read
window after window until the verdict is clear, so museld can be started before the disc plays
and waits through whatever comes before. A weak verdict is waited out: black pictures or a
player seeking give the line period little to lock on, and its estimate then wanders a few
percent per window, so detection goes on until the structure is clear or the line period has
held still for eight windows, and after some 150 windows (about 20 s) it warns and takes the
best it saw. A clear structure is not taken at once either, but when the two windows after it
repeat its line period: a disc spinning up shows clear lines from about half speed on, and the
sample rate measured there is off by as much as the disc's speed is. The sample format, when
it has to be found, is settled on a window with clear lines on a video carrier only, since it
cannot be changed afterwards: the window in which a disc's signal begins, and what a player
puts out just after stopping a disc, both look like a signal under the wrong format. With `--sample-freq` given, a type is taken only when the line period measured
is that type's at that rate (within 3 %, which allows a disc spinning up): what a player
without a disc puts out is then not mistaken for a disc of some type. What detection reads
from a live input is not played; it is at most a second of a clear signal that keeps coming (a
few seconds when the sample format has to be found by trying every format, as for a capture
whose carrier sits high in the band, like NTSC at 30 MHz). A file is instead sampled at a few
positions spread over its length, which keeps a lead-in or a dropout from deciding.

### Network input

The input can be a URL instead of a file:

| Input | What it is |
|---|---|
| `http://host[:port]/path/capture.ldf` | A capture on a web server. The bytes are fetched with HTTP range requests, so seeking and content detection work as for a local file. The server has to honour `Range` (nginx, Apache and Synology's Web Station do; Python's `http.server` does not). Plain http only. |
| `udp://[address]:port` | A live capture stream over UDP, received on that port (bound on all interfaces unless an address is given), from a network-attached capture device still under development. Experimental; the stream format is a proposal, described in `docs/udp-capture-stream.md`. The sample format and rate come from the stream itself, and the input type is detected from the first samples unless `--input-type` says. |

A network stream is live like a fifo: `--seek` does not apply, and the player has to keep up.
A file over http is not live: it plays like a local file, including seeking with the arrow keys.

Detection reads a few short stretches spread across the file
and takes well under a second: the sample format is whichever interpretation of the bytes looks
like a band-limited signal, the line period in samples comes from the periodicity of the FM
carrier's instantaneous frequency; standard definition against MUSE is decided by the carrier's
mean cycles-per-line, and NTSC against PAL by the lines between vertical sync groups (262.5 or
312.5), with the 2.3 MHz NTSC analog audio carrier as the tie breaker. The line period then fixes
the sample rate (NTSC lines at 15.734 kHz, PAL at 15.625, MUSE at 33.75), snapped to a common capture rate when one is
within about a percent.

```console
$ museld --probe capture.lds
capture.lds:
  sample format: lds
  line period 2542.4 samples (correlation 0.88), carrier 518 cycles/line, audio carrier 6239x background
  detected: ntsc-rf at 40 MHz
  suggested: --input-format lds --input-type ntsc-rf --sample-freq 40e6
```

Any argument not starting with `-` is an input filename. Several files can be given, with other
options in between; each file is played with the most recent options in effect, so files with
different formats can be played back to back, and a `--write` file continues across them (see the
option). An argument starting with `!` is ignored, which is practical for temporarily disabling
options when reusing long command lines.

Because the options in effect are the ones seen so far, **every option must come before the file
it applies to**. An option placed after a filename applies only to later files, and options after
the last filename have no effect, which museld warns about:

```console
# both files play with --no-dropout; the second one is also NTSC at 40 MHz
museld --no-dropout muse.ldf --input-type ntsc-rf --sample-freq 40e6 ntsc.ldf

# WRONG: --no-dropout comes too late, and museld says so
museld muse.ldf --no-dropout
#   Warning: this option came after the last input file and had no effect: --no-dropout
```

### Piped input

The input can be piped in. `-` names the standard input, and when no file is given at all and
stdin is a pipe or a redirected file, that is played too, with the options that came last:

```
capture-program | museld -
capture-program | museld --input-type ntsc-rf --sample-freq 40e6 --input-format s16
museld < capture.lds
```

This is also the way to feed museld from a capture program on Windows, which has no `mkfifo`.
A pipe (or a FIFO given by name, as made by `mkfifo`) is live: museld assumes the data is produced
in real time, e.g. by a capture program such as picostream, and playback follows the incoming
data rate. An empty pipe means waiting rather than end of file (a FIFO is even waited through
its writer going away and coming back; a pipe on stdin ends when its writer does), a field is
dropped if the input buffers fill up, and the OS pipe buffer size is increased (Linux). Seeking
is not possible with live input, and `--seek` is refused. A file redirected into stdin is not
live: it plays like a file named on the command line, seeking included. Being live has nothing
to do with speed: a file piped through `cat` arrives faster than real time and loses the fields
the decoder cannot keep up with, so play files by name.

### Changing discs on a live input

A live input whose type was detected (no `--input-type`) is watched for a change of type
while it plays, for the decoder-box setup where the player is fed discs of any standard. The
demodulator hands every few seconds of samples to a content watch, which classifies them the
way the probe does (carrier frequency, line period, field period); when three consecutive
chunks agree on another type, the player is rebuilt for it on the same stream, keeping the
window. While the reader has no sync, or most of a frame's lines have no sync pulse (a
player with no disc gives noise), the watch looks every second, the picture is blanked with
`NO SIGNAL` in the OSD, the reader drops its lattice after half a second so the next disc is
acquired afresh, and the analog-to-EFM audio fallback waits; a new disc of the same
standard is re-acquired within about a second of its signal. A switch of standard comes
three seconds after the first chunk that classifies as the new type, which on a disc
spinning up is five or six seconds after its signal appears (the first seconds classify as
nothing, or as the type at a line rate off the stream's, which is disregarded), and
anything the old demodulator had buffered at that moment is skipped. The sample rate is the
stream's and never changes, so for MUSE to be among the possibilities the capture must run at
a rate that suits MUSE (62.5 MHz, say); `--write` records one type and stops at a switch.
This was checked on the ethadc UDP stream with disc changes made from captures
(`tools/compound-capture.py`, the tool's comment has the recipe).

## Playback options

| Option | Description |
|---|---|
| `--efm` | Use EFM data for audio instead of the MUSE audio, or of the NTSC analog audio (RF input only). A DTS bitstream on the track (DTS laserdiscs) is detected and decoded automatically. |
| `--ac3` | NTSC: use the AC3-RF surround track (RF input only; decoding requires an FFmpeg build — without it the track is silent). All 5.1 channels go to the audio device, and `--write` files carry the original AC3 bitstream (stream copy, no transcode). |
| `--analog` | NTSC/PAL: keep the analog audio track even when no carrier is heard. Without it, a disc whose analog carriers are absent (a digital-only PAL disc) switches to the EFM track once the analog demodulator has been squelched on both channels for two seconds, with "EFM AUDIO (NO ANALOG)" on the OSD. The switch is provisional: if the EFM decoder has not locked within 2.5 s the disc has no EFM track either (a capture that starts before the player's carriers are up), and the analog track comes back with "ANALOG AUDIO (NO EFM)". `--efm`, `--ac3`, a track chosen with the A key or the menu, or one remembered for the disc turn the automatic choice off. |
| `--audio-channels <mode>` | The channels heard of two-channel audio: `stereo` (default), `left` or `right`, for a bilingual disc with a language per channel -- what the B key cycles. Remembered per disc. `--write` files keep both channels whatever the mode |
| `--efm-filter-size <n>` | Number of taps in the adaptive FIR filter ahead of the EFM timing detector (default 31, 0 disables it). A short filter cannot correct a poorly equalized eye, and sizes between about 5 and 23 adapt noisily and did worse than both ends on good discs; the default is the shortest length that was at least as good as 3 taps on every capture tried. Try 63 or more when a distorted signal causes many errors; the same setting as `ac3rf-efm-decode --adaptive-filter-size`. The E key cycles it during playback. |
| `--no-video` / `--no-audio` | Do not decode video, or audio, at all (not merely silence the output): a `--write` file made with `--no-audio` has an empty audio stream |
| `--no-sync` | Display frames as fast as possible (benchmark mode). Without it playback runs at real time: the display's refresh sets the cadence when it matches the field rate (NTSC on a 60 Hz display), with the clock as a guard a few fields behind in case the refresh stops pacing (macOS does not block on it while the window is covered or minimized); slower material (PAL on 60 Hz) is paced by the clock itself |
| `--no-keys` | Ignore the keyboard and open the window without taking input focus. For runs made beside other work (measurements, scripts): nothing typed into another window can pause or change the decode. The window's close button still quits. |
| `--no-state` | Neither read nor write what museld remembers between runs (the browser's recent addresses and last directory, and per disc the aspect, overscan, audio track and subtitle choices, see the file browser section): the run starts from the options alone and leaves no record. For tests, measurements and picture comparisons; the regression suite passes it |
| `--full-frames-only` | Skip every other field update (reduces CPU/GPU load) |
| `--all-fields` | Update display at 60 Hz (default) |
| `--full-screen` | Start full screen (at the monitor's current mode; the picture is scaled to it) |
| `--aspect <mode>` | How the picture is fitted to the window — same as the F key. `normal` (default) keeps its shape, 16:9 for MUSE and 4:3 for NTSC, with black bars where the window is wider or taller; `zoom` fills the window and crops what overflows, which shows a letterboxed film full width on a wide screen; `squeeze` is for anamorphic NTSC discs, whose 4:3 frame holds a 16:9 picture squeezed horizontally; `stretch` fills the window ignoring the shape |
| `--overscan <percent>` | How much of the edges to hide, as a TV does — same as the O key. `0` (default) shows the standard picture: for NTSC the part of the decoded image that is exactly 4:3, which leaves out the blanking margins at the sides (black on most discs); for MUSE all but four columns (a luma sample and a third) at each end of the line, where the discs carry the transients of their mastering chain next to the sync and the guard sample (a bright or dark column, varying from disc to disc, that a real decoder shows too). A percentage hides that much more in each dimension, half on either side (`5` shows the central 95 %). `full` shows the whole decoded image, margins included |
| `--seek <seconds>` | Seek to position before starting playback. A position past the end of the file is an error (an interactive seek past the end is ignored instead) |
| `--chapter <n>` | Start playing at chapter `n`, found by searching the capture for its chapter codes (see below); after `--seek`, if given |
| `--time <h:mm:ss>` | Start playing at this time of the disc's time code (CLV discs; `mm:ss` also accepted), found like a chapter |
| `--frame <n>` | Start playing at frame `n` of a CAV disc, or of a MUSE CLV disc (whose disc code numbers its frames too), found like a chapter |
| `--pause` | Start paused |
| `--repeat` | Play the file again from its start when it ends, until stopped; the R key toggles it, and the choice is remembered per disc. Not for a live input |
| `--export-frame <file>` | Save one decoded frame as PNG to `<file>` and quit. Combine with `--export-frame-at` to give the decoder (sync lock, adaptive equaliser, motion detection) a warm-up run from the `--seek` position. |
| `--export-frame-at <seconds>` | Stream position of the frame saved by `--export-frame` (absolute, same units as `--seek` — not a delay after it). Default: the first decoded frame. |
| `--no-dropout` / `--highlight-dropout` | Disable dropout concealment, or highlight dropouts instead of concealing them (see below) |
| `--write-muse16 <file>` | Re-encode input to the 16.2 MHz format (see below) |
| `--write <file>` | Write decoded video and audio to a media file (requires FFmpeg ≥ 7.1). The file stays open from one input to the next as long as the name stays the same, so the sides of a disc given as consecutive inputs come out as one continuous file; an input that decodes to another picture size, frame rate or audio stream kind than the file was opened with is refused, and a new `--write` name ends the file and starts another. The file also says where on the disc it is: its start timecode is the disc's time at the first frame (non-drop, counted in the file's frame rate; a file that begins before the programme, as a capture of a side from its start does, has a start before zero, written wrapped below 24 hours, `23:59:58:26` for 1.13 s before zero, so the timecode passes `00:00:00:00` where the disc's time does), and the disc's chapters are chapter marks, the stretch before the first one a chapter named Start. `ffprobe -show_entries stream_tags=timecode:format_tags=timecode -show_chapters` prints both. An NTSC input's closed captions (see below) go into a text subtitle stream (SubRip in Matroska, 3GPP timed text in MP4), present but empty on a disc without captions. The timecode is taken from the first half second of frames whose disc code runs steadily, so a player's jump back during spin-up does not set it; a disc without a time code, or one that gives none in the first minute (the first few seconds for the lossless preset), leaves the file without a timecode |
| `--write-audio <tracks>` | The audio streams of the `--write` file, a comma-separated list of `analog`, `efm` and `ac3` on NTSC/PAL, or of `muse` and `efm` on MUSE, in the order the streams are to have, each titled by its track. Every listed track is demodulated and decoded besides the one played, the AC3 track as its original bitstream and the others as PCM, each kept in sync with the video clock on its own; a listed track the disc does not have gives a silent stream, and the sound of a track is written as the disc carries it (the analog track of an AC3 disc is its left channel with a silent right). Without the option the file has one stream, the track played. The extra decoding slows a batch render: the AC3 clip of the regression set renders three tracks about 17 % slower than one |
| `--write-overscan <percent>` | Crop the `--write` file as `--overscan` crops the display: `0` writes the standard picture (for NTSC and PAL the 4:3 picture without the blanking margins, 748 columns of the 764; for MUSE the line without the four columns at each end), a percentage that much less in each dimension, `full` (default) the whole decoded image. For a file to watch in a player that cannot hide the edges itself. The crop is on even pixel edges, the display aspect in the metadata follows it, and the frame count, timecode and chapters are unchanged |
| `--write-preset <preset>` | Media file preset: `standard` (H.264 + AAC in MP4, default) or `archival` (lossless FFV1 16-bit + PCM in Matroska). Container and codecs come from the preset, not the filename extension. |
| `--write-duration <seconds>` | Stop an input after writing this much of its video (default: run to the end of the input); the file is finalized when the last input ends |
| `--log <spec>` | Log level per category, e.g. `A3V4` (Audio=Info, Video=Debug). Categories: M P A V D I O; levels 0–4 = Off Error Warn Info Debug. `MUSELD_LOG` in the environment is the same specification, applied first, which is how the Apple TV app, which has no command line, is made to log |
| `--benchmark-shaders` | Print GPU shader timing statistics |
| `--eq <mode>` | MUSE adaptive equaliser mode: `on` (default, taps adapt continuously via LMS), `frozen` (use current taps without further adaptation), `off` (bypass the equaliser) |
| `--field-interpolation <mode>` | Initial de-interlacing mode: `normal` (motion-adaptive), `intra-field`, or `inter-frame` — same as keys 1/2/3 |
| `--no-3d-comb` | Start with the temporal Y/C separation off (spatial 3-line comb everywhere) — same as key 4 |
| `--no-click-repair` | MUSE: leave the demodulator's cycle slips unrepaired (see the MUSE data flow below) |
| `--no-edge-directed` | NTSC/PAL: interpolate the moving parts of the picture from the two vertical neighbours only, instead of along the local edge direction (see the de-interlacing notes below) |
| `--nr <level>` | NTSC/PAL: temporal noise reduction, `off` (default), `low` or `high` — same as key 6. A first-order recursion over the fields on the decoded luma and chroma, gated per pixel by the motion masks that also gate the de-interlacer's weave, so only the still parts of the picture are averaged and nothing that moves is smeared. Low keeps half of the previous output, high three quarters; on still parts that is about 5 and 8 dB less noise on top of the 3D comb's frame averaging. The price is a trail of a few fields behind anything the motion detector misses, such as a slow fade or very low-contrast motion in noise. |
| `--no-film-mode` | NTSC: start with the film mode off instead of auto — same as key 5 |
| `--black-level <mode>` | NTSC: where the disc puts black — `auto` (default) reads it off the picture, `m` forces NTSC-M (US discs: 7.5 IRE above blanking), `j` forces NTSC-J (Japanese discs: black at blanking). Same as the J key. Wrong in the M direction, a Japanese disc loses its darkest 7.5 IRE; wrong in the J direction, a US disc shows black as dark grey and slightly desaturated |
| `--tint <degrees>` | NTSC/PAL: rotate the chroma hue. Added to the decoder's calibrated angle; compensates source-dependent differential phase (player and disc), like a TV's tint control. The K and L keys adjust it while playing, and the setting is remembered per disc |
| `--saturation <factor>` | NTSC: scale the chroma gain (default 1.0, applied on top of the burst-referenced AGC) |
| `--cx <mode>` | NTSC analog audio CX expansion: `auto` (default, follow the disc's VBI flag), `on`, or `off` — same as the X key. `off` is also how to record the un-expanded signal for comparisons |
| `--subtitles-file <file.srt>` | Start with this file (a path or an `http://` address) as the primary subtitle track; it need not match the naming pattern below |
| `--subtitle-offset <seconds>` | Delay the subtitles by this much; negative shows them earlier. Useful for tracks timed against a `--write` render rather than the disc's own time code (the render's start timecode is that difference: subtitle time on the disc = time in the file + start timecode) |
| `--subtitle-font <file.ttf>` | Override the default subtitle font (bundled Noto Sans JP) |

SRT subtitles need no option: the tracks are the `.srt` files next to the input whose names
start with the input's name minus its extension (`capture.srt`, `capture.ja.srt`, … for
`capture.raw`), on the file system or, for an `http://` input, in the web server's index of the
capture's directory, as the file browser lists it. The first one alphabetically starts as the
primary (bottom) track; the `[` and `]` keys cycle the primary and secondary (top) track through
all of them, and the choice, "off" included, is remembered per disc. They are synced to the
disc's own time code, or to the playback position when the capture carries no disc code
(baseband captures usually do not). A file whose label is a live track's, `capture.CC.srt` from
`--cc-write` beside an NTSC disc's live CC track, is left out, the live track being the same
captions.

### Closed captions (NTSC)

NTSC discs mastered with EIA-608 closed captions (line 21) are decoded during
playback into a live "CC" subtitle track — no option needed; select it with the
`[` and `]` keys like any other track. Pop-on, roll-up and paint-on captions
are supported; the channel-2 services and field 2 (CC3/CC4, XDS) are not.

| Option | Description |
|---|---|
| `--cc-write` | Save the captions collected during playback at exit as `<input>.CC.srt` next to the input, with their original on-screen timing — it is found on the next playback of a capture that is not NTSC RF (where the live CC track is the same captions) |

A `--write` file carries the captions as a subtitle stream as well, timed against the file.

### LD-G graphics (NTSC and PAL)

Some laserdiscs carry graphics in the subcode of their digital sound track, the CD+G
format of karaoke CDs: the LD-G subtitle track of late Pioneer Japan film discs (LDDB lists
it as "CC/LD-G") and the lyrics of LD-G karaoke discs. They come with the EFM track, so museld
shows them while that is the audio played (`--efm`, the A key), and draws the 300 by 216 pixel
screen over the standard picture, with the
transparency the disc sets per colour, below any text subtitles, so a caption track and the
LD-G track can be compared at once. The disc positions its graphics itself, which is why they
are a layer of their own and not a subtitle track.

A disc offers alternative texts as CD+G channels, 0 to 15, each tile block naming its channel:
Star Trek: Insurrection puts its English subtitles on channel 1 and its Japanese on channel 2
and nothing on channel 0. A player shows channel 0 and the channels the viewer turns on, and so
does museld: the menu's Subtitles page lists a toggle for every channel the disc has used so
far (they appear as the disc sends them, and the log notes them), and the set is remembered per
disc.

| Option | Description |
|---|---|
| `--ldg <list>` | The channels drawn, numbers 0 to 15 comma separated, or `off`; channel 0 alone by default, as a player shows it |

With the analog track playing the graphics are not decoded: the EFM demodulation they need
is the costlier of the two, and the Apple TV cannot run both in real time. The decoder keeps
the screen in step with the sound it came with; a change of channels takes effect at the next
frame decoded, not on a paused picture. The graphics are drawn on the screen only: a `--write`
file does not carry them, and `--export-frame` takes them with `MUSELD_EXPORT_OVERLAYS=1`.
The graphics are not read on MUSE discs. `ac3rf-efm-decode --graphics-filename` writes the same
screens as PNG files and a movie of them (see its reference).

### Disc signature

`--signature-write FILE` records the picture signature of a disc while it plays, from a
capture or a live input: for every frame read, the mean level of the frame buffer over a 16 by
12 grid of blocks per field (the inner part of the picture, taken before the colour decoding,
so the decode settings do not change it), with the frame's disc code. Two plays of one disc
give the same numbers at the same disc frame, which is meant for recognizing a disc as it
plays, to pick its subtitles; so far only the recording exists. The file is 776 bytes per
frame (about 80 MB for an hour of NTSC); its layout is described in
`player/src/signature/DiscSignature.h`. `tools/disc-signature-compare.py A B` pairs the
frames of two recordings by disc frame and reports how well windows of them agree, against
windows taken from different places.

### Live subtitle OCR and translation (experimental)

Discs with burned-in subtitles can be read and translated during playback. This
needs a build with OCR support (`USE_OCR`, on by default, requires ONNX Runtime; the full
release packages have it, the minimal ones do not) and the PP-OCR text
detection and recognition models as `.onnx` files (with "det" and "rec" in
their names) in a directory of your choice.

Use the RapidOCR conversions of the PP-OCR models — museld reads the character
dictionary embedded in their ONNX metadata, which raw PaddleOCR exports lack.
The [RapidOCR model collection on Hugging Face](https://huggingface.co/SWHL/RapidOCR)
hosts them; the default Chinese/Japanese pair is:

```
mkdir ocr-models && cd ocr-models
curl -LO https://huggingface.co/SWHL/RapidOCR/resolve/main/PP-OCRv4/ch_PP-OCRv4_det_infer.onnx
curl -LO https://huggingface.co/SWHL/RapidOCR/resolve/main/PP-OCRv4/ch_PP-OCRv4_rec_infer.onnx
```

then play with `--ocr ocr-models`. Recognition models for other scripts
(latin, korean, cyrillic, …) live in the same repository; the detection model
is script-independent. On a successful start, `--log M3` logs
`OCR models loaded, N character classes`.

| Option | Description |
|---|---|
| `--ocr <dir>` | OCR the burned-in subtitles into a live "OCR" subtitle track, selectable like any file track with the `[` and `]` keys. `<dir>` holds the detection and recognition models; the recognition model decides the alphabet (PaddleOCR publishes per-script models: the default Chinese/Japanese one, `latin`, `korean`, `cyrillic`, …) |
| `--ocr-script <script>` | Script a text row must contain to count as a subtitle, dropping film credits and stray detections: `cjk` (default; Japanese and Chinese), `latin`, or `any` (keep everything) |
| `--ocr-translate <url>` | Translate the OCR track into a live translated track via the OpenAI-compatible server at `<url>` (llama.cpp, Ollama, vLLM, …; e.g. `http://localhost:11434`). `$OPENAI_API_KEY` is sent as a bearer token if set. Each cue is translated with a rolling window of the recent dialogue as context |
| `--ocr-translate-model <name>` | Model to use (default: the first one the server reports) |
| `--ocr-language <name>` | Language of the burned-in subtitles, for the translation prompt (default Japanese) |
| `--ocr-translate-to <name>` | Language to translate into (default English). The live track and the saved file are named after its first two letters ("OCR-EN", "OCR-SV", …) |
| `--ocr-write` | Save the collected cues at exit as `<input>.OCR.srt` (and `<input>.OCR-XX.srt` with `--ocr-translate`) next to the input, with the cues' original on-screen timing — they are found on the next playback, so one watched pass extracts a finished subtitle pair |

The OCR watches the bottom of the frame and runs only when the subtitle area
changes, so the model cost is per cue, not per frame. Text appears on the live
tracks with a small lag (OCR plus translation, typically around a second); a
cue that appeared late is kept up correspondingly longer. Translating into a
language whose script the bundled font does not cover may need
`--subtitle-font`.

**PAL discs** (`pal-rf`) are decoded with spatial and temporal combs as NTSC is, with the
Philips code (chapter, CLV time, picture number) and the analog or EFM track: PAL discs carry one
or the other, so a disc without analog carriers switches to the EFM track by itself (`--efm` and
`--analog` choose). `--write` tags the colour metadata BT.470BG and writes 50 frames/s, one per
field, or 25 with `--full-frames-only`, as 59.94/29.97 for NTSC. `docs/pal-decoding.md` describes
the decoder and what it was calibrated against.

**Dropouts** (RF input): the default is to conceal detected dropouts. `--no-dropout` leaves them
untouched; `--highlight-dropout` paints them red (dropout in the luminance area) or green
(dropout in the color area). The D key cycles between the three modes during playback.

A flag from the RF detector is kept only where the demodulated video shows the damage, a sample
within ten columns pinned outside the signal range after de-emphasis: on a noisy PAL disc the
envelope dips and slews on bright detail over a weak carrier just as on real dropouts, and three
flags in five were on clean picture before this check; a run of samples at the clamp starts a
flag by itself, since the detector's flag comes a few samples after the hole it marks. On NTSC and PAL a defect is a pixel the RF detector flagged, or one whose level is illegal (far
below blanking or above peak white, which a demodulator produces where the carrier faltered too
briefly for the detector), including the tails such a hole leaves. The repair is temporal where
the surroundings are still -- the same pixel of the stiller neighbour frame, decoded in place,
unless that frame has a hole of its own nearby, whose tail it would copy -- and spatial otherwise: the average of the neighbouring lines for a flagged pixel, the nearest
healthy line for an illegal level. Whether the surroundings are still is read from the motion
masks on the nearest clean lines above and below, never at the pixel itself, which the defect
makes look like motion whatever the scene does. An illegal level that does not differ from the
neighbouring frames is left alone: that is picture content, typically a title stroke overshooting
on noise. (The Big Day PAL capture in the stu sample set has hundreds of small sky dropouts, and
the hang-glider shot at pictures 3577-3700 exercises both repairs.)

Both MUSE and NTSC detect dropouts from the RF envelope (`detect_dropouts_envelope.comp`), the way
hardware players do: a dropout is a collapse of the carrier amplitude, whatever the demodulated
value happens to be. The local envelope is compared against the same position on the neighbouring
lines and against a long strided average, so no absolute threshold or per-capture gain calibration
is needed; the more sensitive line-referenced condition additionally requires the demodulated
signal to have gone noisy.

The two paths use quite different thresholds, because the legal envelope variation is
format-specific. MUSE deviates far enough that picture content alone roughly halves the envelope
power between black and peak white, so its ratios are set well below NTSC's — see the comment in
`MuseRfDemodulator.cpp` for the measurements behind them. MUSE previously used a plain value
threshold on the demodulated signal, which could not tell bright detail from a dropout and
concealed white-on-black titles away as if they were dropouts.

There is a lot of room between the two cases, so the thresholds are not a compromise: content
takes the envelope down to about 0.16 of the local median at worst, while the real dropouts in
the quick start's sample capture (around 55.5–56.1 s) reach 0.0036. That capture is the one
to reach for when working on dropout handling — it has a disc blemish that is struck once per
revolution for about 18 frames.

**NTSC Y/C separation and de-interlacing**: the decoder banks four composite frames and displays
one frame behind the input (audio is delayed to match). Per-pixel directional motion masks select,
for each side, between temporal Y/C separation against the still neighbouring frames (a 3D comb:
full vertical resolution, no dot crawl) and the 3-line spatial comb where the picture moves. The
spatial comb only acts on the band around the subcarrier: the luma is the composite less that
band of the comb's chroma estimate, so horizontal edges and thin strokes keep their vertical
sharpness, and only fine horizontal detail is averaged over the lines. Still parts average that
luma over the three frames as well, which is where most of the noise reduction comes from. The
same masks drive motion-adaptive de-interlacing: still parts weave the previous field, moving
parts are interpolated from the current field (keys 1/2/3 select adaptive/bob/weave). That
interpolation follows the local edge: for each missing pixel the rows above and below are
compared along the vertical and along diagonals up to two pixels of shift either way, and the
pair that matches best is averaged, so a diagonal edge in motion comes out as a line rather
than a staircase. A diagonal has to beat the vertical by a margin above the noise, its match
has to run across an edge on both rows (the end of a horizontal stroke offers a match of two
flat stretches, which would cut the stroke short), and the result is held within the range of
the nearest pixels of the two rows, which keeps noise and strokes thinner than the line pitch
from steering it; `--no-edge-directed` is the plain vertical average for comparison.

**NTSC reverse telecine (film mode)**: film-sourced discs carry 24 fps film as a 3:2 field
cadence, where one field in five repeats the same-parity field of the previous frame. The decoder
detects that cadence from the picture itself (the VBI white flag is written on every frame on real
discs and carries no cadence information) and, while locked, pairs each field with the field it
shares a film frame with: full vertical resolution with none of the motion-adaptive compromises.
Fields that start a new film frame re-show the previous, completed film frame — the presentation
3:2 timing asks for anyway — at the cost of one field of latency. The lock engages after about
half a second of unambiguous cadence, coasts through cuts and static scenes, drops within two
missed repeats when the cadence breaks (film/video splices), and any frame whose expected repeat
is missing falls back to the motion-adaptive path on its own. Lock transitions are logged at
`--log D3`. Key 5 switches between auto and off; it is only active in the `normal` de-interlacing
mode with all fields decoded. The disc code overlay (V key) shows the state: `Telecine: off`,
`Telecine: searching` (watching, nothing detected), or `Telecine: 3:2 locked`. PAL film discs
carry a 2:2 cadence instead, one film frame per video frame with no repeated field, so the
evidence is which of the two adjacent-field pairings weaves without combing while the picture
moves: the frame's own two fields, or the previous frame's second field with this frame's first.
Four moving frames that agree lock it (`Telecine: 2:2 locked`, with the pairing `F1+F2` or
`F2+F1` shown when paused), stills neither lock nor unlock, video-sourced material combs in both
pairings and never locks, and two contradicting moving frames in a row, as at a cut on an odd
field, unlock it until the new pairing has shown itself. When paused,
the locked line also shows what the displayed field is, e.g. `Telecine: 3:2 locked A weave` — the letter is the film
frame within the (A1A2)(A3B1)(B2C1)(C2C3)(D1D2) pulldown cycle the output currently shows (step
with N to watch its 3, 2, 3, 2 rhythm), `hold` marks the fields that re-show the previous film
frame, and `adapt` a locked frame whose missing repeat made it fall back to the motion-adaptive
path.

**Chapters, times and frames**: laserdisc frames carry their chapter number (the VBI codes
for NTSC/PAL, the line 564 disc code for MUSE) on discs that have chapters, and their position
as the disc counts it: a time code on CLV discs, a frame number on CAV discs.  A MUSE disc
numbers its frames on CLV discs too and has no time code: its time is counted from the frame
number, 30 to the second, the disc code display (V) shows both, G asks for the time and
`--frame` takes the number.  A chapter index
exists only on some discs, in the lead-in, which captures usually leave out, and `museld`
doesn't read it.  The Up and Down keys, and `--chapter`, therefore search iteratively for the
chapter boundary: this typically takes less than a second.  Down goes to the start of the
current chapter, or, within the first seconds of it, to the chapter before.  Going to a time
or a frame by number, as a player's remote does, is the G key (H for a chapter), or the menu's Playback page,
whose Time (Frame on a CAV disc) and Chapter lines show where playback is, step it with Left
and Right as the keys do (10 seconds, a chapter) and open a number entry on select; `--time`
and `--frame` do the same from the command line.  The number is set like a clock, the cursor on one digit, Up and Down
changing it, Left and Right moving between the digits, select going there and back
cancelling, starting from where playback is, so a jump nearby changes a digit or two; a
keyboard types the digits straight in, Return goes, Escape cancels.  The cursor starts on the
first digit, so a number is typed in full with its leading zeros (frame 1501 as 01501); Left
from there wraps to the last digit.  The search takes two or
three probes and lands on the frame asked for (within a fraction of a second on a CLV disc
whose time code has no picture numbers), paused if playback was paused, as a player's frame
search does.  A position past the end of the capture says NOT FOUND, one before its
start lands at the start.  The searches need the input's length, and work on files and http
input, not on live streams or the 16.2 MHz baseband reader.

**Stop code**: the picture stop code of NTSC and PAL
CAV discs (`82CFFF`, IEC 60857 10.1.4) pauses playback on the frame it marks, once per stop;
the P key turns that off.  If `--write`, `--export-frame` or `--no-keys` was given, picture
stops are ignored.  On a live input (a pipe, fifo or udp:// stream) they start off, since
the source has a transport of its own: a disc player feeding museld stops on the code
itself, and a pause in museld on top of it would need its own release, and again on every
frame while the player sits on its still.  P turns them on.

**Picture numbers on film discs**: a CAV disc mastered from film numbers film frames, on the first
field of each, and under 3:2 pulldown film frames alternate three and two fields long, so one video
frame in five (a film frame's second and third fields) carries no number on the disc. The overlay
shows the previous frame's number for it, which is the film frame it belongs to; a longer gap
shows none.

**NTSC level calibration**: video levels are calibrated automatically against references in the
signal. Black (0 IRE) is clamped to the back porch blanking level of every line (a keyed
clamp): the FM carrier, and with it the whole baseband, can wander with the disc's eccentricity
(+-7 IRE within one rotation on one CAV capture, which lit one field against the other under a
per-frame offset) or over seconds (a PAL capture flickered at 2.5 Hz). The gain (100 IRE) is taken
from the white flag — a flat 100 IRE line in the vertical interval that most discs carry — when
one is found, and stays at the nominal FM deviation mapping otherwise. Where black sits above
blanking is a property of the disc's standard rather than of the signal: NTSC-M (US) discs put it
at 7.5 IRE with the picture, chroma included, squeezed into the 92.5 IRE above, NTSC-J (Japanese)
discs at blanking. The decoder places black at output zero and rescales the picture accordingly,
for the display and `--write` alike. By default it reads the disc's black off the picture: the
black setup shows as a peak at the dark end of the luma histogram, at 7.5 IRE on an NTSC-M disc
and near 0 on an NTSC-J one (a peak, unlike a percentile, is not shifted by noise). The lowest
that peak has been is held for minutes — every fade, dark shot or letterbox matte refreshes it,
while a bright scene cannot pull it up — and a held value below 4 IRE selects NTSC-J, staying
there until it decays back above 5; a signal loss (a disc change on live input) starts the
measurement over. The V overlay shows the setting in effect and the measured black, e.g.
`Black: auto J 0.0 IRE, disc 2.3`, and `--log D3` records each automatic choice. `--black-level`
/ the J key force either standard for discs the measurement gets wrong (a US disc whose letterbox
mattes are mastered below black, say). The measured levels are logged with the noise figures
(`--log D3`).

**Display rendering**: for display and PNG export, both the MUSE and NTSC paths convert the
decoded signal to linear light (CRT law, gamma 2.2) with SMPTE C primaries mapped to sRGB;
the sRGB swapchain then encodes it for the monitor. The `--write` output is unaffected — it
stays in the signal domain as Y'CbCr, tagged with the source's color metadata.

**`--write-muse16`** writes the input stream in the 16.2 MHz format (each sample stored ×4 as a
little-endian 16-bit value), which is what `--input-type muse-16` reads. This is useful for cutting
small video segments out of larger files, and for re-coding oversampled or RF captures to the much
smaller 16.2 MHz format. Note that when the source is RF, the EFM data is not part of the written
stream and is lost. Combining with `--no-video --no-audio` makes re-coding faster since nothing is
decoded.

**`--write`** renders to a media file; playback is capped at 1.0× realtime unless `--no-sync` is
also given, which is the mode to use for batch rendering.

## Keyboard shortcuts during playback

All of these are off with `--no-keys`, which also keeps the window from taking the keyboard focus when it opens.

| Key | Action |
|---|---|
| M | Open and close the on-screen menu (see below) |
| Q / Escape | Quit; Escape closes the menu instead while it is open |
| Tab | Toggle full screen |
| F | Cycle how the picture is fitted to the window: normal → zoom → squeeze (NTSC only) → stretch (see `--aspect`) |
| Space | Pause / resume |
| N | Step one field forward (while paused) |
| Left / Right | Seek ±10 seconds |
| Up / Down | Next / previous chapter (see Chapters above) |
| G | Go to a time (CLV) or frame (CAV): a number entry over the picture (see Chapters above) |
| H | Go to a chapter by its number: the same number entry (see Chapters above) |
| P | Toggle honouring the picture stop codes (on by default for files, off for live input) |
| R | Toggle repeat: the file plays again from its start when it ends (`--repeat` sets it; remembered per disc) |
| 1 | Normal field interpolation (motion detection) |
| 2 | Force intra-field interpolation (treat everything as motion) |
| 3 | Force inter-frame interpolation (treat everything as still) |
| 4 | NTSC: toggle the 3D comb (temporal Y/C separation on still parts) |
| 5 | NTSC: film mode auto / off (reverse-telecine weave on a 3:2 cadence lock) |
| 6 | NTSC/PAL: cycle the temporal noise reduction: off → low → high, see `--nr` |
| D | Cycle dropout handling: conceal → ignore → highlight (red = luminance dropout, green = color dropout) |
| A | Cycle the audio track: MUSE (or NTSC/PAL analog) → EFM → AC3 (NTSC only) (RF input only). A disc without analog carriers starts on EFM by itself (see `--analog`) |
| E | Cycle the EFM adaptive filter size: 31 → 63 → 127 → 3 → 9 → 15 taps → off → 31 (RF input only, see `--efm-filter-size`). The filter restarts from identity at each change. |
| B | Cycle the audio channels heard: stereo → left only → right only (bilingual discs, or the left-only analog track on AC3 discs; `--audio-channels` sets the initial mode, the choice is remembered per disc, and `--write` output always keeps stereo). Shown in parentheses, and left out of the menu, while multichannel audio plays (4-channel MUSE, 5.1 AC3/DTS), which goes to the device as it is |
| X | Cycle CX noise reduction for the NTSC analog audio: auto (follow the VBI flag, the default) → off → on; `--cx` sets the initial mode. Shown in parentheses when the audio playing is not the analog track (the setting is remembered but inaudible). The V info line shows the CX status: the disc's flag in auto mode, or e.g. "CX off forced (disc on)" when overridden. |
| V | Toggle disc code / chapter / frame display (while paused, the frame number is followed by the field on screen, 1 or 2), plus the NTSC film mode and black level status |
| J | NTSC: cycle the black level: auto → NTSC-M (7.5 IRE) → NTSC-J (0 IRE), see `--black-level` |
| K / L | NTSC/PAL: tint, a degree of hue rotation down / up (±45° at most), see `--tint`; the menu's Picture page has it as a line too |
| C | Show cursor coordinates and input-file offsets (see below) |
| O | Cycle the overscan: 0 % (EDGES HIDDEN on MUSE) → 2.5 % → 5 % → full image (see `--overscan`) |
| Z | Cycle the magnifier: 1× → 2× → 4× (arrow keys pan when zoomed) |
| S | Export the displayed frame to a timestamped PNG in the current directory (without OSD text and subtitles) |
| [ | Cycle the primary subtitle track (bottom of the frame) through the available tracks and off |
| ] | Cycle the secondary subtitle track (top of the frame) through the available tracks and off |
| Print Screen | Copy the displayed cursor/offset text to the clipboard |

### Cursor coordinates

The C key overlay shows the cursor position both in single-field coordinates (374×516 for MUSE,
764×240 for NTSC and 764×288 for PAL: the column over the whole decoded width, the line within
the field) and in the decoded picture (1122×1032 for MUSE, 764×480 or 764×576 for the SD
standards). When playback is paused and intra-field interpolation is forced (key 2), it also
shows the field on screen and calculated input-file offsets for the pixel under the cursor: the
frame start, the field start (the start of the sound data, i.e. the third line of the field),
and the Y, Cr, and Cb sample offsets.  Fields are named as the television standards do: field 1
is the first field of the frame, the one whose vertical sync group starts at a line boundary,
and it carries the odd-numbered lines of the 525 (625) line count, which are the even rows of
the decoded picture counting from zero; field 2 follows half a line later. The paused disc
info overlay (I key) names the field the same way. This is useful for locating a dropout in the input RF file when working on
dropout detection — the offsets are off by something like a thousand samples for unknown reasons,
but usually close enough to find the dropout.  For NTSC the offsets are line-accurate (the frame
start is tracked to the input sample), and Y, Cr, and Cb are the same offset since the composite
carries no separate chroma samples.

### The on-screen menu

M opens a menu over the picture with the same settings as the keys, for a remote
control or a game controller as much as for the keyboard: the arrow keys move in
it, Left and Right step a setting, Space or Return steps it forward or runs an
action or opens a page, Escape (or Backspace) goes back a page and closes the menu
from its root, and M closes it from anywhere.  While the menu is open the arrows
and Space belong to it, so seeking and pausing wait until it is closed, and so
does quitting with Escape.  Settings that mean nothing for the disc being played
(the 3D comb on MUSE, the equaliser on NTSC) are left out of its pages.  On a
MUSE disc the Contents page lists the disc's table of contents once its lead-in
has been read (see the MUSE data flow below): each side's chapters with their
start time and frame, and selecting a chapter searches for its first frame.  The
menu's last item ends playback: Quit museld when a file was given on the command
line, Stop when museld was started with `--browse`, which returns to the file
browser.

### The file browser

The menu's Open page is a file browser: an address field, the directory the
browser was last in, this computer's directories, and the addresses opened
recently.  A player with a sample capture beside it (the Apple TV app ships one,
see below; a desktop build finds the same file under `samples/` next to the
executable) offers "Play the sample capture" as well.  It lists a directory on
this machine or on a web server through the server's index page (Apache, nginx, Python's `http.server` and the like),
directories first, with the sizes the listing gives.  Choosing a file plays it,
and the player comes back to the browser when the input ends, or at once with
the reason when the file cannot be played.  The address field takes anything
museld opens: a path, an `http://` location (a bare `host/path` gets the
`http://`, a web address is listed as a directory unless its name has a
capture's extension, and the server's redirects are followed) or a `udp://`
capture stream.  Only `http://` is read; a redirect to `https://` is reported in
the listing.  The field opens with what was typed last, so a wrong address is
corrected rather than retyped; a keyboard types straight into it, Return accepts
and Escape cancels, and a gamepad or the space bar picks keys on its on-screen
keyboard.

`museld --browse` starts in the browser instead of with an input file.  What the
browser remembers -- the recent addresses and the last directory -- is written
to `state.txt` in the player's per-user preferences directory
(`MUSELD_STATE_FILE` names another file).  The same file remembers, per capture,
what belongs to the disc: the aspect mode, the overscan, the audio track, the
subtitle tracks chosen (or turned off), the black level mode, the CX mode, the tint, the
channels heard and repeat, each only where it was left away from its default, so a disc played with everything
at the defaults has no entry.  They come back when the capture is opened again, from
the browser or the command line.  An option given on the command line beats what the
disc remembers for that setting, and the settings the keys changed on the previous
input of the run beat both: within one run they carry from one input to the next of
the same standard (NTSC, PAL or MUSE), so what was set on a disc's first side holds on
its second, played next on the command line or chosen in the browser.  Each input
records what it ends with, so a change made on the first side is remembered for the
second as well.  Full screen and the decode
toggles (field interpolation, 3D comb, film mode, noise reduction, dropouts, the
equaliser) are not remembered.  `--no-state` leaves all of it out of a run:
nothing remembered is applied and nothing is recorded.

### Picture shape

The decoded image does not have square pixels, so the picture is resampled to its intended shape
when displayed, windowed or full screen, and letterboxed or pillarboxed when the window's shape
differs. MUSE decodes to 1122×1032 for a 16:9 picture. NTSC decodes to 764×480 with pixels 6/7
as wide as they are high, which is a little wider than 4:3: the 764 columns are the BT.601
digital active line (the 720 columns of a DVD, at our sampling rate), made wider than the analog
picture so that the blanking edges fall inside it. The standard 4:3 picture is the middle 747
columns, and that is what is shown by default; the remaining columns are blanking margin, black
on most discs, which a TV hides in its overscan. The O key and `--overscan` select how much of
the edges to hide: the standard picture, a further 2.5 % or 5 %, or nothing (the whole decoded
image, at its true 1.364:1 shape).

The monitor's pixel shape is taken into account too, from the physical size and video mode the
driver reports (logged at `--log V3`, as is the part of the image shown and where in the window);
square pixels are assumed when the report is missing or implausible. The F key and `--aspect`
select the fitting: `zoom` is for letterboxed films on a wide screen, `squeeze` for anamorphic
("squeeze") NTSC discs, and `stretch` disables the fitting altogether. The OSD text and subtitles
stay inside the part of the picture on screen, so zooming does not cut them off. `--write` files
and exported frames are unaffected by all of this: they carry the whole decoded image at its
native size, with its true shape in the metadata (6:7 pixels, 191:140, for NTSC), unless
`--write-overscan` asks for the file to be cropped as the display is.

### Remote control

Every playback function is a single key press, so museld can be driven by anything that can send
key presses, like a Bluetooth keyboard.
[BridgedIrRemote](https://bitbucket.org/staffanulfberg/bridgedirremote/src/master/) is a universal
remote control app for Android that includes a museld remote: while that remote is selected, the
phone registers itself as a Bluetooth HID keyboard (Android 9 or later) with the computer it is
paired with, and its buttons send the shortcuts in the table above instead of infrared commands.

The same app also controls other equipment commonly used with museld — Pioneer CLD-95, Pioneer HLD-X9,
Sony MSC-4000 MUSE decoder, and the Victor HR-W5 W-VHS player — either from the phone's own IR
transmitter or through a Bluetooth-to-infrared bridge built from an Arduino Nano 33 BLE and a handful
of components.

### Apple TV

museld also runs on the Apple TV (`docs/tvos-port.md` records the port and its state).  The app
is in public beta on TestFlight rather than on the App Store: install the TestFlight app on the
Apple TV, open https://testflight.apple.com/join/sY1EABfd on a phone or computer signed in to
the same Apple ID and accept the invitation, and the TestFlight app on the box installs museld
and its updates.  Or build it yourself with Xcode and the `tvos-device` preset, which needs a
Mac and an Apple ID (a free one signs the app for your own Apple TV for a week at a time).
The app has no command line: it starts in the file browser, which lists web servers only,
there being no local directories, and it keeps what it remembers in its application container.
The browser's first screen offers the sample capture bundled with the app, ten seconds of a Space
Shuttle launch: NASA's mission report footage from the SpaceDisc vol. 1 laserdisc, which is a US
government work and so free of copyright, captured at 33.33 MHz and played with the disc's
English (right) analog channel alone, the left one carrying the publisher's Japanese narration,
repeating until stopped, and with a television's 2.5 % overscan, which hides the tape
master's head-switching tear in the last lines of each field (in the disc: the sync there is
intact and the picture shifted).  It plays at once, before any server is set up, is what to
try first, and stays out of the browser's list of recent addresses.  The app needs an
Apple TV 4K (2017 or later): the Apple TV HD's GPU is below what the video pipeline uses, and
the app says so at start instead of showing a black picture.
The Siri Remote drives it (a TV remote over HDMI-CEC sends the arrows, select and back, nothing
else): select pauses, left and right seek, up and down find chapters, and the Menu button opens
the on-screen menu over the picture and, from its root page, closes it again.  The menu's Stop
item ends playback and returns to the browser; back from the browser's page leaves the app.
Select on the Playback page's Time, Frame and Chapter lines opens a number entry set from the
remote's arrows, and the address field's on-screen keyboard is typed with the remote too, select
picking the key under the cursor and Menu deleting.

## Architecture

### Data flow — MUSE

```
RF capture (any rate; 62.5 MHz typical) → MuseRfDemodulator → MuseFrameReader (timebase, resampling to 16.2 MHz)
  → FrameBuffer → Vulkan GPU shaders (de-emphasis, gamma, color decode, motion detection)
  → SDL3 window + miniaudio
```

The reader runs in a dedicated CPU thread.  It measures the HD sync edge at the start of every
line on the demodulated stream (the crossing of the midpoint between the sync's two plateaus),
chains the measurements onto the line lattice, smooths them with the same fixed-lag Kalman
smoother the SD readers use (`LineTimebase`), and resamples each line to its 480 pixels between
two smoothed line starts.  Lock is acquired by chaining edge candidates a line period apart,
judging a chain by its polarity sequence (the sync alternates line to line, a picture edge does
not) and verifying it by the frame pulses of lines 1-2 before it becomes the lattice, which also
anchors the frame.  Vulkan command recording and SDL event handling run on the main
thread. The GPU pipeline has two stages separated by a semaphore.

The frame shown is two frames behind the one read.  A weak carrier makes the FM demodulator
slip a cycle now and then, an impulse of a sample or two in the baseband that shows as a black
break across a white stroke or a bright dot on black, and nothing in the frame itself, nor in
the frames before it, tells such a sample from picture: text at this resolution has strokes one
sample wide, film weave moves them by fractions of a sample, and on 2:3 pulldown the same-phase
frames before and after are often the same film frame while the one between is the other.  What
a click never is, is repeatable, so the decoder keeps five frames and repairs each one once the
frames two before and two after it are in: a run of at most three samples that departs from
both where they agree, whose summed departure is about one carrier cycle (the slip is a fixed
step of the phase, so its area in the baseband is a quantum that a moved stroke's alternating
departure never adds up to) and whose flanks sum to little, is replaced over the de-emphasis
filter's reach by the neighbours' mean.  `--no-click-repair` turns it off; the two-frame delay
stays.  Measured on a Top Gun side from an HLD-X9 (2026-12-05): five to ten clicks per frame on
its title card, 87 % of them found and the picture's one-frame departures from the adjacent
frames down by 3800 for 1200 introduced where the repaired stroke is the neighbours' rather
than the frame's own; on clean captures the repair changes nothing or a sample or two a second.

The MUSE audio (the ternary data on the audio lines, deinterleaved, BCH-corrected and
DPCM-decoded, two channels in mode B or four in mode A) is concealed like the EFM track: a
sample whose data row or range word the BCH decoder cannot correct, or whose block arrived
without its sync pattern, is a prediction only and is flagged as an erasure for the same
autoregressive concealer (one per channel pair).  The rows are decoded with the code the
audio control word's bit 17 announces: the broadcast standard's (82,74), which corrects one
error in a row, or the disc standard's (82,67), which corrects two (see below;
`MUSELD_MUSE_AUDIO_BCH=disc|broadcast` forces one).  `--log A3` reports the samples concealed
each second and the control word's bits when the word changes.  A seek forgets the
deinterleaver, whose bits would otherwise be those of two places on the disc, and a control
word the decoder does not recognize keeps the audio mode in use rather than silencing the
track.

### Hi-Vision LD against broadcast MUSE

The Hi-Vision LD standard (EIAJ CP-3303, withdrawn 2004; its author's summary in the ITE
journal, see the references) records the broadcast MUSE signal unchanged, emphasis included,
FM on a 12.5 MHz carrier with 3.8 MHz deviation, a 2.278 MHz pilot for the player's time-base
corrector and an optional EFM track below it, so the demodulator and the picture decoder are
the broadcast's.  What differs is around the picture.  The audio rows carry a stronger BCH
code, (82,67) correcting two errors where the broadcast's (82,74) corrects one, chosen by bit
17 of the audio control word, which every disc sets; the disc code is a subcode of the
broadcast code, so a broadcast decoder reads a disc's rows too, correcting one error instead
of two, which is how museld's broadcast path has been exercised, no off-air MUSE capture
existing (on a disc with a worn side it concealed a sixth more samples than the disc code).
Of the control word's remaining bits, 15 is data suppression, 16 audio output suppression, 21
copy guard and 22 the video disc mark, and in the video control data bit 19 marks the signal
as non-standard, 25 the copy guard and 26 the video disc.  Line 564 carries the standard's
control address signal, museld's disc code: the track type (lead-in, programme, lead-out),
the chapter, the frame number (CLV like CAV, the disc's time being that number at 30 frames a
second; the lead-in's last frames count up to the programme's frame 0 from below), the frame
within the chapter, and a picture stop bit, which museld honours as it does the CAV picture
stop of an NTSC disc (no disc at hand sets it).  The lead-in's frames announce the side
instead of a position, its chapter count and the programme's last frame number, which the
disc code display shows there.  The same frames carry the table of contents in their picture
lines, in the format of the patent in the references: each side's first and last chapter and
last frame, and every chapter's first frame.  museld reads it from any lead-in frame it
decodes, which a capture started from standstill begins with, logs it (`--log M3`), shows its
summary on the disc code display (V) and lists its chapters on the menu's Contents page, from
which a chapter is reached by its first frame.  The table is kept for as long as the disc
plays, through the player's own searches and side changes; when another disc follows in the
same capture or on a live input, its lead-in's table replaces the one kept, and failing a
lead-in, a run of programme frames the table cannot account for drops it.

### Data flow — NTSC

```
RF capture (any rate; 30, 40 and 62.5 MHz tested) → SdtvRfDemodulator → SdtvFrameReader (timebase, resampling to 4 fsc)
  → SdtvFrame → Vulkan GPU shaders (sync burst detection, color filtering, field decode)
  → SDL3 window
```

The NTSC reader has no phase-locked loop. It finds the sync pulses in a cheap lowpassed pass,
numbers them on a line lattice, fits a smooth curve through them with a fixed-lag Kalman
smoother (about 190 lines of look-ahead, which is what lets it follow disc wow), and resamples
each line between its two curve points. It takes about 2 ms of CPU per frame.

### Data flow — EFM (inside museld)

```
RF → TimingRecovery (Mueller-Müller PLL) → EfmDecoder → CIRC C1/C2 Reed-Solomon
  → erasure concealment → pop detection → stereo PCM
```

### Data flow — NTSC analog audio (inside museld)

The default NTSC audio; both it and EFM run on the demodulator's audio worker thread
(`museld-efm`), fed with the same staged raw RF blocks.

```
RF → shared half-band decimation → per channel (2.3011 / 2.8125 MHz): NCO mix
  → complex decimation + channel filter → atan2 FM discriminator → audio decimation
  → resample to 48 kHz → 75 µs de-emphasis → squelch → float stereo
  → (decoder, per frame) CX expansion → stereo PCM
```

A channel whose carrier is missing (the right channel on AC3 discs) is squelched. The CX
expander runs in the decoder, on the audio of the frame being read, so that it follows the
CX flag decoded from that frame's VBI (or the forced mode): the worker runs ahead of the
VBI decode by a scheduling-dependent number of blocks, so applying the flag there made the
switch-on point differ from run to run.

### Data flow — AC3 and DTS (inside museld)

The `--ac3` track (or the A key) runs the AC3-RF QPSK demodulator on the same audio worker
thread; the recovered AC3 sync frames are decoded to PCM with libavcodec. On DTS laserdiscs
the EFM track carries a DTS bitstream instead of PCM: museld watches the decoded EFM
samples for DTS sync words and, once they arrive at the density of a DTS stream (eight
within a second; PCM produces a chance match about once a minute), bypasses the PCM 
processing (concealment, de-emphasis, and pop detection) and feeds the bytes to
libavcodec's DTS decoder, until four seconds pass without a sync word. Both need an FFmpeg build
(`--write` capable); without it the tracks are selectable but silent. Compressed frames
that fail to decode (dropouts) become silence of the same duration, keeping A/V sync.

All 5.1 channels are kept and sent to the audio device with a 5.1 channel map; miniaudio
(and the OS) deliver them as multichannel LPCM on surround-capable outputs such as HDMI,
or downmix to the device's actual speaker layout.

For `--write` with the AC3 track selected, the file's audio stream is the original AC3
bitstream, muxed as-is (both presets; AC3 is standard in MP4 and Matroska — note that
QuickTime Player cannot decode AC3, though VLC, ffmpeg and most TVs can). A compressed
stream cannot be stretched for A/V sync, so demodulation gaps become pts jumps against the
video clock. With any other track selected the file keeps the preset's PCM/AAC audio;
DTS is still written as decoded PCM (stereo downmix), since the container header must be
written before the DTS detection has seen the stream.

```
AC3: RF → bandpass/decimation → IQ mix (DPLL) → QPSK demod → framing/de-interleave
  → Reed-Solomon C1/C2 → AC3 sync frames → libavcodec ac3 → 5.1 PCM (48 kHz)
DTS: EFM stereo samples → DTS sync detection → byte stream → libavcodec dca → 5.1 PCM (44.1 kHz)
```

## Known limitations and future work

- **Motion vectors**: MUSE specifies motion compensation in control data (3+4 bits), but these bits are
  always zero on every disc tested, so the decoder does not use them. Initial experiments with
  decoder-side motion estimation gained nothing over the still/moving decision.
- **Direct USB input**: Currently requires an external capture program writing to a pipe or a FIFO (e.g., picostream).
- **MUSE audio format field**: the six-bit audio format of the audio control word is defined in
  an annex of the Hi-Vision LD standard that is not at hand, so the decoder tells mode A from
  mode B by the two values the discs at hand carry, not from the standard's table.
- **Subtitle OCR** (experimental; see the option section above):
  - The full release packages include ONNX Runtime but not the PP-OCR models, which have to be downloaded separately (see above); the minimal packages are built without OCR (see docs/packaging.md).
  - `--ocr-translate` speaks plain HTTP only; hosted TLS endpoints would need an OpenSSL-enabled cpp-httplib build.
  - The live tracks lag the burned-in text by about a second. A presentation-delay buffer would fix the sync, and would also enable inpainting the burned-in text away.
  - A translation still in flight when playback ends is dropped instead of flushed into the `--ocr-write` file.
  - On Latin-script discs the `--ocr-script latin` filter cannot tell subtitles from film credits; only the confidence threshold filters noise.

## References

- *MUSE－ハイビジョン伝送方式*, Yuichi Ninomiya, 1990 (in Japanese)
- *[High Definition Television Hi Vision Technology](https://archive.org/details/high-definition-television-hi-vision-technology)*, NHK STRL, 1993
- *An HDTV Broadcasting System Utilizing a Bandwidth Compression Technique-MUSE*, Seiichi Gohshi, 1988.
  Note: the mapping table from audio ternary symbols to bits in this article is incorrect —
  presumably it was changed after publication.
- *A method of moving area-detection technique in a muse decoder*, Yoshinori Izumi, Seiichi Gohshi, Yuichi Ninomiya, 1993
- ITU-R BO.786, *MUSE system for HDTV broadcasting-satellite services*, 1992
- EP0532277A2, *Method of recording information on video disk* (Disc Code / TOC)
- Toshiaki Hioki, *ハイビジョンLD (MUSE方式ハイビジョンビデオディスク) 規格* (the Hi-Vision LD standard, EIAJ CP-3303), ITE Journal 48(3), 1994, https://doi.org/10.3169/itej1978.48.283 (free): the disc's FM parameters, the audio's enhanced error correction, the disc-specific control bits and the line-564 disc code

## Author and License

Software written by Staffan Ulfberg 2021–2026.

Licensed under the [GNU General Public License](../gpl-3.0.txt), version 3 or (at your option) any later version.
