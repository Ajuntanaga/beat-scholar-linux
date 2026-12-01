# Building on Linux

Run these commands from the repository root. The core needs CMake 3.25 or newer,
a C++20 compiler, and Python 3.10 or newer. The plug-in also needs JUCE and Linux
audio, font, OpenGL, and X11 development packages.

On Debian or Ubuntu, the package names used by the cloud build are:

```text
build-essential cmake ninja-build pkg-config python3-venv unzip gdb ladspa-sdk
libasound2-dev libfontconfig1-dev libfreetype6-dev libgl1-mesa-dev libgtk-3-dev
libx11-dev libxcomposite-dev libxcursor-dev libxext-dev libxinerama-dev
libxrandr-dev libxrender-dev
```

The GUI tests also use these packages:

```text
xvfb openbox xauth xdotool x11-utils bubblewrap fonts-lato fonts-urw-base35
```

Create a Python environment for the test helpers:

```bash
python3 -m venv .venv
. .venv/bin/activate
python -m pip install numpy==2.2.6 Pillow==11.3.0
```

## Core and tests

```bash
cmake --preset debug
cmake --build --preset debug --parallel 2
ctest --preset debug
```

These five suites cover the core, audio engine, scheduler, factory migration,
and effect-comparison helpers. They use generated or synthetic content.

## VST3 and standalone

The tested JUCE version is
[8.0.16-security](https://github.com/juce-framework/JUCE/releases/tag/8.0.16-security),
commit `ea77444750de45e036e0279bb0291144bf8e3688`, with the upstream
[X11 queued-event fix](https://github.com/juce-framework/JUCE/commit/823a0b9d58235e5e63344efd9cac0fdb0e8bb1d1).
The backport keeps input responsive when an Xlib reply buffers pending events. Fetch and patch it separately:

```bash
git clone --depth 1 --branch 8.0.16-security https://github.com/juce-framework/JUCE.git third_party/JUCE
git -C third_party/JUCE apply "$PWD/tools/patches/juce-x11-queued-events.patch"
cmake -S . -B build/plugin -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBSL_BUILD_TESTS=ON -DBSL_BUILD_PLUGIN=ON
cmake --build build/plugin --parallel 2
ctest --test-dir build/plugin --output-on-failure
```

The outputs are:

```text
build/plugin/BeatScholarLinux_artefacts/Release/VST3/Beat Scholar Linux.vst3
build/plugin/BeatScholarLinux_artefacts/Release/Standalone/Beat Scholar Linux
```

The build does not install them automatically. Test a new bundle in a separate
host session before replacing one used by an open project.

The full configuration registers core, processor, editor and actual-VST checks;
the available suites depend on the enabled targets and installed tools. The
private factory playback suite returns skip code 77 when its content is absent. The remaining tests need
no original samples or presets. GUI tests use Xvfb to avoid the desktop session. Without `xvfb-run`, CMake disables
the editor test and reports a warning. Install the Xvfb/openbox packages above and
reconfigure to enable it before running `ctest`.

CTest runs the synchronous editor fixtures and real keyboard/menu input in
separate processes and isolated displays. The input suite retains its original
assertions and deadlines. A direct editor-test invocation still runs both
together; `--editor-fixtures` and `--keyboard-focus` select the separate groups.

ThreadSanitizer coverage is opt-in and is not part of the default CI run. Configure a separate build with `-DBSL_ENABLE_TSAN=ON`, build `beat_scholar_processor_tsan_tests`, then run `ctest --test-dir <build-directory> -R beat_scholar_processor_tsan_tests --output-on-failure`. This checks the processor stress cases under the sanitizer; a normal test run does not provide that coverage.

## Using and checking the standalone app

Launch the executable without a host:

```bash
"build/plugin/BeatScholarLinux_artefacts/Release/Standalone/Beat Scholar Linux"
```

Use the cog beside Master to open Audio/MIDI Settings. Choose your output device,
sample rate, buffer size, and any MIDI inputs or output you want to use. Load a
sample or local preset, set the tempo, and use the editor's Play/Pause/Stop
controls. Pause keeps the current position; Stop returns to the beginning.

Plate reverb at 96 kHz with an eight-sample buffer is not supported for
real-time playback: measured processing exceeded the callback deadline.
Increase the audio buffer if playback crackles or misses deadlines. The
standalone and VST3 use the same convolution implementation.

The standalone app mixes all pads to stereo, including projects saved with
multiple outputs. The VST3 retains its multiple-output routing and follows the
host's transport. On a normal close, the app saves its project and tempo; JUCE
also stores the audio-device setup for the next launch.

For a GUI check that avoids your desktop, settings, and audio devices, run:

```bash
xvfb-run -a -s '-screen 0 1600x1200x24' python tools/run_standalone_settings_test.py \
  "build/plugin/BeatScholarLinux_artefacts/Release/Standalone/Beat Scholar Linux" \
  /tmp/beat-scholar-standalone-check
```

The helper uses a temporary home directory, an isolated Xvfb display, and null
audio. It opens settings from the cog, closes them with Escape, enters 137 BPM,
then closes and reopens the app and compares the saved project. It writes
screenshots, a log, and a JSON result to the output directory. It disables
real-time priority only for the test process and its children. It does not
select or validate a physical audio or MIDI device; that needs a separate check.

## Local content

The factory lookup uses an absolute `XDG_DATA_HOME` when set, otherwise
`~/.local/share`, followed by `BeatScholarLinux/Factory`. The source repository
does not provide that library. Custom samples can be loaded through the editor.

For an existing licensed local data library, the migration helper accepts an
explicit source and supports a dry run:

```bash
python tools/migrate_factory_content.py --source /path/to/BeatScholarData --dry-run
```

It copies preset, kit, and step-randomizer JSON when run without `--dry-run`;
it does not migrate license files or extract audio. Keep migrated content local.

The toolbar also accepts locally supplied SVG artwork at
`BeatScholarLinux/Private/BeatScholarWordmark.svg` under the same data root.
It loads the file when the editor opens; missing, invalid, or oversized files
leave the built-in text title in place. The artwork is not bundled with the
source or candidate binaries. Local reference captures can explicitly pass
`BSL_TEST_WORDMARK_FILE=/path/to/BeatScholarWordmark.svg` to
`tools/run_editor_tests.py`; the runner copies it into its temporary data root.
CI uses synthetic artwork and the text fallback.

The About button similarly accepts `Private/ModalicsWordmark.svg` in that data
root, with the same size limit, caching and fallback behavior. To include it in
an isolated local capture, set `BSL_TEST_ABOUT_FILE=/path/to/ModalicsWordmark.svg`.
Neither capture variable installs artwork into the normal application data root.

The large factory-sample drawing can use optional local SVGs from
`Private/Drums/pad-00.svg` through `pad-15.svg`. These are cached on editor open
with the same 256 KiB per-file limit. Missing or invalid files retain the drawn
fallback. The compact Ride and three tom tiles share that cache; other compact tiles and
custom-sample waveforms keep their own rendering.
For isolated captures, `BSL_TEST_DRUM_ARTWORK_DIR=/path/to/svg-directory` copies
only those named files into the test data root. These assets are not distributed
with the source or binaries.

## GitHub Actions validation

The **Linux validation** workflow replaces the CPU build-and-test portion of
Modal. It runs only through Actions → Linux validation → Run workflow in this
repository. Public repositories run on free standard runners and need no
confirmation. For a private repository, verify the account's remaining
included Actions minutes, set an Actions spending limit of $0 in GitHub
billing, and tick the `free_tier_confirmed` input; the job is skipped
otherwise. That confirmation is an operator acknowledgement, not an automated
billing check. A timeout limits runtime; it does not guarantee a free run.

The workflow uses a standard Ubuntu runner, a 60-minute job limit, two-way
compilation parallelism, pinned JUCE and pluginval, and synthetic test content.
It builds both VST3 and standalone, runs CTest (including editor screenshots
and actual VST3 MIDI checks), pluginval at strictness 10, and the standalone settings/recall
check. The factory playback suite explicitly skips without private content.
A standalone failure fails the workflow; it is not treated as a successful audit.

Reports can optionally be uploaded for one day. Uploads are off by default to
avoid consuming artifact storage; run logs remain available in Actions.
The workflow excludes factory content, original binaries and native captures.
Only when `upload_candidate` is ticked does the run save, for one day, the
source-built candidate binaries, test helpers, two third-party licence files and
synthetic editor previews. Anyone with repository read access can download that
artifact while retained. There is no dependency cache or scheduled
run. It never installs a plugin or connects to the workstation's REAPER session.
Cloud checks do not establish reference-video identity or physical audio quality.

The former `tools/modal_audit.py` remains for historical reproducibility. It is stale: its image does not mount `third_party/chowdsp_fft`, `assets/` or the newer check scripts, so it will not configure the current tree, and it exits 0 even when a step fails.
Modal access is currently unavailable; do not run it or other paid compute jobs.

## Validation storage

Keep test source, small result reports and the current release plus one rollback
copy. After reviewing a successful run, remove its generated audio, temporary
captures, downloaded archives and obsolete build products. Retain a failing
fixture only while it is needed to repair or reproduce the failure. GitHub
artifacts expire after one day; download only the files needed for the current
check. Never remove user projects, custom samples or reference originals as
part of test cleanup.
