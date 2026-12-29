# Third-party notices

## Example music

The 22 EDO arrangement of *Flight of the Bumblebee* is © 真理哥.
The music in *False Testament*, *Overclocked Reason* and `example.cwv` is © BingAlpha.
See [example song credits and licensing](example/README.md) for the full list, including the four CC0 projects.

## Workspace extensions

Centweave embeds Lua 5.4.8 (MIT) for workstation extensions. Package installation
uses libarchive (BSD), liblzma from XZ Utils (0BSD) and zlib (Zlib). Their notices
are in `LICENSES/Lua-MIT.txt`, `LICENSES/libarchive-COPYING.txt`, `LICENSES/libarchive-source-notices.txt`,
`LICENSES/liblzma-0BSD.txt` and `LICENSES/zlib-LICENSE.txt`.

The optional Chord Diagram Lua package credits LΛMPLIGHT for Shasavistic notation
and Rtt for Nafchanaphata. BingAlpha adapted the interval and chord tools in
`ji_intervals.lua` and `tuning.lua` from JI-DAW by Elisamin123456 and its contributors.
These modules use the JI-DAW Noncommercial Fan Community Source License 1.0
(`LicenseRef-JI-DAW-NC-1.0`). The extension ZIP includes its Lua source,
upstream license, third-party notices and build instructions. [JI-DAW](https://github.com/Elisamin123456/JI-DAW) · [Original license](https://github.com/Elisamin123456/JI-DAW/blob/4a85aa6b2a457605a127a30da2a89da7236f4e55/LICENSE)

## Optional Windows installer

The Windows setup executable uses an NSIS installer stub with zlib compression.
NSIS 3.13 was used for the reference package. Its original notice is in
`LICENSES/development/NSIS-3.13-COPYING.txt`. The NSIS compiler is a
separate build tool and is not installed with Centweave.

## Optional independent MIDI validation

Development tests can use mido 1.3.3 (MIT), with packaging 24.1
(Apache-2.0 or BSD-2-Clause). Their complete original notices are retained in
`LICENSES/development/mido-1.3.3-MIT.txt` and
`LICENSES/development/packaging-24.1-LICENSE*`. These optional Python modules
are not linked into Centweave or bundled in the runtime package.

## Signalsmith Stretch and Linear

Pitch-preserving offline and realtime time stretching uses Signalsmith Stretch,
commit `a670068d9aeb64913331d5cc29337b19a457a7df`, and its required Signalsmith
Linear 0.6.6 backend. Both retain their MIT license. Stretch is Copyright
(c) 2022 Geraint Luff / Signalsmith Audio Ltd.; Linear is Copyright (c) 2025
Signalsmith Audio. Full texts: `LICENSES/signalsmith-stretch-MIT.txt` and
`LICENSES/signalsmith-linear-MIT.txt`. Sources:
[Stretch](https://github.com/Signalsmith-Audio/signalsmith-stretch/tree/a670068d9aeb64913331d5cc29337b19a457a7df),
[Linear](https://github.com/Signalsmith-Audio/linear/tree/0.6.6).
Archive SHA-256 values are pinned in `dependencies.lock.json`. Only the C++
headers are used; web bindings and examples are not compiled or distributed.
The supported PFFFT single-precision backend is used for synthesis. Existing
KISS FFT double-precision analysis and Signalsmith effects remain separate
consumers; Linear is required by Stretch's current API.

The realtime and offline consumers share a generated local precision patch from
`cmake/SignalsmithPrecision.cmake`: input intervals differing by even one sample
are reanalysed rather than reusing a previous spectrum. The downloaded source
remain unchanged. Both consumers use identical template/backend definitions
to avoid C++ ODR mismatches. The patch verifies the locked header
SHA-256 and retains the upstream MIT text in the generated header. Modification
Copyright (c) 2026 BingAlpha, MIT; this does not replace upstream copyrights.

The realtime sampler also copies the mutable state of a completed spectral
onset into a separately configured voice when their source, seek, and pitch
match. The generated Stretch and Linear STFT headers contain this change.
Centweave can prepare source spectra, energy, peaks and input phase angles for
constant-tempo onsets within a shared 2 MiB budget. Each voice uses its own
pitch mapping and computes the output frequency at render time. A voice
that leaves shared rendering also carries the current energy smoothing state.
For constant-tempo starts, a worker can publish an independent mid-preroll copy
of the STFT state and source-prefix cursor. The audio thread can finish this
preroll from the snapshot. Simultaneous voices sharing a rendered stream keep
separate envelopes and copy the required DSP history when their paths diverge.

The generated patch optionally shares input FFT spectra and input frequency twists when every input channel is bit-identical. Centweave detects this property once in the immutable source analysis. Both synthesis channels and their independent output histories, energy sums and phase locking are retained. The feature defaults to disabled for other consumers.

The duration-preserving host pitch processor also tracks silence and exact
left/right equality for each plugin output pair. The patch skips transforms
for silent pairs and reuses matching channel work while their histories agree.
These optimizations are opt-in and do not change the downloaded headers.

During faster playback with a small pitch shift, the generated Stretch patch can
batch mapped phase recovery, input interpolation and phase mixing for four
bands on SSE2. The
original scalar path handles slower playback, wider shifts, custom maps and
bins near classification or floating-point rounding boundaries. The Centweave
implementation is in `src/engine/SpectralPhaseBatch.h`, copyright (c) 2026
BingAlpha, MIT.

Sampler voices can also reuse an input FFT for the same immutable source,
channel and source-frame interval. The source cache and its integration
are Centweave modifications, copyright (c) 2026 BingAlpha, MIT.

The generated Linear derivative adds direct single-frame output from the
selected STFT ring. The build checks the locked Linear header SHA-256 and
retains its original MIT text in the generated header. Modification Copyright
(c) 2026 BingAlpha, MIT.

The generated patch also enables the existing silence path after a reset and
a full, exactly silent seek, using steady zero-history window normalization.
Partial seeks and intervening processing do not take this shortcut. Upstream
downloaded headers and their original copyright/license remain unchanged.

The generated Linear header also exposes separate window normalization,
inverse transform and overlap-add passes for the realtime scheduler. These
changes retain the same synthesis windows and output ring.

An optional CMake probe adds spectral stage timing to the generated header
for Windows callback diagnostics. The default production build omits it.

The generated header also exposes an explicit random-seed reset used by
Centweave's tempo voice seeks. Fresh, recycled and background-prepared voices
therefore start from the same seed, including extreme stretch ratios where the
upstream algorithm randomizes phase predictions. This extension does not change
the original archive or strip its notice.

The generated Stretch derivative also replaces four floor-to-integer band-index
conversions with equivalent truncation and negative-fraction correction. The
original finite, int-representable index domain is retained. The previous
precision/seed implementation is generated under a separate namespace solely
for differential tests; it is not included in the application executable.

## PFFFT single-precision synthesis backend

PFFFT is pinned to commit `b3344191adc040a0f4c8553a168ab38b3ef04367`
from [marton78/pffft](https://github.com/marton78/pffft/tree/b3344191adc040a0f4c8553a168ab38b3ef04367).
Its FFTPACK/UCAR BSD-style three-clause license, complete original copyrights
and the selected source/header notices are retained under `LICENSES/PFFFT/`.
The runtime uses pffft.c and pffft_common.c plus their float SIMD headers;
benchmarks, examples, PFDSP, convolution and double-precision FFT are not built.
Windows x64 uses the normal SSE backend; AVX2 is not required. Existing KISS FFT
is retained for analysis, rather than replaced with a float synthesis engine.

`cmake/PffftAlignedAllocator.cmake` produces a local allocator derivative with
a zero-size/overflow guard. This prevents an allocation retained by the Linear
adapter's zero-size destruction path. Original source bytes stay unchanged,
and the generated source retains the upstream license and local modification
notice. The patch and immutable input hashes are recorded in the dependency
lock. The Centweave integration scripts and wrappers are Copyright (c) 2026
BingAlpha, MIT; upstream copyrights and BSD obligations remain in force.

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
| SDL3 | 3.4.18 | zlib, LICENSES/SDL-zlib.txt | window/input and optional Direct3D 11 texture presentation; audio disabled |
| stb_truetype | 1.26, commit 2c980bb59875b0d32144a71867fbdebb2f77cd20 | MIT OR Unlicense (MIT selected), LICENSES/stb_truetype-MIT-or-Unlicense.txt | font rasterization for Centweave's software-rendered UI |
| miniaudio | 0.11.25 | MIT-0 option, LICENSES/miniaudio-MIT0-and-PublicDomain.txt | WASAPI device only |
| FluidSynth | 2.6.1 | LGPL-2.1-or-later, LICENSES/FluidSynth-LGPL.txt | dynamically linked SF2 engine |
| libsndfile | 1.2.2 | LGPL-2.1-or-later, LICENSES/libsndfile-LGPL.txt | dynamically linked WAV I/O |
| GCEM | 1.18.0 | Apache-2.0, LICENSES/GCEM-Apache2.txt | FluidSynth compile-time math |
| nlohmann/json | 3.12.0 | MIT, LICENSES/JSON-MIT.txt | non-real-time serialization |
| CLAP SDK | a47f6badb49d948fd009998f28309cdab78979c9 | MIT, LICENSES/CLAP-MIT.txt | native plugin host ABI |
| VST3 pluginterfaces | 4f547e8e102b47de4a8b8aaf343c73b700786372 | MIT, LICENSES/VST3-Pluginterfaces-MIT.txt | host interfaces and FUnknown implementation |
| OpenMPT VST2 declarations | [f223a2800b90ed2032ed81e3b7b102307deb1199](https://github.com/OpenMPT/openmpt/blob/f223a2800b90ed2032ed81e3b7b102307deb1199/mptrack/plugins/VstDefinitions.h) | BSD-3-Clause, LICENSES/OpenMPT-VST2-BSD-3-Clause.txt | VST2 ABI declarations adapted to use standard C++ types and headers |
| miniz | 3.0.2 | MIT, LICENSES/miniz-MIT.txt | project ZIP container |
| Centweave Sans SC Regular (Noto Sans SC derivative) | wght=400 from pinned source | OFL-1.1, LICENSES/NotoSansSC-OFL.txt | UI font; weight instantiation and family rename, recorded in manifest |
| Upright Piano KW small | SF2 archive 20190703 | CC0-1.0; package license retained in resources/soundfonts | factory piano |
| FM Electric Piano | Standalone preset from MuseScore General 0.2 | MIT; sample credit to S. Christian Collins and original notices in resources/soundfonts | default piano |
| Release Cut VCSL | VCSL M1 V2.1, Dance Piano | CC0-1.0; credits Yingchun Soul and Versilian Studios LLC. See `LICENSES/Release-Cut-VCSL-CC0.md`. | preset SoundFont |
| [Stargate Sample Pack](https://github.com/stargatedaw/stargate-sample-pack/tree/dbfd6ec52d4ed53b60bdbea5fc6adf295127c027) | Microlag and Fugue State Audio (Kevin B.) | [CC0-1.0](LICENSES/Stargate-Sample-Pack-CC0.txt), [credits and original paths](resources/samples/README.md) | 19 unmodified WAV samples, including the sounds for Audio-Clips.cwv |

Full dependency URLs/hashes: dependencies.lock.json. Resource source/hashes: resources/resource_manifest.json.

### Factory plug-ins for Windows and Linux x86-64

Windows includes Chiptune Synth. Linux includes PlainOldSynth. Oiko Wow and Weft are supplied as native binaries for each target.

| Plug-in | Role | Origin and notices |
|---|---|---|
| Chiptune Synth 0.3.0 (CLAP) | Polyphonic chiptune instrument | AgustinMoyanoD, MIT. Compiled from the tagged source. Its five embedded factory patches and bitmap font are part of that source. The CLAP SDK, MinGW-w64 runtime and GCC Runtime Library Exception notices are in `LICENSES/preset-plugins`. |
| PlainOldSynth 0.9.1 (CLAP) | Subtractive synthesizer | Eric Kampman, MIT. The original license and upstream notices for the DejaVu Sans and Almendra fonts and bundled libraries are in `LICENSES/preset-plugins/PlainOldSynth-0.9.1-*`. |
| Oiko Wow 0.5.1 (CLAP) | Pitch modulation | Oiko Audio, MIT or Apache-2.0. The upstream dependency report, dependency notices and embedded font licenses are in `LICENSES/preset-plugins/Oiko-Wow-0.5.1.zip` (Windows) and `LICENSES/preset-plugins/Oiko-Wow-0.5.1-linux-x64.zip` (Linux). |
| Oiko Weft 0.5.1 (VST3) | Spectral filter | Oiko Audio, MIT or Apache-2.0. The upstream dependency report, dependency notices and embedded font licenses are in `LICENSES/preset-plugins/Oiko-Weft-0.5.1.zip` (Windows) and `LICENSES/preset-plugins/Oiko-Weft-0.5.1-linux-x64.zip` (Linux). |

Centweave's Windows build of [Oiko Weft 0.5.1](https://github.com/oikoaudio/oikoaudio/tree/125c246ca2fee15cf3576bf21a27f31cf415e632) changes the parameter repaint notification in the bundled NicePlug VST3 wrapper and egui editor. It sets the editor's shared repaint flag directly. The original notices for nice-plug, nice-plug-core and nice-plug-egui (ISC) remain in the Windows dependency archive above. See [the preparation script](tools/prepare_weft_windows.py) and [build instructions](docs/plugin-compatibility/README.md#windows-预设效果器-oiko-weft) in the Centweave source tree.

The plug-ins are distributed as separate files loaded through the standard CLAP or VST3 interfaces. The plug-in and asset notices apply to their respective components. Centweave is distributed under its own MIT license.

LGPL DLLs remain replaceable. Release packaging must provide corresponding library source (including the FluidSynth modification), build options and all notices, or another compliant source access arrangement. A private development folder is not a completed release-compliance package. The application's MIT license does not waive LGPL or any SDK/plugin licensing.

SDL 3.4.18 Windows builds use altered, generated copies of src/video/windows/SDL_windowsevents.c and src/video/windows/SDL_windowswindow.c. Centweave adds the client drop position to the legacy WM_DROPFILES path. The OLE path rejects points outside the native client area, ends an active drag when it leaves that area, and releases the format enumerator and target device descriptors. The generated window source prefers CF_HDROP over plain text, preserves the OLE release modifiers during event dispatch, accepts copies only when the source offers that effect, and exposes the SDL drop target to the in-process regression test. Both generated files retain the original zlib notice and identify the modifications.

The current UI uses CPU rasterization and default SDL window-surface presentation, without ImGui or OpenGL. Optional Direct3D 11 texture transport uses the pinned SDL renderer/shader sources under the same SDL zlib license; system Direct3D libraries are not bundled. Old ImGui notices remain for historical provenance and do not indicate a current build dependency. Windows SDK/MSVC build tools are not redistributed. No ASIO SDK, JUCE, Qt, commercial artwork, or proprietary factory sound banks are included. Python extraction tooling is a development-only dependency, not part of the runtime package.

Calibration SF2: generated sine data under CC0-1.0, no external samples. Generator code belongs to Centweave under MIT. KISS FFT is used for background analysis. CLAP/VST3 interfaces are pinned in dependencies.lock.json and their full original notices are included. The CLAP test module is Centweave-owned test code, not a bundled third-party instrument.


## Preset Sound Library — MuseScore General 0.2

The unmodified MuseScore General SF2 is distributed under MIT. FluidR3 by Frank Wen (2000–2002, 2008), mono conversion by Michael Cowgill (2014–2017), MuseScore General adaptation by S. Christian Collins (2018–2019), Temple Blocks by Ethan Winer (2002), and Drumline Cymbals by Michael Schorsch (2016). The original license and detailed sample credits are in `LICENSES/MuseScore-General-MIT.md` and `LICENSES/MuseScore-General-Sample-Sources.csv`. The pinned binary URL, SHA-256, and size are recorded in `resources/resource_manifest.json`. The separate FreePats Upright Piano KW is CC0. No Edirol samples are included.

## miniaudio WASAPI capture modification

The Windows build generates a modified miniaudio header from the pinned upstream file. `cmake/MiniaudioCaptureContinuity.cmake` exposes WASAPI capture packet flags and forwards loss of a pinned duplex endpoint to the host's interruption callback. The generated header retains the upstream MIT-0 notice. The vendored header is kept intact.

Standalone FLAC, OGG, MP3 and M4A export locates a user-installed FFmpeg executable through PATH.

## FluidSynth continuous-pitch local modification

FluidSynth 2.6.1 `src/rvoice/fluid_rvoice.c` retains its original LGPL-2.1-or-later copyright/license. Centweave modifies sample phase-increment cents-to-Hz conversion to retain fractional cents, via `cmake/FluidSynthContinuousPitch.cmake`; Copyright (c) 2026 BingAlpha, LGPL-2.1-or-later. The downloaded upstream source is unchanged. The corresponding modified build source is `build/<preset>/generated/fluidsynth/fluid_rvoice.c`; source distribution must include the fixed upstream source and patch/build instructions. Modified FluidSynth remains a replaceable shared library. This local library modification remains LGPL and is not relicensed to MIT.

`src/instruments/sf2/FluidMidiState.c` is an additional LGPL-2.1-or-later extension (Copyright (c) 2026 BingAlpha), compiled into the same shared library by `cmake/FluidSynthMidiState.cmake`. It copies pointer-free channel controller state between preallocated private channels and transient runtime snapshots, reusing FluidSynth's CC/RPN/NRPN implementation. It does not copy presets, tuning objects, voice ownership or GUI resources. The active-voice retarget entry point updates existing modulators/generators without replacing their presets, preserves the host continuous-pitch offsets, and explicitly commits the DSP events. The transport-reset helper completes queued voice-off events using one fixed, discarded silent block; it is not used for active-playback retargeting. The build checks ten audited upstream internal-header hashes (channel, synth, voice, event handler, render voice, IIR filter, SoundFont sample, modulator, ADSR and LFO); corresponding source packages must include this extension and build script. These private snapshots are process-local and are never persisted as project/plugin state.

The LGPL-2.1-or-later extension `src/instruments/sf2/FluidVoiceTransfer.c` (Copyright (c) 2026 BingAlpha) adds an experimental, bounded transfer of matching private-channel DSP voice states between separately owned synths loaded with identical SoundFont contents. It preserves destination sample/filter-table/channel/modulator/callback pointers and rejects pending events, partial output quanta, mismatched layers and overflow voices. The caller must validate identical asset contents. This primitive is not yet integrated into playback reconstruction and is not part of the currently published runtime. Corresponding source distributions must include it and the additional header checks.

`src/instruments/sf2/FluidVoiceStem.c` is an additional LGPL-2.1-or-later extension (Copyright (c) 2026 BingAlpha). It includes the unchanged, pinned FluidSynth mixer implementation in place of its original translation unit, retaining the upstream copyright and reusing the private mixing routine for worker-only, per-channel audio preview. The build verifies the mixer source and header hashes and rejects duplicate or missing mixer objects. Source packages must include this extension, the upstream mixer and `cmake/FluidSynthMidiState.cmake`. It does not relicense FluidSynth to MIT. These native helpers participate in the guarded SF2 restoration path; universal reconstruction capability remains disabled.

The same LGPL extensions now also provide non-mutating controller-state equality (excluding the owner-local sostenuto allocation counter), empty-channel physical capacity checks and exclusive-owner DSP-event synchronization at an exhausted cache boundary. The MIT application receiver in `Sf2VoiceRestore.cpp` retains destination sample/table ownership and original sample-selection tuning. It is experimental and not yet connected to asynchronous playback updates or published in `bin`. Original LGPL notices and corresponding sources must remain included.

`FluidVoiceTransfer.c` also exposes a separate fresh-only subset transfer for partially ended layered notes. It validates all surviving layers before finishing unmatched, never-rendered provisional layers through the original FluidSynth DSP event mechanism. The original strict equal-layer transfer remains available. Native cache guards follow upstream empty-cache semantics, including the initial `cur=64, curmax=0` sentinel. These changes remain LGPL-2.1-or-later; include their corresponding sources and unchanged original notices. The partial-layer calibration SF2 uses CC0 mathematical samples generated by the MIT test tool `tools/generate_partial_layer_sf2.py`; it is not an installed instrument resource.

`FluidVoiceStem.c` additionally supports exclusive-owner rollback of provisional private-channel voices without rendering audio. It reuses the upstream finished-voice queue and ownership accounting, and snapshots/restores owner-local idle voice mixing ramps so that later note attacks remain unchanged after a failed batch. Its rollback scratch is allocated during instrument loading. These internal snapshots are not portable assets or project state. This extension remains LGPL-2.1-or-later; corresponding source distributions must include it and the pinned upstream mixer implementation. The application-side batch receiver remains MIT; its guarded asynchronous SF2 restoration is used by the published runtime.

The same LGPL extension can reconcile scalar mixing-ramp history in the ordered free native-voice pools of a receiver and its complete private replay. Only equal-size, exclusively owned pools with drained caches/events and matching configuration are copied; active DSP and owner pointers are untouched. A staged transaction's existing idle-buffer snapshot also rolls this change back on later failure. Unequal free-pool populations remain an explicitly unsupported alignment case. This helper is part of the corresponding modified FluidSynth source, not MIT application code.

The LGPL-2.1-or-later extension `FluidMidiState.c` also prepares owner-local shadow-channel controller commits. It resolves resident presets and copies controller data during staging; the exclusively owned synth and its immutable default-loader presets must remain unchanged until commit. Prepared records contain receiver-local native identities and never cross synth owners or enter project files. The MIT application code in `Sf2RestoreControls.cpp` stages context allocation, retirement and controller metadata. Include both extensions and their unchanged upstream dependencies in corresponding-source distributions; this does not relicense FluidSynth to MIT.

The same LGPL adapters also expose exclusive-owner cached-frame inspection and pointer-free channel/snapshot comparison for the MIT `Sf2VoiceHandoff` coordinator. Native voice completion is reconciled through FluidSynth's existing public API before preview or boundary synchronization; DSP phase and cached audio are not advanced by this housekeeping. Include the corresponding C adapter sources and original notices in source distributions. The coordinator is not yet connected to published engine playback updates.

## KISS FFT 131.1.0

Copyright (c) 2003-2010 Mark Borgerding. BSD-3-Clause. Source: https://github.com/mborgerding/kissfft/tree/131.1.0 . Used unmodified kiss_fft.c and kiss_fftr.c for background audio analysis; built with double scalar. Full upstream copyright and license: LICENSES/KISS-FFT-BSD3.txt. Archive SHA-256: 9c2e19cc34ed910dcb509fd8ab561a523b923b6578703ace8c8f37f5a286bb25.

## libsamplerate 0.2.2

Source: https://github.com/libsndfile/libsamplerate/tree/0.2.2

Copyright (c) 2012-2016, Erik de Castro Lopo <erikd@mega-nerd.com>. BSD-2-Clause; full notice in LICENSES/libsamplerate-BSD2.txt. Unmodified upstream source, statically linked medium-quality sinc converter; initialization at sampler preparation, independent streaming state per voice. No upstream example/test applications included in distribution. Source archive SHA-256: `7bd06fabd57027e9c0fa22e6bd873e4916ab96ea132d6cb1b76e7fdd2ade1d20`.

## Signalsmith Basics / DSP

FDN reverb and lookahead limiter from Signalsmith Basics, commit 369e906e03760ec219d07b06fa06dc4fd099f377, MIT, Copyright 2022-2025 Signalsmith Audio / Geraint Luff. Source https://github.com/Signalsmith-Audio/basics/tree/369e906e03760ec219d07b06fa06dc4fd099f377 ; archive SHA-256 098f8b308d5a978705c173ad52d67ac206b5f58c9c0d8c8d6ffe41a0ac06c068.

DSP support headers v1.7.1, MIT, Copyright (c) 2021 Geraint Luff / Signalsmith Audio Ltd. Source https://github.com/Signalsmith-Audio/dsp/tree/v1.7.1 ; archive SHA-256 fa9ebe820fb28e89cb52c7b5da10b4d7a41d4ba28ee45d96dfc8371cd70e7035.

Upstream sources unmodified. Full notices in LICENSES/signalsmith-basics-MIT.txt and LICENSES/signalsmith-dsp-MIT.txt. Only reverb, limiter and required DSP headers instantiated; upstream plugins, GUI, analyser, linear and Hilbert components are not built.

The generated Signalsmith patch corrects mapped phase advance using the nearest
source bin instantaneous frequency while preserving prediction magnitude. The
reset/floor differential reference shares this correction and is not unmodified
upstream. This correction increases processing cost when transposing.

## Centweave Accidentals Regular

[Bravura 1.482](https://github.com/steinbergmedia/bravura/tree/37b194378b710cc40e406ab6c4b07608bb9548ae) is copyright © 2026 Steinberg Media Technologies GmbH, with Reserved Font Name "Bravura". Centweave Accidentals Regular contains nine of its glyphs, converted to TrueType outlines and resized for inline text by `tools/build_accidentals.py`. The renamed font remains under the [SIL Open Font License 1.1](LICENSES/Bravura-OFL.txt). Centweave application code remains under MIT.

## Centweave Sans JP Regular

The optional Japanese language pack uses Centweave Sans JP Regular, a static 400-weight instance of Noto Sans JP. The modified font uses a new family name and remains under the SIL Open Font License 1.1. The upstream copyright and license are included in [NotoSansJP-OFL.txt](LICENSES/NotoSansJP-OFL.txt).

## Factory theme artwork

Skeuomorphism uses CC0 textures prepared by Memos Plus from Poly Haven, and original Centweave artwork. Frutiger Aero uses original Centweave artwork. Both external packs include the CC0 terms and credits. See [Factory-Theme-Art-CC0.txt](LICENSES/Factory-Theme-Art-CC0.txt) for sources and authors.


## Score preview MP4 export

Score preview exports H.264 video and AAC-LC audio with the following components:

- [minih264](https://github.com/lieff/minih264) (CC0-1.0) encodes video.
- [minimp4](https://github.com/lieff/minimp4) (CC0-1.0) writes MP4. The build adapts its writer to record AAC encoder delay in an edit list.
- [VisualOn AAC encoder](https://github.com/mstorsjo/vo-aacenc) (Apache-2.0) encodes audio.

Source revisions and license files are recorded in `dependencies.lock.json` and `LICENSES/manifest.json`.

## Scale Workshop

The 64 scale presets are derived from [Scale Workshop 3.6.0's preset catalog](https://github.com/xenharmonic-devs/scale-workshop/blob/3e92d4f1df388279a5859978f083e50f02ce4a6c/src/presets.json). Scale Workshop's generation panels also serve as references for the Centweave builders. The preset pitches are compiled into Centweave. The website and JavaScript runtime are not bundled. The original MIT notice is in [Scale-Workshop-MIT.txt](LICENSES/Scale-Workshop-MIT.txt).
