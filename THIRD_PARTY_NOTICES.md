# Third-party notices

## libebur128 1.2.6

Loudness and true-peak measurements for offline export use unmodified libebur128,
commit `67b33abe1558160ed76ada1322329b0e9e058b02` (v1.2.6),
[upstream source](https://github.com/jiixyj/libebur128/tree/67b33abe1558160ed76ada1322329b0e9e058b02).
Copyright (c) 2011 Jan Kokemüller, MIT. The internal BSD queue implementation is
Copyright (c) 1991, 1993 The Regents of the University of California,
BSD-3-Clause. Full notices are in `LICENSES/libebur128-MIT.txt` and
`LICENSES/libebur128-queue-BSD3.txt`; the upstream R128Scan notice is also retained
in `LICENSES/libebur128-R128Scan-MIT.txt` (that example is not built).
Only `ebur128.c` and its bundled queue header are compiled; upstream examples and
players are excluded. Pinned archive SHA-256:
`d937ec68d83db083e39950d30b96676dfe81d6add78101d3477b061696a75459`.

Centweave original application code: Copyright (c) 2026 BingAlpha, MIT (see LICENSE). Third-party components and local modifications to FluidSynth retain their separate licenses. Do not replace third-party copyright statements. The complete inventory is in LICENSES/README.md and LICENSES/manifest.json.

感谢 BioHazard 开源 MusicBoxDesigner 项目，为本项目提供参考和可复用的技术资源。

MusicBoxDesigner: Copyright (c) 2023 BioHazard, MIT, pinned commit 56531b9e8319b58311a8c1b7cd2dd02c59d2303d. Design reference only in this implementation; optional offline reuse is deferred. Full original text: LICENSES/MusicBoxDesigner-MIT.txt. No upstream fonts/images included.

| Component | Version | License / text | Use |
|---|---|---|---|
| SDL3 | 3.4.18 | zlib, LICENSES/SDL-zlib.txt | window/input; audio disabled |
| Dear ImGui | 1.92.9b docking | MIT, LICENSES/ImGui-MIT.txt | controls, drawing, official SDL/OpenGL backends |
| miniaudio | 0.11.25 | MIT-0 option, LICENSES/miniaudio-MIT0-and-PublicDomain.txt | WASAPI device only |
| FluidSynth | 2.6.1 | LGPL-2.1-or-later, LICENSES/FluidSynth-LGPL.txt | dynamically linked SF2 engine |
| libsndfile | 1.2.2 | LGPL-2.1-or-later, LICENSES/libsndfile-LGPL.txt | dynamically linked WAV I/O |
| GCEM | 1.18.0 | Apache-2.0, LICENSES/GCEM-Apache2.txt | FluidSynth compile-time math |
| nlohmann/json | 3.12.0 | MIT, LICENSES/JSON-MIT.txt | non-real-time serialization |
| CLAP SDK | a47f6badb49d948fd009998f28309cdab78979c9 | MIT, LICENSES/CLAP-MIT.txt | native plugin host ABI |
| VST3 pluginterfaces | 4f547e8e102b47de4a8b8aaf343c73b700786372 | MIT, LICENSES/VST3-Pluginterfaces-MIT.txt | host interfaces and FUnknown implementation |
| miniz | 3.0.2 | MIT, LICENSES/miniz-MIT.txt | project ZIP container |
| Centweave Sans SC Regular (Noto Sans SC derivative) | wght=400 from pinned source | OFL-1.1, LICENSES/NotoSansSC-OFL.txt | UI font; weight instantiation and family rename, recorded in manifest |
| Upright Piano KW small | SF2 archive 20190703 | CC0-1.0; package license retained in resources/soundfonts | default piano |

Full dependency URLs/hashes: dependencies.lock.json. Resource source/hashes: resources/resource_manifest.json.

LGPL DLLs remain replaceable. Release packaging must provide corresponding library source (including the FluidSynth modification), build options and all notices, or another compliant source access arrangement. A private development folder is not a completed release-compliance package. The application's MIT license does not waive LGPL or any SDK/plugin licensing.

OpenGL uses system drivers; Windows SDK/MSVC build tools are not redistributed. No ASIO SDK, JUCE, Qt, commercial FL artwork, or Lovely Composer sound resources are included. Python extraction tooling is a development-only dependency, not part of the runtime package.

Calibration SF2: generated sine data under CC0-1.0, no external samples. Generator code belongs to Centweave under MIT. KISS FFT is used for background analysis. CLAP/VST3 interfaces are pinned in dependencies.lock.json and their full original notices are included. The CLAP test module is Centweave-owned test code, not a bundled third-party instrument.


## User-owned RasterTone migration

The human author explicitly requested integration of their own lovely-vst source. `reuse/lovely_dsp/adapted/SynthEngine.h/.cpp` retain and adapt that sound core; `PresetLibrary.h` contains only the relevant data structures. Source paths and SHA-256 are recorded in `reuse/lovely_dsp/upstream_manifest.json`. Removed JUCE containers/math helpers, supplied native output and continuous-note adapters, and retained original low-resolution synthesis character. Centweave changes are Copyright (c) 2026 BingAlpha under this project's chosen code license.

The original research/redistribution wording is retained in `reuse/lovely_dsp/original_notices/README-license-excerpt.txt`. Human authorization covers their own code integration; it does not license third-party factory banks, graphics, skins, JUCE implementation, or Lovely Composer data. Those resources are excluded. The original plugin project remains unmodified. A locally installed RasterTone.vst3 is loaded only for an optional integration test and is not bundled.

OGG/MP3 uses a user-installed FFmpeg executable. FFmpeg is not distributed in the application package; its installed build has its own license and enabled-codec configuration.

## FluidSynth continuous-pitch local modification

FluidSynth 2.6.1 `src/rvoice/fluid_rvoice.c` retains its original LGPL-2.1-or-later copyright/license. Centweave modifies only sample phase-increment cents-to-Hz conversion to retain fractional cents, via `cmake/FluidSynthContinuousPitch.cmake`; Copyright (c) 2026 BingAlpha, LGPL-2.1-or-later. The downloaded upstream source is unchanged. The corresponding modified build source is `build/<preset>/generated/fluidsynth/fluid_rvoice.c`; source distribution must include the fixed upstream source and patch/build instructions. Modified FluidSynth remains a replaceable shared library. This local library modification remains LGPL and is not relicensed to MIT.

## KISS FFT 131.1.0

Copyright (c) 2003-2010 Mark Borgerding. BSD-3-Clause. Source: https://github.com/mborgerding/kissfft/tree/131.1.0 . Used unmodified kiss_fft.c and kiss_fftr.c for background audio analysis; built with double scalar. Full upstream copyright and license: LICENSES/KISS-FFT-BSD3.txt. Archive SHA-256: 9c2e19cc34ed910dcb509fd8ab561a523b923b6578703ace8c8f37f5a286bb25.

## libsamplerate 0.2.2

Source: https://github.com/libsndfile/libsamplerate/tree/0.2.2

Copyright (c) 2012-2016, Erik de Castro Lopo <erikd@mega-nerd.com>. BSD-2-Clause; full notice in LICENSES/libsamplerate-BSD2.txt. Unmodified upstream source, statically linked medium-quality sinc converter; initialization at sampler preparation, independent streaming state per voice. No upstream example/test applications included in distribution. Source archive SHA-256: `7bd06fabd57027e9c0fa22e6bd873e4916ab96ea132d6cb1b76e7fdd2ade1d20`.

## Signalsmith Basics / DSP

FDN reverb and lookahead limiter from Signalsmith Basics, commit 369e906e03760ec219d07b06fa06dc4fd099f377, MIT, Copyright 2022-2025 Signalsmith Audio / Geraint Luff. Source https://github.com/Signalsmith-Audio/basics/tree/369e906e03760ec219d07b06fa06dc4fd099f377 ; archive SHA-256 098f8b308d5a978705c173ad52d67ac206b5f58c9c0d8c8d6ffe41a0ac06c068.

DSP support headers v1.7.1, MIT, Copyright (c) 2021 Geraint Luff / Signalsmith Audio Ltd. Source https://github.com/Signalsmith-Audio/dsp/tree/v1.7.1 ; archive SHA-256 fa9ebe820fb28e89cb52c7b5da10b4d7a41d4ba28ee45d96dfc8371cd70e7035.

Upstream sources unmodified. Full notices in LICENSES/signalsmith-basics-MIT.txt and LICENSES/signalsmith-dsp-MIT.txt. Only reverb, limiter and required DSP headers instantiated; upstream plugins, GUI, analyser, linear and Hilbert components are not built.
