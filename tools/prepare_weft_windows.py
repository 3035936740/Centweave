# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
"""Prepare a separate Weft 0.5.1 Windows build with realtime-safe VST3 repaint requests."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess


REVISION = "125c246ca2fee15cf3576bf21a27f31cf415e632"
INTERFACE = "vendor/nice-plug-core/src/editor.rs"
EGUI = "vendor/nice-plug-egui/src/editor.rs"
WRAPPER = "vendor/nice-plug/src/wrapper/vst3/inner.rs"


def rewrite(root, name, *edits):
    path = root / name
    checksums = json.loads((root / "vendor-checksums.json").read_text(encoding="utf-8"))
    body = path.read_text(encoding="utf-8")
    if hashlib.sha256(body.encode()).hexdigest() != checksums[name]:
        raise ValueError(f"Unexpected source for {name}")
    for old, new in edits:
        if body.count(old) != 1:
            raise ValueError(f"Unexpected anchor in {name}: {old}")
        body = body.replace(old, new)
    header = "// Centweave build uses the editor's atomic flag for parameter repaint requests.\n"
    path.write_bytes((header + body).encode())


def prepare(source, root):
    source, root = source.resolve(), root.resolve()
    revision = subprocess.check_output(
        ["git", "-C", source, "rev-parse", "HEAD"], text=True).strip()
    if revision != REVISION:
        raise ValueError(f"Expected Weft v0.5.1 at {REVISION}")
    if root.exists() or source in root.parents:
        raise ValueError("Use a fresh directory outside the source tree")
    # Export only the pinned commit, leaving both the checkout and its working files untouched.
    root.mkdir(parents=True)
    archive = root / "weft-source.zip"
    subprocess.run(["git", "-C", source, "archive", "--format=zip", "-o", archive.resolve(), REVISION], check=True)
    shutil.unpack_archive(archive, root)
    archive.unlink()
    rewrite(root, INTERFACE, (
        "    type Handle: EditorHandle;",
        """    type Handle: EditorHandle;

    /// Opt in only if every parameter notification is the same realtime-safe repaint.
    fn parameter_repaint(&self) -> Option<Box<dyn Fn() + Send + Sync>> {
        None
    }"""))
    rewrite(root, EGUI, (
        "    type Handle = EguiEditorHandle;",
        """    type Handle = EguiEditorHandle;

    fn parameter_repaint(&self) -> Option<Box<dyn Fn() + Send + Sync>> {
        let notifier = self.repaint_notifier.clone();
        Some(Box::new(move || notifier.request_repaint()))
    }"""))
    # The editor object is built once per instance. Its handles all share this notifier.
    # Keep other editors, host restart callbacks and state-change tasks on the GUI queue.
    rewrite(root, WRAPPER, (
        "    pub editor: AtomicRefCell<Option<Arc<Mutex<P::Editor>>>>,",
        """    pub editor: AtomicRefCell<Option<Arc<Mutex<P::Editor>>>>,
    #[cfg(feature = "editor")]
    parameter_repaint: std::sync::OnceLock<Box<dyn Fn() + Send + Sync>>,"""), (
        "            editor: AtomicRefCell::new(None),",
        """            editor: AtomicRefCell::new(None),
            #[cfg(feature = "editor")]
            parameter_repaint: std::sync::OnceLock::new(),"""), (
        "                .map(|editor| Arc::new(Mutex::new(editor)));",
        """                .map(|editor| {
                    if let Some(repaint) = editor.parameter_repaint() {
                        let _ = wrapper.parameter_repaint.set(repaint);
                    }
                    Arc::new(Mutex::new(editor))
                });"""), (
        """                    {
                        let task_posted =
                            self.schedule_gui(Task::ParameterValueChanged(hash, normalized_value));""",
        """                    if let Some(repaint) = self.parameter_repaint.get() {
                        repaint();
                    } else {
                        let task_posted =
                            self.schedule_gui(Task::ParameterValueChanged(hash, normalized_value));"""))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="checkout of the upstream weft/v0.5.1 tag")
    parser.add_argument("root", type=Path, help="new separate directory for the patched sources")
    args = parser.parse_args()
    prepare(args.source, args.root)
