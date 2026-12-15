# museld — Real-time MUSE, NTSC and PAL Laserdisc Player

[![CI](https://github.com/staffanu/museld/actions/workflows/ci.yml/badge.svg)](https://github.com/staffanu/museld/actions/workflows/ci.yml)

This repository contains a real-time decoder for Hi-Vision MUSE, NTSC and PAL
laserdiscs, along with a reusable library and CLI for decoding AC3-RF surround audio and EFM CD
audio from laserdisc RF captures.

museld is a player: it decodes a capture while it plays, to a window and the audio device,
and can also render it to a video file. The
[ld-decode project](https://github.com/happycube/ld-decode) is the place for archival work,
where a capture is decoded offline into a time-base-corrected file that its tools then
analyse and filter. The two overlap on NTSC and PAL decoding but differ in what they are
for, and ld-decode has no MUSE decoder.

`ac3rf-efm-decode` decodes the AC3-RF surround track and the EFM (CD) track of a capture on
their own, without the player. It is not integrated with the ld-decode toolchain, but it
reads the same captures, so it is worth trying on an AC3 disc, or on a damaged disc whose
EFM track decodes badly elsewhere.

## Download

Windows and macOS builds are produced by CI and attached to
[releases](https://github.com/staffanu/museld/releases). Each zip contains everything the
programs need to run — unpack it and run them from a terminal. The macOS builds are
universal, running natively on both Apple Silicon and Intel, and need macOS 15 or newer:

| Download | Contains |
|---|---|
| `museld-windows-x86_64.zip`<br>`museld-macos-universal.zip` | The player and the decoder CLI. |
| `museld-windows-x86_64-full.zip`<br>`museld-macos-universal-full.zip` | The same, plus FFmpeg so that `--write` works and ONNX Runtime so that `--ocr` works. Several times the size. |

museld needs a GPU with Vulkan support and current graphics drivers; on macOS it reaches
the GPU through the bundled MoltenVK. Both builds are tested against real captures, the
macOS one on Apple Silicon, where museld is developed; the Intel half of the universal
build is built and run by CI but has had less use on real machines.

Neither download is signed with a paid certificate, so both systems object the first time.
On macOS, clear the quarantine tag once with `xattr -cr <folder>`, or download with `curl`
instead of a browser, which never sets it. On Windows, SmartScreen offers "More info" then
"Run anyway".

Builds of the latest commit (rather than the latest release) can be downloaded from the
artifacts of any green
[CI run](https://github.com/staffanu/museld/actions/workflows/ci.yml); this requires being
signed in to GitHub. On Linux, build from source as described below.

See **[docs/packaging.md](docs/packaging.md)** for what is inside the packages, how CI
builds them, and how to make a release.

The Apple TV app is in public beta on TestFlight: install the TestFlight app on the Apple TV,
then open [testflight.apple.com/join/sY1EABfd](https://testflight.apple.com/join/sY1EABfd)
on a phone or computer signed in to the same Apple ID and accept the invitation. It needs an
Apple TV 4K (2017 or later) and plays captures from a web server on the local network, see
*Apple TV* in [docs/museld.md](docs/museld.md). The port and its state are recorded in
[docs/tvos-port.md](docs/tvos-port.md).

## Components

### museld

A real-time [MUSE](https://en.wikipedia.org/wiki/Multiple_sub-Nyquist_sampling_encoding),
NTSC and PAL laserdisc decoder. Video filtering runs on the GPU via Vulkan
and GLSL compute shaders. Audio is output via the bundled [miniaudio](https://miniaud.io/) library.
NTSC playback can take its audio from the analog FM, EFM (CD), or AC3-RF surround track;
AC3 — and the DTS bitstream that DTS discs carry on the EFM track, detected automatically —
are decoded with FFmpeg (in the builds that include it), with all 5.1 channels sent to the
audio device; `--write` keeps the AC3 track as the original bitstream.

Playback is controlled entirely with keyboard shortcuts, so it can be driven from the sofa with
any Bluetooth keyboard, or [BridgedIrRemote](https://bitbucket.org/staffanulfberg/bridgedirremote/src/master/), an Android
remote control app that pairs with the computer.

See **[docs/museld.md](docs/museld.md)** for the full player reference, and
**[docs/udp-capture-stream.md](docs/udp-capture-stream.md)** for the UDP stream a
network-attached capture device sends it (a proposal, open for comment).

### ac3rf-efm-decode

A CLI and reusable C++ library for decoding:
- **EFM**: digital CD audio, using CIRC Reed-Solomon error correction. Works for RF signals from
  Laserdiscs or CD players. DTS on Laserdiscs is also EFM-encoded.
- **AC3-RF**: QPSK-modulated AC3 surround audio at 2.88 MHz carrier, as stored on Laserdiscs.
- **The EFM subcode**: the table of contents, track positions, catalogue number, ISRCs and
  CD-TEXT as a text dump, and the CD+G graphics (karaoke discs, the LD-G subtitle track of
  some laserdiscs) drawn to PNG files, with a script for ffmpeg to make a movie of them.

See **[docs/ac3rf-efm-decode.md](docs/ac3rf-efm-decode.md)** for the CLI reference, and
**[docs/ac3rf-decoding.md](docs/ac3rf-decoding.md)** for a detailed explanation of how AC3-RF
decoding works.

### fl2kmuse

Standalone test signal generator for MUSE signals via an FL2K USB device.
This project has very limited scope and was used to validate from assumptions
about MUSE encoding.

### picostream

Standalone tool for streaming data from a Picoscope 5000-series oscilloscope to a file or FIFO,
from either an analog channel or the digital ports (MSO models). Sample rate, ADC resolution,
voltage range, coupling, channel, and capture length are set with command line options
(see `picostream --help`). It can auto-stop when the analog input goes silent
(`--stop-on-signal-loss`) and reports the min/max sample level and any ADC clipping on exit.
Used to capture MUSE RF in real time for piping directly into museld.
(The current tool I use to capture MUSE RF is [fx3usbadc](https://bitbucket.org/staffanulfberg/fx3usbadc).)

### ldconv

Standalone converter between the sample formats laserdisc RF captures come in: the packed
10-bit `.lds` of the Domesday Duplicator, the FLAC-compressed `.ldf`, and raw files such as
`.s16`. It does what `ld-compress` and `ld-lds-converter` do, byte for byte, but as a single
program rather than a shell pipeline, and it can cut a range out of a capture while
converting.

See **[ldconv/README.md](ldconv/README.md)**.

## Building

All components require CMake 3.22+ and a C++20 compiler.

### museld + ac3rf-efm-decode (default)

Both are built by default. Dependencies: Vulkan (a recent SDK, see below), SDL3, FLAC++,
pkg-config. Audio output (miniaudio), font rendering (stb_truetype), and the
subtitle font are bundled and need no packages. FFmpeg ≥ 7.1 is optional and enables video
file output (`--write`); with older or no FFmpeg, museld builds without it.

Ubuntu packages:
```bash
sudo apt install cmake pkg-config libvulkan-dev glslc libsdl3-dev libflac++-dev \
    libavcodec-dev libavformat-dev libavutil-dev libswresample-dev libswscale-dev \
    catch2
```

On Ubuntu 24.04 the distro Vulkan headers are too old for museld; instead of
`libvulkan-dev glslc`, install the [LunarG Vulkan SDK](https://vulkan.lunarg.com/sdk/home):

```bash
wget -qO- https://packages.lunarg.com/lunarg-signing-key-pub.asc | sudo tee /etc/apt/trusted.gpg.d/lunarg.asc
sudo wget -qO /etc/apt/sources.list.d/lunarg-vulkan.list \
    "https://packages.lunarg.com/vulkan/lunarg-vulkan-$(lsb_release -cs).list"
sudo apt update && sudo apt install vulkan-sdk
```

Ubuntu 24.04 has no `libsdl3-dev` either; on Linux, when CMake finds no SDL3 it builds one
from a release tarball into museld, which needs the X11 and Wayland development headers
(`libx11-dev libxext-dev libxcursor-dev libxi-dev libxrandr-dev libxfixes-dev
libwayland-dev libxkbcommon-dev wayland-protocols libdecor-0-dev`).  On macOS and
Windows a missing SDL3 package stops the configure instead, since the package managers
there have it (`-DMUSELD_FETCH_SDL3=ON` forces the build from source anywhere).

macOS (Homebrew):

```bash
brew install sdl3 vulkan-headers vulkan-loader molten-vk shaderc flac catch2 ffmpeg
```

Windows (MSYS2, UCRT64 environment — museld builds, but runtime is not yet well tested):

```bash
pacman -S mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,flac,catch,vulkan-headers,vulkan-loader,sdl3,shaderc}
```

FreeBSD (pkg — a secondary platform, built and tested by CI but without prebuilt
downloads; `ffmpeg` and `catch2` are only needed for `--write` and the tests):

```bash
sudo pkg install cmake pkgconf vulkan-headers vulkan-loader sdl3 shaderc flac ffmpeg catch2
```

Then build with:

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S player -B player/build-release
cmake --build player/build-release
```

GLSL shaders in `player/src/shaders/` are compiled to SPIR-V by `glslc` at build time.

### ac3rf-efm-decode only (minimal dependencies)

Dependencies: FLAC++ (`libflac++`), pkg-config.

```bash
cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_MUSE=OFF -S player -B player/build-ac3rf
cmake --build player/build-ac3rf

# With AddressSanitizer
cmake -DCMAKE_BUILD_TYPE=Debug -DBUILD_MUSE=OFF -S player -B player/build-debug
cmake --build player/build-debug
```

### fl2kmuse (standalone, requires libosmo-fl2k)

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S fl2kmuse -B fl2kmuse/build-release
cmake --build fl2kmuse/build-release
```

### picostream (standalone, requires Picoscope SDK at /opt/picoscope)

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S picostream -B picostream/build-release
cmake --build picostream/build-release
```

### ldconv (standalone, requires FLAC++)

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S ldconv -B ldconv/build-release
cmake --build ldconv/build-release
```

## Running tests

```bash
cmake -DCMAKE_BUILD_TYPE=Debug -DBUILD_MUSE=OFF -DBUILD_TESTING=ON \
    -S player -B player/build-debug
cmake --build player/build-debug
cd player/build-debug && ctest -V
```

## Quick start — museld

```console
wget https://madeye.org/ld-captures/public/MUSE-sony-test-disc-makeup-62.5MHz.rf.s16
./player/build-release/src/museld MUSE-sony-test-disc-makeup-62.5MHz.rf.s16
```

![MUSE test picture](test-picture.png)

## Author and License

Software written by Staffan Ulfberg 2021–2026.

Licensed under the [GNU General Public License](gpl-3.0.txt), version 3 or (at your option) any later version.
