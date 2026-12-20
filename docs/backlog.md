# Developer backlog

Work worth doing, in rough order of value, with the reasoning behind each item so it can be
picked up cold.  This is a working list for development, not the list of known limitations in
`museld.md`: nothing here is promised, and items leave when done or when they stop making sense.
Last revised 2026-12-20.

## Housekeeping

- **Remove the abseil workaround in CI** once MSYS2 rebuilds `mingw-w64-ucrt-x86_64-onnxruntime`
  against abseil 20260817 (or later).  The step "Work around onnxruntime linked against an older
  abseil" in `.github/workflows/ci.yml` prints "this workaround step can be removed" when that
  has happened.  Background: MSYS2 moved abseil-cpp on 2026-10-29 without rebuilding onnxruntime
  1.29.0-2, and the full Windows package's museld.exe failed to load.
- **muse-16 (16.2 MHz baseband) input type** is legacy: keep it working for existing u16 files,
  no new formats or level work, remove when nothing needs it.
## Picture quality

- **Noise reduction, spatial.**  The temporal NR (`--nr`, key 6, 2026-11-11) averages still parts
  only; moving parts and PAL's 2.4x noise on them would need a spatial or motion-compensated
  stage, which is a different order of work.
- **Edge-template deringing of NTSC luma.**  Two artefacts sit next to every hard edge of some
  discs and are tied to the edge, not to the channel.  A dip 150-250 ns before the edge, mirrored
  on the two polarities (a linear-phase lowpass with a cutoff around 4-5 MHz and a first lobe of
  3-4% of the step, in the post-production chain: the VBI code pulses of the same frames come
  through flat within 1 IRE, so the disc, player and museld's filters are clean, and the pulses
  are too slow, 260 ns rise against the picture's 150, to train anything above 3 MHz); and a
  bright halo of 3-9 IRE for about 1 us after white-to-black edges, the pre-emphasis undershoot
  clipped at the sync tip at mastering.  No linear filter removes either: inverting the source
  lowpass boosts a band the channel has already emptied, and softening the video lowpass (what
  ld-decode's Butterworth does) only trades it against sharpness.  The adaptive fix: estimate a
  residual template per disc by averaging the signal around detected edges relative to their
  plateaus, normalised by step height (zero on a disc without the source filter), and subtract it
  at every edge scaled by that edge's height at its sub-sample crossing; the halo gets a template
  conditioned on step height, since it only appears when the undershoot clips.  The edge itself
  is left alone, so nothing softens.  Its limit is a real 200 ns line of a few IRE beside an
  edge, told apart only by not being edge-correlated over the frame.  Seen on black text on a
  white card (2026-11).  Tried offline on that frame (2026-11-11), three model levels: a
  per-edge template outside the transition (the dip fell from 5.0% to 3.6% of white), the
  measured edge response minus a clean step over the whole edge (3.7%), and a per-line step
  fit with joint least squares of the heights and per-edge softness (4.2%).  None cleared it,
  because the glyphs are anti-aliased by their character generator and so softer than the
  card's own edges: the ringing they carry is the same chain's, but smeared and shifted, and a
  response learned from the sharp edges misfits them on the foot of the edge rather than on
  the lobe.  A joint non-linear fit of position, width and height per edge might, but not at
  real-time cost and not safely on noisy film; the practical lever stays a softer video lowpass
  as a per-disc option.  Parked.
## Functionality

- **Per-capture remembered settings:** a sidecar file next to the input, written on quit and
  read on open, for what the state file remembers (aspect, overscan, audio track, subtitle
  tracks, black level, CX, tint).
- **Player-like transport:** step backwards, slow motion, fast scan with picture.  These need
  frames decoded out of order or at another rate, unlike the searches (done 2026-11-14), which
  only seek.
- **AC3 bitstream passthrough** to the audio device for an AV receiver, instead of decoding to
  5.1 PCM.  Natural for the decoder-box setup.
- **Direct USB capture input** (Domesday Duplicator, Picoscope) without an external program.
- **HTTPS on the desktop builds**, not on tvOS (decided 2026-12-02).  As a streaming transport
  it buys little: the captures are too large for anything but the home network, where http
  works, and a NAS's self-signed certificate is exactly what would stop a stream from "just
  working".  As a client of public services it is a different matter: the OCR translation
  worker speaks OpenAI-compatible chat completions through cpp-httplib, and Anthropic serves
  that format at https://api.anthropic.com/v1/ (a Developer API key as the bearer token, a
  Claude model name; documented as a layer for testing and comparing models, the native
  Messages API being a small change to the JSON and two headers), so TLS in the desktop build
  would let `--ocr-translate` use a hosted model, and the same client then fetches .srt files
  and streams from an https:// server with no further code.  TLS costs nothing at run time for
  a few kilobytes of JSON (and a decryption pass of 3-12 % of one core for a stream); the cost
  is cpp-httplib's OpenSSL dependency in the build and the packages (docs/packaging.md), with
  the system trust store doing the certificate work.  The tvOS build stays http: OpenSSL would
  have to be built and a CA bundle shipped there, for no gain.
- **The EFM adaptive equalizer's criterion.**  The 31-tap sign-error LMS ahead of the timing
  detector adapts blind, towards samples of +-1 with its own slicer as the reference, and the
  first CD-TEXT capture (a CD's RF at 25 MS/s, 8 bit, decoded as baseband) showed where that
  gives way: with noise above the EFM band reaching it, the taps drifted into shapes with a
  half-bit delay built in (two equal centre taps) and an asymmetric response, the
  Mueller-Muller error then carried an offset at every sampling phase, the loop's integrator
  sat at the edge of its anchor window and the frame lattice could not hold until the next
  disturbance shook the taps loose -- a third of the subcode blocks lost, and which third
  depended on the input level and on the first sample, because the taps' path is chaotic.
  The lowpass the RF path always had cures it on both baseband captures at hand (the
  2026-12-20 Done entry).  The criterion itself is still fragile: constraining the taps to
  linear phase removed the timing coupling and decoded that capture best of all, but the
  LD-1100's reference-disc capture needs the asymmetric correction and stops decoding with the
  constraint; a fixed centre tap, a ten times smaller step, and taking the timing error from
  the unequalized signal each made the capture worse.  A criterion that cannot move the
  sampling phase (a fractionally spaced equalizer with the timing loop on its input, or a
  decision-directed update gated on the frame sync) is the proper fix if another disc
  misadapts with the lowpass in place.
- **OCR polish:** a presentation-delay buffer would remove the one-second subtitle lag and allow
  inpainting the burned-in text away; in-flight translations should be flushed at exit.

## Done since this list was started

- 2026-12-20: the baseband EFM input (`--efm`) is lowpassed at 1.7 MHz before the timing
  recovery like the RF input always was.  Found through the input level dependency of the
  Trummor & Orgel CD-TEXT capture: the same samples at the 8-bit level and scaled to 16 bits
  decoded to different subcode block counts, as did the capture shifted by one sample or
  scaled by three -- not a level effect but chaos in the adaptive equalizer's taps on the
  out-of-band noise, which the lowpass removes (the open item above has the mechanism).  With
  it every variant decodes alike and the lead-in's blocks are all read; the user-contributed
  10 MS/s CD sample, which had C1 erasures in half its frames, decodes without any.  museld
  always uses the RF path, so its decode is unchanged.

- 2026-12-11: the README's "LD MUSE vs BS MUSE" question answered.  The Hi-Vision LD standard is
  EIAJ CP-3303 (1991, withdrawn 2004-09, based on the LaserVision CP-3302); its author's summary
  (Hioki, ITE journal 48(3) 1994, free on J-STAGE) says the disc records the broadcast signal
  with its emphasis as is (FM, 12.5 MHz carrier at level 128, 3.8 MHz deviation over 16-239, a
  2.278 MHz pilot at -31 dB for the player's TBC, EFM audio at -28 dB optional), and differs in
  the audio's row code -- a shortened (82,67) DEC-TED BCH over the same field instead of the
  broadcast's (82,74) SEC-DED, because disc errors are bursty: what AudioDecoder had found
  empirically ("all the specs say SEC-DED, but it is in fact DEC-TED") -- chosen by bit 17 of
  the audio control code, whose bits 15 (data suppression), 16 (audio output suppression), 21
  (copy guard) and 22 (video disc) are defined too, and in the video control bits 19 (non-standard
  source), 25 (copy guard) and 26 (video disc), all set on every disc scanned (bit 27, undefined
  there, is set as well on all three).  The decoder now picks the row code by bit 17 and logs the
  named bits; `MUSELD_MUSE_AUDIO_BCH=disc|broadcast` forces one.  Tested on discs, since a
  disc row is a valid broadcast codeword (the disc generator has the broadcast one as a factor):
  the broadcast decoder on Ursa Minor Blue's clip gives the same audio but 162 samples around the
  one row with two errors, on 30 s of the Top Gun x9 excerpt 8874 concealed samples against 7612
  (922 uncorrectable rows against 712; the weak code also miscorrects triple errors it cannot see);
  a unit test encodes rows with both generators and checks one error corrected by both, two by the
  disc decoder only.  The disc code's picture stop bit is now read (ST, the first bit of FADR2 on
  the programme track; the universal frame number's 17 bits and the track type in FADR1's bits
  2-3 confirm the reader); none of Ursa Minor Blue, jp-muse, 100 s of Top Gun or the Sony test
  disc's 120 s clip sets it.  Still unknown: the audio format field (bits 1-6, the standard's
  annex D), the TOC's format (annex A; the patent EP 0 532 277 remains the source) and video bit
  27.  The regression suite's MUSE renders are identical.
  Later that day, with the Sony test disc's capture whole on the NAS: no picture stop in
  chapters 0-8 and the last 16 s (the scan broke when the NAS dropped off the network); the
  capture starts on the lead-in's tail, and Hioki's table names what it carries: the track
  type in FADR1 (00 lead-in, 01 programme, 11 lead-out; the PF bit marks the TOC frames only),
  TCN the side's chapter count and LFN the programme's last frame on the lead-in (18 and
  42239 there, chapters 0-17, the programme ending on 42239), UFN all ones on the lead-in's
  last frame, CFN from 0 at each chapter and at the lead-out, TA for a TOC present.  DiscCode
  reads the track type for lead-in, lead-out, chapter and time (the pre-roll wrap rule went),
  shows the lead-in's announcement and the lead-out's frame, and exposes the chapter count,
  last frame and frame within the chapter for a later use; the unit test holds the measured
  words.  Regression identical.
- 2026-12-14: the EFM subcode decoded in full (`efm/SubcodeDecoder`, asked for by users of
  ac3rf-efm-decode): P, the Q channel's every ADR (position, lead-in TOC, catalogue number,
  ISRC, the laserdisc's ADR 4) with its CRC, the R-W channels' CD-TEXT (assembled per block,
  type and track, CRC checked) and graphics packs (counted by instruction, their GF(64) parity
  not checked), `--subcode-filename` for the dump with a summary that also goes to the log,
  `EfmDecoder::subcode()` for the player, which uses nothing of it yet.  Checked on the
  Jurassic Park CD capture (16-track TOC, lead-out 70:22:55, R-W all ones), Alien and Empire
  (ADR 4 chapters) and The Big Day (empty Q).  Open: the player could show the EFM track's
  TOC and position (the TOC is also what a freedb or MusicBrainz disc ID is computed from, so
  the titles could come from the network); the graphics parity.
- 2026-12-15: the CD+G screen (`efm/CdGraphics`): every TV-graphics instruction (memory and
  border presets, tile blocks set and XOR, scroll preset and copy with the display offset,
  colour tables, the transparent colour) on the 300 x 216 screen of indices, rendered as RGBA;
  the subcode decoder draws the packs as they come, `ac3rf-efm-decode --graphics-filename`
  writes a PNG when the screen has changed and settled, the blank screen at time zero first,
  and an ffconcat script that ffmpeg muxes with the decoded audio into a movie to scrub
  (no new dependency in the CLI).  Written from the format on synthetic
  packs (the unit test) before any disc with graphics was at hand: the CD+G pressing of Anita
  Baker's Rapture and three late Pioneer Japan laserdiscs with an LD-G subtitle track (PILF-2280
  Eraser, PILF-2787 Star Trek: Insurrection, PILF-2830 The Phantom Menace) are to be captured;
  the first look at their packs decides the player's LD-G subtitle track (the screen drawn over
  the picture as the subtitle overlay is, not text) and whether the GF(64) parity is needed on a
  laserdisc's noisier track.  The sign of the display offset (the picture moved up and left by
  it) is the convention chosen, to be checked on a scrolling karaoke disc.  Insurrection side 1
  captured the same day: the packs made no sense until the R-W channel's interleave (the Cirrus
  patent US5502696 describes it: three symbol swaps, symbol i delayed i mod 8 packs) was undone,
  which CD drives do in firmware; with it the subtitles render, Japanese and English.  The
  misread tiles that still drew wrong (a missing letter, a stray character at the screen's edge)
  led to the parity the same evening: the (24,20) code's field, roots and symbol order were
  found by trying the candidates on the clean packs (x^6+x+1, alpha^0..3, symbol 0 highest),
  `ReedSolomon` got the field width as a template argument, and the subcode decoder now
  corrects a symbol or three erasures per pack and refuses the rest (483 corrected, 4 refused in
  the first 58,000 packs).  2026-12-16: the two languages turned out to be CD+G channels (tile
  blocks carry one in their colour symbols' upper bits; the disc uses 1 for English and 2 for
  Japanese), chosen with `--graphics-channels` and counted in the summary, and the transparency
  instruction is a table of 16 levels, not one index: the dumps had been opaque black.  Done
  the same day: the player draws it as a layer of its own (not a subtitle track: the disc
  positions its graphics, the channel set is a mask, and CC and LD-G are to be compared side
  by side), the screen keeping a plane per channel so the mask applies when read; the SDTV
  decoder delays the rendered screen like the EFM audio, the overlay stretches it over the
  standard picture, the Subtitles page toggles the channels the disc has used, `--ldg` and
  the per-disc memory set them, channel 0 alone the default.  Checked on Insurrection side 1: the
  English in the letterbox bar, the Japanese over the picture, each on its own channel.  Not
  done: MUSE discs, the graphics in `--write` files, a channel change on a paused picture.
  On the Apple TV (same day, docs/tvos-port.md): fine with the EFM track as the audio
  (29.8 frames/s, no underrun), too slow with the analog track (22 frames/s), since the one
  audio worker then runs the EFM demodulation (12.2 ms) and the analog (5.5 ms) in a 13.1 ms
  block.  Settled by rule rather than a second worker (CPU is scarce there too): the graphics
  come only while the EFM track is the audio played, which is what an EFM feature suggests
  anyway; the extra decoding and its 15 s probe went.
- 2026-12-14: the MUSE table of contents read (`muse/DiscToc`).  It is in the picture lines
  of the same lead-in frames that announce the side (not in frames with PF set on line 564,
  which turned out to be transit frames with nothing in them): 128 words in line 564's format
  on lines 48+8n and 610+8n, as the patent EP 0 532 277 draws them, every word decoding on
  the Sony test disc and A River Runs Through It (side 1), and the Sony chapter starts all
  exact against a scan of the whole disc.  Lines 1-2 give each side's first chapter (and a
  small number in the frame field the patent's text does not name), 3-4 its last chapter and
  last frame, 5 on each chapter's start frame, side 1 then side 2; a chapter running over the
  side change is listed on both.  The player keeps the most complete block seen and logs it;
  the position search does not use it yet (it could land on a chapter without probing).
  Unit test with both discs' words.  Regression identical.  The same day: the menu's Contents
  page lists it (sides and chapters with start time and frame; select searches for the frame)
  and the V display carries its summary line.  And a disc change within one input (several
  discs in a capture, a live ADC over a swap) refreshes it: a lead-in whose table disagrees
  with the kept one replaces it, five frames of programme code that do not fit it drop it;
  signal loss was considered and rejected as a trigger, since a player's remote searches and
  side changes lose the carrier and land in the programme, with no lead-in to refill from.
  Checked on spliced m16 dumps (River lead-in then Sony lead-in: replaced; River lead-in then
  Sony programme end: dropped at the fifth frame) and on the Sony start alone (kept).  Two
  regression clips added for the lead-in and TOC (the Sony and River side 1 captures from
  2.5 s, cut over ssh from multivac): both captures hold 2.9 s of spin-up before the first
  frame locks, and the probe calls the Sony stretch ambiguous, so its clip gives the type.
- 2026-12-05: MUSE click repair (commit on this date).  The 2026-11-19 item: white-on-black
  titles on a weak-carrier capture (a Top Gun side from an HLD-X9) showed black breaks across
  the strokes, one- or two-sample impulses of either polarity from the demodulator's cycle
  slips, not dropouts.  Measured on 100 s of that side from the text card with
  `--write-muse16` and the decoder's rescale, non-linear step, de-emphasis and gamma redone in
  numpy: the strokes are one sample wide on the 16.2 MHz grid and the card is film, whose
  weave changes a stroke's sample by 60-110 levels between same-phase frames some fifty times
  per frame, and on 2:3 pulldown the same-phase neighbours N-2 and N+2 are often the same film
  frame while N is the other, so of the two-sided departures in the frame buffer's domain only
  one in twenty was a click by the output's own verdict, and a one-sided comparison with N-2 was
  at chance on which frame held the click (every third opinion tried -- frame N-1 at the sample
  or interpolated, the vertical neighbours, the sign -- was too).  What separates the slip is
  its area: a fixed step of the phase is an impulse of fixed area in the baseband, about 900
  raw units, where a moved stroke's departure alternates in sign and sums to nothing (438 of
  520 two-sided departures under 100, 65 between 800 and 1000, none between); only the raw
  baseband keeps it, the non-linear step and the gamma's clip taking it away.  So the decoder
  now keeps five frames and shows the one two reads behind (the audio held with it, as the SDTV
  decoder does for PAL; 67 ms more latency), each `FrameBuffer` keeps the equaliser's output
  beside the decoded frame, and `repair_clicks_find.comp` flags a run of at most three samples
  departing from the agreeing neighbours' mean by 150 levels whose area over the run and a
  sample either side exceeds 450 and whose three-sample flanks sum to under 150 (a feature a
  film frame carries for its two video frames departs along its width and fails that), and
  `repair_clicks_apply.comp` replaces the de-emphasis filter's reach around it by the
  neighbours' mean.  On the card: 61 of its 70 raw-domain clicks found, the written output's
  one-frame departures from the adjacent fields (over 60 levels, the fields agreeing within 26)
  3822 removed against 1158 introduced over 3 s, the latter where the repaired stroke is the
  neighbours' rather than the frame's own; jp-muse 0.3 events per frame (4.9 without the flank
  test), Ursa Minor Blue 0.1.  The regression suite's MUSE renders are two frames shorter and
  Ursa Minor Blue's differ where its own few clicks are repaired; the NTSC and PAL renders are
  identical.  On the 2017 Apple TV (2026-12-08, Ursa Minor Blue from the NAS, the GPU
  timeline over 50 s with the repair on and with `--no-click-repair`): the second decoder
  stage's GPU time went from 6.2 to 6.4 ms per field, 12 ms more per second on the A10X's
  shared queue, which stayed at 82-83 % busy either way; the audio clean in both runs.
- 2026-11-23: the SDTV sync pass refuses a pulse found in an RF dropout.  A burst of carrier
  collapse had the slicer crossing its levels in the demodulated noise, and the false pulses
  chained onto the lattice pulled it off the grid: a clean PAL capture with the RF replaced by
  2 % noise for 1 ms twenty times a second (made offline) made the reader re-anchor on a
  vertical drift 18 times and re-label the lattice 17 times in 20 s, with the curve 456
  samples rms from the undamaged capture's and its local line period off by up to 9 %; at
  0.5 ms a hundred times a second, 10 and 21.  Now a pulse with 0.4 us of flagged samples over
  its extent and a microsecond either side is not a measurement and the lattice coasts on its
  period: no events on either burst copy, the curve within 0.16 samples rms of the undamaged
  one and the local period within 161 ppm.  Not any flagged sample: the detector flags about
  half of a collapse's samples in short runs, but a clean PAL disc carries isolated flags of
  one to three samples (the slew test, false on PAL) at 440 ppm, and refusing on any of them
  took 1.5 % of the real pulses (the unsupported lines per frame 15 to 24, the lattice none
  the worse); the count keeps that to 0.2 %, the curve within 0.01 samples of before.  The
  flag runs of a real scratch (the Abyss clip) are 8 to 15 samples, which the count refuses.
  Found while testing the video line clock as the EFM bit clock reference: the two are
  genlocked to 0.001 ppm and follow each other through 2000 ppm of wow to 0.04 bits, but the
  EFM loop gained nothing from it on noise or rot and lost through bursts, so that idea is
  dropped.
- 2026-11-21: live type switching tried on the ethadc UDP stream, from the desk: `ethadc-tx`
  (the ethadc repository's stand-in for the hardware) streamed compound captures -- a disc,
  8 s of no-carrier noise, another disc, made by `tools/compound-capture.py` -- to
  `museld udp://`, NTSC to PAL and to NTSC at 40 MHz, NTSC to MUSE and MUSE to MUSE at
  62.5 MHz.  Found and fixed: the SDTV reader stayed anchored through the gap (the sync
  detector finds pulses in noise, so the no-pulses guard never fired), the picture showed
  decoded noise instead of NO SIGNAL, and the next disc of the same standard took more than
  ten seconds of drift corrections to settle; now a frame with most lines unsupported by a
  pulse reports no signal, the lattice is dropped after half a second of it, and the next disc
  is acquired within about a second.  The analog-to-EFM audio fallback no longer fires during
  the gap.  Measured: a switch of standard comes 3 s after the first classifiable chunk (three
  agreeing chunks a second apart), 5-6 s after a spinning-up disc appears since its first
  seconds classify as nothing or at a line rate off the stream's; the three-chunk count is
  kept, since noise never classified as a type and the count costs two seconds.  The MUSE
  reader was right already.  On a Mac the loopback loses a tenth of 1440-byte packets at
  40 MHz (kern.ipc.maxsockbuf caps the receive buffer at 8 MiB); `--jumbo` cures it.
- 2026-11-21: the settings the keys change carry to the next input of the run (a disc's other
  side, on the command line or chosen in the browser), and the disc settings -- aspect,
  overscan, audio track, subtitle tracks, black level, CX, tint -- are applied by how recent
  the intent is: over the defaults the disc's memory, then the options given on the command
  line (before, the memory silently undid an option), then what the keys changed on the
  previous input of the same standard.  The state file holds only what differs from the
  defaults, so an untouched disc has no entry and nothing freezes the defaults of the day.
  The tint became a live setting the same day (K and L, the menu's Tint line, remembered per
  disc).
- 2026-11-21: the PAL dropout detector threshold, measured and left alone.  The slew
  corroboration's threshold is in units of the standard's deviation and was calibrated on
  NTSC; on PAL (deviation 0.57 MHz against 0.85, video band 5.8 against 4.2 MHz) legal signal
  crosses it 40 times as often, and the RF detector flags 390-490 ppm of the samples on clean
  PAL discs against 5 on NTSC at equal video SNR.  A ground truth was built from three
  independent masterings of one PAL programme (NYCSTM: two good copies at 27 dB and the
  rotted one at 13 dB, 18 s aligned by disc code to the line, by cross-correlation of the
  derivative to the sub-sample, compared after a 2 MHz low-pass with an edge mask, since the
  masterings' edge responses differ, and each departure attributed by the RF envelope): the
  good copies hold three real departures in 18 s, so their flags are false to within rounding;
  the rotted copy's 126 departures are 116 cycle slips of the demodulation (one sample, 400
  IRE after the low-pass, the envelope holding) and two carrier collapses of a microsecond.
  Doubling the threshold (what the bandwidth-over-deviation ratio suggests) takes the false
  flags from 494 to 18 ppm on the good copy and 391 to 1 on Big Day and keeps both collapses,
  but the picture does not change: the pinned-level corroboration that follows already
  discards the false RF flags, and the painted pixels per frame stay at 164 to 159 on the good
  copy and 120 to 119 on Big Day.  So the threshold is miscalibrated on paper and harmless in
  the picture, and is left as it is rather than re-recording the PAL goldens for nothing.
  Hanover bars and the V switch were checked on the rotted copy at 13 dB against a good copy
  the same day: below 0.0002 of full scale, no line loses its switch.  Reusable: the method,
  independent copies of a programme as a dropout truth, works for false alarms; it cannot
  label the defects a disc shares with no other copy, so a hit rate needs a disc known to be
  scratched and a second pressing of it.
- 2026-11-21: the SDTV black level sat 0.08 sigma of the blanking noise too high on every
  disc: `RobustNoise::median` returned the upper of the two middle values on an even count,
  and the porch windows it measures hold 16 samples, so each row's clamp level and the
  frame's blanking estimate were biased by that much (0.4 IRE on a 27 dB capture, 1.7 IRE on
  a rotted PAL disc at 13 dB), and the white-flag gain on NTSC the other way.  Found while
  comparing the decoder's rescaled frame against its own raw composite dump (a comparison
  between copies of a disc is no use: three masterings of one PAL programme differ by 4 % of
  range between themselves).  The median is the mean of the two middle values now; all 53
  regression goldens re-recorded (NTSC 59-65 dB against the old ones, the WOW text clip 43.8
  as its gain moved, PAL 50-56, MUSE 65-71).
- 2026-11-20: the MUSE motion detection.  The detector was the two-frame difference alone
  (frames N and N-2, the same sub-sampling phase), cored by a threshold that grew with the edge
  signal and the brightness.  Judged offline against the decoder's own intra-field decode (the
  difference between consecutive intra-field decodes of the same parity is alias-free, so it is
  a true change between the two frames the still path weaves; a candidate map's picture is the
  linear mix of the intra and inter-frame decodes, which is what the combine shader does), it
  missed most slowly panning outlines on Ursa Minor Blue -- beaded, dashed lines where the still
  path was woven over motion -- and on that 2:3 pulldown film called two frames in five moving
  where frame N-2 is another film frame but the weave partner N-1 is the same one.  The
  detector is now the NHK book's one-frame low-band detection (section 4.14): a 3 MHz
  low-pass of frame N minus that of frame N-1, the vertical [1 2 1] over the field's lines,
  rectified and cored from 2 to 5 grey levels, with the two-frame difference kept as the
  book's supplement for small high-frequency objects at a plain ramp from 8 to 16.  The two
  frames' samples are offset by half a sample whose side alternates line by line (the
  frame-offset pattern is a line-offset pattern within a field) and flips with the frame phase,
  so frame N-1 is read through the other polyphase of the same kernel from the side the row's
  phase says; without that the vertical [1 2 1] alone cancels the offset to first order (a
  still edge's residual 1.4 instead of 1.2 grey levels at 3 MHz; without the vertical filter
  5), which is why the book insists on it.  Measured on Ursa Minor Blue per field, pixels of
  the field grid where the reference sees a change of 3 or more grey levels: missed 23800 to
  14100, falsely moving 3400 to 3800; the normal decode's distance from the intra decode in
  moving regions 118k to 80k grey levels summed, from the inter-frame decode in still regions
  13.5k to 16.7k.  On the Sony test disc's still pattern the new detector gives a partial mix
  on 0.5 % of the pixels, along the colour bars' hard vertical edges, invisible.  Cost on the
  M2: the four passes 560 to about 310 us per field (the 9x4 difference window of the old
  pass 2 became a horizontal pass); on the Apple TV's A10X about 0.4 ms more per field of the
  decoder's 10 and 7.7 (fields 0 and 1, Sony test disc) at an unchanged 29.96 frames/s, and
  an interior path without the column clamps changed nothing measurable, so it was not kept.
- 2026-11-20: the MUSE chroma reconstruction filters.  The still path gathers four fields into
  row pairs, two adjacent frame lines from the two fields, whose rows hold complementary
  columns; `filter_c` filled each row's missing columns from the row's own neighbours, which
  halved the horizontal chroma resolution and quantised every vertical chroma edge a column
  apart in the two rows, a line-alternating sawtooth on every such edge (the V plane of Ursa
  Minor Blue shows it on every outline).  Now the missing column is the other row's sample, the
  book's inter-field interpolation, which the line-sequential chroma's vertical band (an eighth
  of a cycle per line) makes as good as the row's own.  The still path's 1:3 chroma upsampler
  is a Catmull-Rom cubic (a triangle before) and the moving path's chroma upsampler a separable
  cubic over 4x4 samples (bilinear).  Measured on the written file's U/V planes (point-sampled
  from the decoder's chroma, so a chroma-plane pixel is two luma pixels): the still path's
  horizontal edges 3.1-4.1 to 2.0-2.7 chroma pixels, which is 1.3-1.9 of the raw chroma
  samples, the signal's own limit; the moving path's 2.7-5.1 to 2.7-4.8 horizontally and
  2.6-3.1 to 2.1-2.65 vertically; a thin orange pole in Ursa Minor Blue keeps 29 units of
  chroma amplitude instead of 22.5.  Cost: the partner-row fill and the cubic 1:3 nothing
  measurable, the moving path's cubic about 15% of the combine shader (835 to 976 us per field
  on the M2).  Left as it was: the vertical fill between the two colours' row pairs, a linear
  interpolation the chroma's vertical band justifies.
- 2026-11-20: the MUSE luma reconstruction filters, measured on the Sony test disc's wedges and
  sweep (the stripes' contrast at a known frequency, fitted as a sine, against the flat areas'
  black-to-white swing): the quincunx diamond interpolator is the windowed ideal interpolator,
  7 lines by 13 pixels, in place of the 7x7 kernel from Vetterli's paper, which passed 0.60 at
  0.3 cycles per line and turned the rest into the stripes' alias -- a half-band interpolator
  wastes nothing, what it does not pass comes back as a checkerboard on the detail, the beaded
  texture on fine stripes and diagonals, 2.2 grey levels on the sweep's fine end and 0.06 after.
  The resolution limit itself did not move (the encoder's), the contrast at the limit rose by
  a tenth on the still path and a quarter on the moving one; the moving path's vertical
  interpolation is a cubic in place of the two-line average.  Costs: 301 against 161 us per
  still-path field on the M2, 1.0 ms per frame of the decoder's 16 on the Apple TV's A10X at an
  unchanged 30 frames/s (measured there from the decoder's per-field log; MoltenVK's
  per-dispatch timestamps read 40-60 us for every dispatch on that GPU and are no use).  Tried
  and rejected: a sharper 2:3 filter for the moving path (cutoff 0.16 instead of 0.13), which
  tripled the flat areas' texture.  Not touched: the chroma filters and the motion detection.
- 2026-11-19: a player's baseband output carries the MUSE signal as transmitted, both emphases
  intact, so museld's de-emphasis stages apply to it as to RF: the HIL-C1's 16.2 MHz output and
  the X9's RF of the same disc (A River Runs Through It, the Pioneer title card, a static
  white-on-black frame, 16 same-phase frames averaged on each side) agree sample for sample
  with the RF's emphasised samples (residual 4.8 codes after a gain and offset fit, below the
  single-frame noise), not with the RF after the linear de-emphasis (10.3; the edge profiles
  show it: both have the pre-edge dip and the overshoot of the emphasis, the de-emphasised
  RF neither), and where the non-linear stage acts (2500 of 35000 samples, by 11 codes rms)
  the RF before it matches better than after it (9.2 against 12.9).  The reader's crude
  level fit on such input (the 500th sample from each end of two frames to 16 and 239) does not
  matter: the decoder rescales every frame from the signal's own reference lines, and the two
  decoded pictures agree within 8 %.  The L key and the menu's non-linear de-emphasis toggle,
  which existed for this question, are gone.
- 2026-11-05: picture and sound regression harness (`tests/regression/`).
- 2026-11-06: live NTSC/PAL/MUSE type switching on a live input.
- 2026-11-09: `--write` keeps one file across the inputs that name it (the sides of a disc).
- 2026-11-10: EFM robustness merged: sync-anchored timing loop, confirmed re-framing, flagged
  start-up, opt-in gated C1 (`--c1-strategy`), the symbol and concealment dumps and `ldstack`.
- 2026-11-11: discs without analog audio carriers switch to the EFM track by themselves
  (`--analog` keeps the analog track).
- 2026-11-11: motion-gated temporal noise reduction on SD (`--nr off|low|high`, key 6, the
  menu's Picture page), off by default.
- 2026-11-11: the PAL CAV picture stop checked on the PAL test disc: the player pauses on its stop
  code as on NTSC.
- 2026-11-11: the black level and CX modes remembered per disc with the other disc settings.
- 2026-11-11: edge-directed interpolation of the moving parts on SD (`--no-edge-directed` for the
  vertical average).
- 2026-11-12: `--write` files carry the disc's start timecode and chapter marks, and an NTSC
  input's closed captions as a subtitle stream.
- 2026-11-12: `--write-audio analog,efm,ac3` writes the listed tracks as separate audio streams
  (2026-11-13: `muse,efm` on MUSE, checked on a MUSE capture with an EFM track: the EFM stream
  of the two-track file is bit-identical to the `--efm` render).
- 2026-11-13: the MUSE audio sync search leaves the pattern for the frame decode instead of
  consuming it, so a sync found at the tail of a pass no longer costs two misdecoded frames and
  three warnings on the next.
- 2026-11-14: going to a chapter, a CLV time or a CAV frame by number: select on the menu's
  Time/Frame and Chapter lines, which show the position (a digit cursor driven by the remote's five keys, or typed), the G key, `--time`
  and `--frame`, on the chapter search generalised to a position search.
