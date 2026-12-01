# Reference notes

The main behavior reference is the
[Beat Scholar manual](https://downloads.modalics.com/BeatScholar/Beat%20Scholar%20Manual.pdf).
The [official product page](https://www.modalics.com/beatscholar) provides an
overview and visuals. The
[1.2.6 release notes](https://www.modalics.com/post/beat-scholar-version-1-2-6)
describe fixes and additions such as effect bypass automation, MIDI-export
corrections, and finer pattern-switch quantization.

The sources sometimes describe different versions. For example, the manual
describes up to 45 slices while some product copy says 42. The implementation
keeps the manual's 45-slice limit. A screenshot from a later version can also
show options absent from the earlier manual.

Community reports and video demonstrations are useful for finding things to
check. A feature request or a proposed future feature is not evidence that a
released version implements it. When references disagree, record the version
and the observed behavior before changing the plug-in.

This repository links to the references rather than redistributing the manual,
official images, commercial presets, or original audio. JUCE is fetched from
[its upstream repository](https://github.com/juce-framework/JUCE) and retains its
own licensing terms.

The agreed reconstruction scope omits activation, trial enforcement, license
entry/status, vendor update checks, and account/device deactivation. These
omissions are intentional differences from the original. Third-party license
notices for the Linux build remain included; they are separate from product
activation and licensing services.

## SoundForMore Getting Started walkthrough

[Modalics Beat Scholar - Demo / Tutorial 1: Getting Started](https://www.youtube.com/watch?v=qOY2oMsUEMs)
shows the iPad AUv3 version in Logic Pro. The context menu at 8:35 supplies a
useful shared-workflow reference: Copy, Paste, Clear, Fill, Mirror, Shift Right,
Shift Left and grouped subdivisions. Desktop keeps the manual's 45-slice limit;
the video shows 42. Its touch-only toolbar and host chrome are platform-specific.
Current validation and remaining limitations are recorded in [STATUS.md](STATUS.md).

## Randomizer behavior in desktop 1.6.2

The manual (page 22) describes 100% Trigger Chance as triggering all slices.
Desktop 1.6.2 applies Spacing after a generated hit even at 100% Chance.
Above 50% Spacing, the next eligible slice's probability is
`Chance * 2 * (1 - Spacing)`. At 100% for both controls, hits and misses
alternate, starting with a hit when the previous decision is false.
The Linux implementation follows this behavior.

Repeated three-slice actions with both controls at 100% produced
`010 -> 101 -> 010`, with other modules disabled. Trigger history persists
between actions, including selecting Init and then restoring the previous
randomizer preset. The implementation shares transient history between lane
and beat actions; it is neither serialized nor included in undo snapshots.

With slicing disabled and Drum Selection empty, existing assignments remain
unchanged. Disabled Velocity similarly preserves existing slice velocity.
With other modules disabled, increasing subdivision from three to four retains
`101` and appends a silent slice, producing `1010`. These observations are
covered by distinguishing regression tests. They do not establish every
combination of newly created slices and enabled randomizer modules.

## Bar note-value dragging

Desktop 1.6.2 uses a 250-pixel normalized denominator drag range and retains
fractional movement between gestures. It maps `floor(3 * normalized)` to
`16, 8, 4, 2`. Starting at 4, successive gestures up 12, up 48, down 48,
up 100, down 100 and down 12 pixels produced `4, 4, 4, 2, 8, 8`.
The editor regression reproduces this sequence and checks undo.

Switching patterns resets the fractional position: starting at 4, dragging
up 50 pixels retains 4, switching A -> B -> A and dragging down 25 produces 8.
Adding a bar also resets it: starting at 4/8, dragging up 50 retains 8,
adding a bar retains 8, and dragging down 25 changes the first bar to 16.
Both sequences have regression coverage. Other reconstruction paths are not
established by these observations.

## MIDI display and saved-state compatibility

Desktop 1.6.2 offers direct toggles for `Middle C = C4`, `Note Names`, and
`Use Sharps`. Disabling the first changes MIDI note 60 from C4 to C3;
disabling names displays 60. MIDI Channel offers Any and channels 1–16.
Fresh defaults are C4, note names enabled, and flats.
Recorded display-toggle comparisons leave Undo unavailable; changing these
three preferences therefore does not add an undo step in the Linux editor.

The Linux implementation uses those fresh defaults and explicitly saves the
display preferences. Older native saves that omitted them retain their
historical C3/sharps labels. State tests cover fresh defaults, all four explicit
C3/C4 and flats/sharps combinations, and older omitted-key recall.

## Custom sample dropdown

The manual describes a working dropdown when clicking a custom sample name.
The observed desktop 1.6.2 checks did not open it. The Linux implementation
retains the manual's working dropdown by user decision.

## User Data import and Linux export

Desktop 1.6.2 User Data > Export opens a directory chooser titled
“Save Beat Scholar Data”. Controlled checks left a newly created destination
empty, including a check with a verified saved user preset in the source.
This establishes failure for the tested arrangements, not every arrangement
or a compatible backup format. The user chose an intentional Linux difference:
Export writes a native backup of nested user Presets, Kits and Randomizers,
excludes Factory content, and supports importing that backup into the
corresponding User menu directories.

A controlled direct-file import succeeded: selecting a folder containing
`Presets/IMPORTPROBE2714.JSON` copied the file into the destination `Presets`
root with an identical SHA-256. The two existing user files were unchanged.
The imported file did not appear in the User submenu during the check. This
does not establish nested-folder copying or menu visibility after restart. The failed export does not imply failed import.

The Linux main menu now exposes User Data > Import with the captured chooser
title. It copies direct files by basename into the Presets, Kits and Step
Randomizer roots and skips directories, following the observed preset result
and the original import implementation. Existing same-name files are replaced. A separate live original collision check
on November 27 used a disposable lowercase `.json` file: the destination contained
`OLD2720` before import and `NEW2720` afterward, matching the source. The chooser
returned to the editor without a confirmation prompt. This confirms silent
overwrite and copying of the tested lowercase extension; it does not establish
validation of preset contents.
The imported category roots are deliberately separate from the Linux menu's
`User/Presets`, `User/Kits` and `User/Randomizers` folders. Imported files therefore
remain absent from those menus, matching the captured original preset quirk;
visibility for imported kits and randomizers has not been captured.
`Step Randomizer` is the original data category name, not a spelling variant of
the Linux menu's `Randomizers` folder. The original post-import file listing
retained `Step Randomizer/User/historyprobe.json`; the live import exercised only
`Presets`, while the three-category import mapping comes from implementation evidence.
The Linux status message reports copied files, failures and skipped folders;
that feedback is an intentional addition. Native export implements the chosen
Linux backup behavior; compatibility with an original export format is not claimed.

## MIDI display on factory preset loads

Desktop 1.6.2 retains Use Sharps, Middle C = C3, and numeric note display
when advancing from Init to a factory preset. Legacy preset loading preserves
these application choices in the Linux build. Native preset and host-state
recall continue restoring their explicitly saved display settings.

Dark Mode retention: a controlled original-plugin check confirmed that enabling Dark Mode and navigating from Aint Reznor to Unapologetic preserves the theme. Legacy preset loading preserves this application preference alongside MIDI display choices. Native state recall retains its existing behavior.

Open Source Libs: the original main, kit and randomizer preset menus expose the license action. The main menu opens a separate 600 x 400 Open Source Licenses window with 36-pixel dependency rows. Clicking its JUCE License action launches the external browser while leaving the table open. This was observed offline; the destination URL and successful page loading were not established. The Linux build follows that dispatch behavior using the JUCE 8 licence URL in its bundled notice. If dispatch fails, it opens the bundled text. Its own chowdsp_fft and Montserrat notices remain embedded for offline reading; original link behavior for those dependencies is unmeasured.

### Preset and kit file dialogs
Original main and kit dialogs both use `Load Preset` and `Save Preset`, with an empty filename and a JSON filter. The candidate now matches the titles and empty save filename; its explicit native `.bslpreset`/`.bslkit` save formats remain, and load supports both JSON and native files. Main load starts in the user preset directory, corresponding to the original writable preset location. Cross-platform native dialog decoration is platform-owned.

### Enable switches during factory preset navigation
Desktop 1.6.2 retains Sequencer, Sampler, AUX and Master Enable choices across factory preset arrows. With all four disabled, the next preset leaves all four unchecked. Disabling AUX dims its controls. Legacy preset loading now preserves these application switches; native project/host recall still restores saved state.

Module Enable undo: on the original, enabling Sequencer, Sampler, AUX or Master after Init and pressing Undo once restores the preceding main preset. The toggle itself does not add a musical undo step; the restored snapshot includes its saved Enable state. The candidate follows that behavior for all four switches.

MIDI Channel undo: after selecting Init and changing the original to channel 5, one Undo restores the preceding main preset. The channel choice adds no separate musical undo step. The candidate matches this behavior; its real-menu regression exercises Any and all 16 channels. A subsequent controlled check confirmed that Undo restores the preceding preset's MIDI Channel (channel 1 after selecting channel 5 on Init); see the snapshot-retention finding below.

Dark Mode history: original Undo and Redo restore musical presets while retaining the current theme. A controlled Redo check changed the theme after Undo, then restored Init with the newly selected theme intact. The checked Dark Mode setting is the black theme; unchecked is the blue theme. Theme changes create no musical undo step and do not clear Redo. The candidate preserves the current theme through both operations.

Dark Mode appearance: the original 1.6.2 Init capture at a 960×540 client size uses a #050505 background, #232323 toolbar, #0F0F0F lane canvas and #6F6F6F empty-beat outlines. The toolbar is 40 pixels tall. Lane controls use a #0E0E0E fill, #4D4D4D border and #8C8C8C text; the selected pattern card uses a #1E1E1E fill and thin #ADB1CB outline. The candidate follows those measured colors and keeps dark lane separators free of the brighter horizontal cell border. These changes apply only to the dark theme. Edge rasterization, glyphs and fractional separator coverage still differ; this is a measured palette correction, not a claim of complete visual parity.

Dark lower controls: the same original capture uses radial knob shading from #191919 at the centre to #232323 at the edge. Percentage-dial interiors are #0F0F0F with #6E6E6E rings. Sample-selector bodies and arrow cells share #191919. Pad shading runs radially from #0F0F0F to #191919, and inactive frames blend into the outer color. Lower-module bodies use #0F0F0F with #050505 gaps rather than bright outlines. The candidate follows these measured colors and fills. The selected-card solid edge now matches, but the original's fractional border coverage still differs from the candidate integer bounds; the full-card crop error did not improve. Different preset colors and control values were excluded from theme conclusions.

### MIDI display choices and musical history

Controlled original checks show Middle C, Note Names and Use Sharps remain at their current settings through musical Undo and Redo. For the Redo check, all three choices were changed after Undo restored Riffage; one Redo restored Init while retaining C4, Note Names and flats, together with the newly enabled black theme. The Linux history preserves these display preferences while restoring musical content, matching both observed operations.

MIDI Channel is part of musical history: in the original, selecting channel 5 after Init and undoing Init restored the prior preset and channel 1. Candidate snapshot restoration already matches; the preference-preservation exception applies to display choices and theme, not MIDI Channel.

Default editor size and F2 reset use a 960×540 client area, matching the controlled original reset capture and its fixed sizing method. The standalone's JUCE frame adds 8 pixels horizontally and 34 vertically in the isolated Linux check. A settled screenshot confirms the full interface remains visible after resetting from a larger window.

The original 1.6.2 standalone permits resizing down to a 480x270 client area (controlled corner-drag capture, 2026-11-27). The Linux editor now permits that same minimum, retaining its measured 960x540 default and F2 reset. The isolated standalone minimum-size capture shows the full interface; the standalone regression suite and rebuilt VST3 smoke check passed. Maximum-size behavior was subsequently traced: a zero maximum pair leaves JUCE’s default maximum of 1,073,741,823 pixels per axis intact, while the minimum is applied separately. The candidate now retains those default maximum limits. Its isolated editor regression exercises resize constraints and rendered geometry through 2560×1440; the large-window screenshot was inspected and the full editor suite passed. Both candidate formats rebuilt, and the actual VST3 smoke check passed.

Rotary indicator endpoints: retained original 1.6.2 Init captures show minimum Attack/HPF/Drive near 240 degrees clockwise from top and maximum Cutoff near 120 degrees. Shared controls now use a continuous 240-to-480-degree sweep rather than JUCE's 216-to-504-degree default. This concerns indicator geometry only; parameter ranges and audio values are unchanged.

Room convolution: controlled original comparisons establish power-of-two internal block rounding, four-times-block FFT size through block 128 and twice-block FFT size above it, with partitions spanning FFT size minus block size. Matching the FFT implementation and tail-before-head accumulation reproduces saved stereo room output exactly at 48 kHz/64 frames. Normalization is unchanged. The candidate retains a minimum internal block of eight (32-point FFT): the original configured a four-point FFT for a one-frame host block and subsequently crashed in the isolated probe. This is a deliberate stability exception, not claimed tiny-block parity. Full-preset residuals remain below 2.39e-7 in the three measured cases; this does not establish parity for every preset, rate, or effect.

Plate convolution: a controlled 24,000-frame original input/output capture also matches the uniform FFT implementation exactly in both channels, while the previous nonuniform implementation differs by up to 8.74e-10. The integrated plate replacement reproduces that exact result. The debugger reported a thread-cleanup error after capture; the completed 34-channel audio recording matches the saved non-debug baseline bit-for-bit, independently validating the captured run.

Distortion threshold conversion preserves float intermediates: decibels = (1 - Drive) * 60 - 60, then threshold = pow(10, decibels * 0.05). Algebraically simplifying the exponent changes rounding at Drive 49%. The preserved order matches the captured pre-convolution output and the complete 16 Stairs to Heaven preset in the bounded 48 kHz/64-frame comparison.

Pad Drive conversion preserves the float decibel exponent and normalized setter/getter round trip. It shares the measured power approximation and logarithm/exponential rounding between the audio engine and host parameter range. A bounded sweep of 2,401 hundredth-dB inputs from 0 through 24 dB now matches every captured reference amount; the previous conversion differed at eight inputs. Regression tests pin those eight amounts and parameter recall. Four complete Audience comparisons, at its factory setting and at 4.08, 19.74 and 21.96 dB, each match 476,280 frames across 34 outputs and all 28 MIDI events at 44.1 kHz, 512-frame blocks and 100 BPM with factory effects retained. This establishes the measured grid and audio cases, not all possible automation values or host configurations.

Pad pan precision: a controlled multichannel Jail comparison isolated a left-channel difference at normalized pan 0.88. Centering that pad removed the difference. Rounding double cosine to float for the left equal-power gain then matched all 873,180 frames across 34 channels and all 276 MIDI events at 44.1 kHz, 512-frame blocks, and 100 BPM with the factory processing retained. This establishes the measured pan case, not universal floating-point parity.

### Pad processing across MIDI subdivisions

A controlled Timely Pitch comparison showed that replacing the last voice on a pad resets its compressor for the complete host block, including the samples before that MIDI event. Voice rendering retains event subdivision timing; the mixed pad signal passes through pan, compression, gain and sends after all subdivisions have rendered. With this ordering, the isolated Linux VST3 capture matches the original exactly across 476,280 frames and 34 output channels at 44.1 kHz, 512-frame blocks and 100 BPM; all 1,112 MIDI events also match. This result covers that preset and configuration, rather than the entire factory library.

The whole-block pad-processing repair also retains sample-exact output in the recorded Bonzo (476,280 frames, 34 channels) and Fast Devil (873,180 frames, 34 channels) comparisons. Their 228 and 242 output MIDI events respectively match the originals exactly. These checks cover those captured configurations, not the entire preset library.

### Pattern switches immediately after a loop

Controlled Fresh Cakes and This DJ Sucks comparisons distinguish two note-release orders. The original compares the preceding monotonic playback run's start phase with the incoming run's start phase. A rewind releases held notes before incoming hits; otherwise lane/pitch ownership carries over, matching retriggers release inline, and unmatched held notes release after new hits. Merely crossing a loop boundary in the preceding callback is insufficient: the first post-loop sample can have an exact zero phase, a tiny positive remainder, or a positive sample offset. Only the exact-zero case avoids a rewind when the next pattern starts at zero. Preserving host timeline arithmetic reproduces the first- and second-loop differences in both presets. Moving the loop one callback earlier or doubling the outgoing pattern length also restores release-first order.

The candidate now follows these captured cases. Five comparisons at 44.1 kHz, 512-frame blocks and 100 BPM match all 1,530 MIDI events and 4,319,800 audio frames across 34 outputs: This DJ Sucks (472 events), Fresh Cakes (411), Kit Kick (374), This DJ Sucks after its first outgoing loop (149), and Fresh Cakes after its second (124). Factory effects remain enabled. Sixteen scheduler cases cover the four captured run-start phases, two held-note lanes, and both normal and one-event output buffers; twelve assertions fail with the previous loop-crossing heuristic. These results establish the captured switch configurations, not every possible host timing.

Two additional live-switch comparisons at 48 kHz, 256-frame blocks and 137 BPM match exactly: Fresh Cakes (300 MIDI events) and This DJ Sucks (366). Each contains 636,613 frames across 34 outputs with factory processing retained. These extend the run-start repair checks to nonintegral samples per quarter; no further production change was needed.

### Legacy slice timing in non-quarter-note beats

Legacy `Time.start` values are normalized fractions of their source beat, even when the beat lasts two quarters or half a quarter. Dividing them by the saved duration discarded nonzero timing hints and changed seven-way subdivision rounding. The importer now preserves the stored fractions directly. Synthetic half-, quarter- and eighth-note fixtures distinguish the repair: twelve assertions fail with the previous importer and pass with the corrected one.

In the captured The 5 Steps / Step 4 comparison, this fixes five note-ons that were one sample late. The repaired capture matches all 208 MIDI events and 476,280 audio frames across 34 outputs. Step 3 and This DJ Sucks / Go Home also retain their exact 176- and 44-event matches and sample-exact audio. All three checks use 44.1 kHz, 512-frame blocks and 100 BPM with factory processing retained.

### New MIDI requests within a quantization-boundary callback

Controlled Djenterator comparisons distinguish newly arriving requests from requests queued in earlier callbacks. During playback, a new request arriving in the callback containing its quantization boundary takes effect at its MIDI sample offset. Requests already queued for that boundary retain callback-start activation. Initial timeline selection also retains sample-zero activation. The candidate previously moved every quantized request to callback start, making the captured Djenterator switch 240 samples early.

The scheduler now preserves the receiving callback's MIDI offset and clears it only if the request remains queued. Eight regression cases cover four offsets around the boundary, both with and without an older pending request. Six actual-host comparisons match all 1,605 MIDI events and 5,487,800 audio frames across 34 outputs: the complete Djenterator switch, three neighboring arrival controls, startup, and the earlier Fresh Cakes queued switch. Five cases use 44.1 kHz, 512-frame blocks and 100 BPM; startup uses 48 kHz, 1,024-frame blocks and 140 BPM. Factory processing remains enabled. These results cover the captured configurations.

### Maracas and Snare 2 contours

Original 1.6.2 captures at 960 and 1280 pixels show a curved gap across each large maraca head and a narrower outer strike arc for Snare 2. The candidate follows those contours while preserving the small kit symbols. Fixed crops improve at both sizes; corresponding standalone and VST3 editor crops match. Remaining contour and antialiasing differences prevent a claim of exact visual parity.

The same captures show a narrower lower palm on the large Clap symbol and a smaller, slightly higher Triangle beater. Those contours are corrected independently of the compact kit drawings. Both sizes improve in fixed-crop comparison, with matching standalone and VST3 editor crops. A further correction rounds the large Triangle’s lower-left bend without moving its upper vertex or suspension ring; both saved-reference comparisons improve. Fine antialiasing and contour differences remain.

### Lane-control column

Original 1.6.2 captures at 960 and 1280 pixels show an unframed lane-control
column, with its margins and row separators sharing the grid-band shading.
The candidate now follows that background and width while preserving the
existing control positions and hit targets. Fixed-crop RGB mean absolute error
decreased from 7.01 to 2.00 at 960 pixels and from 8.24 to 3.10 at 1280 pixels.
Both wrapper modes render the corrected region identically, and pixels outside
the column are unchanged. These measurements cover the captured default layout;
they do not establish whole-interface pixel identity.

The tall Solo/Mute/remove/add frames measure 20 pixels wide at 960 and 27 at
1280. Their design width now scales accordingly, correcting a one-pixel
shortfall at 1280 while leaving the 960 rendering unchanged. Drawing and hit
bounds use the same rectangles. Both wrapper crops agree; the 1280 control-crop
mean absolute error decreased from 7.29 to 6.36. Fractional edge coverage and
label rasterization still differ, so neither a uniform border recolor nor a
blanket font-width adjustment is justified by these captures.


### Bar time-signature header and toolbar velocity

The captured original headers use a regular-weight numeral, a closer gap around
the separator and a two-pixel separator stem. The correction follows those
measurements at 960 and 1280 pixels without changing hit targets. Header-crop
RGB mean absolute error decreases from 9.87 to 2.87 at 960 and from 8.72 to
2.54 at 1280; both wrapper modes produce the same crop. The separator interior
matches exactly, while fractional endpoints differ by at most two channel
levels. Numeral rasterization differences remain. These are local comparisons,
not whole-interface pixel parity.

The manual's default-velocity pointer gesture is also exercised through real
mouse-down, successive drag positions and mouse-up. In standalone and VST3
wrapper modes at both sizes, the displayed MIDI value updates the model and
one Undo restores the entire gesture.

### Selected-drum Solo and Mute

The Sounds Module on manual page 16 assigns Solo/Mute to the selected drum.
A two-pad synthetic-audio test now clicks the real controls in standalone and
VST3 wrapper modes at 960 and 1280 pixels. Solo suppresses the other pad; Mute
suppresses only the selected pad; toggling either off restores output. Switching
the selected drum refreshes both indicators without changing the other drum's
settings. The four configurations pass, and the saved Solo/Mute states were
visually inspected. This verifies candidate behavior against the documented
requirement; it is not an original-plugin audio comparison.

### Pattern sidebar actions and fractional edges

Paired original light/dark Init captures show grey dark-theme action frames, overlapping filled Copy pages and a horizontal Remove mark. The light theme retains its X. The short-list add tile measures 64 design pixels high at both captured sizes, with a muted cross and frame. The candidate previously used 62 pixels in Patterns and a brighter generic plus. Six dark action crops and both add-tile theme crops improve after the correction.

The selected Pattern card at 960 pixels preserves fractional edges from its design rectangle rather than rounding the rectangle before painting. Keeping fractional fill/frame bounds reduces the full-card RGB mean absolute error from 19.5313 to 18.7054 in light mode and from 8.3778 to 7.5392 in dark mode. The 1280-pixel image is unchanged by that adjustment. Card hit targets, child controls and labels retain their previous bounds. These are fixed local crop comparisons; remaining glyph and edge differences are visible.

### Light sidebar action controls

Controlled original light-theme Pattern-card captures at 960 and 1280 pixels show compact white frames, smaller plus/remove marks, and two filled overlapping Copy pages. Matching the measured footprint reduces fixed-crop RGB mean absolute error for all six size/control cases. At 1280 pixels, add falls from 30.9324 to 2.8537, remove from 43.2170 to 19.7769 and copy from 54.6637 to 14.9658. The fractional drawing dimensions are inferred from these captures, not an assertion about the original implementation. Remaining rasterization differences are visible.

The control hit targets are unchanged. Dark rendering remained pixel-identical in this action-control correction. Direct Bars coverage was added separately below.

### Bars cards in both themes

Fresh original 1.6.2 captures at 960 pixels distinguish Bars from Patterns: the
card displays its time signature and has no outer selection frame. Its dark
fill is RGB 30/30/30, with fractional right, top and bottom coverage. The
candidate now follows these measurements and the narrower, taller meter
separator. Input bounds and card actions are unchanged.

Fixed-crop RGB mean absolute error changes from 5.6300 to 4.7148
for the light card and 16.3842 to 2.4775 for the dark card. The meter
changes from 4.8524 to 2.8964 in light mode and
11.8524 to 3.5504 in dark mode. These are local crop measurements;
remaining icon and numeral rasterization differs from the original.

The original retains one bar when its Remove action is clicked. Add then Copy
creates two then three bars, and Remove returns to two. The candidate's existing
behavior agrees. All eight Patterns screenshots are unchanged by the Bars-only
paint correction. Shared candidate rendering agrees between standalone and
VST3 wrappers at 960 and 1280 pixels, excluding host-specific controls. No
1280-pixel original was captured in this check.

### Bars numeral weight and canvas side edges

The same original 960-pixel Init captures show a regular-weight Bars numeral
and continuous side edges through each lane body. The candidate now uses
Montserrat Regular at 21 design pixels for this meter alone. It is bundled
under the existing OFL notice; the pinned upstream revision and file hash are
recorded in assets/fonts/provenance.json. Other labels retain their fonts.
Numeral-region RGB mean absolute error decreases from 4.7651 to 1.7931
in light mode and 5.5902 to 2.3208 in dark mode. Remaining differences
include glyph rasterization, so this is an improvement rather than identity.

Cell backgrounds previously covered the canvas side frame. Painting the
side edges after cells and before horizontal lane bands restores the original
lane-body pixels: RGB 48/48/85 in light mode and 49/49/49 in dark mode.
The measured edge columns match exactly at 960 pixels. Shared candidate
rendering agrees in Bars and Patterns, both themes and both 960/1280 sizes;
the larger size is a wrapper-consistency check, not an original comparison.
Control hit targets and behavior are unchanged.

### Light toolbar background height

Original light and dark Init captures at 960 pixels both put the toolbar
background at y=6 through y=45. The light candidate previously stopped at y=39;
using the same 160/3-design-pixel height as dark mode corrects this six-pixel gap.
The blank x=150 scan now matches the original exactly. Control geometry and
callbacks are unchanged. Isolated Bars and Patterns captures cover both wrapper
modes at 960 and 1280 pixels; dark screenshots are unchanged and light changes
are confined to the extended background strip. A subsequent correction restores
the lower band and prevents the lane and arrangement backgrounds from overwriting
the last toolbar row. That row and the dark band now match the original exactly
at 960 pixels. The light band uses the existing canvas shading and differs by at
most one RGB level per channel. Text rasterization remains different.

### Toolbar Swing label placement

Saved original light/dark Bars captures at 960 pixels place the Swing label one pixel left of the previous candidate. The horizontal-only correction reduces fixed-crop RGB error by about 35% in both themes while retaining the baseline. Moving the baseline up is a worse match; no such change is retained. Init already has matching ink bounds; BPM and velocity differences do not establish a shared placement correction. The original and candidate subdivision numerals differ in these states and cannot be compared as identical text. Both candidate formats were rebuilt and captured in Bars/Patterns at 960 and 1280 pixels; only Swing-label pixels change, and shared wrapper rendering agrees. Font rasterization remains different.

### Lower-module title color

The selected-drum and Master titles now use the measured original pale blue (RGB 215, 219, 246) in both themes. Their fonts, geometry and disabled-state styling are unchanged. Both candidate formats rebuilt. All 64 title comparisons across sixteen drums and two sizes improve, all 64 corresponding wrapper title crops agree, and all eight Bars theme/size/wrapper captures change only within the title regions. The light/dark core color matches the saved original at 960 pixels; the instrument comparison also uses original 1280-pixel captures. Targeted screenshots passed and were visually inspected. Prior broad-suite results predate this drawing-only correction; residual font shapes and edges remain different.


### Toolbar wordmark

Saved original captures show white lettering over a grey wireframe mesh. The optional locally supplied SVG retains its canvas margins and is placed at (11.5, 10, 100, 31) in the 960-by-540 editor. Both themes use the artwork's embedded colors. Captures compare the original at 960 pixels in both themes and at 1280 pixels in light mode; both candidate wrapper modes also agree at 1280 in dark mode. Antialiasing differences remain. The vendor artwork is not included in this repository or its binaries; the source-only fallback retains its prior appearance. See [BUILD.md](BUILD.md) for the optional local file and isolated capture hook.


### About-button artwork

Saved original captures place the logo canvas at (868, 17.5) with width 78 and aspect ratio 161:35 in the 960-by-540 editor. The same placement fits light and dark 960-pixel captures and the light 1280-pixel capture. The optional local SVG preserves that canvas and its embedded colors. Cached loading, invalid-file fallback and unchanged source-only rendering are covered in both candidate wrappers. Residual edge rasterization remains; no whole-interface equivalence is claimed. See [BUILD.md](BUILD.md) for the local file and isolated capture variable.


## MONO disc rendering

Controlled original screenshots show larger, more closely overlapping discs than the previous candidate drawing. The active blue shape is a crescent around an intersecting lens rather than a complete disc painted over the rear disc. The candidate now preserves the fractional artwork canvas independently of its rounded hit target. This improves the measured disc regions in all three available state/size comparisons. The original inactive-artwork dimensions alone did not improve both screenshot sizes, so that variant was not retained. Exact frame, text and inactive-edge parity remains open.


## Selected Crash 2 stand

Controlled original screenshots show the same thin stand intensity at 960 and 1280 pixels. The former proportional stroke became too bright at the larger size. A 0.6-pixel minimum-width stroke improves both measured glyph crops while retaining the drawing's length and placement. This is an observed rendering correction for those sizes, not a recovered scaling rule or a claim of exact glyph parity. A separate RIM stroke-only reduction regressed the smaller screenshot comparison and was not retained.

## Compact tom artwork

The optional local tom artwork now supplies both the selected-sample panel and
the three compact tom tiles from a single cache. It improves all six measured
light-theme tile crops at 960 and 1280 pixels; residual rasterization and
selection-frame differences remain. Missing or invalid artwork keeps the
source-only drawing. Synthetic fixtures cover cached rendering, glow beneath
the artwork and dimming in MIDI-map mode in both wrapper modes at both sizes.
See [BUILD.md](BUILD.md) for the local files and isolated capture hook. These
files are not bundled with the source or binaries.

A separate two-design-pixel reduction of the factory sample selectors worsened
three of four reference crops and was reverted. Their widths remain unchanged.


## Selected drum-pad frame

Controlled original captures use #D7DBF6 for the light selected frame and #D9DBE6 in dark mode. The light frame occupies a pixel-snapped 48-by-54 design-pixel rectangle; it is inset independently of the existing click target. At the measured sizes, the light stroke scales with the editor while the captured 960-pixel dark stroke is two physical pixels. The candidate uses these measured colors and bounds. Fixed border-region comparisons improve for all sixteen light-theme selections at both sizes and for the available dark Kick reference at 960 pixels. Standalone and VST3 wrapper rendering agrees at both sizes. Dark scaling beyond that original capture and residual edge coverage remain unproven; click targets and playback glow are unchanged.


## Master fader thumb

Controlled original captures use #D7DBF6 for the solid thumb interior in both themes. At 960 pixels wide, visibly confirmed −100.00, 0.00 and +6.00 dB states establish about 65 pixels of travel. The candidate previously travelled 70 pixels; its unity thumb was 2.5 pixels too high. Captures at 1280 pixels, including a pointer-clear +6.00 dB endpoint, support scaling a 22-by-7-pixel thumb and 65-pixel travel from the 960-by-540 design. Painting now uses those floating design coordinates instead of rounded component bounds, which had added a pixel to the larger thumb. Gain mapping, gesture bounds and host automation values are unchanged.

At 960 pixels, both original and candidate solid interiors occupy x=918..939, y=471..476 at unity and y=457..463 at maximum. At minimum, both now have solid rows 522..527 and a partially covered row 528. At 1280 pixels, all three solid bounds match: x=1224..1252, with rows 628..635 at unity, 696..704 at minimum and 610..617 at maximum. The minimum thumb no longer paints an extra partial row 705. This endpoint uses a 6.75-design-pixel height; other positions keep 7 pixels. The regression fixture checks all three controlled values within a one-pixel edge and half-pixel centre tolerance, plus the exact last solid row and partial/clear lower-edge classification at minimum. Both candidate wrappers agree. Typed -100 dB and dragging fully down give the same original minimum position and displayed value. The 960-pixel partial row still differs in coverage (about 0.876 original versus 0.750 candidate, estimated after background normalization), so this does not establish pixel identity. The endpoint correction leaves unity and maximum screenshots unchanged.


## Master gain and effect preparation

Fresh Master output gain fades in over 100 ms. Ordinary reset preserves an
in-progress Master gain ramp; preparation at a new sample rate settles its
previous target. Later gain changes still use the normal 100-ms ramp.

Preparation also settles the Master compressor's amount and makeup targets
independently, and settles the three effect-return targets. Recomputing makeup
from the final amount loses the intermediate state after a short warmup.
Controlled 48-to-44.1 kHz original-plugin comparisons distinguish this case:
64-frame and 512-frame warmups produce different initial makeup gains. The
candidate now matches every rendered sample in both compressor-only cases
and in the isolated Room-return case. Ordinary reset still restarts those
compressor and return ramps.

The distortion input gain also settles after preparation and the new-rate
response reload. Fresh preparation and ordinary reset retain their startup
ramp. The isolated distortion and combined-effects replays now match the
original sample for sample, and a fresh combined-effects control stays exact.
These seven cases each cover 476280 frames at 44.1 kHz and 114 matching MIDI
events. They establish the captured Factory Meltdown startup and rate-change
behavior, not every preset, active individual pad output, or physical device
reconnection; the original individual pad buses are silent in these captures.

## Master and Pad Level numeric entry

The original Master double-click editor displays decibels, including 0.00 dB at unity and -100.00 dB at minimum. The candidate previously interpreted these numbers as linear gain, so entering 0 or -6 muted Master. It now displays dB and converts accepted input to linear gain. Bare numbers and the displayed dB suffix are accepted; invalid input keeps the previous value. The existing slider range and host parameter remain linear internally. This repair does not change the remaining fader raster differences.

Controlled original Pad Level checks separately confirm 0.00 dB at unity,
-6.00 dB after entering -6, 6.00 dB at maximum and -100.00 dB at minimum.
The candidate had the same linear-entry error here. Pad Level now uses the
same decibel display and conversion, while saved gain, host mapping and audio
processing retain their existing linear values. Switching to Randomizer clears
the conversion on its reused control; returning to sound restores it.

At 1280 pixels, the captured Pad Level popup occupies client rectangle
[987, 530, 1066, 570) above its label, with centred text. The candidate uses
that geometry. A controlled 960-pixel capture places the visible popup at
x=740..799, y=397..426, including its antialiased edges. The design rectangle
scales to (740.25, 397.5, 59.25, 30). The candidate now preserves those fractional
coordinates instead of snapping the popup to (740, 398, 59, 30). The editor
tests check the transformed rectangle and reset the transform when reusing the
entry for another control. Border coverage still differs from the original.
The original dark popup interior is #0f0f0f. The candidate now
uses that panel colour for dark Pad Level entry, leaving other numeric controls
and the light theme unchanged. Its selected-text background also matches the
original #234a59 once the underlying fill is corrected. The captured dark Pad Level caret is white, so this entry uses a white caret; other entries retain their inherited caret colour. At 1280 pixels the original has a one-pixel white core plus an antialiased fringe, while the candidate retains a two-pixel core. That raster difference remains open. Captures must use a focused desktop peer:
JUCE changes the outline and selection opacity when the editor is unfocused.
The original caret's core and fringes together cover about two pixels; the
one-pixel solid core alone does not justify changing caret width.

The candidate Pad Level entry now uses embedded Montserrat SemiBold with a
14-pixel font height. Focused comparisons of 0, -6, +6 and -100 dB all improve
over the previous platform-default font, whose rendered output was Liberation
Sans on the measured Linux host. The shared editor restores its existing
default font for other controls. The original typeface and size remain
unidentified. Text and edge rasterization still differ; no pixel-exact popup
claim is made.


## Sidebar Copy page alignment

Original light-theme Patterns captures at 960 and 1280 pixels show rounded,
overlapping pages higher inside the Copy frame. The original 960-pixel Bars
capture aligns Copy with Patterns despite the taller Bars card. The shared
editor follows those page bounds and preserves fractional placement. Dark-mode
drawing and hit targets are unchanged. Three fixed Copy crops improve in mean
RGB error; all eight corresponding wrapper-mode comparisons agree. Remaining
edge rasterization differences prevent a pixel-identity claim. No original
1280-pixel Bars capture was included in this comparison.
