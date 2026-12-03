<p align="center">
  <img src="centweave-icon.svg" alt="Centweave logo" width="112" height="112">
</p>

<h1 align="center">Centweave · 音织</h1>

<p align="center"><strong>A desktop digital audio workstation for microtonal composition</strong></p>

<p align="center">
  <a href="README.md">English</a> · <a href="README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <a href="#get-started">Get started</a> ·
  <a href="#features">Features</a> ·
  <a href="#build-and-package">Build and package</a> ·
  <a href="#documentation-and-license">Documentation and license</a>
</p>

Write **C♯5 + 32 cents** in the Piano Roll, or enter **431 Hz** in the Frequency Roll. Both views edit the same notes and preserve pitch, duration, and expression when you switch between them. Give patterns their own tunings, put SoundFonts, samples, and plugins on separate tracks, then export audio or microtonal MIDI.

## Get started

1. Open Centweave. A new project loads the **Upright Piano KW** piano. Select its channel in the Channel Rack and open the Piano Roll.
2. Choose a pitch grid in **Tuning**. Start with 24 or 31 EDO, or import a Scala scale. Time snap and pitch snap have separate controls.
3. Draw some notes, then switch to **Frequency Roll** to see their frequencies. Click the ruler to set the playback start and press **Space** to play.
4. Arrange patterns and audio clips in the Playlist. Save a `.cwv` project from the toolbar, or choose **File → Export** to render it.

| Action | Shortcut or control |
| --- | --- |
| Play or pause | Space |
| Set playback start | Click the timeline ruler in the roll or Playlist |
| Zoom the roll vertically or horizontally | Alt + wheel or Ctrl + wheel, respectively |
| Pan the roll | Drag with the middle mouse button |
| Save or Save As | Ctrl + S or Ctrl + Shift + S |
| Replace a track's instrument | Drop a sample or SF2 onto its channel in the Channel Rack |
| Select the audio device and buffer size | Open Audio Settings from the toolbar |

## Features

| Area | What's available |
| --- | --- |
| **Notes and tuning** | The Piano Roll shows note names and cents, and the Frequency Roll shows Hz. Use per-note slides and expression, ghost notes, separate time and pitch snap, just intonation, historical temperaments, world tuning presets, and Scala `.scl` / `.kbm`. Each pattern can have its own pitch grid. |
| **Arrangement and projects** | Arrange patterns and audio clips in the Playlist. Set loop regions, time signatures, mode markers, and tempo changes. Undo, project recovery, and asset collection are built in. |
| **Instruments** | Assign the bundled CC0 piano, another SF2, a WAV sampler, RasterTone, the additive synthesizer, or a third-party plugin to each instrument track. Exchange additive presets as `.cwa` files. |
| **Mixing and plugins** | Use dB faders, pan, buses, EQ, sidechain compression, delay, reverb, limiting, and effect chains. Host VST3 and CLAP instruments and effects, and record and edit parameter automation. Per-note tuning depends on the plugin's expression support. |
| **Recording and analysis** | Monitor audio input, record loop takes and multiple punch regions, and comp takes. Record MIDI and per-note expression, and edit MIDI events. Spectral tools cover FFT and STFT, fundamental and harmonic analysis, time–frequency masking, and WAV reconstruction. |
| **Time stretching and exports** | Tempo Sync follows project tempo while preserving pitch. Export WAV and microtonal MIDI, or encode OGG and MP3 with FFmpeg. |
| **Workspace** | Switch between Chinese and English, use light or dark themes, drag in samples, and float panels. |

Microtonal MIDI uses separate channels and pitch bend. The receiving host needs to route MIDI ports separately and honor the pitch-bend range. For OGG and MP3 export, make FFmpeg available on your system.

## Build and package

### Windows x64

Install Visual Studio with **Desktop development with C++** and a Windows SDK, plus CMake 3.26 or later, Ninja, and Python 3.10 or later.

```powershell
.\build.bat
```

This builds Release by default. Run `bin\Centweave.exe` when the build finishes. The first build fetches missing dependencies and assets from the lock files. Build files and logs go into `build`. The executable, resources, and licenses go into `bin`.

```powershell
.\build.bat -Package Portable
.\build.bat -Package Installer
```

The portable ZIP and installer are written to `build/windows-ninja/packages`. Building the installer requires NSIS 3.03 or later. Windows audio uses WASAPI.

### Linux and macOS

Use a C++20 compiler, CMake 3.26 or later, Ninja, and Python 3.10 or later. Linux needs the X11 and GLib development packages. macOS requires the Xcode Command Line Tools and the GLib development environment used by FluidSynth.

```bash
./build.sh
./bin/Centweave
```

Use `./build.sh --package` to create a portable archive. The Linux x64 build and package were completed under Ubuntu WSL. The macOS source build is available for verification on a Mac, where compilation, device access, and desktop operation still need to be checked.

## Documentation and license

- [World tunings and pattern grids](docs/WORLD_TUNING.md) · Historical temperaments, world tuning presets, and the pitch models they use
- [MusicBoxDesigner offline conversion](docs/MUSICBOX_INTERCHANGE.md) · MIDI, EMID, and FMP interchange and format limits
- [Development checklist](DEVELOPMENT_CHECKLIST.md) · Delivery and verification status
- [Development log](schedule.md) · Dated changes

Centweave's own code is licensed under [MIT](LICENSE), **Copyright (c) 2026 BingAlpha**. Third-party components and resources retain their own licenses. See the [third-party notices](THIRD_PARTY_NOTICES.md) and [license directory](LICENSES/).

Thanks to BioHazard for open-sourcing MusicBoxDesigner and providing a reference and reusable tools. The bundled Upright Piano KW is from FreePats and is available under CC0 1.0.

## TODO: Hardware verification

- [ ] **PC-02** · Verify per-note expression end to end with a physical MPE controller and a CLAP instrument with an exclusive `0x4` input that supports independent per-note expression
- [ ] **MI-02** · Measure a physical MIDI OUT → IN loopback and verify recorded note placement
- [ ] **AR-01** · Measure a physical audio output → Line In loopback and verify recording latency compensation
