# Project status — 2026-12-01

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
velocities. The rebuilt VST3 now also matches every sample across all 34 audio
outputs over those 476,280 frames, with all 2,288 ordered MIDI events exact.
The validated standalone and VST3 from commit `27c88b0` are installed together;
installed hashes match the tested build. The previous pair is the sole rollback.

## Local artwork deployment — 2026-12-01

The accepted private artwork had been verified in isolated captures but was
missing from the normal application data folder. The two toolbar assets and
all sixteen drum drawings are now installed locally, totaling 91.4 KB. They remain
outside the public repository and distributed binaries. New editor instances
load them through the existing cache; pads without accepted assets retain their
drawn fallback.

The initial two-launch check of the installed standalone, with physical audio hidden,
confirmed the title, About artwork, selected-sample drawing and compact tom
tiles change as expected. All twelve region checks passed at 960 pixels, and
both launches closed cleanly. The full editor and enlarged tom crops were
visually inspected. The check took 7.5 seconds and peaked at 84.6 MiB of memory.
Prior wrapper and reference comparisons cover the accepted assets; this small
deployment check does not establish complete visual parity or a new VST3 host
validation. The open REAPER session was preserved.

After verification, 702 generated files from completed artwork checks were
removed, reclaiming 73.4 MB of allocated storage. The new smoke check retains
41.6 KB of scripts, hashes, results and one small visual receipt. Accepted
assets and compact historical results remain; generated suite captures do not.

The two remaining sample drawings now use a placement fit measured at both
960 and 1280 pixels. All four selected-sample crops improve against the saved
original: mean RGB error changes from 3.031 to 2.524 and 2.595 to 2.441 for one
icon, and from 1.590 to 1.538 and 1.596 to 1.454 for the other. The installed
standalone and an isolated REAPER instance render those four crops identically
with silent pad selection. Audition glow is excluded from this artwork check.
The serial check took 22.6 seconds and peaked at 297.7 MiB, with no swap.

Only 6.3 KB of private SVG data was added; the tested binaries are unchanged.
The raw crops, failed-capture diagnostic and temporary host data were removed
immediately. This follow-up retains about 64 KB of scripts, compact results,
asset provenance and one comparison image. The two drawings still have visible
raster differences from the original, so this is an improvement and wrapper
consistency result, not full pixel parity.

A follow-up tested whether applying the Rim drawing's SVG masks would reduce
the remaining difference. It worsened both sizes, so the change was rejected
and the installed drawing remains unchanged. The check peaked at 83.2 MiB;
all generated images, trial artwork and the one-off harness were removed,
leaving a compact result record of less than 2 KB.

## Latest tutorial coverage and storage — 2026-12-01

Three additional full-loop checks of the earlier aaf3593 pair match the
original exactly across all 34 audio outputs and all 546 ordered MIDI events:
47 RimGroove pattern one, This is Beat Scholar pattern one, and To Linear Or
Not pattern two. Each runs beyond two complete loops at 44.1 kHz, 100 BPM and
512-frame blocks, with factory effects retained. Total coverage in this batch
is 1,614,060 frames. These checks predate the rebuilt-plugin loop-boundary
verification above.

Generated audio, states and logs were deleted immediately after each passing
case: 440.6 MB removed, with 23.6 KB of compact results and reproduction commands
retained. Five superseded GitHub artifacts were also deleted (213.7 MB). The
installed release and one rollback remain available.

Two further installed-release cases, CascaDoron and Doron DC pattern one,
match exactly across all 34 outputs and all 618 ordered MIDI events over
952,560 frames. Their 260.2 MB of generated audio, state and logs were removed
after verification, leaving 15.7 KB of results and reproduction commands.

The ordinary, uninstrumented [validation run](https://github.com/Ajuntanaga/beat-scholar-linux/actions/runs/46652469145)
passes all 17 executed CTest suites, pluginval strictness 10, and standalone
settings/relaunch at 960 and 1280 pixels. The private factory suite skips in CI
because its licensed inputs remain local. Keyboard focus now runs in a fresh
process, separate from synchronous editor fixtures; both groups retain their
assertions and deadlines. This resolves the combined-suite failure without a
production input change. It does not establish which queued callback caused
the earlier stale key state.

Two further local comparisons of that build cover ClockWork pattern one and
Try Swing pattern two. All 34 outputs match exactly over 952,560 frames, as do
all 1,592 ordered MIDI events, with factory effects retained. Their 260.4 MB of
generated payloads were deleted immediately after recording compact results.

Another 81.6 MB of completed local probe executables and screenshots were
removed, followed by 1.24 GB of superseded audio probes and stock REAPER files
copied into eleven completed test sandboxes. Each removed stock file matched
the installed source byte for byte. Test configurations, projects, unique
probes, regression source and compact results remain. Remote artifact storage
is empty after the successful candidate download; diagnostic artifact uploads
stay disabled. Another 1.66 GB of superseded diagnostic audio, scratch disk
images and instrumented runtime captures has been removed. The resolved Swing
reference and candidate output were also removed after the exact comparison.
Downloaded archives are deleted after verification, and only helpers still
needed for remaining comparisons are retained from the packaged test suite.
A further 539.3 MB of obsolete compiled tests and resolved normalization/audio
captures was removed, preserving compact reports and the two still-used helpers.
These four recent cleanup receipts account for 3.43 GB of reclaimed storage.

A subsequent cleanup removed 403 MB across 5,091 completed GUI/MIDI test files
and duplicate stock REAPER resources. The stock resources matched the installed
originals by SHA-256, and active-file checks passed before deletion. Compact
verdicts, regression source, original references and the sole rollback remain.

Unapologetic and Drummer Soundcheck pattern one now also match through two
complete loops each, closing earlier four-second capture limits. All 34 audio
outputs and all 650 ordered MIDI events match exactly over 1,746,360 frames at
44.1 kHz, 100 BPM and 512-frame blocks, with factory effects retained. Generated
audio, states and logs were deleted after each pass: 476.2 MB removed and
15.9 KB of compact results retained. The serial comparison peaked at 633 MiB
of memory with no swap. The harness rejects any case requiring more than
512 MiB of generated audio, so larger cases need a smaller bounded capture.

Nine more full-loop comparisons now pass on the installed release: GR8 Init
Preset, Gravitational, Astro Laid-Back, 744 Funky Break, SikBit, Perform Trap HH,
Janky Junk, Bouncy Castle and Jungle Polyrhythm, each on its first pattern.
All 34 outputs match sample for sample across 7,461,720 frames, with all 3,228
ordered MIDI events exact at 44.1 kHz, 100 BPM and 512-frame blocks. Factory
effects remain enabled as saved. No production change was needed.

Each case was cleaned before the next began. The three batches generated and
deleted 2.04 GB in total, leaving only 71.0 KB in 42 compact result/command
files and no WAVs. This was cumulative output, never an accumulated suite;
the per-case generated-audio cap remains 512 MiB. The largest batch peaked at
about 1 GiB of memory, with no swap. Seven older passing full-loop reports were
also reconciled into the index without rerunning their comparisons.

Completed test payloads are disposable: keep a compact result and reproduction
command, then remove generated audio, screenshots, copied runtimes and download
archives. Retain unresolved comparison inputs only until the comparison is
settled, and retain one installed-release rollback. Test source stays in Git.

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

Earlier validation: both candidate formats rebuilt after the audio restart repair. All 16 local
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
checks above identify earlier installed pairs; the current pair is recorded at
the top of this document.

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

A historical evidence index, supplemented by the retained compact results,
recognizes full-loop, sample-exact audio reports for 243 of 244 factory patterns
(99.59%). The other pattern, Bonzo 9, has a complete 476,280-frame comparison
with 228 exact MIDI events and a maximum audio residual of 1.84e-10; it is
excluded from the strict zero-difference count. This percentage describes
recorded coverage across development checkpoints, not current-build
certification or overall project completion. The frozen index remains usable
after successful test payloads are deleted. Private factory assets and
original captures are not distributed in this repository.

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
