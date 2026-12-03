#!/usr/bin/env python3
"""Convert MIDI, EMID and FMP with an external MusicBoxDesigner checkout."""

import argparse
from collections import Counter
import hashlib
import io
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from types import ModuleType


# Git blob IDs from BiologyHazard/music-box-designer at this revision.
UPSTREAM_REVISION = "56531b9e8319b58311a8c1b7cd2dd02c59d2303d"
UPSTREAM_BLOBS = {
    "consts.py": "ba23b651571dc9643d391c3288ff1f6f7c7ca8d4",
    "log.py": "8460564cb33ce7f2855edb2b772c1897edbe346e",
    "emid.py": "e54e7972183523fa7a0ec45d3a854e9fc748d0f8",
    "fmp/__init__.py": "bd138c624d96ecd5b7d62cd05d386b346c61d05f",
    "fmp/fmp_v2.py": "14912b7a076deb86664e86a9f78cddc9146e9a37",
}
FORMATS = {".mid": "midi", ".midi": "midi", ".emid": "emid", ".fmp": "fmp"}


def load_upstream(checkout, formats):
    if sys.version_info < (3, 13):
        raise ValueError("MusicBoxDesigner requires Python 3.13 or later.")
    if "fmp" in formats and not __debug__:
        raise ValueError("Run without Python -O so the FMP reader can check the file format.")

    package_root = checkout.resolve() / "music_box_designer"
    files = ["consts.py", "log.py"]
    if "emid" in formats:
        files.append("emid.py")
    if "fmp" in formats:
        files.extend(("fmp/__init__.py", "fmp/fmp_v2.py"))
    for filename in files:
        path = package_root / filename
        try:
            data = path.read_bytes().replace(b"\r\n", b"\n")
        except FileNotFoundError as error:
            raise ValueError(f"Missing {path}. Supply the MusicBoxDesigner checkout root.") from error
        blob = hashlib.sha1(f"blob {len(data)}\0".encode("ascii") + data).hexdigest()
        if blob != UPSTREAM_BLOBS[filename]:
            raise ValueError(f"{path} differs from MusicBoxDesigner commit {UPSTREAM_REVISION}.")

    # Give the unchanged codecs a package path without starting upstream's
    # drawing, recognition and PDF imports in music_box_designer/__init__.py.
    package = ModuleType("music_box_designer")
    package.__path__ = [str(package_root)]
    sys.modules[package.__name__] = package
    sys.dont_write_bytecode = True

    from music_box_designer.log import set_level

    set_level("WARNING")


def count_attacks(midi):
    return sum(
        msg.type == "note_on" and msg.velocity > 0
        for track in midi.tracks
        for msg in track
    )


def read_as_midi(path, source_format, transpose):
    if source_format == "midi":
        from mido import MidiFile

        midi = MidiFile(path)
        if midi.type not in (0, 1) or midi.ticks_per_beat <= 0:
            raise ValueError("Expected type 0 or 1 MIDI with ticks per quarter note.")
        return midi, count_attacks(midi)

    if source_format == "emid":
        from music_box_designer.emid import EMID_PITCHES, EmidFile

        emid = EmidFile.load_from_file(path)
        if any(
            not 0 <= note.emid_pitch < len(EMID_PITCHES) or note.tick < 0
            for track in emid.tracks
            for note in track.notes
        ):
            raise ValueError("EMID contains an invalid pitch index or negative tick.")
        return emid.export_midi(transposition=transpose), sum(
            len(track.notes) for track in emid.tracks
        )

    from music_box_designer.fmp import FmpFile

    fmp = FmpFile.open(path)
    if not 1 <= fmp.ticks_per_beat <= 32767:
        raise ValueError("FMP resolution is outside the MIDI ticks-per-quarter range.")
    return fmp.export_midi(
        transposition=transpose, ticks_per_beat=fmp.ticks_per_beat
    ), sum(note.velocity > 0 for track in fmp.tracks for note in track.notes)


def report_midi_projection(midi, target_format):
    handled = {"end_of_track", "note_on", "note_off"}
    if target_format == "fmp":
        handled.update(("set_tempo", "time_signature", "track_name"))
    omitted = Counter(
        msg.type
        for track in midi.tracks
        for msg in track
        if msg.type not in handled
    )
    if omitted:
        counts = ", ".join(f"{kind}={count}" for kind, count in sorted(omitted.items()))
        print(f"Warning: {target_format.upper()} drops MIDI messages ({counts}).", file=sys.stderr)


def encode_output(midi, output_format, transpose):
    if output_format == "midi":
        output = io.BytesIO()
        midi.charset = "utf-8"
        midi.save(file=output)
        return output.getvalue(), count_attacks(midi)

    report_midi_projection(midi, output_format)
    if output_format == "emid":
        from music_box_designer.emid import EMID_PITCHES, EmidFile

        if not any(
            msg.type == "note_on" and msg.velocity > 0
            and msg.note + transpose in EMID_PITCHES
            for track in midi.tracks
            for msg in track
        ):
            raise ValueError("No MIDI note attacks fit the EMID note range after transposition.")
        emid = EmidFile.from_midi(midi, transposition=transpose)
        return emid.to_str().encode("utf-8"), sum(len(track.notes) for track in emid.tracks)

    from music_box_designer.fmp import FmpFile

    fmp = FmpFile.new("Instrument").import_midi(midi, transposition=transpose)
    return fmp.to_bytes(), sum(len(track.notes) for track in fmp.tracks)


def publish_output(destination, data):
    # Create the destination only after encoding and writing the complete file.
    with TemporaryDirectory(prefix=".musicbox-", dir=destination.parent) as directory:
        temporary = Path(directory) / "output"
        temporary.write_bytes(data)
        if os.name == "nt":
            temporary.rename(destination)
        else:
            os.link(temporary, destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="input .mid, .midi, .emid or .fmp")
    parser.add_argument("destination", type=Path, help="new output path in another format")
    parser.add_argument("--upstream", required=True, type=Path, help="MusicBoxDesigner checkout root")
    parser.add_argument("--transpose", type=int, default=0, metavar="SEMITONES")
    args = parser.parse_args()

    source_format = FORMATS.get(args.source.suffix.lower())
    output_format = FORMATS.get(args.destination.suffix.lower())
    if source_format is None or output_format is None or source_format == output_format:
        parser.error("Choose different input and output formats from .mid/.midi, .emid and .fmp.")

    try:
        if args.destination.exists() or args.destination.is_symlink():
            raise FileExistsError(f"Output already exists: {args.destination}")
        load_upstream(args.upstream, {source_format, output_format})
        midi, input_attacks = read_as_midi(args.source, source_format, args.transpose)
        output_transpose = args.transpose if source_format == "midi" else 0
        data, output_attacks = encode_output(midi, output_format, output_transpose)
        publish_output(args.destination, data)
    except ImportError as error:
        parser.exit(1, f"MusicBoxDesigner dependency unavailable: {error}\n")
    except Exception as error:
        detail = str(error) or type(error).__name__
        parser.exit(1, f"Music box conversion failed: {detail}\n")

    print(f"Wrote {args.destination} ({input_attacks} input, {output_attacks} output note attacks).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
