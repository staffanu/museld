# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What This Project Does

**museld** is a real-time MUSE/NTSC laserdisc player and audio decoder suite. Primary components:

- **museld** — Real-time MUSE (Hi-Vision HD) and NTSC laserdisc decoder with Vulkan GPU compute, SDL3 window and input, and miniaudio audio output
- **ac3rf-efm-decode** — CLI tool (and reusable library) for AC3-RF QPSK surround audio and EFM CD audio decoding from laserdisc RF captures

Supported formats:
- **MUSE**: Hi-Vision laserdisc high-definition video + audio
- **NTSC**: Standard definition laserdisc video + audio
- **EFM**: CD audio (CIRC Reed-Solomon, stereo PCM)
- **AC3RF**: QPSK-demodulated AC3 surround audio
- **Analog**: NTSC analog FM stereo audio (2.3011/2.8125 MHz carriers, CX expansion, squelch)

The SD pipeline (`sdtv/`) is parameterized by a `VideoStandard` (`sdtv/VideoStandard.h`:
geometry of the line-locked frame buffer, frame rate, RF carrier, VBI lines, noise windows;
`VideoStandard::ntsc()` and `::pal()`), and the `shaders/sdtv/sdtv_*.comp` sources are compiled
once per standard, as `ntsc_*.spv` and as `pal_*.spv` with `-DSDTV_PAL` (the `SDTV_*` macros in
`shaders/muse/muse.h` take the PAL values there).  Names: `Sdtv…` is what both standards share
(`SdtvFrameReader`, `SdtvDecoder`, ...), `Ntsc…`/`Pal…` only what belongs to one of them
(`NtscCadenceTracker` for 3:2, `PalCadenceTracker` for 2:2).  `--nr low|high` (key 6) adds a motion-gated
first-order temporal recursion on the decoded Y/U/V in `sdtv_combine_still_and_moving.comp`, advanced
once per frame per row (on hold fields in a state-only pass), off by default.  The same shader's
interpolation of the moving parts is edge-directed (a greedy search over diagonals of up to two
pixels whose match must cross an edge on both rows, the result held within the range of the
neighbouring pixels; `--no-edge-directed` is the vertical average).  `--input-type pal-rf` plays PAL discs in colour: a 3-line comb over
the ±90° neighbours, a line-pair burst reference for the swinging burst with the V switch voted
over five lines, the delay-line U/V average and a temporal comb over frames N ± 2 (the decoder
keeps 3d + 1 frames with d = 2 on PAL and shows frame N two reads behind), the pilot-refined
timebase, VBI, analog or EFM audio, `--write` and content detection; calibrated on the GGV1011
test disc.  `docs/pal-decoding.md` describes the PAL path and what it was calibrated against.

NTSC playback in museld selects between the analog, EFM and AC3-RF tracks (`AudioTrack`,
A key / `--efm` / `--ac3`; a disc whose analog carriers stay squelched for two seconds switches to
EFM by itself, provisionally until the EFM decoder locks, else back to analog; not when a track was chosen or remembered, and `--analog` keeps it); a DTS bitstream on the EFM track is auto-detected. AC3 and DTS
are decoded by `CompressedAudioDecoder` (libavcodec + libswresample), which is gated on
`HAVE_LIBAV` — in builds without FFmpeg those tracks are selectable but silent. `AudioFrame`
carries up to 6 channels (5.1 slot order FL FR FC LFE SL SR); playback opens a 6-channel
device for the 5.1 modes. `--write` with the AC3 track muxes the original AC3 bitstream
(stream copy via `DecodedField::ac3_frames`); DTS and the other tracks are written as PCM,
with 5.1 downmixed to the file's stereo track; `--write-audio` lists several tracks as separate streams.

## Repository Structure

```
player/            — Main C++ project (museld player + ac3rf-efm-decode library/CLI)
  CMakeLists.txt
  src/             — All C++ source (shared between both binaries)
    ac3/           — AC3-RF QPSK demodulation, DPLL, frame sync, decoder
    analog/        — Analog FM audio demodulator (NTSC carriers) and CX expander
    efm/           — EFM demodulation, timing recovery, CIRC decoding, concealment, the subcode
                     (SubcodeDecoder: P, every Q mode with the lead-in TOC, catalogue and ISRC, the
                     laserdisc's ADR 4, R-W graphics and CD-TEXT packs; ac3rf-efm-decode
                     --subcode-filename dumps it, EfmDecoder::subcode() holds it for the player;
                     CdGraphics: the CD+G screen the graphics packs draw, --graphics-filename
                     writes it as PNGs when it has changed and settled)
    filter/        — FIR/IIR primitives, Parks-McClellan, FFT, SIMD (AVX/NEON)
    rs/            — Header-only Reed-Solomon codec over GF(2^8) with erasure support
    input/         — Input format readers for ac3rf-efm-decode (lds, ldf/FLAC)
    logging/       — Abstract Logger, StreamLogger (shared by both binaries)
    bch/           — BCH decoder (MUSE control data)
    muse/          — MUSE frame buffers, audio/video decoders, GPU shaders interface
    sdtv/          — Standard definition (NTSC and PAL) frame buffers, sync detection, field
                     decoder, the video standard descriptor
    timebase/      — LineTimebase: the feed-forward line timebase (lattice chain, fixed-lag Kalman
                     smoother, finalized curve) shared by the SDTV and MUSE frame readers
    musevk/        — Vulkan abstraction layer (buffers, images, command pools, compute)
    subtitles/     — SRT parser, stb_truetype-based glyph atlas, GPU subtitle overlay,
                     SubtitleDiscovery (the .srt files beside an input, in its directory or
                     on its web server's index page; always looked for on tvOS),
                     EIA-608 closed caption decoder (live "CC" track on NTSC discs,
                     line 21 sliced in sdtv/SdtvFrame; --cc-write saves <input>.CC.srt),
                     GraphicsOverlay: the digital sound track's CD+G screen (LD-G subtitles,
                     karaoke lyrics) blended over the standard picture from the
                     Decoder::GraphicsFrame the SDTV decoder delivers with the field whose
                     audio it belongs to; the channels (PlayerState::ldg_channels, --ldg, the
                     Subtitles page's toggles, remembered per disc) are drawn by the decoder,
                     only while the EFM track is the audio played
    ocr/           — Live subtitle OCR + translation (PP-OCR on ONNX Runtime, no OpenCV):
                     OcrEngine, OcrWorker thread, Vulkan band readback, TranslationWorker
                     (OpenAI-compatible HTTP, cpp-httplib + nlohmann/json).  Built with
                     -DUSE_OCR=ON; museld --ocr <models-dir> adds a live "OCR" track,
                     --ocr-translate <url> adds "OCR-EN", --ocr-write saves both as .srt
                     with original imprint timing.  subocr-test is the regression harness
                     against the tools/subocr Python reference
    signature/     — DiscSignature: block means of every frame read (16x12 per field, from the
                     frame buffer before colour decoding) with its disc code, for recognizing a
                     disc as it plays; so far the recorder only (--signature-write FILE, both
                     decoders fill DecodedField::signature), tools/disc-signature-compare.py
                     scores two recordings against each other
    util/          — PercentileFilter, LinearRegression, ConstExprHelpers, FmtAddons
    shaders/       — GLSL compute shaders (compiled to SPIR-V at build time)
    museld.cpp
    ac3rf-efm-decode.cpp
  tests/           — Catch2 unit tests (ReedSolomonTest, BchDecoderTest, SrtParserTest)
  third_party/     — Vendored single-header libs (stb_truetype.h, miniaudio.h, httplib.h), the ethadc
                     stream receiver headers (ethadc/, copied verbatim by its update.sh from ../ethadc;
                     included as "ethadc/X.h" -- never put a third_party subdirectory holding
                     non-header files on the include path, macOS/Windows ignore case)
                     and the bundled subtitle font (Noto Sans JP, SIL OFL)
  cmake/           — CMake helpers (ac3rfConfig.cmake.in, modules/FindLIBAV.cmake, etc.)
fl2kmuse/          — Standalone: MUSE test signal generator via FL2K USB device
picostream/        — Standalone: Picoscope oscilloscope capture tool (analog + MSO digital)
ldconv/            — Standalone: converter between capture formats (.lds/.ldf/.s16/...)
ldstack/           — Standalone: offline analysis of several RF captures of one pressing
                     (scan/extract/stack/stackbb), plus an EFM test bench: a CIRC encoder that
                     predicts a disc's exact symbol stream from its audio and `efmscore`, which
                     scores an ac3rf-efm-decode --symbol-debug-filename dump against it
octave/            — Octave/Matlab scripts for filter design and algorithm exploration
tools/             — Miscellaneous tools (efm-filters, muse-de-emphasis, parseQ.awk,
                     srt-furigana.py for beginner-friendly Japanese subtitle variants,
                     subocr/ prototype: OCR burned-in Japanese subtitles from rendered
                     frames to .srt and translate them via the Claude API or a local
                     OpenAI-compatible model server; muse-ctlscan.py and
                     muse-fieldpair-{check,analyze}.py scan a 16.2 MHz MUSE baseband
                     file (u16 capture or --write-muse16 dump) for the control bits and
                     for frame-paired field processing, the MUSE-III encoder signatures)
packaging/         — Scripts and per-package READMEs for the Windows/macOS downloads
docs/              — Reference documentation (player, CLI, AC3-RF decoding, packaging,
                     tvos-port.md: the Apple TV plan and its state)
```

## Developer Backlog

`docs/backlog.md` is the working list of improvements still to make, with the reasoning behind
each; it is not the user-facing limitations list in `docs/museld.md`.  Move an item there when
the user asks to park work, and strike it when done.

## Clangd / LSP Diagnostics

CMake generates `compile_commands.json` in the build directory, which clangd uses for accurate diagnostics. The user maintains a symlink `compile_commands.json` → `player/cmake-build-relwithdebinfo/compile_commands.json` at the repo root, so clangd reads from the CLion-managed RelWithDebInfo build.

Diagnostic errors about missing headers (Vulkan, SDL3, etc.) indicate the build directory hasn't been set up yet — they are not real code errors.

## Build Commands

All C++ components use CMake 3.22+ with out-of-source builds.

### Preferred build (RelWithDebInfo, used day-to-day)

The user normally builds and runs from `player/cmake-build-relwithdebinfo` (set up automatically by CLion). Default to this directory when building or testing changes — it's already configured with `BUILD_MUSE=ON`, so the `museld` target is available and incremental builds are fastest:

```bash
cmake --build player/cmake-build-relwithdebinfo --target museld
# or, to build everything:
cmake --build player/cmake-build-relwithdebinfo
```

### Other build configurations

```bash
# Release build (museld + ac3rf-efm-decode)
cmake -DCMAKE_BUILD_TYPE=Release -S player -B player/build-release
cmake --build player/build-release

# ac3rf-efm-decode only (minimal deps)
cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_MUSE=OFF -S player -B player/build-ac3rf
cmake --build player/build-ac3rf

# Debug build (includes AddressSanitizer)
cmake -DCMAKE_BUILD_TYPE=Debug -DBUILD_MUSE=OFF -S player -B player/build-debug
cmake --build player/build-debug
```

GLSL shaders in `player/src/shaders/` are compiled to SPIR-V via `glslc` as part of the build.

### fl2kmuse (standalone — requires libosmo-fl2k)

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S fl2kmuse -B fl2kmuse/build-release
cmake --build fl2kmuse/build-release
```

### picostream (standalone — requires Picoscope SDK at /opt/picoscope)

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S picostream -B picostream/build-release
cmake --build picostream/build-release
```

### ldconv (standalone — requires libFLAC++)

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S ldconv -B ldconv/build-release
cmake --build ldconv/build-release
ldconv/tests/roundtrip.sh ldconv/build-release/ldconv   # lossless round-trip checks
```

Converts between `.lds`, `.ldf`, `.s16` and the other capture formats, replacing
`ld-compress` and `ld-lds-converter`. The conversions are byte-exact against those
tools; `ldconv/README.md` records the format conventions and the measured speeds.
The one exception is `--bits N`, which rounds samples to N bits of resolution to
make a capture compress smaller (`--info` reports the resolution a file uses).

## Running Tests

```bash
cmake -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -S player -B player/build-debug
cmake --build player/build-debug
cd player/build-debug && ctest -V
```

**Picture and sound regression** (`tests/regression/regress.py run`, see
**docs/regression-testing.md**): renders seventeen 4 s reference clips (fetched from multivac on
first use, 1.5 GB) with lossless `--write` and compares every frame, the audio, the disc codes
and the probe verdict against the goldens in `tests/regression/golden/`. Output is bit-exact run
to run on one machine, so PASS means nothing changed; DIFF reports per-frame PSNR against the
golden render. Run it after any change to the decode (shaders, timebase, dropout, audio), and
`run --accept --upload multivac.madeye.org:/nas/video/LD-Captures/public/museld-testdata/golden` to
re-record the goldens of an intended change, committing the JSON with the change. The goldens
were recorded on the M2 Mac (2026-11-10): a run there passes bit-exact, another GPU shows DIFFs
around 45-60 dB. The suite also catches `--write` writing on an iteration without a decoded
field (zero planes, green frames), which shows as frames shifted by +N and an audio residual.

Tests are only built when `-DBUILD_TESTING=ON` is passed. They are in `player/tests/`
(`ReedSolomonTest.cpp`, `BchDecoderTest.cpp`, `FilterSimdParityTest.cpp`, `InputProbeTest.cpp`, `SubtitleDiscoveryTest.cpp`,
`NtscCadenceTrackerTest.cpp`, `PalCadenceTrackerTest.cpp`, `PrefetchingInputReaderTest.cpp`, `SrtParserTest.cpp`,
`DisplayGeometryTest.cpp`). On macOS
the Homebrew Catch2 is not ASan-instrumented, so run them with
`ASAN_OPTIONS=detect_container_overflow=0` to avoid a false container-overflow abort at startup.

## Debugging the NTSC decode

Judge sync and level quality from measurements, never from single frames or
downscaled montages (they lie — clean stretches land in the sample). The
instruments, all in the RelWithDebInfo build:

**Log categories** (`--log <letter><level>…`, letters MPAVDIO = Main, Performance,
Audio, Video, Decoder, Input, Output; levels 0–4 = off, error, warn, info, debug):
- `M4` — one line per change of the disc code (chapter, frame or time) with the input
  offset it was read at, to find a disc frame in a capture.
- `P3` — per-stage timing (demodulator per block, reader and decoder per frame) and
  the final frames/s; the frame rate is set by the slowest stage, the demodulator.
- `MUSELD_GPU_TIMELINE=1` (an environment variable, not a log category) prints to stderr one
  line per command buffer from every thread with the CPU's submit, wait and return times and
  the GPU's own start and end (labels demod, dec1, dec2, show; `musevk/GpuTimeline.h`), and
  `tools/gpu-timeline.py LOG summary` turns a run's output together with its `P3` log into the
  queue's occupancy per second and per label: the way to see who is starving whom on the one
  queue that all stages share (on the 2017 Apple TV it runs about 82 % busy during MUSE).
- `I3` — timebase: anchoring, resets, lattice slips, re-anchors. `I4` adds one line
  per frame, `N of M lines unsupported by a nearby sync pulse`; exactly 18 per
  frame (the two vertical intervals) means every hsync was found.
- `D3` — every 30 frames: noise/SNR, levels (blanking, white flag, gain), the black
  level statistic (`picture black: dark peak … held minimum …`, with the automatic
  NTSC-M/J choice), film cadence lock/unlock events with their reason.
- `D4` adds per frame: `VBI frame N: codes …; clv/time/pic/chapter/cx`, the VBI
  slicer's failure reasons per line, and `film cadence: frame N d0 d1 floor locked
  misses scores`.
- Options must precede the input file they apply to; trailing options are ignored
  with a warning.
- The on-screen menu (`ui/Menu` the model, `ui/PlayerMenu` its pages bound to the player's state
  through `PlayerActions`, which the keys in `InputController` share, `ui/MenuOverlay` drawing it
  with `TextRenderer::fillRect` and `drawText`): M opens it, the arrows move in it, Escape backs out.
  `MUSELD_MENU_OPEN=1` (or a page's name) starts with it open and `MUSELD_EXPORT_OVERLAYS=1` makes
  `--export-frame` take the frame after the OSD and menu are drawn, which is how to look at it in a
  scripted run.  The file browser (`ui/Browser` on `ui/DirectoryListing`, which lists a directory or
  a web server's index page, `ui/TextEntry` the address field with its on-screen keyboard,
  `ui/SavedState` the recent addresses, last directory and per-disc settings -- aspect, overscan,
  audio track, subtitle tracks, black level, CX, tint, applied in `runPlayer` at start and recorded at its end, only the fields away from the defaults; partial sets applied in order of recency, the disc's memory, then the command line's explicit options (`given_settings`), then what the keys changed on the previous input of the same standard within the run (`PlayOutcome::settings_at_end`, the diff of start and end) -- in SDL's
  pref path, `MUSELD_STATE_FILE` overriding) is the menu's Open page (its `fill_rect.comp` binds the image twice, read-only
  and write-only: a storage image both loaded and stored is a read-write texture to Metal, which
  the Apple TV's A10X has for single-channel formats only); `--browse` (always on tvOS) starts in it on a black frame
  (`browseForInput` in museld.cpp), and a chosen file comes back as `PlayOutcome::open_next` for
  `play_from` to play with the same window; an input that cannot be played throws `InputError` (the
  command line prints it and exits as before, the browse loop shows it on the browser's screen).
  Scripted checks (the first browser screen of a run only): `MUSELD_BROWSE_EXPORT=<png>` renders
  the browser once and writes it, `MUSELD_BROWSE_LOCATION=<dir>` lists that directory first,
  `MUSELD_BROWSE_ENTRY=1` opens the address field, `MUSELD_BROWSE_KEYS=down,down,select` (up, down,
  left, right, select, back) presses keys in the browser before the loop (`down,down,down,select`
  opens the first recent file on a PC), `MUSELD_OPEN_NEXT=<input>` plays on to that input
  after 60 fields as the browser's choice would.  A `--browse` run under a tool must have stdin
  redirected from /dev/null, or a non-terminal stdin is taken as the input.
- Always add `--no-keys --no-state` to museld runs made for measurements or exports: the window
  then opens without taking the keyboard focus and ignores keys, so the user's typing in another
  window cannot pause the decode or toggle a stage mid-run, and the run neither applies what
  museld remembers between runs (per-disc aspect, overscan, audio and subtitle choices, the
  browser's recent addresses) nor leaves a record of itself in the user's state file.

**Dumps** (environment variables, append to the file; delete old dumps first):
- `MUSELD_DUMP_DEMOD=<path>` with `MUSELD_DUMP_DEMOD_BLOCKS=<n>` (default 32; a block
  is 262144 demodulated samples, 8.4 ms at 62.5 MHz input) — the demodulated
  composite as float32 at the video-decimated rate (31.25 MHz for 62.5 MHz captures,
  20 MHz for 40 MHz). Sync tip ≈ 0.0, blanking ≈ 0.3, white ≈ 1.0; no de-emphasis.
- `MUSELD_DUMP_TIMEBASE=<prefix>` — `<prefix>.curve.f64`: (line k, input sample
  position of its start) per finalized line; `<prefix>.meas.f64`: the accepted sync
  measurements. Use together with a demod dump **from the same run**.
- `MUSELD_DUMP_DEMOD` also writes `<path>.do`, the detector's dropout flags of the same blocks
  as the reader's ring holds them, one byte per decimated sample.
- `MUSELD_DUMP_DROPOUT=<prefix>` with `MUSELD_DUMP_DROPOUT_BLOCKS=<n>` (default 32) — what the
  dropout detector sees, per raw input sample: `<prefix>.env.f32` (the 9-sample box of the squared
  envelope), `<prefix>.demod.f32` (the raw quadrature output its slew test reads) and
  `<prefix>.do.u8` (its flags per decimated sample). The flags are delayed like the video, two to
  four decimated samples after the envelope dip. To judge the detector, classify its flag runs by
  whether the de-emphasised video is pinned outside the signal range there (the frame dump's
  `<path>` file, not `.raw`: pre-emphasis overshoots on every sharp edge): on The Big Day that
  separated real dropouts from bright detail where the envelope ratio and the slew count could not,
  and `sdtv_extend_dropouts.comp` now keeps a flag only on that evidence.  Since every flag is so
  corroborated, the composite concealment (`sdtv_conceal_composite.comp`) no longer gates a flag on
  temporal motion: a scratch cutting the same lines in every frame is pinned to the same clamp
  frame after frame, shows no motion, and stayed unconcealed with its purple de-emphasis tail (the
  ABBA disc, 2026-11-16).  Two more holes closed then: a run of samples at the clamp starts a core
  flag by itself (`video_hole`; the envelope detector flags a hole a few samples late and the pad
  did not always reach its first, darkest samples, and some holes it missed altogether -- not on a
  field's last two lines, where the GGV1011 bars carry a blacker-than-black marker at the clamp),
  and the decode's temporal donor refuses a pixel
  next to a hole in its own frame (`hole_nearby_prev/next`), which was that hole's dark but legal
  tail.  Judged by the raw-minus-concealed streak measure of that session, not by eye.
- `MUSELD_DUMP_PROBE=<path>` — the raw bytes of the last 16 windows (64 MiB) a live input's
  detection read while looking for the sample format, written when it settles on one, that
  window last; `museld --log I4 --probe - < <path>` replays the decision.  For a wrong format
  on a live input, which cannot be read again.
- `MUSELD_DUMP_VBI_FAIL=<path>` — each VBI code line that failed to slice, as 910
  floats (the 4 fsc frame-buffer row).
- `MUSELD_DUMP_FRAME=<path>` — one whole frame buffer (the de-emphasized, rescaled
  composite, `total_lines × samples_per_line` float32, blanking 0, white 1) and the
  reader's raw line-locked composite of the same frame as `<path>.raw` and the dropout
  detector's flags as `<path>.do` (one byte per sample); the first frame after
  `MUSELD_DUMP_FRAME_NO` (default 30).

**Offline checks** (`tools/`, numpy + scipy + PIL): `ntsc-sync-delta.py <fs> <demod
dump> <timebase prefix> <out>` plots detected minus reconstructed sync per line —
must stay within ±0.1 µs with no walks; `ntsc-burst-check.py <prefix> <dump> <out>
<fs>` measures the curve's timing error against the colour burst phase, content-
independent — expect ±40 ns and ~1 ns line-to-line jitter; `pal-pilot-check.py <prefix>
<dump> <out> <fs>` is the PAL counterpart, against the 3.75 MHz pilot burst on the sync tip
(measured ±30 ns, 2 ns jitter on the GGV1011 test disc and the NYCSTM captures; the reader
refines PAL line starts with the pilot, and `<prefix>.pilot.f64` holds the corrected curve --
run the tool on it as a prefix to see the residual, 0.4 ns).

**MUSE line edges** (2026-11-14): the NHK book's figure 4.13 (~/work/MuseBook, the TCI
waveform with MUSE sample numbers) lays the line out as HD sync 1-11, chroma 12-105, a guard
sample 106, luma 107-480, which is where the shaders take them (`MUSE_C_OFFSET`, `col + 106`);
averaging the demodulated baseband at the reader's pixel positions over ~4000 picture lines
(the dumps below and a script like tools/muse-sync-delta.py) confirms the 105/107 boundary on
every capture, so the grid is not shifted.  But on all six captures (blue1, Sony test disc, jp,
1to11, Hills; fx3, Picoscope and unfiltered chains) the last two luma samples carry the same
transient whatever the picture: 479 above the picture level (+5 on a dark picture, +33 on a
bright one) and 480 far below it (about level-50 on positive-sync lines, level-85 on negative).
It is not the chain's step response -- a luma step inside the picture shows the emphasis
pre-shoot (dip, bump, bigger bump before a fall; bump, dip, deep dip before a rise) that the
de-emphasis undoes, and the line-end pair fits neither polarity -- so it belongs to the
recorded signal at the luma/sync junction.  It is inside the MUSE band (an 8.1 or 7 MHz low-pass
on the dumped 31.25 MHz baseband before the cubic resampling leaves it, so it is not aliasing of
the resampler, nor the equaliser, which comes after the dump), and the de-emphasis FIR reading
the real samples past 480 instead of its 128 pad does not remove it either.  A player's own
baseband output (the 16.2 MHz u16 capture of A River Runs Through It, analysed line-locked as
tools/muse-ctlscan.py does) shows only a residue: 479 at the picture level and 480 about 12
below it on negative-sync lines, nothing on positive ones -- so a real decoder's chain tames
what ours shows in full, by what mechanism is not known.
Nominally luma by the book: the frame is decoded whole, and `PictureFormat::muse` leaves four
columns (a luma sample and a third, the most that shows on the discs measured) at each end of the line outside the standard picture, as the NTSC format
leaves out its blanking margins (the O key's full image shows them; a hold of the last samples
was tried first and showed as streaks).  The horizontal upsampler repeats the end sample
instead of padding with 128 (`edge_repeat`; the audio rows keep the pad), and the field chroma
interpolation clamps its right and bottom neighbours inside the buffer.
Before that the right edge showed a bright and a dark column, alternating with the line.
The chroma sits two thirds of a luma pixel to the right of where the grid `4k + o`
(compressed chroma sample k, sub-sampling phase o) puts it, so the combine shader's
upsamplers shift it two output columns left (`c_chroma_shift`; 2026-11-17, measured on the
Sony test disc's white/blue checker and its colour bars in the written file's own U/V
planes, not in a PNG export, whose RGB hides the chroma behind the gamma: the chroma edge
lay 0.65 luma pixels after the luma edge, and lies within a tenth of it with the shift, in
both fields and both paths; a whole pixel put it a quarter to a half early.  The intra
path's bilinear fetch counted its weights from one column off its index and is centred on
the same column now).  The B-Y upsampler of the still path switched
on the unshifted column where R-Y switched on the shifted one, which put B-Y a pixel and a
half right of R-Y with a bump in every blue edge.  Still visible after that: a 4% ringing
of the luma 2-3 pixels before a sharp edge, and the chroma's own two-to-three pixel transition.
The ringing is in the signal, not the filters: it is there once the standard de-emphasis is
applied to the raw samples, and unchanged by the still path's 4:3 luma filter, which since
2026-11-17 is the standard's own (`m_filter_4_to_3_video_buffer`, the NHK book's Table 4.1,
the "12 MHz filter including the 32.4 to 24.3 MHz conversion" on the 97.2 MHz clock of
`convert_horiz_sample_rate.comp`, 31 taps normalised to unity; it peaks +3 dB at 6-10 MHz as
the encoder's matched filter expects, where the 37-tap least-squares design before it was flat
and steeper).  The book standardises only that filter: the intra path's 2:3 filter, the audio's
65-tap 4:3 and the field interpolations are the decoder's own choice.  Those were revisited
2026-11-20 with the Sony test disc's wedges and sweep as the instrument (the contrast of the
stripes at a known frequency, fitted as a sine, against the flat areas' swing; a frame written
at least 1.5 s after a `--seek`, since the first second after a seek decodes intra-field
whatever the mode): `filter_diamond.comp` is the windowed ideal quincunx interpolator (7x13,
Kaiser 3) and the moving path's vertical interpolation in the combine shader a cubic; the
details and the numbers are in the shader's header and the backlog's Done entry.  The point
of a half-band quincunx interpolator is what it does not pass comes back as the detail's own
alias (a checkerboard), so a kernel is judged by its stopband texture as much as its passband.  The chroma's still
path was found there to fill each row's missing columns from the row itself where the other
field's adjacent line holds them (`filter_c.comp`): judge chroma changes on the written file's
U/V planes, which the combine shader point-samples from its own chroma, by edge widths and by
the line-pair sawtooth on Ursa Minor Blue's outlines that the old fill produced.  The motion detection
(`detect_motion.comp`, 2026-11-20) is the book's one-frame low-band difference with the
two-frame difference as its supplement; the two frames' samples are offset by half a sample
on alternating sides line by line, undone by reading frame N-1 through the other polyphase of
the kernel.  Judge detector changes offline, not by eye: render the clip with `--write-muse16`
and lossless `--write` in intra-field, inter-frame and normal modes (output field k is m16
frame k/2, parity k%2), take the difference between consecutive intra-field decodes of the
same parity as the reference for a true change between the weave partners, synthesise a
candidate map's picture as the mix of the intra and inter-frame decodes, and count the pixels
missed and falsely flagged against the reference; the combine shader's written luma carries
an output gamma and the 24.6..206.6 range mapping that have to be undone first.

**MUSE timebase**: the two dumps exist for MUSE too: `MUSELD_DUMP_DEMOD` writes
the demodulated 31.25 MHz baseband (MUSE levels, plateaus of the HD sync at about 57 and 178;
with `MUSELD_DUMP_DEMOD_AFTER_SEEK=1` it starts at the first block after the seek and writes the
dump's stream position to `<path>.pos`, which the tool reads) and `MUSELD_DUMP_TIMEBASE=<prefix>`
writes `<prefix>.muse.f64`, one record per line with the stream position the reader gave pixel 1.
`tools/muse-sync-delta.py <fs> <dump> <prefix> <out>`
finds the HD sync edge of every line on its own (midpoint crossing between the plateaus of
pixels 2-4.5 and 7.5-10, cubic spline) and reports edge minus grid per line, the single-edge
measurement noise and the wow; `MUSELD_TRACE_SYNC=1` with `--log I4` logs every line the
reader's tracking misses and every acquisition chain that dies. Measured 2026-10 on three
62.5 MHz captures (blue, jp-muse, the Sony test disc at 120 s), the dump started at `--seek`:
edge noise 3.4-4.5 ns rms; the reader's grid within 2.6-2.9 ns rms of the edges (p99 7-8 ns,
max 15-26), every line tracked, no resets (the per-line DPLL it replaced in 2026-10 was within
4.7-5.2 ns rms, p99 12-14 ns, max 31-36, with a lag-1 autocorrelation of -0.3 to -0.4 from its
proportional term chasing that noise).  The MUSE-specific traps met on the way, all found with these instruments:
the plateau windows must start at pixel 2, not 1.5, since the dip before the sync ends only at
pixel 1.5 on the negative lines (93% and 12% of positive/negative lines passed the test a sample
early, against 99.9% and 99%); the tracking window must be predicted from the last edge and the
chain's period, not from the smoother's look-ahead head, whose 64-line extrapolation is good to
a few pixels only (15% of lines missed); and MUSE's line-sequential chroma makes a static colour
edge alternate polarity line to line exactly like the sync, so an acquisition chain is verified
by the frame pulses of lines 1-2 before it becomes the lattice (the Sony test disc's bars locked
the chain otherwise). A player spinning up (the first two seconds of the blue capture) hunts
+-2% around nominal speed.
The tracking (`MuseFrameReader::track`) holds a pulse found after misses, or more than two
pixels off its prediction, as pending until the next line confirms it with a pulse of the other
polarity one period on, and the candidate test has a loose form, used only within two pixels of
where the chain predicts the sync, that asks the full sync level of the plateau before the
crossing alone (2026-11-16, a Top Gun capture from an HLD-X9 whose line timing wobbles +-6 us
at 39 Hz, the velocity +-1500 ppm): the audio lines 3-46 and 564-608 carry the sync followed at
once by the ternary audio data, which rings into the sync's high plateau so that a few of them in
a row fail the flatness test, and a step of the data a few samples off was then accepted in the
widened window; the chain's reference is the last accepted pulse, so every later line was
searched in the wrong place and steps of the data or picture edges hundreds of samples away
were accepted as the window grew, until a re-anchor or a timebase reset.  Besides that, in
stretches of some ten milliseconds in step with the wobble, the level after the sync's crossing
settles at 100-135 instead of 57/178 while the plateau before it and the step keep their
height, and in shorter ones the sync is gone from the predicted place altogether, with picture
content there -- both in the RF itself (an independent demodulation of the capture shows the
same lines the same way), which looks like the pickup drifting towards the adjacent track.
The loose form keeps the chain through the first kind; the second is coasted, with the window
placed by a period that follows the clean intervals at 10% per line
(`LineTimebase::predictionPeriod`; the chain's own period, 2% per line and the one the lattice
and the smoother use, lagged the wobble's velocity by nearly a sample per line, and a coast of
fifty lines after an audio block ran away from a window widening at 0.44 samples per line --
adapting the chain's period itself faster changed which measurements the smoother accepts on
the clean captures, so the lattice keeps the slow one and only the prediction uses the fast
one).  The measurement still depends a little on the prediction: the candidate test passes on
a run of neighbouring positions, the one nearest the prediction is taken, and its plateau means
set the level the crossing is refined at, so a change of the prediction's period moved every
frame of the Sony test disc and Ursa Minor Blue by a fraction of a sample (64-71 dB; the two
disc codes reported differing are the same numbers read two samples earlier), and their
goldens were re-recorded; taking the position with the largest step instead, to make the
measurement the signal's alone, tracked worse (four times the untracked lines, a re-anchor)
and was not kept.  Over the 50 s of that clip the
lines without a sync pulse went from 11410 to 783, eight frames with hundreds of unsupported
lines to none, two re-anchors and a reset to none; on a 3.5 s stretch
the grid's error against the sync edges went from 6.3 to 3.9 ns rms (p99 13 to 10 ns), with
every line found.  Picture steps from a dark plateau pass the loose form far too often for it
to be used in searching (tried: three times the untracked lines).

**Sample rates**: anything in the sync pass and timebase that is a count of (decimated)
samples must be derived from a time, never a constant: a 30 MHz Domesday Duplicator capture
(`~/Downloads/RF_Reference_30mhz.ddd.s16`, with a 40 MHz capture of the same disc beside it)
exposed two such constants in 2026-10 -- a back-porch window that reached into the picture at
15 MHz demod rate, and pulse widths in whole decimated samples (0.53 µs there) that let
equalizing pulses pass as hsync. Both showed as per-field sawtooth in `ntsc-burst-check.py`,
vertical-interval missing-runs shorter than 9 in the timebase dump, and `vertical drift`/
`lattice slipped` warnings. Re-run the 30, 40 and 62.5 MHz checks after touching that code.  A pulse with 0.4 us of the
detector's dropout flags over its extent is refused (2026-11-23: the slicer finds pulses in the
noise of a carrier collapse, and a burst of them pulled the lattice off the grid; the test is a
clean capture with 1 ms of noise written in twenty times a second, judged by the re-anchor count
and the curve against the undamaged capture's). The slicer's 50% threshold must
come from the last pulse's own back porch, not a slow average: the WOW demo capture's baseband
wanders ±4 IRE per rotation (eccentricity), and an averaged reference biased the crossings ±50 ns
in step with it, which put the two fields a pixel apart (2026-10). `ntsc-sync-delta.py` slices at a
fixed level and is biased the same way on such captures; the burst check is not. The direct test for
field displacement is a static-text frame: cross-correlate each odd row with its even neighbours.

**Frames**: `--seek T --export-frame-at T2 --export-frame f.png` writes the decoded
764×480 image (all of it: the display shows only its 4:3 middle, see `PictureFormat`; `V3`
logs the part shown and where) (`--field-interpolation intra-field` for a single field, `--no-3d-comb`,
`--no-film-mode`, `--black-level m|j` to isolate stages). `--export-frame-at` counts
displayed fields, so do not combine it with `--no-sync`. The GNOME session must be
unlocked or the PNGs come out black. Test captures on the development machine:
`~/alien2.ldf` (40 MHz, clean reference), `~/data/white-squall-*.s8` (62.5 MHz s8, noisy,
strong wow) and `~/data/godzilla*.s8` (62.5 MHz s8, an NTSC-J disc; the first file has a
cadence phase jump at ~25 s).

## CI and Packaging

`.github/workflows/ci.yml` builds on Linux, macOS and Windows (MSYS2 UCRT64) on every push,
and also packages downloadable binaries: two zips per platform (the player and the decoder
CLI, with and without FFmpeg for `--write` and ONNX Runtime for `--ocr`), attached to a
GitHub release when a `v*` tag is pushed. The staging scripts live in `packaging/`.

Two options exist for the packages and matter when touching the build:

- `MUSELD_ARCH` — the value passed to `-march=`, default `native`. The packages set a
  portable baseline instead, since `native` targets the CPU doing the build. Empty means
  no `-march` at all (used for arm64 macOS).
- `USE_LIBAV` — default ON; OFF builds museld without the video file writer, which is how
  the small packages avoid FFmpeg.

See **docs/packaging.md** before changing any of this — it records why the packages are
split, what museld loads at runtime, and how Vulkan is wired up on macOS.

## Architecture

### src/ Internal Structure

The `src/` directory is the include root for both binaries. The `ac3rf` CMake target covers the reusable library (`ac3/`, `analog/`, `efm/`, `filter/`, `rs/`, `logging/`). The `museld` target adds everything else (`muse/`, `sdtv/`, `musevk/`, `bch/`, `util/`, `shaders/`).

### Key Design Patterns

**Static library / CLI separation**: `ac3rf` (pure decoding logic) is a library; `ac3rf-efm-decode` adds I/O.

**`ByteWithErasureFlag<T>` template**: Carries erasure metadata through the entire pipeline — filter stages, demodulation, Reed-Solomon — enabling fine-grained error tracking.

**Pluggable erasure concealment**: Abstract `ErasureConcealer` interface with four implementations (`RepeatingSample`, `LinearInterpolation`, `Ar`, `SlowAr`), selected via CLI.

**Position search and picture stops**: the Up/Down keys and `--chapter` find a chapter start,
and `--time H:MM:SS`, `--frame N` and select on the menu's Time/Frame and Chapter lines (the Playback
page shows the position; Left/Right there seek and skip chapters) a time of the CLV time code or a
CAV frame number, by probing the input (`PositionSearch`, pure decision logic with a Catch2
test, driven by the player loop in `museld.cpp`; a chapter is bracketed and bisected, a time or
frame is interpolated from the current position, since the capture runs at the disc's rate, and
lands in two or three probes, on the frame itself when the code numbers the frames, within
0.15 s on a CLV code of whole seconds -- `DiscInfo::discTimeSeconds()` is the code's own
count, 30 frames per second on NTSC, not playback time, with `discTimeResolutionSeconds()`
saying which, and `frameNumber()`/`isClv()` the rest).  The entries are `ui/PositionEntry`
(a digit cursor set like a clock from the remote's five keys, typed into like a VCR from a
keyboard; `ui/Entry` is what it and the address field's `TextEntry` share, and
`Menu::startEntry` on a closed menu opens it for the entry alone, as the G key does over the
picture); `MUSELD_MENU_OPEN="Playback/Time"` opens one for a scripted screenshot.
Probes use `DecodeControls::metadata_only` (first decoder stage
only, no picture or audio), absolute seeks (`FrameReader::seekToInputSample`, returning a seek
generation that every frame carries in `DecodedField::seek_generation`, so frames from before
the seek are told apart) and the input length (`InputReader::sampleCount()`, taken from the
file's tail for FLAC: the last Ogg page's granule position, or the last frame header of a
plain stream). STREAMINFO's sample count is only 36 bits (28 min at 40 MHz), so long captures
have it at zero or wrapped, and libFLAC refuses seeks beyond a wrapped value: `LdfInputReader`
zeroes the field in the bytes it hands libFLAC (re-checksumming the Ogg page), which makes it
seek by stream length instead. A plain FLAC stream (no Ogg, no seek table) is the opposite case:
libFLAC bisects it between the count and the stream length, and without a count it starts from
the end, where its first probe must decode the last frame: a file that ends inside a frame
(flac still writing, or killed -- what `usbstream | flac` leaves until it finishes) made every
seek fail there, the one restoring the position after a refused seek included, which ended
museld, and libFLAC walked the file a frame at a time when the probe merely landed inside the
last whole frame. So the count is kept when it is plausible for the file size, and otherwise
(zero, or wrapped as on the Technidisc capture) the reader scans the file's tail for the last
frame header, writes the exact count into the field for libFLAC when it fits the 36 bits, and
ends the stream for libFLAC at the header of a cut frame (its CRC-16 is not at the end of the
file) so neither seeks nor playback see the partial frame. A count that does not fit (a disc
side at 62.5 MHz: the river captures, 159 and 173 G samples) cannot be given to libFLAC, whose
end probe then gambles on the last frame being shorter than its guess (about 40% of captures
lose), so there the reader seeks by its own search (`seekBySearch`: interpolation between the
first frame and the stream's end, each probe decoding the frame after its offset with
`decodeFrameAt`, the last 64 KiB decoded forward to the frame holding the target, left in the
sample buffer with the read position at the target as libFLAC's seek leaves it; a target at or
past the count is refused without touching libFLAC; 4 to 16 probes of a chapter or time search
each took about 50 ms on the 200 GB files). A refused seek puts the decoder back by byte offset
(`get_decode_position`) with the kept samples of the current frame, not by a second bisection.
`LdfInputReader::setStreamInfoCountLimitForTest(0)` makes every plain file take the search
path, which is how the test covers it. A seek the input refuses returns false up the chain
(`InputReader::seek`, `RfDemodulator::seekLocked`, `FrameReader::seek`) and nothing moves. Readers
reset their timebase/PLL on the reader thread when a block's generation changes, never from
the seeking thread, and the NTSC reader drops the partial frame after a reset. A probe costs
about 50 ms. End of file finishes the demodulator and reader threads for good, and a probe near the end
of a capture may find no signal left there and run into it: while a search is on, the demodulator
waits at the end for a seek instead (`RfDemodulator::holdAtEnd`), the player loop tells the search
(`PositionSearch::probeReachedEnd`), and the search looks further back for the last frames there are.
A search ends with a seek to the probe position that read the frame found (`Action::seek_offset`:
a seek to the frame's own offset reads the frame after it), and the player presents nothing until
the displayed frame is of that seek's generation (`PlayerState::search_landing_generation`; the SDTV
decoder shows a frame behind the read, so the first frame after the landing is the last probe's).
Both decoders decode a frame within itself (no 3D comb, no inter-frame weave or interpolation) when
its temporal neighbours in the frame ring came from another seek, which the probes' frames did; a
slot not yet read at the start of a run (`c_no_frame_yet`) is left as it always was. `DiscInfo` exposes chapter, lead-in/out and the CAV picture stop (which pauses
playback unless turned off with P).

**Input format abstraction**: `InputReader` specializations (raw widths, lds, FLAC; a seekable
FLAC-in-Ogg stream is decoded on two threads by `ParallelOggFlacReader` on machines with three
cores or more, except tvOS, where the serial `LdfInputReader` with the NEON-patched libFLAC
(`cmake/patches`) keeps real time and a second thread starves the GPU driver; `MUSELD_FLAC_THREADS`
overrides) with
auto-detection by file extension, reading through a `ByteSource` (`input/ByteSource.h`) that
hides where the bytes come from: a file, fifo or stdin (`FdByteSource`; `-` names stdin, which
is live when it is a pipe and a plain seekable source when a file is redirected in, decided by
`fstat`), a web server via HTTP range requests (`HttpByteSource`, cpp-httplib, 16 MiB chunks
fetched up to 2 ahead on one connection -- a second connection is faster from an SSD-backed
server and much slower from a spinning disk, whose head then seeks between the streams;
`MUSELD_HTTP_CONNECTIONS`/`MUSELD_HTTP_CHUNK_MIB` for A/B) or the live ethadc UDP capture stream (`EthadcByteSource`, built on the vendored
`third_party/ethadc` receiver; not in the Windows build). Names starting with `http://` or
`udp://` select them; `inputIsLive()` replaces the old `filesystem::is_fifo()` checks. A udp://
stream's format and rate come from its packet headers (`networkStreamInfo()` on the open source;
options that contradict them are refused), and the ethadc `u10p` format is the `.lds` packing.
museld opens every input once, in `museld.cpp`, as a `PreparedInput` (`input/PreparedInput.h`)
that the probe reads and the frame reader then opens as its `InputReader`: a live input cannot
be reopened where detection left it. Where detection had to decode a live stream (one reader
per stream, so FLAC works), the player takes that reader over through `RebatchingInputReader`.
A live input with a detected type is also watched while it plays (`ContentWatch` in
`InputProbe.h`, fed by `RfDemodulator::readInput` on the demodulator thread, classifying a chunk
on a thread of its own every 4 s, or every 1 s while the reader has no sync or a lattice losing
its pulses); three agreeing verdicts of another type end `runPlayer`, `process_file` returns a
`PlayOutcome` with the type and the reader's released `InputReader`, and `main` calls
`process_file` again for that type on the same `PlayerSurface` (window and Vulkan device).
A disc change is tested without the hardware: `tools/compound-capture.py` joins raw s16
captures with a no-carrier gap of noise, and the ethadc repository's `ethadc-tx` streams the
result to `museld udp://127.0.0.1:5000` throttled to real time (`--jumbo` on a Mac, whose
loopback loses a tenth of 1440-byte packets at 40 MHz; `--export-frame` ends the run, so judge
a gap from a `--write` or the log).  Measured 2026-11-21: the SDTV reader anchors onto noise
and must drop its lattice on a frame mostly without sync pulses (`m_signal_lost`,
`signalPresent()`), or the next disc takes ten seconds and more to settle; a switch of
standard comes 3 s after the first classifiable chunk, 5-6 s after a spinning-up disc appears.

**Content-based input detection**: `src/InputProbe.{h,cpp}` (museld only, CPU-only, no GPU)
detects sample format, MUSE/NTSC RF type and sample rate from short windows of samples: a file
is sampled at a few positions spread over its length, a live input (pipe, fifo, udp://) is read
window after window until the verdict is clear (what it consumed is gone; the first window is
replayed to the reader so a FLAC header is not lost; a live format is committed to only on a
clear line lock on a video carrier, and a clear verdict only once two more windows repeat its
line period, both because of a disc spinning up -- a stream recorded over a stop and a start
of the player, piped into `museld --probe -` from different byte offsets, is the test). This is museld's default: type, rate and
format are each detected only when not given (`--input-type`, `--sample-freq`, `--input-format`
or the extension), and `--probe` prints the measurements instead of decoding.

**No bare `long` for sample offsets or bit patterns**: Windows is LLP64, so `long` is 32
bits there (this once broke NTSC vertical sync lock on Windows only). Sample/file offsets
use `int64_t`, bit-pattern accumulators `uint64_t`, with `ULL` suffixes on wide literals.
File seeking goes through `seekFile()` (`input/FileSeek.h`), never bare `lseek`/`off_t`,
which are 32-bit on MinGW.

**SIMD-aware FIR filtering**: `FirFilterStage.h` has AVX, NEON, and scalar paths. On x86 the AVX path is compiled in regardless of `-march` (function-level target attribute) and chosen at runtime via CPUID, so `MUSELD_ARCH` sets which CPUs can run the binary without deciding whether AVX is used. `--simd`/`--no-simd` override the automatic choice; forcing `--simd` on a CPU without support is an error.

**Video file output presets**: `museld --write <file> --write-preset standard|archival` (`VideoFileWriter`, `VideoWriterOptions.h`). `standard` = H.264 (libx264, CRF) + AAC in MP4; `archival` = lossless FFV1 16-bit + PCM in Matroska. Container/codecs come from the preset, not the filename extension. Color metadata (BT.709 for MUSE, SMPTE 170M for NTSC, full range) is tagged per input type. Audio is kept in sync with the video clock: small deficits (25–100 ms) are concealed by stretching/interpolation, larger gaps by silence with a fade-out, excess audio by dropping samples. For batch rendering add `--no-sync`, otherwise the display loop caps decoding at 1.0x realtime. Raw captures without a recognized extension need `--input-format` (e.g. `s16`). The writer (`VideoFileOutput` in `museld.cpp`) is owned by `main`, not `process_file`: consecutive inputs with the same `--write` name go into one file (checked to decode to the same size, rate and audio stream kind), a new name or the end of the inputs closes it. The file carries the disc's time at its first frame as the container's start timecode and the disc's chapters as chapter marks (`VideoFileTimeline`, pure logic with a Catch2 test, fed the disc code of every frame written): the timecode goes into the header, so the writer holds the header back, queueing the encoded packets, until the disc code has run steadily for half a second (a minute at most, or 256 MB of packets), and a start before the disc's time zero is written wrapped below 24 hours. An NTSC input gives the file a text subtitle stream of its closed captions (SubRip in Matroska, mov_text in MP4, muxed as packets without an encoder, each cue written once the feed has settled it; the muxer's interleave delta is cut to a second so that sparse stream does not hold the video back). `--write-overscan 0|<percent>|full` crops the file as the display's overscan does (`pictureCrop`, even
edges; the whole image by default). `--write-audio analog,efm,ac3` (`muse,efm` on MUSE) gives the file a stream per listed track: the writer holds a vector of audio streams, each with its own resampler and sync schedule (`VideoFileWriter::AudioStream`); the reader demodulates the listed tracks besides the played one (`FrameReader::setExtraAudioTracks`, OR'd into the demodulator's per-block wanted flags; on MUSE it turns the EFM demodulator on) and `SdtvDecoder` runs a delivery FIFO per track (`TrackFifo`), the extra tracks' output in `DecodedField::track_audio` (`MuseDecoder` decodes both of its tracks into it when both are wanted); the streams of a multi-track file are bit-identical to the single-track renders of each track.

### Data Flow

**AC3RF path:**
```
Raw RF → bandpass FIR → decimation → IQ mixing (DPLL) →
post-mix decimation → QPSK demod → frame sync → de-interleave →
Reed-Solomon C1/C2 → AC3 output
```

**EFM path:**
```
RF/baseband → decimation filters → IIR lowpass (1.7 MHz, both inputs; the RF input then also
gets the HIL-C1 equalizer) → TimingRecovery (Mueller-Müller, integrator
anchored to the frame-sync rate, a 31-tap blind sign-error equalizer ahead of the detector) →
fractional resampler → EfmDecoder → CIRC C1/C2 → concealment → pop detection → PCM
                                  → SubcodeDecoder (per 98-frame block: Q frames, TOC, CD-TEXT, R-W packs)
```
The baseband input had no lowpass until 2026-12-20: the equalizer adapted on the noise above
the EFM band into asymmetric, half-bit-delayed shapes that bias the Mueller-Müller detector
(the loop then sits at the anchor window's edge and the lattice fails), so a decode's result
depended on the input level and the first sample; the backlog has the variants tried.
The subcode as the discs at hand carry it (2026-12-14): a CD's Q is ADR 1 with the lead-in TOC
and ADR 2 (catalogue, all zeros on the Jurassic Park CD) and its R-W channels are all ones;
laserdiscs with digital sound use ADR 4 with the chapter as the track and the side's time as
the absolute time (Alien, The Empire Strikes Back), or an all-zero Q (The Big Day).  The R-W
channels are interleaved on the disc (IEC 60908: symbols 1/18, 2/5, 3/23 of a pack swapped,
symbol i sent i mod 8 packs late; a CD drive undoes it in firmware, so CD+G software never
sees it, and the first laserdisc showed the instruction symbol at position 18 until the
decoder undid it, 2026-12-15; CD-TEXT packs are the exception, not interleaved and with a CRC
in place of the parity, which the first CD-TEXT disc showed 2026-12-19 when every pack failed
its CRC after the deinterleave and 97 % passed without it).  `CdGraphics` draws the CD+G packs (karaoke CD+G discs; the
LD-G subtitle track of late Pioneer Japan laserdiscs such as PILF-2787 Star Trek: Insurrection,
which LDDB lists as "CC/LD-G") on the 300 x 216 screen: on Insurrection the subtitles come in
Japanese and English, each cue a memory preset, colour tables, the transparent colour, a
border preset and some 450 tile packs per cue.  The packs' P parity is a (24,20) Reed-Solomon
code over GF(64) with x^6+x+1, roots alpha^0..3, symbol 0 the highest coefficient (found by
trying the candidates against the clean packs; `ReedSolomon` takes the field's width as a
third template argument for it): with it 483 packs of the first 58,000 were corrected and 4
refused, where without it 21 were refused and the misread tiles drew wrong (a missing letter,
a stray character at the edge).  The languages are CD+G channels (the tile block's colour
symbols' upper bits): English on channel 1, Japanese on channel 2, nothing on 0, which a player
shows always; the transparency instruction is a table of 16 levels (0 opaque, 63 clear), the
text opaque and its box half clear on this disc, not CD+G's single transparent index.  The
screen keeps a plane per channel with a stamp per pixel, so the channels are chosen when it
is read (`renderRgba(mask)`) and can be switched at any time.  The player (2026-12-16) draws
it: `SdtvDecoder` renders a `GraphicsFrame` with `DecodeControls::ldg_channels` whenever the
screen or the channels change and delays it like the EFM audio (one frame on NTSC, two on
PAL) so it reaches the output with the field whose sound it came with; `GraphicsOverlay`
stretches it over the standard picture's columns and all its rows.  The graphics come only
while the EFM track is the audio played (Staffan's rule, 2026-12-16: an EFM feature, and the
Apple TV cannot demodulate EFM and analog together in real time, 17.7 ms per 13.1 ms block on
its one audio worker); the menu's channel toggles are hidden otherwise.  Not on MUSE, not in
`--write` files.

**MUSE path:**
```
RF (62.5 MHz) → RF demod → MuseFrameReader (feed-forward timebase: HD sync edge per line →
line lattice → fixed-lag Kalman smoother → per-line resample to 16.2 MHz) →
MUSE frame buffer → video/audio split → Vulkan GPU filters →
HD video + miniaudio
```

`MuseDecoder` keeps a ring of five frames and decodes the one two reads behind the newest
(`c_lookahead`; the audio is held two reads in `m_held_audio` so it stays with its frame, the
disc code reported is the displayed frame's except for a metadata probe, which gets the frame
just read; the first two reads of a run report no field and the last two frames of an input
are never shown, as the SDTV decoder's PAL lookahead does).  The lookahead is for the click
repair (`shaders/muse/repair_clicks_find.comp` on the frames' raw basebands, which each
`FrameBuffer` keeps beside its decoded frame as the equaliser's output, and
`repair_clicks_apply.comp` on the frame buffer; `--no-click-repair`, `DecodeControls::click_repair`):
a demodulator cycle slip is told from picture by the same-phase frames on either side agreeing
where the clicked one departs, by the departure's area being one carrier cycle, and by its
flanks summing to little; the reasoning and the numbers are in the shader's header and
docs/museld.md.  Judge changes to it by the one-frame departures of the written output from
its adjacent fields (removed against introduced) on the Top Gun title card, and by the
regression suite's bit-exactness on the other MUSE clips.

MUSE audio (`muse/AudioDecoder`): the ternary symbols of the audio lines → 25-stage
deinterleaver → 1350-bit blocks (16-bit sync, 22-bit control word, 16 BCH-coded rows) → DPCM
channel decoders (`AudioChannelDecoder`, a leaky integrator) → the EFM track's
`ErasureConcealer` (AR model), one per channel pair.  The rows are the broadcast standard's
(82,74) SEC-DED code (BO.786) or, when bit 17 of the control word says so, the Hi-Vision LD
standard's (82,67) DEC-TED (EIAJ CP-3303, Hioki's 1994 ITE journal summary in the references of
docs/museld.md; every disc sets the bit, and a disc row is a valid broadcast codeword too, so
`MUSELD_MUSE_AUDIO_BCH=broadcast` reads a disc with single-error correction: the way the
broadcast path was tested, 2026-12-11, no off-air capture existing).  The control word's bits
1-6 are the audio format (the two values seen choose mode A/B; the standard's annex D is not at
hand), 15 data suppression, 16 audio output suppression, 21 copy guard, 22 video disc; `--log A3`
prints them when the word changes.  A sample whose row or range word is
uncorrectable, or whose block lacks its sync pattern, is a zero-delta prediction flagged as
erased; `reset()` forgets the bit stream at a seek (the deinterleaver held the previous
place's bits, a burst of noise at every search landing, 2026-11-17); an unrecognized control
word keeps the mode in use.  `--log A3` prints the samples concealed per second.  The disc
code on line 564 (`FrameBuffer::processDiscCode`, `DiscCode`) is the standard's control
address signal (the field table in `DiscCode.h`): the track type in FADR1 tells the lead-in and
lead-out from the programme (not the PF bit, which marks the TOC frames only), the lead-in's
CADR and FADR2 announce the side's chapter count and the programme's last frame
(`chapterCount()`, `lastFrameNumber()`), FADR2 counts the frame within the chapter or the
lead-out elsewhere, and its picture stop bit (ST, on the programme track) `pictureStop()`
reads; no disc at hand sets it (the Sony test disc scanned whole, 2026-12-11).  The lead-in's
frames also carry the table of contents in their picture lines (`muse/DiscToc`, the patent's
format: 128 words like line 564's on lines 48+8n and 610+8n, each side's first and last
chapter and last frame, then every chapter's start frame, side 1's then side 2's), read by
`processDiscCode` on lead-in frames into `DecodedField::disc_toc`; the player keeps the most
complete one in `PlayerState::disc_toc`, logs it at `M3`, shows its summary line on the V
display and fills the menu's Contents page from it (`setContentsPage`: a line per side and per
chapter, select searching for the chapter's first frame; a placeholder before the TOC is read,
so `MUSELD_MENU_OPEN=Contents` works from the start).  A capture started from standstill begins
on those frames, so most captures at hand have the TOC.  The disc the table belongs to can
change within one input (a capture of several discs, a live ADC over a disc swap): a lead-in
whose table disagrees with the one kept (`DiscToc::agreesWith`, a partial read of the same
lead-in agrees) replaces it, and ten fields in a row whose programme code does not fit it
(`fitsFrame`: past the side's last frame or outside the chapter's span, the side from MODE's
SD bit) drop it.  Signal loss is deliberately not a trigger: a player's remote search or side
change loses the carrier for seconds and lands in the programme, where the lead-in is never
seen again, and the same disc stays consistent with its own table.

**NTSC path:**
```
RF (40 MHz) → SdtvRfDemodulator → SdtvFrameReader (feed-forward timebase: sync pulse
pass → line lattice → fixed-lag Kalman smoother → per-line resample, no DPLL) →
NTSC frame buffer (4 fsc, 910×525) → Vulkan GPU color decode → video output
```

### Object Lifetimes and Teardown (museld)

Every class that owns a thread or an armed callback stops and joins it in its
destructor (`FrameReader` and subclasses, `RfDemodulator` and subclasses, the
EFM worker inside `demodulate()`, `AudioPlayback`, `OcrWorker`,
`TranslationWorker`). The `cleanup()` methods still exist for the explicit
happy-path teardown order but are idempotent, so destructor-driven unwinding
after an exception is always safe. Conventions to preserve when touching this
code: thread members are declared last in their class (joined before the state
they use is destroyed); worker-thread exceptions are marshalled via
`exception_ptr` and rethrown on the consumer's thread (`getNextInputBuffer`
ultimately rethrows on the main thread — never `std::exit` from a worker);
frame readers call `RfDemodulator::requestStop()` before joining their reader
thread (deadlock otherwise); destructors never throw. `process_file` owns the
window, the `VulkanManager`, the reader (made by a callable once the device exists) and the
player's objects, declared in that order, so stack unwinding tears down player objects and
decoder → reader (joining its threads, freeing its blocks) → Vulkan device → SDL window on every
path; no explicit teardown guard. `VulkanManager::cleanup()` logs the memory still
sub-allocated when the device goes, and the wrappers' destructors skip a dead device via
`deviceAlive()`, so an ownership mistake is reported, not crashed on.

### museld Threading

- Main thread: Vulkan command recording + SDL event loop (`InputController::poll`, which must stay on the main thread)
- Reader thread: the sync measurement, timebase fit and per-line resampling (about 2 ms per frame for NTSC, 1 ms for MUSE); the lattice, smoother and curve are `timebase/LineTimebase`, shared by `SdtvFrameReader` and `MuseFrameReader`, which supply the standard's sync detection, vertical anchor and resampling
- Demodulator thread (`museld-demod`): input read + RF demod GPU pipeline; logs per-section timing at info level (`ePerformance`), for both MUSE and NTSC
- EFM worker thread (`museld-efm`): EFM demodulation off the demodulator thread; blocks flow vacant → demod → EFM queue → filled, order preserved by the single FIFO worker. The NTSC worker (EFM or analog demod always runs), the NTSC reader thread (timebase and resampling vs input wait per frame) and the NTSC decoder (per-section, including the fence waits and the host reads of mapped buffers) also log `ePerformance` timing
- GPU: Async compute via SPIR-V shaders (`player/src/shaders/*.comp`)

### Compiler Flags

- Always: `-ffast-math`, and `-march=${MUSELD_ARCH}` — `native` by default, but the
  packages pin a portable baseline (see **CI and Packaging**); empty means no `-march`
- Debug: `-fsanitize=address`
- macOS: `-mmacosx-version-min=15.0`

### Reed-Solomon Decoder Strategies

`rs/ReedSolomon.h` supports four `DecodingStrategy` values:
- `RS_NONE` — no correction
- `RS_C1` — conservative: correct 1 error or 2 erasures, otherwise erase all
- `RS_C2` — corrects 1-3 erasures or 1 error (+1 erasure via two-error path)
- `RS_MAX` — error-only correction (erasure path currently disabled via `false &&`)

The CIRC pipeline uses RS_C1 for the first pass and RS_C2 for the second.
