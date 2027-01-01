<p align="center">
  <img src="centweave-icon.svg" alt="Centweave logo" width="112" height="112">
</p>

<h1 align="center">Centweave</h1>

<p align="center">
  <a href="https://github.com/3035936740/Centweave/actions/workflows/build.yml"><img src="https://github.com/3035936740/Centweave/actions/workflows/build.yml/badge.svg?branch=main" alt="Windows and Ubuntu build status"></a>
</p>

<p align="center"><strong>A desktop digital audio workstation for microtonal composition</strong></p>

<p align="center">
  <a href="README.md">English</a> · <a href="README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <a href="#get-started">Get started</a> ·
  <a href="#features">Features</a> ·
  <a href="#build-and-package">Build and package</a> ·
  <a href="#custom-packs">Custom packs</a> ·
  <a href="#documentation-and-license">Documentation and license</a>
</p>

Write **C♯5 + 32 cents** in the Piano Roll, or enter **431 Hz** in the Frequency Roll. Both views edit the same notes and preserve pitch, duration, and expression when you switch between them. Give patterns their own tunings, put SoundFonts, samples, and plugins on separate tracks, then export audio or microtonal MIDI.

## Get started

Open **Beginner guide → First session** and click **Open example**. Follow the arrows to play and stop the song, then double-click a clip to see its notes. Choose **Make your first loop** to write a short piece. Save your current work before opening an exercise. Press **Ctrl + Shift + S** to save a practice copy of an example.

You can jump straight to a topic such as microtonal editing, automation or recording. In **Help → Keyboard and mouse shortcuts**, search by key, action or category. Try `Ctrl+Alt` for link selection, or `FJS`, `RTT` and `Tonnetz` for their keyboard and mouse controls.

- **Built-in resources** — Press **F8** and expand **Preset plugins**, **SoundFonts** or **Samples**. Drag an instrument to a channel, an effect to a mixer strip or a sample to the playlist. Click a sample to audition it. The search box also looks inside collapsed folders. Click the star to save a favorite. [Sample credits](resources/samples/README.md).
- **22 EDO** — Under **File → Example songs**, choose `Flight-of-the-Bumblebee-22EDO-zhenlige.cwv` below the Liszt example. Press **F7** to see the opening tuning marker. The marker and scale-building lessons use this project at A4 = 440 Hz.
- **Key names** — Under **Music Visualization → Visual style → View**, enable **Show keyboard**, then **Show key names**. Key names are hidden by default and follow the keyboard notation in both the preview and MP4 export. Note labels have a separate control.
- **Piano effects** — In any layout, turn on **Show keyboard** and open **Piano effects…** to adjust key relief, travel, lighting, note highlights, particles and the vignette. The **FX** tab has separate **Key relief** and **Note relief** sliders. Both default to 100%. Set either to 0% to remove its bevels and shading. **Note relief** stays available under **Notes** when the keyboard is hidden. The playhead stays at the keys in **Full piano** and **Rising notes**. In **Track mode** its position is adjustable. The straight light strip can stay lit, accent each strike or stay off. Hiding the playhead also hides the strip. Adjust the emission rate, lifetime, reach and size of strike particles independently. The vignette covers only the note area. **Sink notes at playhead** defaults to off and is independent of key travel.
- **Tonnetz** — In **Music Visualization → Visual style → View**, enable **Tonnetz**. The ring marks 1/1. A repeated dot represents the same pitch class. **Show tuning and axes** and **Show voice statistics** default to on. You can hide either overlay while keeping the 1/1 frequency visible. **About** shows axis cycles, layer count and links to the [Xenharmonic Wiki](https://en.xen.wiki/w/Lattice). For example, the [patent val](https://en.xen.wiki/w/Patent_val) gives 17 EDO one layer and 24 EDO two. In 5-limit JI, verified ratios determine the coordinates. For pitches without a verified spelling, matching is limited to four hexagonal steps from 1/1, independent of zoom. Pause and hover over a sounding dot to inspect it, or click to draft a new origin. **Apply** saves the view for the project and MP4 export.
- **Tonnetz Val mapping** — For sounding pitches on an EDO lattice, follow tuning markers or choose a patent val, Wart notation or a custom val independently. In 17 EDO, `17c` and `17 27 40` both change the upper-right axis from 5 to 6 steps. The preview and MP4 recalculate cycles and layers without changing playback pitch.
- **Pitch offsets** — Select cents, frequency ratio or Monzo. In the MIDI import dialog, click the unit next to the offset. On a pitch knob, use the arrow beside its label. For example, `3/2` and `-1, 1, 0` both raise the pitch by about 701.955 cents. Ratio inputs accept products such as `3/2*81/80`. When importing MIDI with a scale, you can set the offset from the chosen root while keeping the MIDI anchor key. A supplied keyboard mapping takes precedence.
- **MIDI and tuning** — Drop MIDI into the Piano Roll with an `.scl`, `.tun` or `.swi` file and an optional `.kbm`, or choose the files in the import dialog. Each imported instrument gets a tuning marker at beat zero of the pattern. If no mapping is available, choose the 1/1 pitch, starting degree and MIDI anchor key.
- **MIDI 1.0 tuning bundles** — Export a ZIP to encode the tuning through mapped keys while retaining drawn pitch bends and slides. For playback, load the scales and keyboard maps listed in `timing.txt`. See the [MIDI tuning guide](docs/midi-tunings.zh-CN.md) (Chinese).
- **Time zoom** — Hold **Ctrl** and scroll over the playlist, piano roll or automation curve. Double-click a zoom slider to type the exact width in pixels per beat.
- **Audio clips** — Open `Audio-Clips.cwv` from **File → Example songs**. Listen to the guitar alone in bar one. Kick, clap and hi-hat join in bar two. Try muting a drum track or fading the guitar.
- **Pitch links** — Open `Pitch-Links.cwv`. Follow ↑ 3/2 and ↓ 4/3 from C5 to G6 in *Pythagorean Fifths*. Press Space in SONG to hear the chain followed by *Answer*, a descending variation. Choose *Practice* above the grid and switch to PAT to try linking the last two notes without changing the song.
- **Arrangement** — Open `False-Testament.cwv` in **File → Example songs**. Listen for G4 on beat two of the 2/4 pickup, then the change to 4/4. The drums enter at 0:11. At A′ (0:43), right-click the green light on Piano Lead to solo it, then left-click Piano Chords and Piano Arp to add them back. Piano Answer enters at 1:05. All four pianos use Release Cut VCSL and the five drum parts use MuseScore. A4 is set to 475.097 Hz to preserve the FL Studio pitch bend.
- **RasterTone** — Open `Overclocked-Reason.cwv` below False Testament. Play in SONG mode to hear the eight-bar intro, then bars 9–116 on repeat. The 20 channels use the built-in synth at 22,050 Hz and 16 bits. Open a lead part near bar 109 to inspect the volume curve of the sustained note.
- **Import** — Click **Practice MIDI** for `False-Testament.mid`, or drag a MIDI file onto the playlist and confirm to place the clip where you released it. Use `Practice.scl` for Scala scales.

1. Open Centweave. A new project loads the **FM Electric Piano** SoundFont. Select its channel in the Channel Rack and open the Piano Roll.
2. Choose a pitch grid in **Tuning**. Start with 24 or 31 EDO, or import a Scala scale. Time snap and pitch snap have separate controls.
3. Draw some notes, then switch to **Frequency Roll** to see their frequencies. Click the ruler to set the playback start and press **Space** to play.
4. Arrange patterns and audio clips in the Playlist. Save a `.cwv` project from the toolbar, or choose **File → Export** to render it.

When you open a project, Centweave prepares its SoundFonts, instruments, enabled mixer plugins and samples before playback. Play and Stop reuse the prepared graph. Long audio files stream through a bounded cache.

| Action | Shortcut or control |
| --- | --- |
| Play or pause | Space |
| Quantize piano roll notes | Alt + Q opens the preview. Ctrl + Q applies the current grid immediately. |
| Set playback start | Click the timeline ruler in the roll or Playlist |
| Loop a time range | Shift + left-drag the Playlist or roll ruler, then press Space |
| Clear a loop range | Double-click the loop cursor, or Shift + left-click the ruler |
| Loop the selected notes' time span | Ctrl + Enter, then Space |
| Zoom horizontally in the Piano Roll or Playlist | Ctrl + mouse wheel |
| Zoom the Piano Roll pitch range or Playlist track height | Alt + mouse wheel |
| Scroll the timeline in either editor | Shift + mouse wheel |
| Set a custom snap interval in either editor | Time grid → Custom |
| Pan the roll | Drag with the middle mouse button |
| Toggle the Piano Roll | F7 |
| Locate a ghost note | Double-right-click it to reveal the note in its source pattern and instrument |
| Select notes or links in Pitch Linking | Hold Ctrl for notes or Ctrl + Alt for links. Click to toggle a single item or drag to select a group. |
| Create a unison link | Drag a handle into empty space and hold Shift on release. FJS keeps the source spelling. |
| Preview a link | Move the pointer to hear the target pitch on the current instrument. Over empty space, Tab plays each nearby snap interval in regular mode or each spelling in FJS. Arrow keys in the picker select silently. |
| Choose an FJS spelling | Arrow keys select silently, Enter confirms and Esc cancels. Drag the title bar to move the picker. |
| Cycle FJS spellings | Drag a handle into empty space. Press Tab for direct placement, then tap to cycle. Hold for about half a second to start repeating, gradually speeding up to a steady maximum. Release Tab to stop, release the mouse or click to place, or press Esc to cancel. |
| Enter an FJS spelling manually | Drag into empty space and release without pressing Tab. Fill in the bottom row of the picker and press Enter. |
| Hide or restore a scale degree | Right-click the marker → Edit marker → check or clear Disable on that row → Apply. |
| Adjust an RTT draft | Left and Right change the interval by 0.01 cent. Press Enter for exact input or Ctrl + Z to undo a draft edit. |
| Delete one note | Left-click it, then press Delete, or right-click the note |
| Save or Save As | Ctrl + S or Ctrl + Shift + S |
| Edit a RasterTone sound | Click **+** in the Channel Rack and choose **RasterTone**. Click the channel name, drag across the waveform and hold a key below to listen. New channels open on **Custom tone** with **Extension line** selected. |
| Replace a track's instrument | Drop a sample or an SF2/SF3 SoundFont onto its channel in the Channel Rack |
| Rename a channel or remove a Mixer Insert | Right-click the channel or Insert |
| Edit a track | Right-click its Playlist header to rename, color, mute, solo, move, or delete it |
| Select the audio device and buffer size | Open Audio Settings from the toolbar |

## Features

| Area | What's available |
| --- | --- |
| **Notes and tuning** | The Piano Roll shows note names and cents, and the Frequency Roll shows Hz. Use per-note slides and expression, ghost notes, separate time and pitch snap, just intonation, historical temperaments, world tuning presets, and Scala `.scl` / `.kbm`. Each pattern can have its own pitch grid. |
| **Microtonal editing** | In [Pitch Linking](#pitch-linking), cycle FJS spellings with Tab or enter modifiers by hand. [Tuning markers](#timeline-markers-and-custom-scales) let you hide individual degrees from the grid and snapping without retuning existing notes. |
| **Arrangement and projects** | Arrange patterns and audio clips in the Playlist. Set loop regions, time signatures, mode markers, and tempo changes. Undo, project recovery, and asset collection are built in. |
| **Instruments** | Assign the bundled CC0 piano, an SF2 or SF3 SoundFont, a WAV sampler, Drum Pads, RasterTone, the additive synthesizer, or a third-party plugin to each instrument track. Exchange additive presets as `.cwa` files and drum kits as `.cwkit` files. |
| **Mixing and plugins** | Use dB faders, pan, buses, EQ, sidechain compression, delay, reverb, limiting, and effect chains. Host VST3 and CLAP instruments and effects, and record and edit parameter automation. Per-note tuning depends on the plugin's expression support. |
| **Recording and analysis** | Monitor audio input, record loop takes and multiple punch regions, and comp takes. Record MIDI and per-note expression, and edit MIDI events. Spectral tools cover FFT and STFT, fundamental and harmonic analysis, time–frequency masking, and WAV reconstruction. |
| **Time stretching and exports** | Tempo Sync follows project tempo while preserving pitch. Export WAV and microtonal MIDI, or encode OGG and MP3 with FFmpeg. |
| **Workspace** | Switch between Chinese and English, use light or dark themes, drag in samples, and float panels. |

Microtonal MIDI uses separate channels and pitch bend. The receiving host needs to route MIDI ports separately and honor the pitch-bend range. For OGG and MP3 export, make FFmpeg available on your system.

With Magical 8bit Plug 2 and RasterTone VST3 0.1.23, Centweave uses separate MIDI channels for independently tuned notes. Keep Magical’s **Bend Range** above zero. For a CLAP instrument that accepts ordinary MIDI only, set the plugin’s up and down bend ranges to two semitones. Notes sharing that bend can sound together. For independent bends in a chord, use the instrument’s native per-note tuning or MIDI-MPE mode.

**Automatic pitch checks.** **Options → Basic settings → General → Automatically correct pitch when loading plugins** is on by default. After adding a VST2, VST3 or CLAP instrument, look for its name and the check’s progress in the lower-left corner, for example `57% · Serum`. The percentage follows the tests completed. A cached result skips the measurements. With the transport idle, a background process tests a copy of the sound and checks individual keys if it detects stable pitch drift across the keyboard. It tries native tuning, host corrections to note messages and, if needed, per-note audio processing. It leaves the plugin's own controls alone. Playback and export use the last applied settings. They can start before a new check finishes.

Changing the patch or editing a control schedules another check. Close the plugin editor and stop playback to let Centweave verify and apply the result. It reuses results for the same plugin build, patch and sample rate. Inconclusive measurements leave the current sound in place. Manually selected routes and older projects without the automatic flag stay under manual control. For the actual project tuning, stop playback and use **Channel settings → Pitch accuracy test**. Compare notes and chords with the rendered audio, particularly for noisy, detuned or monophonic sounds.

**Per-note tuning.** To choose a mode manually, stop playback and open **Channel settings → Pitch and MPE → Per-note tuning**. Test the selected mode before applying it. Host pitch uses separate plugin instances for independently tuned notes. Low-latency resampling changes envelope and echo timing. **Preserve duration** keeps that timing at the cost of more latency and CPU time. Shared effects and legato inside the plugin can sound different across instances.

### Plugin-specific handling

[Plugin compatibility guide (Chinese)](docs/plugin-compatibility/README.md) covers measured pitch routing, controller checks, plugin versions, formats, platforms and CPU architectures.

### Preset sound library

Choose **Add → Preset Sound Library** for the MIT MuseScore General bank (272 melodic presets and 37 percussion presets) or the CC0 FreePats Upright Piano KW. Select presets by name in the SoundFont channel settings. Open the **Sound parameters** tab for envelope, vibrato, filter, reverb and chorus offsets. Settings are saved per track. The General bank adds about 206 MiB to the runtime, and the build fetches it from the pinned source if needed. See [third-party notices](THIRD_PARTY_NOTICES.md) for credits.

### Drum Pads

In the channel rack choose **Add instrument → Add drum sampler**. The **Example** kit uses five bundled one-shots from `resources/samples/One-Shots`. Kick, Snare, Clap, Closed Hat and Open Hat start on MIDI keys 36, 38, 39, 42 and 46. Click a pad to hear it. Open the piano roll with **F7** to draw hits on the named rows. Changing the project's A4 or tuning grid leaves the drum mapping intact.

Banks A and B each contain 16 pads. Drop WAV files onto pads or assign up to four layers per pad and set their starting velocities. Pads can play to the end or follow note length. Assign the same choke group to sounds that should cut each other off, such as the two hats.

The project keeps the kit settings. **Save drum kit** writes a reusable `.cwkit` referencing your files. **Export drum kit** copies external samples into an adjacent `.samples` folder. Keep that folder with the kit when moving it. Built-in samples use relative paths in both cases. Choose **Load drum kit** on a new channel to reuse it.

### Browser and patterns

Use the star beside a file or folder to keep it in **Favorites** across sessions. **History** shows edits to the open project, including note moves, pitch changes, and additions and deletions. Click an entry within the undo range to return to the state after that edit. Undone edits are dimmed. Under **Options → Basic settings**, choose how many entries to show (200 by default) and whether black keys use sharps or flats.

In **Basic settings → File locations**, set a data root or choose individual folders for projects, recordings, exports, generated media, recovery, presets, samples, plugins and the scan cache. On Windows the default data root is `%APPDATA%\BingAlpha\Centweave`. Leave a field blank to use its default. The changes apply to new files, and earlier recording and recovery folders remain discoverable.

Right-click a file or folder in **Browser** or **Favorites** to see its actions. Audio and SoundFont files can replace or add an instrument channel. **Place audio at cursor** adds a waveform clip at the current transport position. **Place SoundFont pattern at cursor** adds a SoundFont channel and places the current pattern on that track. Its clip stays empty until you add notes for the new instrument. The menu can also open the containing folder, reveal the item in your file manager, copy its path, or assign a tag. Tags persist and can be used in the browser search. On Windows, the menu offers Explorer actions and a confirmation before moving an unused asset or folder to the Recycle Bin.

New tracks use the current pattern. The pattern menu in the Channel Rack lets you create, rename, or delete a pattern and remove empty, unused patterns from an older project.

Set **Playback speed** in sampler channel settings to a value such as 0.5×, 1.5×, or 1.14514×. The arrangement's audio clips on that channel adjust their length. In **Part properties**, create a fade-in, fade-out, or crossfade between two selected overlapping audio clips on separate tracks. These commands create editable track-volume automation.

Rename or delete the selected automation clip from the automation panel. Curves created from an instrument channel default to **Follow clip** for the corresponding Pattern placement. Choose **Arrangement position** to keep the curve fixed in the arrangement.

### Arrangement editing

Use **P** to draw a clip, **B** to paint, **D** to delete, **E** to select, **C** to slice and **T** to mute. With Slice, drag vertically across tracks to cut their clips at one beat, or diagonally to cut each track at a different beat. Release to apply the cuts together. **Ctrl + Z** undoes the whole gesture. Hold **Alt** to bypass time snap. In the Piano Roll, the same Slice gesture cuts notes at the pitches the line crosses.

### Piano Roll editing

- **P / B / C / D / E / T** select Draw, Paint, Slice, Delete, Select, and Mute. **Z** fits the selection into view, **Y** plays selected notes once, and **PgUp / PgDown** zoom the timeline.
- **Ctrl + drag** selects a rectangle, **Ctrl + Shift + drag** adds to it, and **Shift + I** inverts the selection. **Alt + M / Alt + Shift + M** mute and unmute selected notes.
- **Shift + ↑ / ↓** follows the active pitch grid, and **Ctrl + ↑ / ↓** moves an octave. **Right Alt + right drag** quantizes note starts to the time grid. **Shift + left drag** on an empty cell draws a note with the dragged length.
- Choose one of 16 note colors before drawing or apply it to selected notes. Colors are saved with the notes and leave MIDI routing and playback intact. **Ctrl + T** toggles monophonic computer-keyboard audition and gives its keys priority over single-letter shortcuts.
- In Draw or Paint, press on an empty cell and drag to place the note. Release to commit. Hold **Shift** to set its length or use **Alt + drag** with Paint to repeat notes. On an existing note, hold **Left Shift** before dragging to clone the selection, or press **Shift** during a move to keep its pitch.
- In the note grid, **Left Shift + right-drag** pans, **Left Alt + right-click** auditions a note, and **Ctrl + right-click** fits the selection into view. Hold the middle button and right-click to open the tool menu. Double-right-click a ghost note to open its source pattern and instrument. The view pans to the selected note, even in a trimmed or looping clip. With auto-scrolling on, the piano roll stays on the selected note while the playlist continues to follow the playhead. Press **Esc** to clear the selection and resume following. Seeking or restarting playback also restores follow.
- **Right Shift + left-click** splits a note. **Right Shift + right-click** splits and removes the shorter piece. **Ctrl + Left Alt + wheel** adjusts the velocity of the note under the pointer.

#### Pitch Linking

Turn on **Pitch Linking**, open the gear beside it and choose **Note spelling → FJS**. Drag a note handle to an empty key row, then choose how to place the note. To practice, open **Beginner guide → Microtonal · Links and slides → Cycle and enter FJS spellings**.

- **Cycle with Tab.** The first press keeps the base spelling and shows its position in the list. With modifier primes 5, 7 and 11, D♯ shows `1/21`. Tap again for D♯⁵, D♯₅ and the remaining D♯ variants, followed by the E♭ and F𝄫 groups. After F𝄫₁₁ the list wraps to D♯. Hold Tab to speed up, release it to stop, then release the mouse to place the note. Direct placement lasts for this link only.
- **Enter a spelling manually.** Release the mouse without pressing Tab to open the picker. In the bottom row, choose G and ♭, type `11` in **Upper** and `5` in **Lower**, then press Enter for **G♭¹¹₅**. Leave unused fields blank. Choosing D𝄫 or D𝄪 above selects the corresponding double accidental below.

**Interval space** limits automatic suggestions and Tab cycling. With only 5 and 7 enabled, manual entry and **Advanced → Compound** still accept 11 without adding it to the list. **Follow mapping** still applies the current mapping constraints. Enable **Common ratios** to list simple ratios first in the picker.

Successive links keep the original FJS origin. Turn on **Expand expressions** to see the factors in a ratio such as `40/27 = 3/2*80/81`. Turning off Pitch Linking restores the grid's note names and preserves existing spellings and links.

- In a scale marker, open **Interval mapping → Common mappings** and choose **Build from constraints** at the end of the list. Enter a rational subgroup such as `2.3.25.7.13/11`. **Copy current mapping** keeps the basis order and tuning of the active Val or linear RTT mapping. Click **Audition draft** for about four seconds of audio, or click the lit button again to stop early.

- Click or drag from a note handle to another note or an empty spot. Links apply immediately by default. Double-click an unused handle to preview a linked note at the start (left) or end (right) of the source. Click **Apply** to create it. Double-click a connected handle to edit a link, choosing one if several share the handle. The gear beside **Pitch Linking** can enable **Open editor when linking**.
- Click a handle and move the pointer, or hold the handle and drag. Move past a grid edge to scroll. The wheel scrolls pitch. Shift + wheel or a horizontal wheel scrolls time. Release a drag inside the grid to link, or release outside the grid or press Esc to cancel.
- In the ratio and cents tabs, bare numbers and values such as `-23.46c` are cents. Enter an exact ratio such as `4/5` for a descending interval. Choosing Up then gives `5/4`. Editing only the arrow color preserves the entire interval.
- In **Pitch Linking**, switch between **Frequency ratio**, **Monzo** and **Cent interval** to view the same interval. For example, `9/8` gives `-3, 2, 0` and about `203.91` cents. Viewing cents preserves the exact ratio. Entering your own cents leaves the other two fields blank until you enter a new exact interval.
- **Frequency ratio**, **Expected ratio** and ratio transposition accept products. Both `3/2*81/80` and `3/2 × 81/80` reduce exactly to `243/160` (Monzo `-5, 5, -1`).
- Select **Monzo** in **Pitch Linking** or **Note properties → Transpose selected** to enter integer exponents of 2, 3, 5, 7 and successive primes. Both `-1, 1, 0` and `[-1 1 0⟩` give `3/2`. The preview shows the ratio and cents. A single `1` in this tab gives `2/1`. **Expected ratio** also accepts a vector such as `-6, 4, 0` for `81/64`.
- Combine ratios, cent steps relative to the source, and scale markers active at the target onset. Exact ratios win ties. Hold **Alt** to bypass snapping or select **Off**.
- Append a directed list such as `5/4, 4/5, 100cent, 19/11, 23.46c` or use it alone. Import and export settings as JSON. In **Advanced**, a zero radius means unlimited distance. Hysteresis sets how many cents closer another candidate must be to replace the current one.
- Open **Pitch Linking → gear → Advanced** to combine sources. To isolate a generator, disable **Common ratios**, clear the custom list and disable the other sources. Select a preview row to inspect the exact ratio, cents, Monzo, Tenney height, all matching sources and which sources used reduction. **Recent intervals** uses the current session’s history.
- In **Advanced → Snap options**, enable **Offer comma compensation paths** (off by default). Two successive `9/8` steps reach `81/64`. If the ordinary snap is `5/4`, the editor offers `5/4 × 81/80 = 81/64` ([syntonic comma](https://en.xen.wiki/w/81/80), +21.506290 ¢). Choose **Use this path** and **Apply** to accept. An existing path must close. Without one, an active scale-marker snap or an optional **Expected ratio** can suggest a target. A maximum of zero allows any size.
- Only one suggestion runs in the background at a time. Moving on skips intermediate targets. If you drop before it finishes, a valid ordinary snap still applies. Suggestions leave the static preview and recent intervals unchanged. A path containing cent offsets shows a cent correction. **Analysis reference** defaults to the earliest connected note, breaking ties by lowest pitch. Changing it affects only the readout. Hold **Alt** to bypass suggestions.
- [Prime limit](https://en.xen.wiki/w/Harmonic_limit) allows every prime up to the selected prime. [Odd limit](https://en.xen.wiki/w/Odd_limit) tests the odd parts of the reduced numerator and denominator after removing all factors of two. A limit of 9 admits `9/8` and excludes `16/15`. Subgroups accept ordered independent rational bases such as `2.3.7` or `2.3.25.7.13/11`. `5^2` means `25` and does not admit `5` by itself. Leave the Val or Wart subgroup blank for the usual prime order. In 17 EDO the patent Val on `2.3.25` is `⟨17 27 79]`, so `25/24` maps to one step.
- **Generator powers** multiplies one power from each row, with independent start, end and step. To see all 25 powers of `3/2` from −12 through 12, use that generator alone, step 1, a Tenney height limit of 32 and no reduction. The default height of 12 excludes more complex powers.
- Bound the generated ratios by [Monzo exponents](https://en.xen.wiki/w/Monzo), numerator, denominator and [Tenney height](https://en.xen.wiki/w/Tenney_height). Keep compounds, reduce into `[1, P)` by octave or by the destination beat’s active period, or keep both. Numerator, denominator and height limits also apply after reduction. The final range filter uses absolute cents. Non-repeating grids have no period. Preview uses the selected note’s onset or the start of the viewport and shows up to 24 live grid steps in each direction. Snapping uses the full grids.
- Prime factors and odd limits run up to 8191. Numerators and denominators use unsigned 64-bit integers. Use up to 12 generators with powers from −1024 to 1024, step 1 to 2048, and Monzo bounds from −63 to 63. Narrow the search if it exceeds 65,536 combinations or generated candidates, or 300,000 search visits.

#### Adaptive JI

Open the gear next to **Pitch Linking**, choose **Adaptive JI**, activate the tool and marquee-select notes. The preview uses your interval space to track references, common tones and commas. It preserves commas by default and respects manual links. Playback changes when you click **Apply**.

- To keep the original base pitches, apply the tuning layer directly. You can disable or clear it later.
- To set one note to a static ratio, select its preview row and choose **Write ratio to base → Apply**. With a source of 369.9944227 Hz and a ratio of `25/21`, the new base is about 440.4695508 Hz and the tuning shift is 0 ¢.
- Use **Restore original pitch → Apply** to recover the previous value, even after reopening the project. Tuning layers use CWV 94. Saving a restorable base pitch requires CWV 95. Save a separate copy if you also use older versions.

See the [Adaptive JI and comma compensation guide (Chinese)](docs/adaptive-ji.zh-CN.md) for sustain modes, compensation, instrument limits and test results.

### Timeline markers and custom scales

- In **Scale builder → Scale source → Rank-N**, edit G1 or choose **Add scale generator**. Each row accepts a ratio (`3/2`), a Monzo (`[-1 1 0⟩`), cents (`700c`) or equal divisions (`18\31`). **Advanced** holds the period (default `2/1`) and the number of periods.
- Drag the **Cent offsets** slider on each Rank-N row to adjust the generator by up to ±50¢. **Actual cents** shows the resulting interval. Projects retain both the original input and the offset for further editing.
- A tuning marker with **Interval mapping** enabled keeps known Rank-N generator ratios and uses tolerance matching for unknown intervals. Choose **Rank-N · RTT matrix** to map primes explicitly. The saved link follows tuning changes even when its current ratio is exact.
- For a [Rank-3 scale](https://en.xen.wiki/w/Rank-3_scale), set G1 to `3/2` and G2 to `5/4`, both with one step up and zero down. Combining the two gives `1/1`, `5/4`, `3/2` and `15/8` within the octave. The displayed rank counts the period and the rows. The [mathematical rank](https://en.xen.wiki/w/Rank) can be lower if generators are dependent. Coincident pitches merge.
- Use up to 32 rows and 8192 combinations before merging. For multiple periods, each up and down count is a total across all periods and must divide evenly between them.
- **Disable a degree.** Right-click a tuning marker, choose **Edit marker**, check **Disable** in the degree table and click **Apply**. This skips the degree in every period covered by the marker. Existing notes keep their pitch. Clear the box and apply to restore the degree. This works on periodic scales without a separate keyboard map. The root and period boundary stay fixed. Try **Beginner guide → Microtonal · Build a scale → Disable a scale degree**.
- **Grid and snapping.** Disable degree 9 (900¢) in 12 EDO and the grid jumps from 800¢ to 1000¢. In 31 EDO starting on C, hiding `D^` leaves 30 rows per octave. The other notes keep their 31 EDO pitches.
- **Keyboard reference.** Choose **Microtonal keyboard → Custom → Keyboard reference** to select 5–72 EDO. **Follow marker tuning** preserves the names and key styles of the remaining degrees. With a different division count, the left keyboard auditions the chosen EDO and hides only keys that coincide exactly with disabled degrees. The grid and snapping still follow the marker. The selection is saved with it.
- Projects store disabled degrees per marker. Reuse the list by importing an appearance preset on the same scale or loading a custom scale from a `.cws` file in the marker editor. Import replaces the list. Older presets with no disabled degrees enable all rows.
- Right-click the Playlist or Piano Roll ruler to add a text, meter, or scale marker. Drag a marker badge left or right to move it, or right-click it to edit or remove it. Hold Alt while moving a marker to bypass time snap. The meter editor accepts custom numerators and denominators such as `7/12`.
- Playlist markers apply across tracks by default and can target one instrument track. Inherited badges in the roll are prefixed with **Arrangement**. Local roll markers appear along the bottom of their clips in the Playlist. A local meter or scale overrides inherited markers of the same type from that point onward.
- Scale markers offer jazz modes and the current Centweave tuning. Set a root such as **D#** and enter a fractional offset such as **+50.25 cents**. Turn on **Fold to scale** to center existing notes on their scale rows without changing their pitch. Turn it off to see cent offsets between rows. This works with both EDOs and unequal tunings. Pitch snap and the active marker control where new notes land.
- Choose **Custom scale**, give it a name, and enter notes such as `A D C D#+50cent bG-25cent`. The note names define the pitches in the octave, and the root offset shifts the whole set. Use **Save custom scale** and **Load custom scale** to reuse the spelling, name, tonic, and offset in `.cws` files across projects.

## Build and package

The [Build workflow](.github/workflows/build.yml) builds Release on Windows and Ubuntu for pushes and pull requests to `main`. You can also start it from **Actions → Build → Run workflow**. To reproduce either job locally, clone the repository and follow the steps for your system.

```sh
git clone https://github.com/3035936740/Centweave.git
cd Centweave
```

The first build downloads the locked dependencies and missing assets, including the MuseScore General SoundFont. The scripts verify the downloads and license files, then install the application in `bin`. The optional `ctest` commands below run the same four headless checks as CI.

### Windows x64

Install Visual Studio 2022 with **Desktop development with C++** (x64 and x86 tools) and a Windows SDK, plus CMake 3.26+, Ninja, and Python 3.10+. Run in PowerShell from the repository root.

```powershell
.\build.bat -Jobs 4
ctest --test-dir build/windows-ninja -C Release --output-on-failure --no-tests=error -R '^(gui_roll|gui_pitch_linking|gui_timeline_zoom|gui_release-update)$'
```

Launch `bin\Centweave.exe`. Build logs are in `build\logs`. Windows audio uses WASAPI.

```powershell
.\build.bat -Package Portable
.\build.bat -Package Installer
```

The portable ZIP and installer are written to `build/windows-ninja/packages`. Building the installer requires NSIS 3.03 or later.

### Linux and macOS

Use a C++20 compiler, CMake 3.26+, Ninja, and Python 3.10+. On Ubuntu 24.04, install the X11 and GLib development packages and build with GCC.

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build pkg-config libglib2.0-dev \
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxfixes-dev libxss-dev
CC=gcc CXX=g++ ./build.sh --jobs 4
ctest --test-dir build/linux-g++-release -C Release --output-on-failure --no-tests=error -R '^(gui_roll|gui_pitch_linking|gui_timeline_zoom|gui_release-update)$'
```

On macOS, install Xcode Command Line Tools and GLib, then run `./build.sh`. The macOS build and desktop operation still need verification on a Mac.

Launch `./bin/Centweave` from a desktop session. Use `./build.sh --package` to create a portable archive.

## Custom packs

Open **Options → Basic settings** to add or manage packs. Pack choices apply across projects.

| Pack | Make the file | Install it |
| --- | --- | --- |
| Theme | Put a UTF-8 `manifest.json` at the ZIP root. Specify an `id`, `name` and `formatVersion: 1`. Add optional colors, PNG textures and a cover in `assets/`. Use `.cwt` or `.zip`. | **Theme → Import theme pack…**. Click the theme card to switch back later. |
| Language | Write a UTF-8 `.json` file with `formatVersion: 1`, a system language tag such as `fr-FR`, a display title, and `translations` keyed by the original English strings. Add optional font filenames and keep placeholders such as `%d` intact. | **General → Language → Import language pack…**. Untranslated strings use English. |
| Workspace Extension | Put `extension.json` and a Lua entry in a ZIP, RAR or 7z archive. Use `type: "centweave.workspace-extension"` and `apiVersion: 1`. List required extension IDs in `dependencies`. | **Extensions → Add extension package…**. Centweave unpacks it into `extensions/<id>/`. It becomes usable after initialization. The same page can enable, disable, reload or remove it. |

The [theme and language pack guide](docs/CUSTOMIZATION_PACKS.md) includes complete JSON examples. The [Workspace Extensions guide](docs/WORKSPACE_EXTENSIONS.md) includes a Lua panel, dependency events and crash recovery. On Windows, `Centweave.exe --console` opens the developer console. Extension crash reports are saved to the user data directory’s `logs/` folder.

### Tuning Workbench

1. Select notes in the Piano Roll and open **Tools → Tuning Workbench**. The lowest selected note is the initial anchor. Click a note name to change it.
2. Choose **12-EDO**, **5-limit just** or **Manual cents**. Manual entries set the target interval from the anchor. The table previews the current frequencies and the per-note changes in cents.
3. Tick the notes to tune and click **Apply**. One `Ctrl+Z` restores the entire batch.

The Workbench is a bundled Lua extension. Manage it from **Basic settings → Extensions**.

### Tap tempo and audio tempo detection

- Open **Tools → Tap tempo**, tap at least three beats, fine-tune the result, then choose **Apply project tempo**.
- Choose **Tools → Detect audio tempo…**, or right-click an audio clip title in the arrangement or its entry in the audio picker. Choose a BPM range to resolve half- or double-tempo estimates. You can also enter BPM or beat count, or use the project tempo.
- **Fit to tempo…** syncs the audio source to the project using the chosen source BPM and preserves pitch. It applies to clips linked to the same audio channel. **No tempo sync** disables synchronization for that source. Automatic detection analyzes up to 120 seconds from the start of the sample.

## Documentation and license

- [World tunings and pattern grids](docs/WORLD_TUNING.md) · Historical temperaments, world tuning presets, and the pitch models they use
- [MusicBoxDesigner offline conversion](docs/MUSICBOX_INTERCHANGE.md) · MIDI, EMID, and FMP interchange and format limits
- [MIDI and tuning files (Chinese)](docs/midi-tunings.zh-CN.md) · MIDI key mapping and tuning ZIP export
- [Nominal intervals, tuning markers and Tonnetz spelling](docs/nominal-intervals-guide.zh-CN.md) · [Design proposal v1.1](docs/nominal-intervals.zh-CN.md) (Chinese)
- [Development checklist](DEVELOPMENT_CHECKLIST.md) · Delivery and verification status
- [Documentation and release notes](docs/README.md)
- [Example song credits and licensing](example/README.md) · Original music by BingAlpha, the 22 EDO arrangement by 真理哥 and four CC0 projects

Centweave's own code is licensed under [MIT](LICENSE), **Copyright (c) 2026 BingAlpha**. Third-party components and resources retain their own licenses. See the [third-party notices](THIRD_PARTY_NOTICES.md) and [license directory](LICENSES/).

## Contributions and acknowledgments

- [MotureS](https://github.com/MotureS) proposed an [interval mapping](docs/nominal-intervals-guide.zh-CN.md) method that selects a subset of just intonation ratios and keeps those within a specified tolerance of the target interval.
- [真理哥 (zhenlige)](https://github.com/zhenlige) arranged *Flight of the Bumblebee* in 22 EDO and contributed the [example project](example/Flight-of-the-Bumblebee-22EDO-zhenlige.cwv).
- BioHazard open-sourced MusicBoxDesigner, providing a reference and reusable tools for Centweave.
- FreePats provided the bundled Upright Piano KW sound bank under CC0 1.0.

## TODO: Hardware verification

- [ ] **PC-02** · Verify per-note expression end to end with a physical MPE controller and a CLAP instrument with an exclusive `0x4` input that supports independent per-note expression
- [ ] **MI-02** · Measure a physical MIDI OUT → IN loopback and verify recorded note placement
- [ ] **AR-01** · Measure a physical audio output → Line In loopback and verify recording latency compensation
