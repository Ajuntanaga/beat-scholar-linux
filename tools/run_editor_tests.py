#!/usr/bin/env python3
"""Run real JUCE focus tests on an isolated DISPLAY without WM shortcut grabs."""
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

# Never inject keys or start a test window manager on the user's desktop.
match = re.fullmatch(r":(\d+)(?:\.\d+)?", os.environ.get("DISPLAY", ""))
if match is None:
    raise RuntimeError("Editor tests require an isolated local Xvfb display")
server_pid = Path(f"/tmp/.X{match[1]}-lock").read_text().strip()
if Path(f"/proc/{server_pid}/comm").read_text().strip() != "Xvfb":
    raise RuntimeError("Refusing editor test input outside Xvfb")

with subprocess.Popen(["openbox"], stdout=subprocess.DEVNULL,
                      stderr=subprocess.DEVNULL) as window_manager:
    try:
        time.sleep(0.5)
        if window_manager.poll() is not None:
            raise RuntimeError("openbox failed to start on the test display")
        # Seed JUCE's required EWMH atoms, then remove global Alt/arrow grabs.
        # Xvfb -noreset retains the atoms when the window manager disconnects.
        window_manager.terminate()
        window_manager.wait(timeout=5)
        # Full audio/editor fixtures can approach 90 seconds under host load.
        # Individual input and menu readiness deadlines remain bounded in C++.
        # Geometry fixtures require default state, not an installed startup
        # preset. Factory-loading tests create their own explicit XDG fixtures.
        with tempfile.TemporaryDirectory(prefix="beat-scholar-editor-data-") as data_home:
            # Explicit local reference runs only; CI uses the source-only fallback.
            for variable, name in (("BSL_TEST_WORDMARK_FILE", "BeatScholarWordmark.svg"),
                                   ("BSL_TEST_ABOUT_FILE", "ModalicsWordmark.svg")):
                if artwork := os.environ.get(variable):
                    target = Path(data_home) / "BeatScholarLinux/Private" / name
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(artwork, target)
            if artwork_directory := os.environ.get("BSL_TEST_DRUM_ARTWORK_DIR"):
                for pad in range(16):
                    artwork = Path(artwork_directory) / f"pad-{pad:02}.svg"
                    if artwork.is_file():
                        target = Path(data_home) / "BeatScholarLinux/Private/Drums" / artwork.name
                        target.parent.mkdir(parents=True, exist_ok=True)
                        shutil.copyfile(artwork, target)
            # Exercise the built-in chooser on workstations with zenity/kdialog
            # installed too. JUCE discovers them via `which`; scope this shim
            # to the test process so real plugin file pickers stay native.
            test_bin = Path(data_home) / "bin"
            test_bin.mkdir()
            which = test_bin / "which"
            which.write_text('#!/bin/sh\ncase "$1" in zenity|kdialog) exit 1;; esac\nexec /usr/bin/which "$@"\n')
            which.chmod(0o755)
            launcher = test_bin / "xdg-open"
            launcher.write_text('#!/bin/sh\nprintf "%s\\n" "$1" > "$BSL_TEST_OPEN_LOG"\nexit 0\n')
            launcher.chmod(0o755)
            result = subprocess.run(sys.argv[1:], timeout=180,
                                    env={**os.environ, "BSL_ISOLATED_GUI_TESTS": "1",
                                         "BSL_TEST_X11_STATE_PROBE": str(Path(__file__).resolve().with_name("probe_x11_key_state.py")),
                                         "BSL_TEST_PYTHON": sys.executable,
                                         "BSL_TEST_OPEN_LOG": str(Path(data_home) / "opened-url"),
                                         "PATH": str(test_bin) + os.pathsep + os.environ.get("PATH", ""),
                                         "XDG_DATA_HOME": data_home})
    finally:
        if window_manager.poll() is None:
            window_manager.terminate()
            window_manager.wait(timeout=5)
if result.returncode < 0:
    print("Editor test terminated by " + signal.Signals(-result.returncode).name, file=sys.stderr)
sys.exit(result.returncode)
