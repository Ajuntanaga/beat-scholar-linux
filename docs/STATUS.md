# Project status — 2026-11-30

The standalone app and VST3 are development candidates. Full reference parity
is not complete. This checkpoint includes repairs to audio, scheduling,
playback lighting, state recall and editor geometry. Behavioral findings and
source conflicts are described in [REFERENCES.md](REFERENCES.md).

The agreed scope excludes activation, trial enforcement, license entry/status,
vendor update checks, and account/device deactivation. Third-party license
notices for the Linux build remain included.

## Current loop-boundary repair — 2026-12-01

A full-loop comparison of Swing to Pitch at 44.1 kHz, 100 BPM and 512-frame
callbacks found eight extra MIDI events in the installed candidate over 476,280
frames. Extremely short swung gates expired before the first representable
sample of each new loop but were still emitted. The scheduler now skips those
expired gates while preserving live gates and carried-note releases.

The new regression fails before the repair and passes afterwards for both
single-event and multi-event batches. The scheduler suite passes, and the
repaired core matches all 2,288 ordered reference MIDI events, including release
velocities. Full rebuilt-plugin audio comparison remains pending; the installed
release has not been replaced by this source repair.

## Latest tutorial coverage and storage — 2026-12-01

Three additional full-loop checks of the installed aaf3593 pair match the
original exactly across all 34 audio outputs and all 546 ordered MIDI events:
47 RimGroove pattern one, This is Beat Scholar pattern one, and To Linear Or
Not pattern two. Each runs beyond two complete loops at 44.1 kHz, 100 BPM and
512-frame blocks, with factory effects retained. Total coverage in this batch
is 1,614,060 frames. This validates the installed pair; it does not validate the
pending loop-boundary source repair above.

Generated audio, states and logs were deleted immediately after each passing
case: 440.6 MB removed, with 23.6 KB of compact results and reproduction commands
retained. Five superseded GitHub artifacts were also deleted (213.7 MB). The
installed release and one rollback remain available.

Ordinary validation of the pending repair still fails eight held Left/Right
editor assertions; the other 15 executed suites pass. A buffered X11 diagnostic
passed all 16 executed suites, plugin validation and standalone checks, so it
did not capture the failure. Ordinary run 46636008028 confirms that X11 has
the correct editor window focused and the expected arrow held while JUCE
reports it released. A diagnostic reads JUCE's cached key bitmap, mapping and
queued-event count only after failure. Run 46640501665 reproduced
the failure with correct mappings and 58/134 events waiting in Xlib's client
queue. The next snapshot checks the registered connection, socket readiness
and queued-dispatch state; it adds no event-path tracing. Artifact reports
remain disabled. No replacement release is installed.

Another 81.6 MB of completed local probe executables and screenshots have been
removed. Regression source and compact results remain; the remote artifact
inventory is empty. Generated test payloads are removed after their results
are verified, with unresolved comparisons retained only until they are settled.

## What changed

- Audio conversion now follows the measured Pad Drive, gain, pan, fine-pitch
  and Master compression behavior. Rate-change preparation preserves gain
  state for Master, compression and effects.
- Scheduling preserves imported slice timing and simultaneous-event order.
  Pattern changes around natural loops retain the correct note ownership and
  release order. Standalone timing uses integer-sample clock spans.
- Pie slices hold their sounding or rest color for the scheduled slice
  interval. Pad and sample-body illumination follow audio activity.
- Pad Level double-click entry displays and accepts decibels while retaining
  the existing linear host parameter and saved gain. Master thumb geometry,
  Pad Level popup placement and typography, and light-theme sidebar Copy
  icons have been corrected against reference captures.
- MIDI display defaults and history behavior match the captured desktop
  version. Legacy preset navigation preserves application preferences and
  Enable choices. Older native saves retain their note labels.
- Randomizer probability and decision history follow the recorded behavior.
  Disabled velocity settings are preserved, and denominator dragging retains
  fractional movement.
- File-dialog titles, theme colors, sample glyphs, default editor size and F2
  reset have been aligned with the reference. The default size is 960×540,
  with a 480×270 minimum; rendered checks also cover 2560×1440.
- User Data import copies direct files into the original category roots.
  The implementation protects existing files against failed copies and
  source/destination aliases. Native export preserves nested user folders and
  restores them into the user menus. The round-trip state tests and remote
  integration run pass.

## Validation

Both candidate formats rebuilt after the audio restart repair. All 16 local
CTest checks passed in 268.01 seconds, covering core, audio, scheduler, factory
migration/playback, effects, ambience, state, headless editor, host validation,
and actual-VST3 smoke, MIDI, panic and routing checks.

Later editor-only repairs passed their focused checks and the complete
isolated editor suite. The latest full editor run passed in 85.04 seconds
after the sidebar Copy correction. The 16-check integration result predates
those later drawing changes. [Remote run 46512637935](https://github.com/Ajuntanaga/beat-scholar-linux/actions/runs/46512637935)
built both formats: 14 of 15 executed CTest suites passed, with the private
factory suite skipped. The editor suite failed held Left/Right key checks.
Pluginval strictness 10 and standalone settings/relaunch at both sizes passed.
The unchanged editor suite subsequently passed locally.

A small isolated regression reproduced an X11 event-queue stall: a synchronous
pointer query buffered a held-key event, leaving JUCE waiting for another
server event. The upstream JUCE queue-dispatch backport fixes that regression
(old code fails, patched code passes). This establishes the queue defect and
repair. Remote run 46557485530 passed that regression but retained the eight
Left/Right editor failures. All 15 other executed CTest suites passed; the
private factory suite skipped. An opt-in bounded X11 trace diagnoses the
remaining failure; instrumented builds cannot be uploaded as candidates.
Run [46593168342](https://github.com/Ajuntanaga/beat-scholar-linux/actions/runs/46593168342)
passed the focused key diagnostic, all 16 executed CTest suites (private factory
assets skipped), plugin validation and standalone checks. The intermittent
held-arrow failure did not recur. The ordinary, uninstrumented release run
[46595825778](https://github.com/Ajuntanaga/beat-scholar-linux/actions/runs/46595825778)
also passed, including the export repair, and produced the matching standalone
and VST3 candidates. The downloaded pair passed local actual-VST3 smoke and
headless standalone settings, transport, editing and restart checks. Both
formats are now installed from that same commit, with installed hashes
matching the tested artifacts and one previous pair retained for rollback.

The standalone settings/relaunch suite previously passed, as did eight
isolated file-chooser checks. Screenshots were inspected at the minimum and
large window sizes. Those earlier checks used isolated development candidates; the release
checks above identify the currently installed pair.

Selected original-plugin comparisons include:

| Comparison | Result and tested scope |
| --- | --- |
| Rate-change restart | Six 48-to-44.1 kHz cases match exactly: dry, compression after 64- and 512-frame warmups, Room, distortion, and all effects together. A fresh-start all-effects control also matches. Each covers 476,280 frames and 114 MIDI events. |
| Latest alternate patterns | The second pattern in 744 Funky Break and patterns two through six in Perform Trap HH match all 2,857,680 frames and 1,078 ordered MIDI events across 34 outputs at 44.1 kHz, 512-frame blocks and 100 BPM, with factory effects retained. |
| Live tempo ramps | Level 5 matches 226 ordered MIDI events and 352,800 frames across 34 outputs during two linear ramps, 120 to 144 to 96 BPM, with pattern changes. The capture uses 44.1 kHz and 512-frame blocks. |
| Mixed-length pattern switching | Level 5 matches 701 ordered MIDI events and 1,764,000 frames across 34 outputs through patterns 0, 1, 2 and back to 0, at 44.1 kHz, 512-frame blocks and 100 BPM. |
| Dense timing and high output | Swing to Pitch matches 2,534 MIDI events and all 34 audio channels bit-for-bit over four seconds at 300 BPM, 48 kHz and 64-frame blocks. High peaks also occur in the original; no attenuation was added. |
| Distortion and compression | 16 Stairs to Heaven matches 219 MIDI events and 480,000 frames across 34 outputs at 48 kHz and 64-frame blocks, with Master compression enabled and bypassed. |

These are bounded comparisons. They do not establish every preset, tempo,
block size, host lifecycle or combination of controls.

A historical evidence index recognizes full-loop, sample-exact audio reports
for 212 of 244 factory patterns (86.89%). Some static or switching evidence is
attributed to 236 patterns (96.72%). These percentages describe recorded
coverage across development checkpoints, not current-build certification or
overall project completion. Private factory assets and original captures are
not distributed in this repository.

Visual checks found:

- Four isolated standalone/REAPER captures observed all twelve tested slice
  positions in order across 4,985 observations, with exact sounding/rest hold
  colors and no sampled overlap or fade. Median sampling was 4.1–4.2 ms.
- Pad Level typography reduced mean RGB crop error from 15.113 to 6.507 at
  0 dB, 18.237 to 7.804 at -6 dB, 15.521 to 5.992 at +6 dB, and 27.936 to
  8.763 at minimum. These measurements include caret timing and platform
  rasterization; they do not identify the original font.
- The three light-theme Copy reference crops improved by 36.87%, 13.44%
  and 81.28% in mean RGB error. All sixteen before/after captures confined
  changes to that region; dark captures were unchanged. The original Bars
  comparison covers 960 pixels. The 1280-pixel Bars check establishes only
  consistency between candidate wrappers.
- Caching unchanged child controls reduced median whole-paint CPU time from
  6.77 to 4.88 ms in a six-second comparison. Total capture CPU and worst
  visible delay did not improve, so this is not a sustained CPU or latency
  guarantee.

## What remains

- Fine rasterization and glyph differences remain. Matching selected crops
  does not establish whole-interface pixel identity across sizes.
- Audio-publication-to-framebuffer delay still has variable tails. Physical
  display timing and visibility of slices shorter than one UI tick remain
  unverified. CPU throttling affected observed wall-clock lit durations.
- Plate processing at 96 kHz with eight-frame blocks exceeded the callback
  deadline on all 12,000 measured blocks in both hosts. The candidate averaged
  746 microseconds against an 83-microsecond budget. The original measurement
  includes Wine/yabridge overhead. Audio and MIDI matched, but this extreme
  configuration was not real-time-safe in the measured setup; broader
  real-time performance remains unverified.
- User Data import matches the observed direct-file, category-root behavior,
  including silent overwrite. Imported files are not automatically added to
  the User menu. Original Export checks produced an empty destination even
  with a saved preset present; the user chose a working Linux export. Native backups retain nested User
  presets, kits and randomizers and import back into their menu directories;
  factory content is excluded. This deliberately differs from the empty original export.
- Physical audio-device reconnect remains unverified. In an isolated
  software-server-loss test the app survived, and manual output reselection
  restored audio and advancing slice lights. No automatic reconnection
  occurred during a 13-second observation. Synthetic recordings before and
  after recovery were finite and nonzero, with peak approximately 0.182 and
  RMS approximately 0.089 in both.
- Deployment is complete for the validated pair. The open REAPER session
  was preserved; live-session behavior after loading the new plugin has not
  been checked in the user project.

The custom-sample dropdown intentionally follows the manual's working
behavior, as requested, despite the captured desktop version not opening it.
Vendor update checks are outside the agreed scope. Neither difference is an
unresolved implementation defect.

## Validation storage

After recording the release results, 85.0 MB of downloaded archives, extracted
duplicates and generated test outputs were removed. Compact verification and
installation manifests remain locally, alongside one rollback pair. Regression
test sources remain in the repository.
