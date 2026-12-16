# Raspberry Pi 5

This document records an investigation into whether museld can play back MUSE or NTSC on a
Raspberry Pi 5. The short answer is no, and not by a margin that tuning can close: NTSC
decodes at about **1 frame per second against a 29.97 fps target**, and the Pi's V3D GPU
turns out to be no faster than software rendering on the four Cortex-A76 cores.

That was July 2026, and the sections from **Verdict** on describe that state.  The next section
is a second look in December 2026, with a newer system and newer code: about **4 fps for NTSC and
1 fps for MUSE, on the CPU**, with the GPU further behind than before.  The conclusion stands.

The investigation is still written up here because the reasons are specific and several of
them are portability bugs that matter beyond this board.

Measured on a Raspberry Pi 5 Model B (4 GB), Debian bookworm, kernel 6.1.69, Mesa 24.2.8
(V3DV, `V3D 7.1.7.0`), on 2026-07-23. Captures: a 40 MHz NTSC `.lds` and a `muse-16`/`u16`
MUSE capture.

## December 2026

Measured 2026-12-16 on a Pi 5 with 8 GB, Debian 13 trixie, kernel 6.18.65,
Mesa 26.2.8 (V3DV `V3D 7.1.7.0`; llvmpipe on LLVM 19), master 0fd5200. `--no-sync`, runs of about
45 s, no thermal throttling. The NTSC input is a 40 MHz `.lds`; the MUSE input is `muse-16`, so it
includes **no RF demodulation** (there was no MUSE RF capture on the machine). Frames per second,
against 30 for real time:

| | July code, V3D | July code, llvmpipe | December code, V3D | December code, llvmpipe |
|---|---|---|---|---|
| NTSC | 0.96 | 1.04 (*) | 0.79 | 3.7-4.1 |
| NTSC, `--no-dropout` | - | 1.31 (*) | 0.79 | 4.1 |
| NTSC, also no 3D comb, edge-directed or film mode | - | - | 0.88 | 4.5 |
| MUSE (`muse-16`) | 2.1 | 1.8 | 0.2 | 1.0 |

(*) Measured in July on Mesa 24.2.8; everything else is on Mesa 26.2.8. The July code hangs on
today's llvmpipe with NTSC input, one thread spinning at 100% before the first field (not
investigated), so how much of the llvmpipe gain is museld's and how much Mesa's is unknown.

- **V3D did not gain from the new driver**: the July code went from 0.92 to 0.96 fps on NTSC.
- **llvmpipe is now about five times faster than V3D** on both inputs.
- **MUSE is slower than in July** on both devices. `filter_diamond.comp` dominates: its two large
  dispatches take 0.8 s and 2.3 s on V3D, 75 ms and 216 ms on llvmpipe. The 7x13 kernel of
  2026-11-20 is the likely cause, but was not isolated by a test.
- **NTSC on V3D**: `sdtv_decode_single_field` 247 ms per field, `sdtv_deemphasis` 100 ms per
  dispatch, two a frame (llvmpipe: 16 ms and 4-5 ms). In the demodulator `envelope_block_sums`
  alone takes 72 ms of a block whose budget is 13.1 ms (llvmpipe: 4.6 ms).
- **NTSC on llvmpipe**: demodulation takes about 34 ms per 13.1 ms block, 2.6x too slow by itself.
- **V3D's picture is right**: against llvmpipe 98.9% of subpixels are identical on an NTSC frame
  (max difference 1/255) and 96.5% on a MUSE frame (max 7/255).

### What changed in the driver

- Mesa 26.2.8 reports `shaderFloat16`, `shaderInt16` and `shaderInt8` on V3D, which 24.2.8 and
  25.0.7 did not, and a `maxComputeSharedMemorySize` of 32768. Whether the 16-bit arithmetic is
  native or still promoted was not checked.
- Unpatched master therefore no longer falls back to llvmpipe on its own: it picks V3D and stops
  with "No available memory for host access type 4", as there is still no `eHostCached` memory
  type. `VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json` selects llvmpipe, the faster
  device anyway.
- `maxPerStageDescriptorStorageBuffers` is still 8. Five shaders now bind more, up to 16 in
  `sdtv_decode_single_field.comp`; they run correctly with master's check out of the way.

### Building

The stock toolchain is enough on trixie, none of the clang and Vulkan-Headers steps below:

```bash
sudo apt-get install cmake pkg-config libvulkan-dev glslc libsdl3-dev libflac++-dev
cmake -S player -B player/build-pi5 -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DUSE_LIBAV=OFF -DUSE_OCR=OFF -DBUILD_AC3RF_DECODE=OFF
cmake --build player/build-pi5 --target museld -j4
```

### State of the branch

Master was merged in December. Of the patches listed under **Changes in this branch**, the workgroup
clamp is gone (master does it itself), the optional 16-bit features matter only for Mesa versions
before they were reported, and the uncached memory fallback is still needed. New is that
`ComputeShader` warns on stderr instead of refusing a shader that exceeds the descriptor limits.

## Verdict

| | V3D GPU | llvmpipe (4× A76) | target |
|---|---|---|---|
| NTSC, dropout concealment on | 0.92 fps | 1.04 fps | 29.97 fps |
| NTSC, `--no-dropout` | 1.14 fps | 1.31 fps | 29.97 fps |

MUSE is likewise a few frames per second.

That llvmpipe — a software rasteriser — beats the actual GPU is the result that settles the
question. V3D is not acting as an accelerator here, so "port the pipeline to the GPU
properly" is not an available fix. Even eliminating every inefficiency identified below
would leave playback several times short of realtime.

RF demodulation alone, GPU time only, is 4.2× over budget for NTSC at 40 MHz and 6.0× for
MUSE at 62.5 MHz — before any decoding happens.

## Building on the Pi

Two obstacles, neither related to performance.

Debian bookworm ships GCC 12, which has no `<format>`, and museld uses `std::format`
throughout. GCC 13 or newer is in neither bookworm nor bookworm-backports. Use clang with
libc++:

```bash
sudo apt-get install clang-19 libc++-19-dev libc++abi-19-dev libflac++-dev
```

Bookworm's Vulkan-Hpp is 1.3.239, but the code uses `vk::detail::DispatchLoaderDynamic`,
which needs 1.3.29x or newer. The headers are header-only, so a newer copy is enough; the
1.3.239 loader is fine to keep.

```bash
git clone --depth 1 --branch v1.4.309 https://github.com/KhronosGroup/Vulkan-Headers.git
cmake -S player -B player/build-pi5 \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++-19 \
  -DCMAKE_CXX_FLAGS="-stdlib=libc++ -isystem $PWD/Vulkan-Headers/include" \
  -DCMAKE_EXE_LINKER_FLAGS="-stdlib=libc++" \
  -DMUSELD_ARCH=native -DBUILD_PYTHON=OFF -DUSE_LIBAV=OFF -DBUILD_AC3RF_DECODE=OFF
cmake --build player/build-pi5 --target museld -j4
```

libFLAC++ is built against libstdc++ but links against a libc++ museld without trouble —
its API does not pass standard library types across the boundary.

## What V3D cannot do

`vulkaninfo` on V3D 7.1 reports, against what the code assumes:

| Feature or limit | V3D | museld assumed at the time |
|---|---|---|
| `shaderFloat16`, `shaderInt16`, `shaderInt8` | not supported | required by `checkDeviceFeaturesSupport` |
| `maxComputeWorkGroupInvocations` | 256 | `c_default_linear_workgroup_size` is 1024 |
| `maxComputeSharedMemorySize` | 16384 | one shader used 16896 — since fixed |
| `maxPerStageDescriptorStorageBuffers` | 8 | one pipeline layout uses 10 — now diagnosed |
| memory types | one, `DeviceLocal\|HostVisible\|HostCoherent` | `eHostCached` on every host-read path |

Two of these were portability bugs rather than Pi quirks, and were fixed on master after this
investigation. The FIR shaders now size their shared memory from specialization constants set
to the filters actually being run, which brings the block to 4-8 KiB and inside the 16 KiB that
`maxComputeSharedMemorySize` is guaranteed to be — so that row no longer applies to any device.
`ComputeShader` now also compares each shader's descriptor counts against what the device
reports and refuses to run rather than exceeding them silently, which is what a V3D would now
hit on `combine_still_and_moving.comp`. The remaining rows are genuine V3D limitations, and the
patches described below are what works around them.

Without the `shaderFloat16` exception, `checkDeviceFeaturesSupport` rejects V3D outright and
museld silently falls back to llvmpipe — which is what happens on an unpatched build, and is
worth knowing when reading any Pi benchmark.

### The 16-bit shaders run anyway

Every `muse/` and `ntsc/` decode shader does real `float16_t` arithmetic, not merely 16-bit
storage, and V3D has no 16-bit ALU. They nonetheless produce correct pictures, because
nothing at runtime enforces the rule: SPIR-V capability bits are checked only by the
validation layer, never by V3DV. Mesa's NIR compiler sees 16-bit operations on a device
without them and promotes the lot to 32-bit.

With `VK_LAYER_KHRONOS_validation` enabled the violation is explicit:

```
vkCreateShaderModule(): The SPIR-V Capability (Float16) was declared,
but none of the requirements were met to use it.   [VUID-VkShaderModuleCreateInfo-pCode-01091]
```

Exporting the same frame from V3D and from llvmpipe, which does support fp16, confirms the
lowering is correct rather than merely plausible: 94.2% of subpixels are bit-identical, the
maximum difference is 3/255 and the mean 0.058/255. That residual is the signature of the
two devices computing at *different* precision — fp32 on V3D against genuine fp16 on
llvmpipe — which is what promotion predicts.

So **no fp32 shader port is needed for the Pi**. The same applies to the `Int8` capability.
Declaring these without the feature leaves the code formally out of spec on V3D, but harmlessly
so: it only matters where the decode shaders are wanted at all, and any device fast enough to
run them has real fp16.

The shared-memory and storage-buffer overruns validation reported alongside these were a
different matter — silent, and not specific to this board — and have since been fixed on
master, as noted above.

## Where the time goes

Per NTSC field, against a 16.7 ms budget, on V3D:

| Shader | Time |
|---|---|
| `ntsc_copy_to_frame` | 407 ms (187 ms with `--no-dropout`) |
| `ntsc_decode_single_field` | 193 ms |
| `ntsc_combine_still_and_moving` | 4.5 ms |
| `ntsc_decode_two_fields` | 3.7 ms |
| `ntsc_detect_color_burst_phase` | 0.3 ms |

Two shaders account for essentially all of it, and both for the same reason: they re-read
global memory many times over where the data they need spans only a few distinct addresses.

`ntsc_copy_to_frame` is a 24-tap de-emphasis FIR that calls `is_dropout()` — itself a 9-tap
scan — inside *every* tap, and on a flagged sample additionally searches outward over up to
eight lines. That is roughly 216 global reads per pixel in the clean case and up to about
1900 in a dropout. Dropout concealment alone costs 219 ms per field, which is what the
`--no-dropout` column isolates.

`ntsc_decode_single_field` recomputes `chroma_sample()`, three global reads, once per tap of
a 19-tap loop: about 95 reads per pixel across only some 21 distinct columns.

The scale of the waste shows up in the achieved rates. These 2D decode shaders manage
roughly 50–60 MMAC/s. The linear RF demodulation FIRs — which stage their input through
shared memory before filtering — reach about 835 MMAC/s on the same GPU. The decode shaders
are therefore around 15× off, purely from untiled redundant loads.

This is the one clear optimisation lead in the whole investigation, and it is not enough:
recovering all 15× still leaves the decode stage roughly 2× short, with the demodulation
stage separately 4–6× over budget on top.

## Command buffer recording

A separate and unrelated cost: V3DV spends **44–52 ms of CPU per block** merely recording
the demodulation command buffer, against 0.14 ms for llvmpipe. Broken down, essentially all
of it falls in the six `enqueueComputeShader` calls, each of which inserts a pipeline
barrier — and on V3DV a barrier ends the current job and begins another.

It is real, it is probably reducible, and it is dwarfed by everything above.

## Changes in this branch

The commit accompanying this document contains the minimum needed to get museld onto V3D at
all. Each change is marked `EXPERIMENT (pi5-investigation)` in the source. They are
diagnostic scaffolding, not a proposed Pi 5 port:

- `VulkanManager` — treat `shaderFloat16`, `shaderInt16` and `shaderInt8` as optional rather
  than required, and enable at device creation only those the device actually has.
- `ComputeShader` — clamp the default linear workgroup size to the device's
  `maxComputeWorkGroupInvocations` instead of assuming 1024.
- `VulkanMemoryObject` — accept uncached host-visible memory as a last resort, since V3D
  offers no `eHostCached` type at all.
- `MuseRfDemodulator` — break the recorded-time figure down by phase, which is how the
  command buffer recording cost above was located.

This branch predates the two portability fixes it prompted, so it does not carry them. Rebasing
it onto a master that has them would drop nothing here: they address different limits than the
four patches above, which remain the ones V3D needs.

## If this is revisited

The kernel used here, 6.1.69, dates from December 2023 and is old for a Pi 5; current
Raspberry Pi OS carries 6.12 and Mesa 25.x. That is worth re-testing for certainty, and it
might well dent the command buffer recording overhead. It will not move a 25× gap.

Closing that gap needs an algorithmic change rather than driver or shader tuning — a
cheaper concealment strategy and shared-memory tiling in the 2D decode shaders would be the
places to start, but the demodulation stage would still have to be reconsidered separately.
