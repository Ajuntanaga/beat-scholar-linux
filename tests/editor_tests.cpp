#include "plugin/PluginEditor.h"
#include "plugin/StateCodec.h"
#include "plugin/DataPaths.h"
#include "native_dense_timing.h"
#include <juce_cryptography/juce_cryptography.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_graphics/juce_graphics.h>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <map>
#include <tuple>

#if JUCE_LINUX
// Defined only in the disposable diagnostic JUCE checkout. Ordinary builds
// have no hook and no event-path instrumentation.
namespace juce { String bslX11FailureSnapshot() __attribute__((weak)); }
#endif

// Observe publication and provide deterministic convolution fixtures without factory IRs.
struct BeatScholarLinuxProcessorTestAccess
{
    static void setPadGlowRms(BeatScholarLinuxProcessor& processor, std::size_t pad, float rms)
    {
        processor.padGlowRms_[pad].store(rms, std::memory_order_relaxed);
    }
    static bool currentProjectIsPublished(BeatScholarLinuxProcessor& processor)
    {
        const std::lock_guard lock(processor.statePublishMutex_);
        return processor.lastPublishedEditorRevision_ == processor.projectEditor().revision()
            && processor.lastPublishedExplicitRevision_
                == processor.explicitRevision_.load(std::memory_order_relaxed);
    }

    static std::int64_t fallbackSamplePosition(BeatScholarLinuxProcessor& processor)
    {
        return processor.fallbackSamplePosition_.load();
    }

    static double fallbackQuarterNotePosition(BeatScholarLinuxProcessor& processor)
    {
        return processor.fallbackQuarterNotePosition_;
    }

    static const juce::MidiBuffer& stagedMidi(BeatScholarLinuxProcessor& processor)
    {
        return processor.incomingMidi_;
    }

    static void prepareDistortion(BeatScholarLinuxProcessor& processor)
    {
        processor.audioEngine_.setDistortionResponse({ std::vector<float>{1.0f}, std::vector<float>{1.0f} });
    }

    static void prepareAmbience(BeatScholarLinuxProcessor& processor)
    {
        juce::AudioBuffer<float> room(2, 4097), plate(2, 8193);
        room.clear();
        plate.clear();
        for (int channel = 0; channel < 2; ++channel)
        {
            room.setSample(channel, 4096, 1.0f);
            plate.setSample(channel, 8192, 1.0f);
        }
        processor.ambience_.prepare(std::move(room), std::move(plate), 48000, 48000, 64);
    }
};

struct BeatScholarLinuxEditorTestAccess
{
    static bool hasPrivateWordmark(const BeatScholarLinuxEditor& editor)
    {
        return editor.privateWordmark_ != nullptr;
    }

    static bool hasPrivateDrumArtwork(const BeatScholarLinuxEditor& editor, std::size_t pad)
    {
        return editor.lookAndFeel_.privateDrumArtwork(pad) != nullptr;
    }

    static bool hasFallbackWordmark(const BeatScholarLinuxEditor& editor)
    {
        return editor.title_.isVisible();
    }

    static juce::DocumentWindow* showLicenses(BeatScholarLinuxEditor& editor)
    {
        editor.showOpenSourceLicenses();
        return editor.licensesWindow_.get();
    }

    static std::vector<juce::Component*> randomizerBody(BeatScholarLinuxEditor& editor, int module)
    {
        if (module == 0) return { &editor.randomClearPads_, &editor.randomAllPads_ };
        if (module == 2) return { &editor.soundControls_[0], &editor.soundControls_[1], &editor.randomFillEmpty_ };
        if (module == 3) return { &editor.soundControls_[2], &editor.soundControls_[3] };
        std::vector<juce::Component*> controls { &editor.randomClearSlices_, &editor.randomAllSlices_,
                                               &editor.randomSlicePrevious_, &editor.randomSliceNext_ };
        for (auto& button : editor.randomSliceButtons_) controls.push_back(&button);
        return controls;
    }

    static void clickSampleArrow(BeatScholarLinuxEditor& editor, int direction)
    {
        auto& button = editor.layerOne_;
        const juce::Point<float> point(direction < 0 ? 2.0f : button.getWidth() - 2.0f,
                                      button.getHeight() * 0.5f);
        const auto now = juce::Time::getCurrentTime();
        const auto event = [&](juce::ModifierKeys modifiers) {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                point, modifiers, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &button, &button,
                now, point, now, 1, false);
        };
        button.mouseDown(event(juce::ModifierKeys::leftButtonModifier));
        button.mouseUp(event({}));
    }
    static bool dragSampleArrowRemainsUnpressed(BeatScholarLinuxEditor& editor, int direction)
    {
        auto& button = editor.layerOne_;
        const juce::Point<float> start(direction < 0 ? 2.0f : button.getWidth() - 2.0f,
                                      button.getHeight() * 0.5f);
        const auto end = button.getLocalBounds().toFloat().getCentre();
        const auto now = juce::Time::getCurrentTime();
        const auto event = [&](juce::Point<float> point, juce::ModifierKeys modifiers) {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                point, modifiers, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &button, &button,
                now, start, now, 1, point != start);
        };
        // JUCE focusGained may mark the button down before mouseDown arrives.
        button.setState(juce::Button::buttonDown);
        button.mouseDown(event(start, juce::ModifierKeys::leftButtonModifier));
        const bool downCleared = !button.isDown();
        button.mouseDrag(event(end, juce::ModifierKeys::leftButtonModifier));
        const bool dragUnpressed = !button.isDown();
        button.mouseUp(event(end, {}));
        return downCleared && dragUnpressed && !button.isDown();
    }
    // kind: 0 preset, 1 kit, 2 randomizer; direction < 0 previous, otherwise next.
    static void clickNavigationArrow(BeatScholarLinuxEditor& editor, int kind, int direction)
    {
        juce::TextButton& button = kind == 0 ? (direction < 0 ? editor.presetPrevious_ : editor.presetNext_)
                                 : kind == 1 ? (direction < 0 ? editor.kitPrevious_ : editor.kitNext_)
                                             : (direction < 0 ? editor.randomizerPrevious_ : editor.randomizerNext_);
        button.onClick();
    }

    static void tick(BeatScholarLinuxEditor& editor) { editor.timerCallback(0); }
    static void tickGlow(BeatScholarLinuxEditor& editor) { editor.timerCallback(1); }
    static float padGlow(const BeatScholarLinuxEditor& editor, std::size_t pad) { return editor.padFlashes_[pad]; }
    static int glowInterval(const BeatScholarLinuxEditor& editor) { return editor.getTimerInterval(1); }
    static bool sliceLit(const BeatScholarLinuxEditor& editor, std::size_t lane, std::size_t beat, std::size_t slice)
    {
        return editor.sliceFlashes_.contains({ lane, beat, slice });
    }
    static int displayInterval(const BeatScholarLinuxEditor& editor) { return editor.getTimerInterval(0); }
    static void dragMapNote(BeatScholarLinuxEditor& editor, int distance)
    {
        auto& label = editor.midiMapLabels_[0];
        const auto start = label.getLocalBounds().toFloat().getCentre();
        const auto now = juce::Time::getCurrentTime();
        const auto event = [&](juce::Point<float> point, juce::ModifierKeys modifiers) {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                point, modifiers, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &label, &label,
                now, start, now, 1, point != start);
        };
        label.mouseDown(event(start, juce::ModifierKeys::leftButtonModifier));
        const auto end = start.translated(0.0f, -static_cast<float>(distance));
        label.mouseDrag(event(end, juce::ModifierKeys::leftButtonModifier));
        static_cast<juce::Component&>(label).mouseUp(event(end, juce::ModifierKeys{}));
    }

    static void tickWithActivityCount(BeatScholarLinuxEditor& editor, int count)
    {
        editor.updateDisplay(count);
    }
};

namespace {
int failures = 0;
std::unique_ptr<BeatScholarLinuxProcessor> makeProcessorForWrapper(juce::AudioProcessor::WrapperType wrapper);
void check(bool condition, const juce::String& message)
{
    if (!condition) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
}

// These fixtures compare steady-state sample identity, routing or voice levels.
// Let the native-style main gain ramp settle before sending their first note;
// startup/retarget timing itself is covered without warmup in audio_tests.cpp.
void settleMainGain(BeatScholarLinuxProcessor& processor, int blockSize)
{
    int remaining = static_cast<int>(std::ceil(processor.getSampleRate() * 0.1));
    while (remaining > 0)
    {
        const int frames = std::min(remaining, blockSize);
        juce::AudioBuffer<float> audio(processor.getTotalNumOutputChannels(), frames);
        audio.clear();
        juce::MidiBuffer midi;
        processor.processBlock(audio, midi);
        remaining -= frames;
    }
}

bool similar(juce::Colour a, juce::Colour b)
{
    return std::abs(int(a.getRed()) - int(b.getRed())) <= 8
        && std::abs(int(a.getGreen()) - int(b.getGreen())) <= 8
        && std::abs(int(a.getBlue()) - int(b.getBlue())) <= 8;
}

void testSectors(const juce::File& output)
{
    // Exercise actual editor painting and mouse handling, with distinct slice
    // identities anchored to six o'clock, clockwise, as shown in Modalics'
    // Basic Beat Making & Editing tutorial. Two slices start on the left half.
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.patterns.front().lanes = { bsl::LaneState::make(4) };
    state.ui.selectedPad = 15;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    const auto centre = juce::Point<float>(67.0f + 1067.0f / 8.0f, 313.0f);
    constexpr float radius = (1067.0f / 4.0f) * 0.4f;
    const std::array colours { 0xffbe3063U, 0xff495dcbU, 0xff30be71U, 0xffe11430U,
        0xffc3a03fU, 0xffb96643U, 0xff5a3aa6U, 0xff7ca83dU, 0xff803232U };
    for (std::size_t count = 1; count <= bsl::maximumSubdivision; ++count)
    {
        auto& beat = state.patterns.front().lanes.front().beats.front();
        beat = bsl::BeatState::withSubdivision(count, 0, 1.0f);
        for (std::size_t i = 0; i < count; ++i)
            beat.slices[i].padIndex = static_cast<std::uint8_t>(i % colours.size());
        const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
        auto stream = output.getChildFile("slices-" + juce::String(int(count)) + ".png").createOutputStream();
        if (stream != nullptr) { stream->setPosition(0); stream->truncate(); }
        check(stream != nullptr && juce::PNGImageFormat().writeImageToStream(snapshot, *stream),
              "write editor screenshot");
        for (std::size_t i = 0; i < count; ++i)
        {
            const float angle = juce::MathConstants<float>::twoPi * (float(i) + 0.5f) / float(count);
            const auto expected = juce::Colour(colours[i % colours.size()]);
            for (const float distance : { 0.35f, 0.80f })
            {
                // At 45 slices use the outer point, safely clear of antialiased edges.
                if (count > 9 && distance < 0.5f) continue;
                const auto point = centre + juce::Point<float>(-std::sin(angle), std::cos(angle))
                                              * (radius * distance);
                check(similar(snapshot.getPixelAt(juce::roundToInt(point.x), juce::roundToInt(point.y)), expected),
                      "radial fill/clockwise identity: " + juce::String(int(count)) + "/" + juce::String(int(i)));
            }
        }
        // A click in each visual sector must change that sector exactly once.
        for (std::size_t i = 0; i < count; ++i)
        {
            const float angle = juce::MathConstants<float>::twoPi * (float(i) + 0.5f) / float(count);
            const auto point = centre + juce::Point<float>(-std::sin(angle), std::cos(angle)) * (radius * 0.8f);
            const juce::MouseEvent click(juce::Desktop::getInstance().getMainMouseSource(), point,
                juce::ModifierKeys::leftButtonModifier, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                editor.get(), editor.get(), juce::Time::getCurrentTime(), point,
                juce::Time::getCurrentTime(), 1, false);
            editor->mouseDown(click);
            editor->mouseUp(click);
            const auto& changed = state.patterns.front().lanes.front().beats.front().slices;
            check(changed[i].enabled && changed[i].padIndex == 15, "click changes the visible sector");
            for (std::size_t j = i + 1; j < count; ++j)
                check(changed[j].padIndex == j % colours.size(), "click leaves other sectors alone");
        }
    }
}

void testPartialSliceOutlines(const juce::File& output)
{
    // Modalics' Samples & Sounds tutorial at 2:35 shows partially populated
    // 4-, 5- and 8-slice beats with bright outlines around the empty slices too.
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.patterns.front().lanes = { bsl::LaneState::make(4) };
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    const auto panel = juce::Colour(bsl::ui::colour::panel);
    for (const int width : { 1280, 960 })
    {
        const float scale = float(width) / 1280.0f;
        editor->setSize(width, width * 9 / 16);
        const auto centre = juce::Point<float>(67.0f + 1067.0f / 8.0f, 313.0f) * scale;
        const float radius = (1067.0f / 4.0f) * 0.4f * scale;
        const auto pointAt = [&](float angle, float distance)
        {
            return centre + juce::Point<float>(-std::sin(angle), std::cos(angle))
                                * (radius * distance);
        };
        const auto brightestNear = [](const juce::Image& snapshot, juce::Point<float> point)
        {
            float brightness = 0.0f;
            const auto pixel = point.roundToInt();
            for (int y = pixel.y - 1; y <= pixel.y + 1; ++y)
                for (int x = pixel.x - 1; x <= pixel.x + 1; ++x)
                    brightness = std::max(brightness, snapshot.getPixelAt(x, y).getBrightness());
            return brightness;
        };
        for (const std::size_t count : { 4U, 5U, 8U })
        {
            auto& beat = state.patterns.front().lanes.front().beats.front();
            beat = bsl::BeatState::withSubdivision(count, 0, 1.0f);
            for (std::size_t i = 1; i < count; ++i)
                beat.slices[i].enabled = false;
            const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
            const auto emptyMid = juce::MathConstants<float>::twoPi * 1.5f / float(count);
            const auto emptyBoundary = juce::MathConstants<float>::twoPi * 2.0f / float(count);
            const auto context = juce::String(int(count)) + " slices at " + juce::String(width);
            check(brightestNear(snapshot, pointAt(emptyMid, 1.0f)) > 0.6f,
                  "partial beat keeps empty outer arc bright: " + context);
            check(brightestNear(snapshot, pointAt(emptyBoundary, 0.7f)) > 0.6f,
                  "partial beat keeps empty radial divider bright: " + context);
            const auto inside = pointAt(emptyMid, 0.7f).roundToInt();
            check(similar(snapshot.getPixelAt(inside.x, inside.y), panel),
                  "empty slice interior remains empty: " + context);
            auto stream = output.getChildFile("partial-slices-" + juce::String(int(count))
                + "-" + juce::String(width) + ".png").createOutputStream();
            if (stream != nullptr) { stream->setPosition(0); stream->truncate(); }
            check(stream != nullptr && juce::PNGImageFormat().writeImageToStream(snapshot, *stream),
                  "write partial slice screenshot");
        }
        auto& beat = state.patterns.front().lanes.front().beats.front();
        beat = bsl::BeatState::withSubdivision(1, 0, 1.0f);
        beat.slices.front().enabled = false;
        const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
        check(brightestNear(snapshot, pointAt(juce::MathConstants<float>::halfPi, 1.0f)) < 0.6f,
              "empty unsplit beat keeps its dim outline at " + juce::String(width));
    }
}

void testStateRefreshPreservesSoundControls(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& initial = processor->projectState();
    initial.ui.selectedPad = 0;
    initial.kit.pads[0].gain = 0.20f;
    initial.kit.pads[0].pan = -0.80f;
    initial.kit.pads[0].oneShot = true;
    initial.kit.pads[0].pitchSemitones = -4.0f;
    initial.master.gain = 0.70f;

    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);

    // This mimics a host restoring BSLX state while the plug-in editor is already open.
    auto restored = processor->projectState();
    restored.ui.selectedPad = 0;
    restored.kit.pads[0].gain = 1.60f;
    restored.kit.pads[0].pan = 0.65f;
    restored.kit.pads[0].oneShot = false;
    restored.kit.pads[0].pitchSemitones = 5.25f;
    restored.kit.pads[0].cutoff = 0.73f;
    restored.master.gain = 1.25f;
    const auto encoded = bsl::statecodec::encode(restored);
    processor->setStateInformation(encoded.getData(), static_cast<int>(encoded.getSize()));

    // These coordinates target the real controls after the editor's 1280x720 layout.
    auto* volume = dynamic_cast<juce::Slider*>(editor->getComponentAt(1011, 650));
    auto* pan = dynamic_cast<juce::Slider*>(editor->getComponentAt(1011, 590));
    auto* pitch = dynamic_cast<juce::Slider*>(editor->getComponentAt(662, 610));
    auto* cutoff = dynamic_cast<juce::Slider*>(editor->getComponentAt(781, 610));
    auto* master = dynamic_cast<juce::Slider*>(editor->getComponentAt(1219, 635));
    auto* oneShot = dynamic_cast<juce::TextButton*>(editor->getComponentAt(470, 652));
    check(volume != nullptr && pan != nullptr && pitch != nullptr && cutoff != nullptr
              && master != nullptr && oneShot != nullptr,
          "state-refresh test locates visible sound controls");
    if (volume == nullptr || pan == nullptr || pitch == nullptr || cutoff == nullptr
        || master == nullptr || oneShot == nullptr)
        return;

    // The first edit is deliberately immediate: no editor timer callback has
    // had a chance to run since restoration.  A state-revision implementation
    // must synchronize before this write, rather than letting the stale panel
    // clobber the restored values.
    cutoff->setValue(0.42, juce::sendNotificationSync);
    {
        const auto& pad = processor->projectState().kit.pads[0];
        const auto& masterState = processor->projectState().master;
        check(std::abs(pad.cutoff - 0.42f) < 1.0e-6f,
              "an immediate FX edit reaches project state after restore");
        check(std::abs(pad.gain - 1.60f) < 1.0e-6f && std::abs(pad.pan - 0.65f) < 1.0e-6f
                  && !pad.oneShot && std::abs(pad.pitchSemitones - 5.25f) < 1.0e-6f,
              "an immediate FX edit preserves restored volume, pan, One Shot, and pitch");
        check(std::abs(masterState.gain - 1.25f) < 1.0e-6f,
              "an immediate FX edit preserves restored master gain");
    }

    // Restore again without touching a control: the periodic refresh must also
    // update a visible editor when the user does nothing.
    auto secondRestore = processor->projectState();
    secondRestore.kit.pads[0].gain = 1.10f;
    const auto secondEncoded = bsl::statecodec::encode(secondRestore);
    processor->setStateInformation(secondEncoded.getData(), static_cast<int>(secondEncoded.getSize()));

    // Pump pending timers until the refresh arrives. A single fixed sleep
    // leaves JUCE's timer thread waiting for an earlier undelivered message.
    // Keep the later keyboard test as the sole owner of the dispatch loop.
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 1000.0;
    do
    {
        juce::Timer::callPendingTimersSynchronously();
        if (std::abs(volume->getValue() - 1.10) < 1.0e-6) break;
        juce::Thread::sleep(10);
    }
    while (juce::Time::getMillisecondCounterHiRes() < deadline);
    check(std::abs(volume->getValue() - 1.10) < 1.0e-6,
          "restored volume refreshes in an open editor");
    check(std::abs(pan->getValue() - 0.65) < 1.0e-6,
          "restored pan refreshes in an open editor");
    check(std::abs(pitch->getValue() - 5.0) < 1.0e-6,
          "restored pitch refreshes in an open editor");
    check(!oneShot->getToggleState(),
          "restored One Shot state refreshes in an open editor");
    check(std::abs(master->getValue() - 1.25) < 1.0e-6,
          "restored master value refreshes in an open editor");

    // The earlier one-control edit must remain intact after the timed UI
    // refresh, with no restored parameter regressing to stale UI state.
    const auto& pad = processor->projectState().kit.pads[0];
    const auto& masterState = processor->projectState().master;
    check(std::abs(pad.cutoff - 0.42f) < 1.0e-6f,
          "the selected effect change reaches project state");
    check(std::abs(pad.gain - 1.10f) < 1.0e-6f && std::abs(pad.pan - 0.65f) < 1.0e-6f
              && !pad.oneShot && std::abs(pad.pitchSemitones - 5.25f) < 1.0e-6f,
          "an FX edit preserves restored volume, pan, One Shot, and pitch");
    check(std::abs(masterState.gain - 1.25f) < 1.0e-6f,
          "an FX edit preserves restored master gain");
    const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
    auto stream = output.getChildFile("restored-controls.png").createOutputStream();
    if (stream != nullptr) { stream->setPosition(0); stream->truncate(); }
    check(stream != nullptr && juce::PNGImageFormat().writeImageToStream(snapshot, *stream),
          "write restored-control screenshot");
}


void testSoundControlEditsPreserveOtherValues()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& pad = processor->projectState().kit.pads[0];
    pad.attackSeconds = 0.0f;
    pad.attackNormalized = 0.3754321f;
    pad.damp = 0.234567f;
    pad.pitchSemitones = 5.25f;
    pad.fineCents = 17.23f;
    pad.highPass = 0.987654f;
    pad.cutoff = 0.753219f;
    // Restore through the host entry point so automated parameters and the
    // imported project start in sync, as they do for a real saved preset.
    const auto encoded = bsl::statecodec::encode(processor->projectState());
    processor->setStateInformation(encoded.getData(), static_cast<int>(encoded.getSize()));
    const auto before = pad;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* level = dynamic_cast<juce::Slider*>(editor->findChildWithID("sound.5"));
    auto* pitch = dynamic_cast<juce::Slider*>(editor->findChildWithID("sound.2"));
    check(level != nullptr && pitch != nullptr, "find sound controls for independent editing");
    if (level == nullptr || pitch == nullptr) return;
    check(pitch->getInterval() == 1.0, "coarse Pitch uses whole semitone steps");
    level->setValue(1.25, juce::sendNotificationSync);
    check(pad.gain == 1.25f, "Level edit reaches the selected pad");
    check(pad.attackSeconds == before.attackSeconds && pad.attackNormalized == before.attackNormalized,
          "Level edit preserves the restored attack representation");
    check(pad.damp == before.damp && pad.pitchSemitones == before.pitchSemitones
              && pad.fineCents == before.fineCents,
          "Level edit leaves unrelated sound values at their saved precision");
    check(pad.highPass == before.highPass && pad.cutoff == before.cutoff,
          "Level edit leaves unrelated effect values at their saved precision");
    pitch->setValue(3.4, juce::sendNotificationSync);
    check(pad.pitchSemitones == 3.0f && pad.fineCents == before.fineCents,
          "Pitch edit selects an integer semitone without changing Fine");
    auto* damp = dynamic_cast<juce::Slider*>(editor->findChildWithID("sound.1"));
    check(damp != nullptr, "find Damp control for native Length step editing");
    if (damp == nullptr) return;
    check(damp->getInterval() == 0.01, "Damp uses the native Length step interval");
    damp->setValue(0.864, juce::sendNotificationSync);
    check(pad.damp == 0.859999954700469970703125f,
          "Damp edit reproduces the original float step value");
    damp->setValue(0.866, juce::sendNotificationSync);
    check(pad.damp == 87.0f * 0.01f && pad.pitchSemitones == 3.0f,
          "Damp rounds across a step without changing Pitch");
}

void appendLe16(std::vector<std::uint8_t>& bytes, std::uint16_t value)
{
    bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
}

void appendLe32(std::vector<std::uint8_t>& bytes, std::uint32_t value)
{
    appendLe16(bytes, static_cast<std::uint16_t>(value & 0xffffU));
    appendLe16(bytes, static_cast<std::uint16_t>((value >> 16U) & 0xffffU));
}

// One channel of constant signed PCM16, with no filesystem or factory data.
std::vector<std::uint8_t> constantPcm16Wav(int sampleRate, int frames)
{
    const auto dataBytes = static_cast<std::uint32_t>(frames * 2);
    std::vector<std::uint8_t> bytes;
    bytes.reserve(44 + dataBytes);
    bytes.insert(bytes.end(), { 'R', 'I', 'F', 'F' });
    appendLe32(bytes, 36U + dataBytes);
    bytes.insert(bytes.end(), { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' });
    appendLe32(bytes, 16);
    appendLe16(bytes, 1); // PCM
    appendLe16(bytes, 1); // mono
    appendLe32(bytes, static_cast<std::uint32_t>(sampleRate));
    appendLe32(bytes, static_cast<std::uint32_t>(sampleRate * 2));
    appendLe16(bytes, 2);
    appendLe16(bytes, 16);
    bytes.insert(bytes.end(), { 'd', 'a', 't', 'a' });
    appendLe32(bytes, dataBytes);
    for (int frame = 0; frame < frames; ++frame)
        appendLe16(bytes, 16384); // +0.5, intentionally non-decaying
    return bytes;
}

std::vector<float> renderSequencedGateCase(int sampleRate, int blockSize, bool oneShot,
                                           bool useHostClock = false, std::vector<int>* releases = nullptr,
                                           bool automateOneShot = false)
{
    // A 4/4 pattern has just one enabled one-slice beat at time zero.  Its
    // native gate is 98% of one beat; the pattern cannot
    // retrigger until the four-beat bar begins again at 2 seconds.
    constexpr double bpm = 120.0;
    const auto gateFrames = static_cast<int>(sampleRate * 60.0 / bpm);
    auto project = bsl::ProjectState::makeDefault();
    project.global.beatsPerMinute = bpm;
    project.patterns.front().bars = { bsl::BarState::make(4, 4) };
    project.patterns.front().lanes = { bsl::LaneState::make(4) };
    for (auto& beat : project.patterns.front().lanes.front().beats)
    {
        beat = bsl::BeatState::withSubdivision(1, 0, 1.0f);
        beat.slices.front().enabled = false;
    }
    project.patterns.front().lanes.front().beats.front().slices.front().enabled = true;

    // The source is two beats long, so One Shot must remain audible after the
    // gate while the non-One-Shot case must be silent at it.
    const auto wav = constantPcm16Wav(sampleRate, gateFrames * 2);
    const juce::MemoryBlock wavBytes(wav.data(), wav.size());
    auto& pad = project.kit.pads.front();
    pad.factorySampleIds = {};
    pad.customSamples[0].name = "sequenced-gate.wav";
    pad.customSamples[0].sha256 = juce::SHA256(wavBytes).toHexString().toStdString();
    pad.customSamples[0].base64 = juce::Base64::toBase64(wavBytes.getData(), wavBytes.getSize()).toStdString();
    pad.oneShot = automateOneShot ? !oneShot : oneShot;
    pad.releaseSeconds = 0.0f; // Isolate the gate boundary from the separately tested release envelope.
    pad.hpfBypass = true; // Keep this DC fixture audible while isolating the note gate.
    const auto state = bsl::statecodec::encode(project);
    check(state.getSize() > 0, "synthetic sequenced-gate state encodes");

    struct HostClock final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    } clock;
    clock.info.setIsPlaying(true);
    clock.info.setBpm(bpm);
    BeatScholarLinuxProcessor processor;
    processor.setRateAndBufferSizeDetails(sampleRate, blockSize);
    processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    processor.prepareToPlay(sampleRate, blockSize);
    if (automateOneShot)
        processor.parameters().getParameter("pad1OneShot")->setValueNotifyingHost(oneShot ? 1.0f : 0.0f);
    if (useHostClock)
        processor.setPlayHead(&clock);
    else
        processor.playStandalone();

    // Render exactly gate + 2 frames.  A partial last buffer is deliberate:
    // it detects block-size-specific scheduling rather than rounding duration
    // up to the host block.
    std::vector<float> output;
    output.reserve(static_cast<std::size_t>(gateFrames + 2));
    juce::MidiBuffer midi;
    for (int rendered = 0; rendered < gateFrames + 2;)
    {
        const int frames = std::min(blockSize, gateFrames + 2 - rendered);
        juce::AudioBuffer<float> buffer(processor.getTotalNumOutputChannels(), frames);
        // Match the original REAPER capture's absolute host PPQ arithmetic.
        // Standalone's integrated clock is tested separately below.
        clock.info.setTimeInSamples(rendered);
        clock.info.setPpqPosition(static_cast<double>(rendered) / sampleRate * bpm / 60.0);
        midi.clear();
        processor.processBlock(buffer, midi);
        if (releases != nullptr)
            for (const auto metadata : midi)
                if (metadata.getMessage().isNoteOff())
                    releases->push_back(rendered + metadata.samplePosition);
        for (int frame = 0; frame < frames; ++frame)
            output.push_back(buffer.getSample(0, frame));
        rendered += frames;
    }
    processor.setPlayHead(nullptr);
    processor.releaseResources();
    return output;
}

float renderAuditionEnergy(std::initializer_list<float> velocities)
{
    auto project = bsl::ProjectState::makeDefault();
    const auto wav = constantPcm16Wav(48000, 1024);
    const juce::MemoryBlock bytes(wav.data(), wav.size());
    auto& pad = project.kit.pads.front();
    pad.factorySampleIds = {};
    pad.customSamples[0].name = "audition.wav";
    pad.customSamples[0].sha256 = juce::SHA256(bytes).toHexString().toStdString();
    pad.customSamples[0].base64 = juce::Base64::toBase64(bytes.getData(), bytes.getSize()).toStdString();
    pad.oneShot = true;
    const auto encoded = bsl::statecodec::encode(project);
    BeatScholarLinuxProcessor processor;
    processor.setRateAndBufferSizeDetails(48000, 256);
    processor.setStateInformation(encoded.getData(), static_cast<int>(encoded.getSize()));
    processor.prepareToPlay(48000, 256);
    processor.stopStandalone();
    settleMainGain(processor, 256);
    for (const auto velocity : velocities) processor.triggerPad(0, velocity);
    juce::AudioBuffer<float> audio(processor.getTotalNumOutputChannels(), 256);
    juce::MidiBuffer midi;
    processor.processBlock(audio, midi);
    float energy = 0.0f;
    for (int frame = 0; frame < audio.getNumSamples(); ++frame)
        energy += std::abs(audio.getSample(0, frame));
    processor.releaseResources();
    return energy;
}

void testAudioReprepareRetainsLoadedSample()
{
    auto project = bsl::ProjectState::makeDefault();
    auto wav = constantPcm16Wav(48000, 48000);
    for (int frame = 0; frame < 48000; ++frame)
    {
        const auto value = static_cast<std::int16_t>(12000.0 * std::sin(
            juce::MathConstants<double>::twoPi * 440.0 * frame / 48000.0));
        const auto bits = static_cast<std::uint16_t>(value);
        wav[44 + 2 * frame] = static_cast<std::uint8_t>(bits & 255U);
        wav[45 + 2 * frame] = static_cast<std::uint8_t>(bits >> 8U);
    }
    const juce::MemoryBlock bytes(wav.data(), wav.size());
    auto& pad = project.kit.pads.front();
    pad.factorySampleIds = {};
    pad.customSamples[0].name = "reprepare.wav";
    pad.customSamples[0].sha256 = juce::SHA256(bytes).toHexString().toStdString();
    pad.customSamples[0].base64 = juce::Base64::toBase64(bytes.getData(), bytes.getSize()).toStdString();
    pad.oneShot = true;
    pad.hpfBypass = true;
    const auto encoded = bsl::statecodec::encode(project);
    BeatScholarLinuxProcessor processor;
    processor.setStateInformation(encoded.getData(), static_cast<int>(encoded.getSize()));
    for (const double rate : { 48000.0, 44100.0, 96000.0, 48000.0 })
    {
        const int blockSize = rate == 44100.0 ? 128 : 512;
        processor.setRateAndBufferSizeDetails(rate, blockSize);
        processor.prepareToPlay(rate, blockSize);
        processor.stopStandalone();
        settleMainGain(processor, blockSize);
        processor.triggerPad(0, 1.0f);
        juce::AudioBuffer<float> audio(processor.getTotalNumOutputChannels(), blockSize);
        juce::MidiBuffer midi;
        float energy = 0.0f;
        bool finite = true;
        float previous = 0.0f;
        std::vector<double> crossings;
        for (int rendered = 0; rendered < static_cast<int>(rate * 0.25); rendered += blockSize)
        {
            midi.clear();
            processor.processBlock(audio, midi);
            for (int channel = 0; channel < audio.getNumChannels(); ++channel)
                for (int frame = 0; frame < blockSize; ++frame)
                {
                    const float value = audio.getSample(channel, frame);
                    finite = finite && std::isfinite(value);
                    energy += std::abs(value);
                    if (channel == 0)
                    {
                        if (previous < 0.0f && value >= 0.0f)
                            crossings.push_back(rendered + frame - value / (value - previous));
                        previous = value;
                    }
                }
        }
        check(finite && energy > 0.01f, "loaded sample remains audible and finite after audio reprepare");
        check(crossings.size() > 80, "reprepared sample produces enough cycles to measure pitch");
        if (crossings.size() > 1)
        {
            const double frequency = rate * (crossings.size() - 1)
                / (crossings.back() - crossings.front());
            check(std::abs(frequency - 440.0) < 1.0,
                  "audio reprepare preserves the embedded sample's 440 Hz pitch");
        }
        processor.releaseResources();
    }
}

void testEmptyPadRestoreIsSilent()
{
    // The unused-layer endpoint awaits a valid original-plugin fixture.
    // Assert only empty-pad silence and playback with the loaded layer selected.
    for (const int fixture : { 0, 2 })
    {
        const bool secondLayerLoaded = fixture != 0;
        BeatScholarLinuxProcessor processor;
        processor.setRateAndBufferSizeDetails(48000, 256);
        processor.prepareToPlay(48000, 256);
        auto project = bsl::ProjectState::makeDefault();
        project.global.sequencerEnabled = false;
        for (auto& pad : project.kit.pads)
        {
            pad.factorySampleIds = {};
            pad.customSamples = {};
        }
        if (secondLayerLoaded)
        {
            const auto wav = constantPcm16Wav(48000, 4096);
            const juce::MemoryBlock bytes(wav.data(), wav.size());
            auto& pad = project.kit.pads[0];
            pad.customSampleLayered = true;
            pad.customSamples[1].name = "second-layer.wav";
            pad.customSamples[1].sha256 = juce::SHA256(bytes).toHexString().toStdString();
            pad.customSamples[1].base64 = juce::Base64::toBase64(bytes.getData(), bytes.getSize()).toStdString();
            pad.layerMix = 0.0f; // Select the populated second layer.
        }
        const auto encoded = bsl::statecodec::encode(project);
        processor.setStateInformation(encoded.getData(), static_cast<int>(encoded.getSize()));
        processor.stopStandalone();
        settleMainGain(processor, 256);
        juce::AudioBuffer<float> audio(processor.getTotalNumOutputChannels(), 256);
        juce::MidiBuffer midi;
        midi.addEvent(juce::MidiMessage::noteOn(1, project.kit.pads[0].midiNote,
                                             static_cast<juce::uint8>(100)), 0);
        processor.processBlock(audio, midi);
        float peak = 0.0f;
        for (int channel = 0; channel < audio.getNumChannels(); ++channel)
            peak = std::max(peak, audio.getMagnitude(channel, 0, audio.getNumSamples()));
        if (fixture == 2)
            check(peak > 0.01f, "restoring an empty first layer preserves audible second-layer playback");
        else
            check(peak == 0.0f,
                  "restoring an empty pad clears the fallback sample and renders silence");
        processor.releaseResources();
    }
}


void testHostNoteOffKeepsMidiChannelsIndependent()
{
    // The same pad can be played simultaneously by tracks on different MIDI
    // channels. Output-note remapping must not change sampler input or release routing.
    for (const int note : { 36, 72 })
    {
        auto project = bsl::ProjectState::makeDefault();
        project.global.sequencerEnabled = false;
        const auto wav = constantPcm16Wav(48000, 4096);
        const juce::MemoryBlock bytes(wav.data(), wav.size());
        auto& pad = project.kit.pads.front();
        pad.factorySampleIds = {};
        pad.customSamples[0].name = "channel-gate.wav";
        pad.customSamples[0].sha256 = juce::SHA256(bytes).toHexString().toStdString();
        pad.customSamples[0].base64 = juce::Base64::toBase64(bytes.getData(), bytes.getSize()).toStdString();
        pad.midiNote = static_cast<std::uint8_t>(note);
        pad.oneShot = false;
        pad.releaseSeconds = 0.0f; // Channel ownership test, independent of envelope duration.
        pad.hpfBypass = true;
        pad.lpfBypass = true;
        const auto state = bsl::statecodec::encode(project);
        BeatScholarLinuxProcessor processor;
        processor.setRateAndBufferSizeDetails(48000, 16);
        processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        processor.prepareToPlay(48000, 16);
        settleMainGain(processor, 16);
        juce::AudioBuffer<float> audio(processor.getTotalNumOutputChannels(), 16);
        const auto render = [&](std::initializer_list<juce::MidiMessage> messages) {
            juce::MidiBuffer midi;
            for (const auto& message : messages) midi.addEvent(message, 0);
            processor.processBlock(audio, midi);
            return audio.getSample(0, 8);
        };
        // Captured native low-velocity conversion and positive-velocity floor.
        const auto amplitude = [](int velocity) { return 0.05f + 0.95f * (velocity * 128.0f / 16383.0f); };
        const auto total = amplitude(16) + amplitude(32) + amplitude(48);
        const auto all = render({ juce::MidiMessage::noteOn(1, 36, juce::uint8(16)),
                                  juce::MidiMessage::noteOn(2, 36, juce::uint8(32)),
                                  juce::MidiMessage::noteOn(16, 36, juce::uint8(48)) });
        check(all > 0.05f, "three MIDI channels trigger the configured pad");
        check(std::abs(render({ juce::MidiMessage::noteOff(3, 36) }) - all) < 1e-6f,
              "unmatched MIDI channel cannot release another channel's held pad");
        check(std::abs(render({ juce::MidiMessage::noteOff(2, 36) }) - all * ((amplitude(16) + amplitude(48)) / total)) < 1e-6f,
              "MIDI channel 2 releases its own voice despite channel 1 starting first");
        check(std::abs(render({ juce::MidiMessage::noteOff(16, 36) }) - all * (amplitude(16) / total)) < 1e-6f,
              "MIDI channel 16 releases its own voice while channel 1 keeps playing");
        check(std::abs(render({ juce::MidiMessage::noteOff(1, 36) })) < 1e-6f,
              "final matching MIDI release stops the remaining held pad voice");
        processor.releaseResources();
    }
}

void testPadAuditionsPreserveRepeatedHits()
{
    const auto single = renderAuditionEnergy({1.0f});
    const auto repeated = renderAuditionEnergy({0.25f, 1.0f});
    check(single > 1.0f, "synthetic pad audition is audible");
    check(std::abs(repeated / single - (1.0f + 0.05f + 0.95f * 0.25f)) < 0.001f,
          "two auditions before one callback retain both hits and velocities");
    check(std::abs(renderAuditionEnergy({1.0f, 0.0f}) - single) < 0.001f,
          "zero-velocity audition does not discard a pending hit");
    check(std::abs(renderAuditionEnergy({1.0f, std::numeric_limits<float>::quiet_NaN()}) - single) < 0.001f,
          "invalid audition velocity does not discard a pending hit");
}

void testSequencedOneShotGateUsesBeatDurationAcrossRatesAndBlocks()
{
    constexpr std::array rates { 44100, 48000, 96000 };
    constexpr std::array blockSizes { 17, 64, 511 };
    for (const auto sampleRate : rates)
    for (const auto blockSize : blockSizes)
    {
        // Standalone integrates its own clock. Check the musical-duration and
        // audio/MIDI alignment contracts here; exact original host timestamps
        // are checked separately against captures below.
        const auto nominalGate = static_cast<int>(std::llround(sampleRate * 0.5 * 0.98));
        std::vector<int> releases;
        const auto gated = renderSequencedGateCase(sampleRate, blockSize, false, false, &releases);
        const auto oneShot = renderSequencedGateCase(sampleRate, blockSize, true);
        check(releases.size() == 1, "standalone single beat emits exactly one release");
        if (releases.size() != 1)
            continue;
        const auto release = releases.front();
        check(std::abs(release - nominalGate) <= 1,
              "standalone release is within one sample of the 98-percent beat duration");
        if (release <= 0 || release + 1 >= static_cast<int>(gated.size()))
        {
            check(false, "standalone release falls inside the rendered beat");
            continue;
        }
        const auto gate = static_cast<std::size_t>(release);
        check(std::abs(gated[gate - 1]) > 0.1f,
              "standalone non-One-Shot remains audible until its MIDI release");
        check(std::abs(gated[gate]) < 1.0e-6f && std::abs(gated[gate + 1]) < 1.0e-6f,
              "standalone non-One-Shot stops exactly at its MIDI release");
        check(std::abs(oneShot[gate]) > 0.1f && std::abs(oneShot[gate + 1]) > 0.1f,
              "standalone One Shot continues beyond the beat gate");
    }
}

void testSequencedOneShotGateMatchesCapturedHostTiming()
{
    // Original-plugin MIDI releases captured in isolated REAPER on 2026-11-14:
    // 120 BPM, one active beat in 4/4, Step.Time.length = 0.98.
    // Native quantization depends on rate AND block size; llround(beat * 0.98)
    // is not the oracle. Local raw captures: single-gate-native-2026-11-13.
    struct Capture { int rate; int block; std::size_t release; };
    constexpr std::array captures {
        Capture {44100, 17, 21608}, Capture {44100, 64, 21609}, Capture {44100, 511, 21608},
        Capture {48000, 17, 23520}, Capture {48000, 64, 23520}, Capture {48000, 511, 23519},
        Capture {96000, 17, 47040}, Capture {96000, 64, 47040}, Capture {96000, 511, 47039}
    };
    for (const auto& capture : captures)
    {
        const auto gated = renderSequencedGateCase(capture.rate, capture.block, false, true);
        const auto oneShot = renderSequencedGateCase(capture.rate, capture.block, true, true);
        const auto gate = capture.release;
        const auto label = juce::String(capture.rate) + "/" + juce::String(capture.block);
        check(std::abs(gated[gate - 1]) > 0.1f,
              "hosted non-One-Shot remains audible before captured release " + label);
        check(std::abs(gated[gate]) < 1.0e-6f && std::abs(gated[gate + 1]) < 1.0e-6f,
              "hosted non-One-Shot stops at captured release " + label);
        check(std::abs(oneShot[gate]) > 0.1f && std::abs(oneShot[gate + 1]) > 0.1f,
              "hosted One Shot continues beyond captured release " + label);
    }
}

juce::MouseEvent visualEvent(BeatScholarLinuxEditor& editor, juce::Point<float> point,
                             juce::ModifierKeys modifiers = juce::ModifierKeys::leftButtonModifier)
{
    return { juce::Desktop::getInstance().getMainMouseSource(), point, modifiers,
             1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &editor, &editor,
             juce::Time::getCurrentTime(), point, juce::Time::getCurrentTime(), 1, false };
}

void saveVisual(juce::Component& editor, const juce::File& output, const char* name)
{
    const auto snapshot = editor.createComponentSnapshot(editor.getLocalBounds());
    auto stream = output.getChildFile(name).createOutputStream();
    if (stream != nullptr) { stream->setPosition(0); stream->truncate(); }
    check(stream != nullptr && juce::PNGImageFormat().writeImageToStream(snapshot, *stream),
          "write public-feature screenshot");
}

// These commands and their order are visible at 5:14 and 8:50 in Modalics'
// Basic Beat Making & Editing tutorial. Run in the existing isolated GUI loop.
class TutorialArrangementMenuTests final : private juce::Timer
{
public:
    explicit TutorialArrangementMenuTests(const juce::File& output) : output_(output)
    {
        processor_.projectEditor().addPattern();
        auto& state = processor_.projectState();
        auto& source = state.patterns[0];
        source.name = "Source";
        source.bars = {{3, 8}};
        source.lanes = {bsl::LaneState::make(3)};
        source.lanes[0].name = "Source lane";
        source.lanes[0].beats[0] = bsl::BeatState::withSubdivision(5, 2, 0.7f);
        source.lanes[0].beats[0].slices[2].enabled = false;
        source.lanes[0].beats[2] = bsl::BeatState::withSubdivision(2, 7, 0.3f);
        auto& destination = state.patterns[1];
        destination.name = "Destination";
        destination.bars = {{4, 4}, {2, 4}};
        destination.lanes = {bsl::LaneState::make(6), bsl::LaneState::make(6)};
        for (std::size_t lane = 0; lane < 2; ++lane)
        {
            destination.lanes[lane].name = "Destination lane " + std::to_string(lane);
            destination.lanes[lane].muted = lane == 1;
            for (std::size_t beat = 0; beat < 6; ++beat)
                destination.lanes[lane].beats[beat] = bsl::BeatState::withSubdivision(
                    beat < 4 ? 3 : 7, static_cast<std::uint8_t>(lane + beat), 0.4f);
        }
        editor_ = std::make_unique<BeatScholarLinuxEditor>(processor_);
        editor_->setSize(1280, 720);
        window_.setContentNonOwned(editor_.get(), true);
    }

    ~TutorialArrangementMenuTests() override { window_.clearContentComponent(); }

    void start(std::function<void()> done)
    {
        done_ = std::move(done);
        window_.setVisible(true);
        window_.toFront(true);
        startTimer(75);
    }

private:
    struct Step { const char* label; bool pattern; std::size_t target; const char* image; };
    const std::array<Step, 13> steps_ {{
        {"Copy", false, 0, "tutorial-bar-menu.png"},
        {"Paste", false, 0, "tutorial-bar-paste-menu.png"},
        {"Clear", false, 0, nullptr},
        {"Duplicate", false, 0, nullptr},
        {"Delete", false, 0, nullptr},
        {"Insert Here", false, 1, nullptr},
        {"Append", false, 0, nullptr},
        {"Copy", true, 0, "tutorial-pattern-menu.png"},
        {"Paste", true, 1, "tutorial-pattern-paste-menu.png"},
        {"Duplicate", true, 0, nullptr},
        {"Insert", true, 1, nullptr},
        {"Delete", true, 0, nullptr},
        {"Trigger note up", true, 1, nullptr}
    }};

    static juce::AccessibilityHandler* findItem(juce::Component& component, const juce::String& title)
    {
        if (auto* handler = component.getAccessibilityHandler();
            handler != nullptr && handler->getTitle() == title)
            return handler;
        for (auto* child : component.getChildren())
            if (auto* item = findItem(*child, title)) return item;
        return nullptr;
    }

    void checkResult()
    {
        const auto& step = steps_[index_];
        const auto label = juce::String(step.pattern ? "pattern " : "bar ") + step.label;
        const auto& state = processor_.projectState();
        auto expected = before_;
        auto& destination = expected.patterns[1];
        if (index_ == 1)
        {
            destination.bars = {{3, 8}, {2, 4}};
            const auto tail = std::vector<bsl::BeatState>(destination.lanes[0].beats.begin() + 4,
                                                        destination.lanes[0].beats.end());
            destination.lanes[0].beats = expected.patterns[0].lanes[0].beats;
            destination.lanes[0].beats.insert(destination.lanes[0].beats.end(), tail.begin(), tail.end());
            auto& extra = destination.lanes[1].beats;
            extra.erase(extra.begin() + 3);
            for (std::size_t beat = 0; beat < 3; ++beat) extra[beat].reset();
        }
        else if (index_ == 2)
            for (auto& lane : destination.lanes)
                for (std::size_t beat = 0; beat < 4; ++beat) lane.beats[beat].reset();
        else if (index_ == 3)
        {
            destination.bars = {{4, 4}, {4, 4}, {2, 4}};
            for (auto& lane : destination.lanes)
            {
                const std::vector<bsl::BeatState> first(lane.beats.begin(), lane.beats.begin() + 4);
                lane.beats.insert(lane.beats.begin() + 4, first.begin(), first.end());
            }
        }
        else if (index_ == 4)
        {
            destination.bars = {{2, 4}};
            for (auto& lane : destination.lanes) lane.beats.erase(lane.beats.begin(), lane.beats.begin() + 4);
        }
        else if (index_ == 5 || index_ == 6)
        {
            // The manual does not define placement/default meter: Insert Here
            // uses the selected position; Append uses the end; both start 4/4.
            destination.bars = index_ == 5 ? std::vector<bsl::BarState>{{4, 4}, {4, 4}, {2, 4}}
                                           : std::vector<bsl::BarState>{{4, 4}, {2, 4}, {4, 4}};
            for (std::size_t lane = 0; lane < destination.lanes.size(); ++lane)
            {
                auto empty = bsl::LaneState::make(1).beats[0];
                empty.slices[0].padIndex = static_cast<std::uint8_t>(lane);
                auto& beats = destination.lanes[lane].beats;
                beats.insert(beats.begin() + (index_ == 5 ? 4 : 6), 4, empty);
            }
        }
        else if (index_ == 8)
        {
            destination.bars = expected.patterns[0].bars;
            destination.lanes = expected.patterns[0].lanes;
            destination.quantization = expected.patterns[0].quantization;
            check(state.patterns[1].runtimeId == before_.patterns[1].runtimeId,
                  label + " preserves destination identity");
        }
        else if (index_ == 9 || index_ == 10)
        {
            check(state.patterns.size() == 3, label + " adds one pattern");
            if (state.patterns.size() != 3) return;
            auto inserted = index_ == 9 ? expected.patterns[0] : bsl::ProjectState::makeDefault().patterns[0];
            inserted.name = index_ == 9 ? "Source Copy" : "Pattern 3";
            inserted.triggerNote = 14;
            expected.patterns.insert(expected.patterns.begin() + 1, inserted);
            expected.activePattern = 1;
            check(state.patterns[1].runtimeId != 0
                      && state.patterns[1].runtimeId != before_.patterns[0].runtimeId
                      && state.patterns[1].runtimeId != before_.patterns[1].runtimeId,
                  label + " assigns a new pattern identity");
            check(state.patterns[0].runtimeId == before_.patterns[0].runtimeId
                      && state.patterns[2].runtimeId == before_.patterns[1].runtimeId,
                  label + " preserves both neighboring pattern identities");
        }
        else if (index_ == 11)
        {
            expected.patterns.erase(expected.patterns.begin());
            expected.activePattern = 0;
            check(state.patterns[0].runtimeId == before_.patterns[1].runtimeId,
                  label + " preserves the surviving pattern identity");
        }
        else if (index_ == 12)
        {
            ++expected.patterns[1].triggerNote;
            checkTriggeredPlayback();
        }
        check(state.isValid(), label + " leaves a valid project");
        check(bsl::statecodec::encode(state) == bsl::statecodec::encode(expected),
              label + " edits the intended content and preserves neighboring music/settings");
    }

    void checkTriggeredPlayback()
    {
        struct PlayHead final : juce::AudioPlayHead
        {
            PositionInfo info;
            juce::Optional<PositionInfo> getPosition() const override { return info; }
        } clock;
        clock.info.setIsPlaying(true);
        clock.info.setBpm(120.0);
        processor_.setPlayHead(&clock);
        std::vector<std::pair<int, int>> notes;
        // The editor timer publishes the menu edit. Do not manually publish or
        // reload state here: that would hide a broken UI-to-audio handoff.
        for (int block = 0; block < 25; ++block)
        {
            clock.info.setTimeInSamples(block * 1024);
            clock.info.setPpqPosition(block * 1024.0 / 24000.0);
            juce::AudioBuffer<float> audio(2, 1024);
            juce::MidiBuffer midi;
            if (block == 0)
            {
                // Opening B's menu selects B. Trigger A exactly at the first
                // boundary. Request B in the following callback so it queues.
                midi.addEvent(juce::MidiMessage::noteOn(1, 12, 0.8f), 0);
            }
            if (block == 1)
                midi.addEvent(juce::MidiMessage::noteOn(1, 14, 0.8f), 100);
            processor_.processBlock(audio, midi);
            for (const auto event : midi)
                if (event.getMessage().isNoteOn())
                    notes.emplace_back(block * 1024 + event.samplePosition,
                                       event.getMessage().getNoteNumber());
        }
        const auto& pads = processor_.projectState().kit.pads;
        const std::vector<std::pair<int, int>> expectedNotes {
            {0, pads[0].midiNote}, {23552, pads[1].midiNote}
        };
        check(notes == expectedNotes,
              "editor-assigned trigger switches in the native quarter-boundary callback with no leaked input");
        check(processor_.takeRequestedPatternForUi() == 1,
              "editor-assigned trigger reports the playing destination to the UI");
        processor_.setPlayHead(nullptr);
        processor_.releaseResources();
    }

    void timerCallback() override
    {
        const auto& step = steps_[index_];
        const auto label = juce::String(step.pattern ? "pattern " : "bar ") + step.label;
        if (phase_ == 0)
        {
            auto& state = processor_.projectState();
            state.ui.patternMode = step.pattern;
            state.activePattern = step.pattern ? step.target : index_ == 0 ? 0 : 1;
            if (index_ == 12)
            {
                state.activePattern = 0;
                state.global.samplerEnabled = false;
                for (std::size_t i = 0; i < state.patterns.size(); ++i)
                {
                    auto& pattern = state.patterns[i];
                    pattern.triggerNote = static_cast<std::uint8_t>(12 + i);
                    state.global.quantization = bsl::PatternQuantization::quarter;
                    pattern.bars = {{4, 4}};
                    pattern.lanes = {bsl::LaneState::make(4)};
                    for (auto& beat : pattern.lanes[0].beats)
                        beat = bsl::BeatState::withSubdivision(1, static_cast<std::uint8_t>(i), 0.8f);
                }
                processor_.markProjectDirty();
                processor_.publishProjectStateIfNeeded();
                processor_.setRateAndBufferSizeDetails(48000, 1024);
                processor_.prepareToPlay(48000, 1024);
            }
            const juce::Point<float> point = step.pattern
                ? juce::Point<float>{1205.0f, step.target == 0 ? 146.0f : 218.0f}
                : juce::Point<float>{step.target == 0 ? 180.0f : 900.0f, 80.0f};
            juce::Desktop::setMousePosition(editor_->localPointToGlobal(point.toInt()));
            editor_->mouseDown(visualEvent(*editor_, point, juce::ModifierKeys::rightButtonModifier));
            before_ = state;
            revision_ = processor_.projectEditor().revision();
            phase_ = 1;
        }
        else if (phase_ == 1)
        {
            auto* menu = juce::Component::getCurrentlyModalComponent();
            check(menu != nullptr, label + " context menu opens");
            auto* item = menu != nullptr ? findItem(*menu, step.label) : nullptr;
            check(item != nullptr, label + " is present under its tutorial label");
            if (menu != nullptr && step.image != nullptr) saveVisual(*menu, output_, step.image);
            invoked_ = item != nullptr && item->getActions().invoke(juce::AccessibilityActionType::press);
            check(invoked_, label + " can be selected");
            if (!invoked_) juce::PopupMenu::dismissAllActiveMenus();
            actionDeadline_ = juce::Time::getMillisecondCounterHiRes() + 2000.0;
            phase_ = 2;
        }
        else
        {
            if (invoked_)
            {
                const bool copy = index_ == 0 || index_ == 7;
                // Menu callbacks and the editor's 20 Hz publication are queued
                // separately. Observe both; never publish on the test's behalf.
                const bool edited = copy || processor_.projectEditor().revision() > revision_;
                const bool published = index_ != 12
                    || BeatScholarLinuxProcessorTestAccess::currentProjectIsPublished(processor_);
                if ((!edited || !published)
                    && juce::Time::getMillisecondCounterHiRes() < actionDeadline_)
                    return;
                check(edited && published, label + " completes and reaches audio within two seconds");
                checkResult();
                check(processor_.projectEditor().revision() == revision_ + (copy ? 0 : 1),
                      label + (copy ? " does not edit the project" : " creates exactly one edit"));
                if (!copy)
                    check(processor_.projectEditor().undo()
                              && bsl::statecodec::encode(processor_.projectState()) == bsl::statecodec::encode(before_),
                          label + " is completely restored by one undo");
            }
            juce::PopupMenu::dismissAllActiveMenus();
            phase_ = 0;
            if (++index_ == steps_.size())
            {
                stopTimer();
                window_.setVisible(false);
                done_();
            }
        }
    }

    juce::File output_;
    BeatScholarLinuxProcessor processor_;
    std::unique_ptr<BeatScholarLinuxEditor> editor_;
    juce::DocumentWindow window_{"Tutorial arrangement menus", juce::Colours::black,
                                juce::DocumentWindow::closeButton};
    bsl::ProjectState before_;
    std::function<void()> done_;
    std::uint64_t revision_ = 0;
    double actionDeadline_ = 0.0;
    std::size_t index_ = 0;
    int phase_ = 0;
    bool invoked_ = false;
};


// Manual p14: rename through the pattern's actual context menu and dialog.
class PatternRenameTests : private juce::Timer
{
public:
    PatternRenameTests()
    {
        processor_.projectState().ui.patternMode = true;
        editor_ = std::make_unique<BeatScholarLinuxEditor>(processor_);
        editor_->setSize(1280, 720);
        window_.setContentNonOwned(editor_.get(), true);
    }
    ~PatternRenameTests() override { window_.clearContentComponent(); }
    void start(std::function<void()> done)
    {
        done_ = std::move(done);
        window_.setVisible(true);
        window_.toFront(true);
        startTimer(75);
    }
private:
    static juce::AccessibilityHandler* item(juce::Component& c)
    {
        if (auto* h = c.getAccessibilityHandler(); h && h->getTitle() == "Rename") return h;
        for (auto* child : c.getChildren()) if (auto* h = item(*child)) return h;
        return nullptr;
    }
    void finish()
    {
        juce::PopupMenu::dismissAllActiveMenus();
        stopTimer();
        window_.setVisible(false);
        done_();
    }
    void timerCallback() override
    {
        if (phase_ == 0)
        {
            const juce::Point<float> point{1205.0f, 146.0f};
            juce::Desktop::setMousePosition(editor_->localPointToGlobal(point.toInt()));
            editor_->mouseDown(visualEvent(*editor_, point, juce::ModifierKeys::rightButtonModifier));
            before_ = bsl::statecodec::encode(processor_.projectState());
            revision_ = processor_.projectEditor().revision();
            phase_ = 1;
        }
        else if (phase_ == 1)
        {
            auto* menu = juce::Component::getCurrentlyModalComponent();
            auto* rename = menu ? item(*menu) : nullptr;
            const bool invoked = rename && rename->getActions().invoke(juce::AccessibilityActionType::press);
            check(invoked, "pattern Rename context-menu action opens");
            if (!invoked) { finish(); return; }
            deadline_ = juce::Time::getMillisecondCounterHiRes() + 2000;
            phase_ = 2;
        }
        else if (phase_ == 2)
        {
            auto* dialog = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
            if (!dialog && juce::Time::getMillisecondCounterHiRes() < deadline_) return;
            check(dialog != nullptr, "pattern Rename creates an editable dialog");
            if (!dialog) { finish(); return; }
            check(dialog->getTextEditorContents("name") == juce::String(processor_.projectState().patterns[0].name),
                  "rename dialog starts with the current pattern name");
            dialog->getTextEditor("name")->setText(case_ == 1 ? "   " : "  Verse 2  ");
            dialog->exitModalState(case_ == 2 ? 0 : 1);
            phase_ = 3;
        }
        else
        {
            const bool cancelled = case_ == 2;
            check(processor_.projectEditor().revision() == revision_ + (cancelled ? 0 : 1),
                  "rename acceptance creates one edit and cancellation creates none");
            if (!cancelled)
            {
                check(processor_.projectState().patterns[0].name == (case_ == 1 ? "Pattern" : "Verse 2"),
                      "rename trims surrounding whitespace and handles an empty name");
                check(processor_.projectEditor().undo(), "pattern rename can be undone");
            }
            check(bsl::statecodec::encode(processor_.projectState()) == before_,
                  "rename undo or cancel preserves the complete prior project");
            if (++case_ == 3) { finish(); return; }
            phase_ = 0;
        }
    }
    BeatScholarLinuxProcessor processor_;
    std::unique_ptr<BeatScholarLinuxEditor> editor_;
    juce::DocumentWindow window_{"Pattern rename", juce::Colours::black, juce::DocumentWindow::closeButton};
    std::function<void()> done_;
    juce::MemoryBlock before_;
    std::uint64_t revision_ = 0;
    double deadline_ = 0;
    int phase_ = 0, case_ = 0;
};

void testReferenceLaneSpacing(const juce::File& output)
{
    // Original 1.6.2: four rows have 95 design-pixel pitch, a 5px top
    // gutter and centres at client y163,258,353,448 (1280px capture).
    // Separator colours were sampled at client x60 in the 960px capture.
    const std::array<juce::uint32, 3> separatorColours { 0xff201d50, 0xff221f53, 0xff221f53 };
    for (const int width : { 960, 1280, 1920, 2560 })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto& state = processor->projectState();
        auto& pattern = state.patterns.front();
        pattern.lanes.assign(4, bsl::LaneState::make(4));
        state.ui.selectedPad = 15;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 9 / 16);
        auto constrained = editor->getBounds();
        editor->getConstrainer()->checkBounds(constrained, editor->getBounds(),
            { 0, 0, 4096, 2304 }, false, false, true, true);
        check(constrained.getWidth() == width && constrained.getHeight() == width * 9 / 16,
              "reference resize limits permit editor sizes beyond full HD");
        const float scale = static_cast<float>(width) / 1280.0f;
        const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
        for (int row = 1; row < 4; ++row)
            check(similar(snapshot.getPixelAt(juce::roundToInt(80.0f * scale),
                                             juce::roundToInt((115.5f + row * 95.0f) * scale)),
                          juce::Colour(separatorColours[static_cast<std::size_t>(row - 1)])),
                  "lane separators retain reference gradient colors across editor sizes");
        for (int row = 0; row < 4; ++row)
        {
            const juce::Point<float> point {
                (67.0f + 1067.0f / 8.0f) * scale,
                (113.0f + (static_cast<float>(row) + 10.0f / 19.0f) * 95.0f) * scale };
            const auto click = visualEvent(*editor, point);
            editor->mouseDown(click);
            editor->mouseUp(click);
            check(pattern.lanes[static_cast<std::size_t>(row)].beats.front().slices.front().padIndex == 15,
                  "reference-position pie clicks select the corresponding lane");
        }
        if (width == 960)
        {
            // Original matched client: a thin beat boundary is RGB(25,25,55).
            // Four beats span the 800px canvas starting at client x50.
            check(similar(snapshot.getPixelAt(250, 94), juce::Colour(0xff191937)),
                  "thin beat boundaries match the reference canvas contrast");
            saveVisual(*editor, output, "reference-lane-spacing.png");
        }
        if (width == 2560)
            saveVisual(*editor, output, "reference-large-editor.png");
    }
}

void testMixedMeterGeometry(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    auto& pattern = state.patterns.front();
    pattern.bars = { bsl::BarState::make(2, 2), bsl::BarState::make(2, 4),
                     bsl::BarState::make(2, 8), bsl::BarState::make(2, 16) };
    pattern.lanes = { bsl::LaneState::make(8) };
    for (std::size_t beat = 0; beat < 8; ++beat)
        pattern.lanes.front().beats[beat] = bsl::BeatState::withSubdivision(1, static_cast<std::uint8_t>(beat), 1.0f);
    state.ui.selectedPad = 15;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    const std::array lengths { 2.0f, 2.0f, 1.0f, 1.0f, 0.5f, 0.5f, 0.25f, 0.25f };
    const std::array colours { 0xffbe3063U, 0xff495dcbU, 0xff30be71U, 0xffe11430U,
                              0xffc3a03fU, 0xffb96643U, 0xff5a3aa6U, 0xff7ca83dU };
    const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
    saveVisual(*editor, output, "mixed-meters.png");
    float start = 0.0f;
    for (std::size_t beat = 0; beat < lengths.size(); ++beat)
    {
        const juce::Point<float> centre { 67.0f + (start + lengths[beat] * 0.5f) * 1067.0f / 7.5f, 313.0f };
        const auto expected = juce::Colour(colours[beat]);
        check(similar(snapshot.getPixelAt(juce::roundToInt(centre.x), juce::roundToInt(centre.y)), expected),
              "mixed-meter beat is drawn at its time-proportional centre");
        const float radius = std::min(1.0f, lengths[beat]) * 1067.0f / 7.5f * 0.4f;
        check(!similar(snapshot.getPixelAt(juce::roundToInt(centre.x + radius * 1.2f),
                                           juce::roundToInt(centre.y)), expected),
              "long beats retain quarter-note circle size as shown in the public visual");
        const auto click = visualEvent(*editor, centre);
        editor->mouseDown(click);
        editor->mouseUp(click);
        check(pattern.lanes.front().beats[beat].slices.front().padIndex == 15,
              "mixed-meter click changes the visually targeted beat");
        start += lengths[beat];
    }

    juce::MouseWheelDetails zoom {};
    zoom.deltaY = std::log(2.0f) / 1.8f;
    editor->mouseWheelMove(visualEvent(*editor, { 100, 300 }, juce::ModifierKeys::altModifier), zoom);
    juce::MouseWheelDetails scroll {};
    scroll.deltaX = -0.8f; // scroll exactly three quarter notes at 2x zoom
    editor->mouseWheelMove(visualEvent(*editor, { 100, 300 }, {}), scroll);
    const auto headerClick = visualEvent(*editor, { 400, 80 });
    editor->mouseDown(headerClick);
    editor->mouseUp(headerClick);
    check(state.ui.selectedBar == 1, "zoomed/scrolled header selects the bar beneath it");
    saveVisual(*editor, output, "mixed-meters-zoomed.png");
}

void testSingleBarHeaderReference(const juce::File& output)
{
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
        for (const int width : { 960, 1280 })
        {
            auto processor = makeProcessorForWrapper(wrapper);
            auto& state = processor->projectState();
            auto source = bsl::BeatState::withSubdivision(3, 7, 0.6f);
            source.slices[0].enabled = true;
            state.patterns[0].lanes[0].beats[0] = source;
            auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
            editor->setSize(width, width * 9 / 16);
            const float scale = width / 1280.0f;
            const auto click = [&](float x) {
                const auto event = visualEvent(*editor, { x * scale, 90.0f * scale });
                editor->mouseDown(event);
                editor->mouseUp(event);
            };
            const auto prefix = juce::String(wrapper == juce::AudioProcessor::wrapperType_Standalone
                                                ? "standalone-" : "vst3-") + juce::String(width);
            saveVisual(*editor, output, (prefix + "-one-bar.png").toRawUTF8());
            // Centers measured in original 1.6.2 single-bar captures at 960/1280.
            // Verify content too: a shifted duplicate target can hit Add instead.
            click(866.5f);
            const auto& duplicated = state.patterns[0];
            check(duplicated.bars.size() == 2 && duplicated.lanes[0].beats.size() == 8
                      && duplicated.lanes[0].beats[4] == source,
                  prefix + " original duplicate target copies the source beat");
            check(processor->projectEditor().undo() && state.patterns[0].bars.size() == 1,
                  prefix + " one Undo restores the single bar");
            click(899.5f);
            const auto& added = state.patterns[0];
            check(added.bars.size() == 2 && added.lanes[0].beats.size() == 8
                      && added.lanes[0].beats[0] == source
                      && added.lanes[0].beats[4].slices.size() == 1
                      && !added.lanes[0].beats[4].slices[0].enabled,
                  prefix + " original add target appends an empty bar");

            // Match the retained original 4/8 + 4/4 geometry at fit and two zoom steps.
            state.patterns[0].bars = { { 4, 8 }, { 4, 4 } };
            for (auto& lane : state.patterns[0].lanes) lane.beats.resize(8);
            saveVisual(*editor, output, (prefix + "-mixed-fit.png").toRawUTF8());
            float previousZoom = 1.0f;
            for (const float zoomFactor : { 1.45f, 1.90f })
            {
                juce::MouseWheelDetails zoom {};
                zoom.deltaY = std::log(zoomFactor / previousZoom) / 1.8f;
                editor->mouseWheelMove(visualEvent(*editor, { 100.0f * scale, 300.0f * scale },
                    juce::ModifierKeys(juce::ModifierKeys::altModifier)), zoom);
                saveVisual(*editor, output,
                    (prefix + "-mixed-zoom" + juce::String(zoomFactor, 2) + ".png").toRawUTF8());
                previousZoom = zoomFactor;
            }
        }
}

void testBarHeaderActions(const juce::File& output)
{
    for (const int width : { 960, 1280, 1600 })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        processor->projectEditor().addBar(0, bsl::BarState::make(4, 4));
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 9 / 16);
        const float scale = width / 1280.0f;
        const auto click = [&](float x) {
            const auto event = visualEvent(*editor, { x * scale, 80.0f * scale });
            editor->mouseDown(event);
            editor->mouseUp(event);
        };
        const auto barCount = [&] { return processor->projectState().patterns.front().bars.size(); };
        // Original action targets remain usable as adding bars resizes each header.
        click(460);
        check(barCount() == 3, "bar-header duplicate follows tutorial placement at each window size");
        check(processor->projectEditor().undo() && barCount() == 2,
              "one Undo restores header duplication");
        check(processor->projectEditor().redo() && barCount() == 3,
              "one Redo restores header duplication");
        click(401);
        check(barCount() == 2, "bar-header remove follows resized bar after duplication");
        click(493);
        check(barCount() == 3, "bar-header add appends a bar at tutorial placement");
        click(434);
        check(barCount() == 3, "empty far-right header space no longer activates remove");
        if (width == 1280) saveVisual(*editor, output, "tutorial-bar-header-three.png");

        processor->projectEditor().addBar(0, bsl::BarState::make(4, 4));
        // Four bars at fit zoom: the tutorial hides all three controls.
        for (const float x : { 249.0f, 282.0f, 315.0f }) click(x);
        check(barCount() == 4, "zoomed-out hidden header actions cannot mutate bars");
        if (width == 1280) saveVisual(*editor, output, "tutorial-bar-header-hidden.png");

        juce::MouseWheelDetails zoom {};
        zoom.deltaY = std::log(2.0f) / 1.8f;
        editor->mouseWheelMove(visualEvent(*editor, { 100.0f * scale, 300.0f * scale },
            juce::ModifierKeys(juce::ModifierKeys::altModifier)), zoom);
        juce::MouseWheelDetails scroll {};
        scroll.deltaX = -0.75f; // 6 quarter notes: bar two is partially clipped.
        editor->mouseWheelMove(visualEvent(*editor, { 100.0f * scale, 300.0f * scale }, {}), scroll);
        if (width == 1280) saveVisual(*editor, output, "tutorial-bar-header-scrolled.png");
        click(192);
        check(barCount() == 5, "partially clipped header retains the visible duplicate target");
        check(processor->projectEditor().undo() && barCount() == 4,
              "one Undo restores the scrolled header action");
    }
}

void testCustomSampleAndMasterVisualStates(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& pad = processor->projectState().kit.pads[0];
    pad.customSamples[0].name = "Speshel Kick.wav";
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    int visibleLayers = 0;
    for (auto* child : editor->getChildren())
        visibleLayers += child->isVisible() && child->getComponentID() == "sample.layer";
    check(visibleLayers == 0, "custom sample display hides both factory-layer selectors");
    auto* mix = editor->findChildWithID("sound.4");
    check(mix != nullptr && !mix->isVisible(), "custom sample display hides factory layer mixing");
    const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
    const auto background = snapshot.getPixelAt(410, 700);
    check(background.getSaturation() < 0.75f && background.getBrightness() < 0.25f,
          "custom sample tile uses the manual's dark background");
    int greenPixels = 0;
    for (int y = 612; y < 704; ++y)
        for (int x = 1233; x < 1249; ++x)
        {
            const auto colour = snapshot.getPixelAt(x, y);
            greenPixels += colour.getGreen() > colour.getRed() * 1.4f
                        && colour.getGreen() > colour.getBlue() * 1.4f;
        }
    check(greenPixels == 0, "master fader does not display fabricated green audio levels at silence");
    saveVisual(*editor, output, "custom-sample.png");
}

void testEmbeddedLayerVisualStateAndHistory(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& pad = processor->projectState().kit.pads[0];
    pad.customSampleLayered = true;
    pad.customSamples[0].name = "Embedded Body.wav";
    pad.customSamples[0].sampleRate = 48000.0;
    pad.customSamples[1].name = "Embedded Click.wav";
    pad.customSamples[1].sampleRate = 96000.0;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);

    int visibleLayers = 0;
    bool bodyLabel = false;
    bool clickLabel = false;
    for (auto* child : editor->getChildren())
        if (child->isVisible() && child->getComponentID() == "sample.layer")
            if (auto* button = dynamic_cast<juce::TextButton*>(child))
            {
                ++visibleLayers;
                bodyLabel = bodyLabel || button->getButtonText() == "Embedded Body.wav";
                clickLabel = clickLabel || button->getButtonText() == "Embedded Click.wav";
            }
    check(visibleLayers == 2 && bodyLabel && clickLabel,
          "layered embedded samples expose both named layer selectors");
    auto* mix = editor->findChildWithID("sound.4");
    check(mix != nullptr && mix->isVisible() && mix->isEnabled(),
          "layered embedded samples keep the documented Mix control available");
    saveVisual(*editor, output, "embedded-layer-controls.png");

    processor->projectEditor().checkpoint();
    pad.customSamples[1].name = "Edited Click.wav";
    pad.customSamples[1].sampleRate = 88200.0;
    check(processor->restoreProjectHistory(false)
              && processor->projectState().kit.pads[0].customSamples[0].sampleRate == 48000.0
              && processor->projectState().kit.pads[0].customSamples[1].name == "Embedded Click.wav"
              && processor->projectState().kit.pads[0].customSamples[1].sampleRate == 96000.0,
          "undo restores both embedded-layer identities and playback rates");
    check(processor->restoreProjectHistory(true)
              && processor->projectState().kit.pads[0].customSamples[0].sampleRate == 48000.0
              && processor->projectState().kit.pads[0].customSamples[1].name == "Edited Click.wav"
              && processor->projectState().kit.pads[0].customSamples[1].sampleRate == 88200.0,
          "redo restores the edited second embedded layer without changing layer one");
}

template <typename Component>
Component* childWithId(juce::Component& owner, const juce::String& id)
{
    return dynamic_cast<Component*>(owner.findChildWithID(id));
}


void testMonoButtonEditsOnlySelectedPadAndSupportsUndo(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true); // JUCE hit testing requires a visible root component.
    auto* mono = childWithId<juce::TextButton>(*editor, "sample.mono");
    check(mono != nullptr, "sampler exposes the documented Mono control");
    if (mono == nullptr) return;
    check(mono->isVisible() && !mono->getToggleState(), "Mono starts disabled for older projects");
    for (const int width : { 960, 1280, 1920 })
    {
        editor->setSize(width, width * 9 / 16);
        const float scale = static_cast<float>(width) / 1280.0f;
        check(editor->getComponentAt(mono->getBounds().getCentre()) == mono,
              "Mono header button is reachable without another control covering it");
        for (const auto point : { juce::Point<float>(419, 539), juce::Point<float>(451, 539) })
        {
            auto* sibling = dynamic_cast<juce::TextButton*>(editor->getComponentAt((point * scale).roundToInt()));
            check(sibling != nullptr && sibling != mono
                      && sibling->getY() == mono->getY() && sibling->getHeight() == mono->getHeight()
                      && !sibling->getBounds().intersects(mono->getBounds()),
                  "Mono shares the M/S header row without covering either button");
        }
        for (const auto* child : editor->getChildren())
            if (child->getComponentID() == "sample.layer")
                check(!mono->getBounds().intersects(child->getBounds()),
                      "Mono header control leaves both sample selectors unobstructed");
    }
    editor->setSize(1280, 720);
    const auto click = visualEvent(*editor, mono->getBounds().getCentre().toFloat())
                           .getEventRelativeTo(mono);
    static_cast<juce::Component*>(mono)->mouseDown(click);
    static_cast<juce::Component*>(mono)->mouseUp(click);
    check(mono->getToggleState() && processor->projectState().kit.pads[0].mono
              && !processor->projectState().kit.pads[1].mono,
          "Mono click updates the selected pad only");
    saveVisual(*editor, output, "mono-enabled.png");
    check(processor->projectEditor().undo() && !processor->projectState().kit.pads[0].mono,
          "Mono is included in project undo");
}

void testRoutingLabelTogglesAndTracksHost(const juce::File& output)
{
    struct Listener final : juce::AudioProcessorParameter::Listener
    {
        std::vector<bool> gestures;
        void parameterValueChanged(int, float) override {}
        void parameterGestureChanged(int, bool starting) override { gestures.push_back(starting); }
    } listener;
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* routing = childWithId<juce::TextButton>(*editor, "routing.mode");
    check(routing != nullptr, "routing uses the manual's single-click text toggle");
    if (routing == nullptr) return;
    auto* parameter = processor->parameters().getParameter("routing");
    parameter->addListener(&listener);
    check(routing->getButtonText() == "Stereo" && !routing->getToggleState(),
          "routing initially shows Stereo");
    const auto click = visualEvent(*editor, routing->getBounds().getCentre().toFloat());
    static_cast<juce::Component*>(routing)->mouseDown(click);
    static_cast<juce::Component*>(routing)->mouseUp(click);
    check(routing->getToggleState() && routing->getButtonText() == "Multi"
          && parameter->getValue() == 1.0f,
          "one routing click selects Multi and updates the host");
    check(listener.gestures == std::vector<bool>({true, false}),
          "routing click reports one complete host automation gesture");
    saveVisual(*editor, output, "routing-multi.png");
    listener.gestures.clear();
    const auto reset = visualEvent(*editor, routing->getBounds().getCentre().toFloat(),
        juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
    static_cast<juce::Component*>(routing)->mouseDown(reset);
    static_cast<juce::Component*>(routing)->mouseUp(reset);
    check(!routing->getToggleState() && routing->getButtonText() == "Stereo"
              && parameter->getValue() == 0.0f,
          "Alt-click resets routing to Stereo");
    check(listener.gestures == std::vector<bool>({true, false}),
          "routing reset reports exactly one complete host automation gesture");
    listener.gestures.clear();
    static_cast<juce::Component*>(routing)->mouseDown(reset);
    static_cast<juce::Component*>(routing)->mouseUp(reset);
    check(!routing->getToggleState() && parameter->getValue() == 0.0f
              && listener.gestures.empty(),
          "Alt-click at default routing is a no-op without a host gesture");
    parameter->setValueNotifyingHost(1.0f);
    check(routing->getToggleState() && routing->getButtonText() == "Multi",
          "host can restore Multi after a routing reset");
    parameter->setValueNotifyingHost(0.0f);
    check(!routing->getToggleState() && routing->getButtonText() == "Stereo",
          "host routing changes update the displayed label");
    check(listener.gestures.empty(), "host routing recall does not emit a touch gesture");
    saveVisual(*editor, output, "routing-stereo.png");
    parameter->removeListener(&listener);
}

void testRandomizerTabRestoresSoundPanel()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);

    auto* dice = childWithId<juce::TextButton>(*editor, "brush.dice");
    check(dice != nullptr, "randomizer test locates dice brush");
    if (dice == nullptr)
        return;
    dice->onClick();
    check(childWithId<juce::Slider>(*editor, "random.0") != nullptr,
          "dice brush exposes randomizer controls");

    editor->keyPressed(juce::KeyPress(juce::KeyPress::tabKey));
    auto* soundAfterFirstTab = childWithId<juce::Slider>(*editor, "sound.0");
    check(soundAfterFirstTab != nullptr && soundAfterFirstTab->isVisible(),
          "Tab from randomizer returns the sound panel with the drum brush");

    editor->keyPressed(juce::KeyPress(juce::KeyPress::tabKey));
    auto* randomAfterSecondTab = childWithId<juce::Slider>(*editor, "random.0");
    check(randomAfterSecondTab != nullptr && randomAfterSecondTab->isVisible(),
          "repeated Tab restores randomizer panel with the randomizer brush");

    for (const bool usePadKeys : { true, false })
    {
        dice->onClick();
        if (usePadKeys)
        {
            editor->keyPressed(juce::KeyPress('a', {}, 'a'));
            editor->keyPressed(juce::KeyPress('s', {}, 's'));
        }
        else
        {
            auto* drum = childWithId<juce::TextButton>(*editor, "brush.drum");
            check(drum != nullptr, "Tab regression locates drum brush");
            if (drum == nullptr) return;
            drum->onClick();
            drum->onClick();
        }
        editor->keyPressed(juce::KeyPress(juce::KeyPress::tabKey));
        auto* restored = childWithId<juce::Slider>(*editor, "random.0");
        check(restored != nullptr && restored->isVisible(),
              usePadKeys ? "Tab remembers last brush after successive pad shortcuts"
                         : "Tab remembers last brush after repeated drum selection");
    }
}

void testRandomizerTriggerModuleToggleIsIndependent(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& settings = processor->projectState().randomizer;
    settings.slicingEnabled = false;
    settings.noteSelectionEnabled = true;
    settings.triggeringEnabled = true;
    settings.velocityEnabled = false;
    settings.fillEmptyOnly = true;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);

    auto* dice = childWithId<juce::TextButton>(*editor, "brush.dice");
    check(dice != nullptr, "trigger-module test locates dice brush");
    if (dice == nullptr)
        return;
    dice->onClick();

    auto* triggerEnabled = childWithId<juce::TextButton>(*editor, "random.module.2");
    check(triggerEnabled != nullptr && triggerEnabled->isVisible(),
          "randomizer exposes a visible Step Triggering enable control");
    if (triggerEnabled == nullptr || !triggerEnabled->isVisible())
        return;

    triggerEnabled->onClick();
    check(!settings.triggeringEnabled, "Step Triggering control disables triggering");
    check(!settings.slicingEnabled && settings.noteSelectionEnabled
              && !settings.velocityEnabled && settings.fillEmptyOnly,
          "Step Triggering control preserves other randomizer submodules");

    triggerEnabled->onClick();
    check(settings.triggeringEnabled, "Step Triggering control re-enables triggering");
    check(!settings.slicingEnabled && settings.noteSelectionEnabled
              && !settings.velocityEnabled && settings.fillEmptyOnly,
          "Step Triggering re-enable preserves other randomizer submodules");
    saveVisual(*editor, output, "randomizer-modules.png");
}

void testDisabledRandomizerModules(const juce::File& output)
{
    // Original 1.6.2 captures 07..12 in randomizer-disabled-original:
    // body input is blocked, the complete body is half-bright, pads still work.
    for (const auto wrapper : {juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3})
    {
        auto processor = makeProcessorForWrapper(wrapper);
        auto& settings = processor->projectState().randomizer;
        settings.noteSelectionEnabled = settings.slicingEnabled = true;
        settings.triggeringEnabled = settings.velocityEnabled = true;
        settings.triggerChance = 0.65f;
        settings.minimumVelocity = 18.0f / 127.0f;
        // Start away from every Alt-click default so a reset is observable.
        settings.spacing = 0.8f;
        settings.maximumVelocity = 0.9f;
        settings.selectedPads = {0};
        settings.selectedSubdivisions = {1, 2, 4, 8};
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        childWithId<juce::TextButton>(*editor, "brush.dice")->onClick();
        const auto directory = output.getChildFile(
            wrapper == juce::AudioProcessor::wrapperType_VST3 ? "randomizer-vst3" : "randomizer-standalone");
        check(directory.createDirectory().wasOk(), "create randomizer module screenshots directory");
        const auto enabledImage = editor->createComponentSnapshot(editor->getLocalBounds());
        saveVisual(*editor, directory, "enabled.png");
        for (int module = 0; module < 4; ++module)
        {
            auto* toggle = childWithId<juce::TextButton>(*editor, "random.module." + juce::String(module));
            toggle->onClick();
            check(toggle->isEnabled(), "disabled module retains its enable switch");
            for (auto* control : BeatScholarLinuxEditorTestAccess::randomizerBody(*editor, module))
            {
                check(!control->isEnabled(), "disabled randomizer body rejects interaction");
                const auto event = visualEvent(*editor, control->getBounds().getCentre().toFloat())
                                       .getEventRelativeTo(control);
                if (dynamic_cast<juce::TextButton*>(control) != nullptr)
                {
                    control->mouseDown(event);
                    control->mouseUp(event);
                }
                if (auto* slider = dynamic_cast<juce::Slider*>(control))
                {
                    const auto value = slider->getValue();
                    editor->mouseDown(visualEvent(*editor, slider->getBounds().getCentre().toFloat(),
                        juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier)
                        .getEventRelativeTo(slider));
                    check(slider->getValue() == value, "Alt-click cannot reset a disabled randomizer slider");
                    editor->mouseDoubleClick(event);
                    check(!childWithId<juce::TextEditor>(*editor, "control.value")->isVisible(),
                          "disabled randomizer slider cannot open numeric entry");
                }
            }
        }
        check(settings.selectedPads == std::vector<std::uint8_t>{0}
                  && settings.selectedSubdivisions == std::vector<std::size_t>({1, 2, 4, 8})
                  && !settings.fillEmptyOnly,
              "disabled buttons preserve selections and Fill Empty");
        const auto disabledImage = editor->createComponentSnapshot(editor->getLocalBounds());
        for (const auto region : { juce::Rectangle<int>(412, 588, 113, 120),
                                  juce::Rectangle<int>(546, 588, 163, 120),
                                  juce::Rectangle<int>(731, 588, 142, 120),
                                  juce::Rectangle<int>(894, 588, 158, 120) })
        {
            bool halfBright = true;
            for (int y = region.getY(); y < region.getBottom(); y += 3)
                for (int x = region.getX(); x < region.getRight(); x += 3)
                {
                    const auto on = enabledImage.getPixelAt(x, y);
                    const auto off = disabledImage.getPixelAt(x, y);
                    halfBright = halfBright && std::abs(off.getRed() * 2 - on.getRed()) <= 2
                        && std::abs(off.getGreen() * 2 - on.getGreen()) <= 2
                        && std::abs(off.getBlue() * 2 - on.getBlue()) <= 2;
                }
            check(halfBright, "disabled module dims its complete body once to half brightness");
        }
        saveVisual(*editor, directory, "disabled.png");
        auto* pad = childWithId<juce::TextButton>(*editor, "pad.1");
        check(pad != nullptr && pad->isEnabled(), "pad bank stays interactive with Drum Selection disabled");
        if (pad != nullptr) pad->onClick();
        check(settings.selectedPads == std::vector<std::uint8_t>({0, 1}),
              "disabled Drum Selection still permits individual pad selection");
        for (int module = 0; module < 4; ++module)
        {
            childWithId<juce::TextButton>(*editor, "random.module." + juce::String(module))->onClick();
            for (int other = 0; other < 4; ++other)
                for (auto* control : BeatScholarLinuxEditorTestAccess::randomizerBody(*editor, other))
                    check(control->isEnabled() == (other <= module), "modules re-enable independently");
        }
        // Every setup value above differs from its Alt-click default, so each
        // reset below is observable once the module is enabled again.
        const float altDefaults[4] = {0.5f, 0.5f, 0.4f, 1.0f};
        const float* altValues[4] = {&settings.triggerChance, &settings.spacing,
                                     &settings.minimumVelocity, &settings.maximumVelocity};
        for (int index = 0; index < 4; ++index)
        {
            auto* slider = childWithId<juce::Slider>(*editor, "random." + juce::String(index));
            editor->mouseDown(visualEvent(*editor, slider->getBounds().getCentre().toFloat(),
                juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier)
                .getEventRelativeTo(slider));
            check(std::abs(*altValues[index] - altDefaults[index]) < 1e-6f,
                  "re-enabled randomizer slider accepts Alt-click reset");
        }
        for (int module = 0; module < 4; ++module)
            childWithId<juce::TextButton>(*editor, "random.module." + juce::String(module))->onClick();
        childWithId<juce::TextButton>(*editor, "brush.drum")->onClick();
        for (int index = 0; index < 4; ++index)
            check(childWithId<juce::Slider>(*editor, "sound." + juce::String(index))->isEnabled(),
                  "returning to sampler restores shared controls despite disabled Randomizer modules");
    }
}

void testRandomizerFillEmptyIsClickToggle(const juce::File& output)
{
    for (const int width : { 960, 1280 })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 9 / 16);
        editor->setVisible(true);
        childWithId<juce::TextButton>(*editor, "brush.dice")->onClick();
        const auto centre = juce::Point<float>(838.0f, 630.0f) * (static_cast<float>(width) / 1280.0f);
        auto* control = editor->getComponentAt(centre.toInt());
        check(control != nullptr && control != editor.get(), "Fill Empty has a visible control");
        if (control == nullptr || control == editor.get()) continue;
        const auto click = visualEvent(*editor, centre).getEventRelativeTo(control);
        control->mouseDown(click);
        control->mouseUp(click);
        check(processor->projectState().randomizer.fillEmptyOnly,
              "one click enables Fill Empty without dragging");
        check(processor->projectEditor().canUndo(), "Fill Empty click creates an undo checkpoint");
        if (width == 1280) saveVisual(*editor, output, "randomizer-fill-empty.png");
        childWithId<juce::TextButton>(*editor, "toolbar.undo")->onClick();
        check(!processor->projectState().randomizer.fillEmptyOnly, "undo restores Fill Empty off");
        childWithId<juce::TextButton>(*editor, "toolbar.redo")->onClick();
        check(processor->projectState().randomizer.fillEmptyOnly, "redo restores Fill Empty on");
        childWithId<juce::Slider>(*editor, "random.0")->setValue(0.7, juce::sendNotificationSync);
        check(processor->projectState().randomizer.fillEmptyOnly,
              "changing Trigger Chance preserves Fill Empty state");
        control->mouseDown(click);
        control->mouseUp(click);
        check(!processor->projectState().randomizer.fillEmptyOnly,
              "a second click disables Fill Empty without dragging");
    }
}

void testRandomizerPadSelectionIsUndoable()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);

    auto* dice = childWithId<juce::TextButton>(*editor, "brush.dice");
    auto* kick = childWithId<juce::TextButton>(*editor, "pad.0");
    check(dice != nullptr && kick != nullptr, "pad-selection test locates editor controls");
    if (dice == nullptr || kick == nullptr)
        return;
    dice->onClick();
    check(!processor->projectEditor().canUndo(),
          "entering randomizer mode does not create an unrelated undo step");

    kick->onClick();
    const auto& selected = processor->projectState().randomizer.selectedPads;
    check(selected == std::vector<std::uint8_t> { 0 },
          "randomizer pad click selects Kick");
    check(processor->projectEditor().canUndo(),
          "randomizer pad selection creates an undo checkpoint");
    check(processor->projectEditor().undo(), "randomizer pad selection can be undone");
    check(processor->projectState().randomizer.selectedPads.empty(),
          "undo restores the prior randomizer pad selection");
}

void testRandomizerAllSelectsOnlyCurrentSlicePage()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    auto* dice = childWithId<juce::TextButton>(*editor, "brush.dice");
    check(dice != nullptr, "slice-page test locates randomizer brush");
    if (dice == nullptr) return;
    dice->onClick();
    const auto click = [&](juce::Point<int> point, const juce::String& caption) {
        auto* button = dynamic_cast<juce::TextButton*>(editor->getComponentAt(point));
        const bool found = button != nullptr && button->getButtonText() == caption;
        check(found, "slice-page control is visible and reachable");
        if (found) button->onClick();
        return found;
    };
    if (!click({ 602, 602 }, "Clear") || !click({ 692, 663 }, "")
        || !click({ 653, 602 }, "All")) return;
    const auto& selected = processor->projectState().randomizer.selectedSubdivisions;
    check(selected == std::vector<std::size_t> { 10, 11, 12, 13, 14, 15, 16, 17, 18 },
          "All selects only the nine subdivisions on the visible second page");
    if (!click({ 692, 663 }, "") || !click({ 653, 602 }, "All")
        || !click({ 653, 602 }, "All")) return;
    check(selected == std::vector<std::size_t> { 10, 11, 12, 13, 14, 15, 16, 17, 18,
                                               19, 20, 21, 22, 23, 24, 25, 26, 27 },
          "page All retains earlier selections without adding duplicates");
    // Complete the manual's 45-value range through the actual page controls.
    for (int page = 0; page < 3; ++page)
        if (!click({ 692, 663 }, "") || !click({ 653, 602 }, "All")) return;
    auto sorted = selected;
    std::sort(sorted.begin(), sorted.end());
    std::vector<std::size_t> expected;
    for (std::size_t value = 1; value <= 45; ++value) expected.push_back(value);
    check(sorted == expected, "all five pages expose exactly subdivisions 1 through 45");
    if (!click({ 602, 602 }, "Clear")) return;
    check(selected.empty(), "Clear removes selections from every subdivision page");
}

void configureExportPattern(bsl::ProjectState& state, int numerator, int denominator,
                            const juce::String& name, bool empty, bool finalTriplet)
{
    auto& pattern = state.patterns.front();
    pattern.name = name.toStdString();
    pattern.bars = { bsl::BarState::make(numerator, denominator) };
    pattern.lanes = { bsl::LaneState::make(static_cast<std::size_t>(numerator)) };
    for (auto& beat : pattern.lanes.front().beats)
    {
        beat = bsl::BeatState::withSubdivision(1, 0, 1.0f);
        beat.slices.front().enabled = false;
    }
    if (empty)
        return;
    if (finalTriplet)
    {
        auto& finalBeat = pattern.lanes.front().beats.back();
        finalBeat = bsl::BeatState::withSubdivision(3, 0, 1.0f);
        for (auto& slice : finalBeat.slices)
            slice.enabled = false;
        finalBeat.slices.back().enabled = true;
    }
    else
    {
        pattern.lanes.front().beats.front().slices.front().enabled = true;
    }
}

void testPatternMidiExportPreservesNameAndMeterDuration(const juce::File& output)
{
    struct Case
    {
        int numerator;
        int denominator;
        const char* name;
        bool empty;
        bool finalTriplet;
        double swing = 0.0;
    };
    constexpr std::array cases {
        Case { 3, 8, "Sparse 3-8", false, false },
        Case { 7, 16, "Late 7-16", false, true },
        Case { 1, 16, "Swung 1-16", false, true, 200.0 },
        Case { 3, 8, "Empty 3-8", true, false },
        Case { 7, 16, "Empty 7-16", true, false },
        Case { 5, 8, "Malyan / 5:8 — café?!", false, false },
    };
    constexpr double ticksPerQuarter = 960.0;
    for (const auto test : cases)
    {
        BeatScholarLinuxProcessor processor;
        configureExportPattern(processor.projectState(), test.numerator, test.denominator,
                               juce::String::fromUTF8(test.name), test.empty, test.finalTriplet);
        processor.projectState().global.swingPercent = test.swing;
        BeatScholarLinuxEditor editor(processor);

        // Proposed public test seam: writer accepts an explicit directory rather
        // than writing into ~/.cache during tests.
        const auto file = editor.writePatternMidi(0, output.getChildFile("midi-export"));
        check(file.existsAsFile(), "empty and sparse patterns export MIDI files");
        juce::FileInputStream input(file);
        juce::MidiFile midi;
        check(input.openedOk() && midi.readFrom(input) && midi.getNumTracks() == 1,
              "exported pattern is a readable single-track MIDI file");
        if (midi.getNumTracks() != 1)
            continue;
        const auto* track = midi.getTrack(0);
        const auto expectedEnd = static_cast<double>(test.numerator) * 4.0
                                 / static_cast<double>(test.denominator) * ticksPerQuarter;
        bool hasName = false;
        bool hasEnd = false;
        double endTick = -1.0;
        double latestNoteOff = -1.0;
        double latestNoteOn = -1.0;
        for (int index = 0; index < track->getNumEvents(); ++index)
        {
            const auto& message = track->getEventPointer(index)->message;
            if (message.isTrackNameEvent())
                hasName = message.getTextFromTextMetaEvent() == juce::String::fromUTF8(test.name);
            if (message.isEndOfTrackMetaEvent())
            {
                hasEnd = true;
                endTick = message.getTimeStamp();
            }
            if (message.isNoteOn())
            {
                latestNoteOn = message.getTimeStamp();
                check(latestNoteOn >= 0.0 && latestNoteOn < expectedEnd,
                      "exported note-on lies inside the complete clip");
            }
            if (message.isNoteOff())
            {
                check(latestNoteOn >= 0.0 && message.getTimeStamp() >= latestNoteOn,
                      "exported note-off follows its single enabled note-on");
                latestNoteOff = std::max(latestNoteOff, message.getTimeStamp());
            }
        }
        check(hasName, "exported MIDI carries the pattern name as track metadata");
        check(hasEnd && std::abs(endTick - expectedEnd) < 1.0e-9,
              "exported MIDI ends at the complete meter-defined pattern duration");
        check(latestNoteOff <= expectedEnd,
              "exported final note-off is clamped to the end-of-track tick");
        if (test.swing == 200.0)
            check(latestNoteOn == 10.0 && latestNoteOff == 56.0,
                  "swung short-meter MIDI retains a playable note and the cyclic start position");
    }
}
void testDrumBrushDoesNotInheritSubdivision()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.patterns.front().lanes = { bsl::LaneState::make(4) };
    state.ui.selectedPad = 15;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);

    // The public keyboard path selects a non-default subdivision. The
    // subsequent explicit Drum selection must take precedence for the click.
    check(editor->keyPressed(juce::KeyPress('4', {}, '4')),
          "4 selects a four-slice subdivision");
    auto* drum = childWithId<juce::TextButton>(*editor, "brush.drum");
    check(drum != nullptr, "drum/subdivision test locates Drum brush");
    if (drum == nullptr)
        return;
    drum->onClick();

    const auto click = visualEvent(*editor, { 196.0f, 306.0f });
    editor->mouseDown(click);
    editor->mouseUp(click);
    const auto& beat = state.patterns.front().lanes.front().beats.front();
    check(beat.slices.size() == 1,
          "Drum brush places/replaces instead of retaining the prior slicer subdivision");
    check(beat.slices.front().enabled && beat.slices.front().padIndex == 15,
          "Drum brush still applies the selected pad");
}

void testTogglingNoteRemembersVelocity()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    state.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(3, 7, 0.3f);
    state.ui.selectedPad = 7;
    state.global.defaultVelocity = 0.8f;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    const auto original = state.patterns[0].lanes[0].beats;
    const auto click = visualEvent(*editor, { 150.0f, 335.0f });
    editor->mouseDown(click);
    editor->mouseUp(click);
    check(!state.patterns[0].lanes[0].beats[0].slices[0].enabled,
          "Drum click disables the targeted note");
    editor->mouseDown(click);
    editor->mouseUp(click);
    check(state.patterns[0].lanes[0].beats == original,
          "off/on restores the note with its remembered velocity and untouched neighbours");
    state.ui.selectedPad = 15;
    editor->mouseDown(click);
    editor->mouseUp(click);
    const auto& replacement = state.patterns[0].lanes[0].beats[0].slices[0];
    check(replacement.enabled && replacement.padIndex == 15 && replacement.velocity == 0.8f,
          "placing a different pad still uses the default velocity");
}

void testFreshNoteUsesDefaultAndKeepsItAfterRecall()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    state.ui.selectedPad = 0;
    state.global.defaultVelocity = 0.45f;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    const auto click = visualEvent(*editor, { 236.0f, 266.0f });
    editor->mouseDown(click);
    editor->mouseUp(click);
    check(state.patterns[0].lanes[0].beats[0].slices[0].velocity == 0.45f,
          "a fresh cell with the same pad identity uses the current toolbar default");
    editor->mouseDown(click);
    editor->mouseUp(click);
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    editor.reset();
    state.global.defaultVelocity = 0.9f;
    editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    const auto recalledClick = visualEvent(*editor, { 236.0f, 266.0f });
    editor->mouseDown(recalledClick);
    editor->mouseUp(recalledClick);
    const auto& restored = state.patterns[0].lanes[0].beats[0].slices[0];
    check(restored.enabled && restored.velocity == 0.45f,
          "off/on after host recall remembers the note instead of the changed default");
}

void testShiftBeatFillOverridesBrushAndRemembersVelocities()
{
    for (const char* brush : { "brush.drum", "brush.slicer", "brush.dice", "brush.velocity" })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto& state = processor->projectState();
        state.patterns[0].lanes = { bsl::LaneState::make(4) };
        state.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(3, 7, 0.3f);
        state.patterns[0].lanes[0].beats[0].slices[1].enabled = false;
        state.ui.selectedPad = 7;
        state.randomizer.selectedSubdivisions = {5};
        state.randomizer.triggerChance = 1.0f;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        editor->keyPressed(juce::KeyPress('5', {}, '5'));
        auto* button = childWithId<juce::TextButton>(*editor, brush);
        check(button != nullptr, "Shift-beat test locates active brush");
        if (button == nullptr) continue;
        button->onClick();
        const auto original = state.patterns[0].lanes[0].beats;
        auto filled = original;
        for (auto& slice : filled[0].slices) slice.enabled = true;
        auto empty = original;
        for (auto& slice : empty[0].slices) slice.enabled = false;
        const auto click = visualEvent(*editor, { 236.0f, 266.0f },
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::shiftModifier));
        editor->mouseDown(click);
        editor->mouseUp(click);
        check(state.patterns[0].lanes[0].beats == filled,
              juce::String(brush) + ": Shift fills a mixed beat without reslicing or changing remembered velocities");
        editor->mouseDown(click);
        editor->mouseUp(click);
        check(state.patterns[0].lanes[0].beats == empty,
              juce::String(brush) + ": Shift empties a filled beat uniformly");
        check(processor->projectEditor().undo() && state.patterns[0].lanes[0].beats == filled,
              "one undo restores the filled beat");
        check(processor->projectEditor().undo() && state.patterns[0].lanes[0].beats == original,
              "second undo restores the original mixed beat");
    }
}

void testShiftLaneResetOverridesActiveBrush()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.patterns.front().lanes = { bsl::LaneState::make(4) };
    for (auto& beat : state.patterns.front().lanes.front().beats)
        beat = bsl::BeatState::withSubdivision(3, 7, 0.5f);
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);

    auto* slicer = childWithId<juce::TextButton>(*editor, "brush.slicer");
    check(slicer != nullptr, "Shift-reset test locates Slicer brush");
    if (slicer == nullptr)
        return;
    slicer->onClick();

    const auto shiftClick = visualEvent(*editor, { 20.0f, 306.0f },
        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier
                           | juce::ModifierKeys::shiftModifier));
    editor->mouseDown(shiftClick);
    editor->mouseUp(shiftClick);

    for (const auto& beat : state.patterns.front().lanes.front().beats)
    {
        check(beat.slices.size() == 3,
              "Shift-click Lane Arrow resets without changing its subdivision");
        for (const auto& slice : beat.slices)
            check(!slice.enabled, "Shift-click Lane Arrow resets every slice");
    }
}

void testShiftLaneResetOverridesRandomizer()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.patterns.front().lanes = { bsl::LaneState::make(4) };
    for (auto& beat : state.patterns.front().lanes.front().beats)
        beat = bsl::BeatState::withSubdivision(3, 7, 0.5f);
    state.randomizer.triggerChance = 1.0f;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);

    auto* slicer = childWithId<juce::TextButton>(*editor, "brush.dice");
    check(slicer != nullptr, "Shift-reset test locates Randomizer brush");
    if (slicer == nullptr)
        return;
    slicer->onClick();

    const auto shiftClick = visualEvent(*editor, { 20.0f, 306.0f },
        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier
                           | juce::ModifierKeys::shiftModifier));
    editor->mouseDown(shiftClick);
    editor->mouseUp(shiftClick);

    for (const auto& beat : state.patterns.front().lanes.front().beats)
    {
        check(beat.slices.size() == 3,
              "Shift-click Lane Arrow resets without changing its subdivision");
        for (const auto& slice : beat.slices)
            check(!slice.enabled, "Shift-click Lane Arrow resets every slice");
    }
}

void testBarMeterDragIsOneUndoStep(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->mouseDown(visualEvent(*editor, { 580.0f, 80.0f }));
    for (const float y : { 68.0f, 56.0f, 44.0f })
        editor->mouseDrag(visualEvent(*editor, { 580.0f, y }));
    editor->mouseUp(visualEvent(*editor, { 580.0f, 44.0f }));
    check(processor->projectState().patterns.front().bars.front().numerator == 7,
          "bar meter drag crosses three numerator steps");
    check(processor->projectEditor().undo(), "meter gesture has an undo step");
    const auto& original = processor->projectState().patterns.front();
    check(original.bars.front().numerator == 4 && original.lanes.front().beats.size() == 4,
          "one undo restores the meter and lane contents before the drag gesture");
    check(processor->projectEditor().redo()
              && processor->projectState().patterns.front().bars.front().numerator == 7,
          "one redo restores the full meter drag gesture");
    check(processor->projectEditor().undo(), "restore meter before arrangement-pad edits");
    editor->mouseDown(visualEvent(*editor, { 1190.0f, 146.0f }));
    for (const float y : { 134.0f, 122.0f, 110.0f })
        editor->mouseDrag(visualEvent(*editor, { 1190.0f, y }));
    editor->mouseUp(visualEvent(*editor, { 1190.0f, 110.0f }));
    check(processor->projectState().patterns[0].bars[0].numerator == 7,
          "left number on arrangement bar pad changes the beat count by vertical drag");
    check(processor->projectState().patterns[0].bars[0].denominator == 4,
          "arrangement beat-count drag retains note value");
    check(processor->projectEditor().undo()
              && processor->projectState().patterns[0].bars[0].numerator == 4,
          "arrangement beat-count gesture is one undo step");
    editor->mouseDown(visualEvent(*editor, { 1220.0f, 146.0f }));
    for (const float y : { 246.0f, 326.0f })
        editor->mouseDrag(visualEvent(*editor, { 1220.0f, y }));
    editor->mouseUp(visualEvent(*editor, { 1220.0f, 326.0f }));
    check(processor->projectState().patterns[0].bars[0].denominator == 16,
          "downward arrangement note-value drag increases denominator like the original");
    check(processor->projectState().patterns[0].bars[0].numerator == 4,
          "arrangement note-value drag retains beat count");
    const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
    auto stream = output.getChildFile("arrangement-meter-drag.png").createOutputStream();
    if (stream) { stream->setPosition(0); stream->truncate(); }
    check(stream && juce::PNGImageFormat().writeImageToStream(snapshot, *stream),
          "capture arrangement meter after actual drag");
    check(processor->projectEditor().undo()
              && processor->projectState().patterns[0].bars[0].denominator == 4,
          "arrangement note-value gesture is one undo step");
    // Replay the original's chronological probes. Reinitializing from the
    // displayed denominator after each drag fails this sequence.
    for (const auto [upwardPixels, expected] : std::array<std::pair<int, int>, 6> {
             {{12, 4}, {48, 4}, {-48, 4}, {100, 2}, {-100, 8}, {-12, 8}} })
    {
        const juce::Point<float> start { 1220.0f, 146.0f };
        const auto end = start.translated(0.0f, -static_cast<float>(upwardPixels));
        editor->mouseDown(visualEvent(*editor, start));
        editor->mouseDrag(visualEvent(*editor, end));
        editor->mouseUp(visualEvent(*editor, end));
        check(processor->projectState().patterns[0].bars[0].denominator == expected,
              "denominator preserves fractional drag position like the original captures");
    }
    check(processor->projectEditor().undo()
              && processor->projectState().patterns[0].bars[0].denominator == 2,
          "subthreshold denominator gesture creates no extra undo step");

    // Original meter-switch-{up50,down25}.png: switching A -> B -> A
    // discards a subthreshold upward drag before the next downward drag.
    auto switchProcessor = std::make_unique<BeatScholarLinuxProcessor>();
    check(switchProcessor->projectEditor().addPattern(), "create second meter-switch pattern");
    switchProcessor->selectPatternFromUi(0);
    auto switchEditor = std::make_unique<BeatScholarLinuxEditor>(*switchProcessor);
    switchEditor->setSize(1280, 720);
    const auto dragDenominator = [&](float upwardPixels) {
        const juce::Point<float> start { 1220.0f, 146.0f };
        const auto end = start.translated(0.0f, -upwardPixels);
        switchEditor->mouseDown(visualEvent(*switchEditor, start));
        switchEditor->mouseDrag(visualEvent(*switchEditor, end));
        switchEditor->mouseUp(visualEvent(*switchEditor, end));
    };
    dragDenominator(50.0f);
    check(switchProcessor->projectState().patterns[0].bars[0].denominator == 4,
          "partial upward denominator drag leaves displayed quarter note");
    for (const auto index : { 1, 0 })
    {
        switchProcessor->selectPatternFromUi(index);
        BeatScholarLinuxEditorTestAccess::tick(*switchEditor);
    }
    dragDenominator(-25.0f);
    check(switchProcessor->projectState().patterns[0].bars[0].denominator == 8,
          "pattern switch resets fractional denominator drag like original");

    // Original reconstruction-{up50,addbar,down25}.png: adding a bar
    // also reconstructs the denominator control and discards its fraction.
    for (const auto index : { 1, 0 })
    {
        switchProcessor->selectPatternFromUi(index);
        BeatScholarLinuxEditorTestAccess::tick(*switchEditor);
    }
    dragDenominator(50.0f);
    check(switchProcessor->projectState().patterns[0].bars[0].denominator == 8,
          "partial upward eighth-note drag remains eighth-note");
    check(switchProcessor->projectEditor().addBar(0, { 4, 8 }),
          "add bar for denominator reconstruction probe");
    BeatScholarLinuxEditorTestAccess::tick(*switchEditor);
    dragDenominator(-25.0f);
    check(switchProcessor->projectState().patterns[0].bars[0].denominator == 16,
          "adding a bar resets fractional denominator drag like original");
}

void testArrowTransformRequiresClick()
{
    for (const auto key : { juce::KeyPress::leftKey, juce::KeyPress::rightKey, juce::KeyPress::downKey })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto& pattern = processor->projectState().patterns[0];
        pattern.lanes = { bsl::LaneState::make(4) };
        auto& beat = pattern.lanes[0].beats[0];
        beat = bsl::BeatState::withSubdivision(3, 2, 0.7f);
        beat.slices[1].padIndex = 5;
        beat.slices[2].padIndex = 8;
        const auto original = beat;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        const auto event = visualEvent(*editor, { 236.0f, 266.0f });
        editor->mouseDown(event);
        editor->mouseUp(event);
        const auto clicked = processor->projectState().patterns[0].lanes[0].beats[0];
        check(clicked != original, "ordinary beat click changes the target note");
        editor->keyPressed(juce::KeyPress(key));
        check(processor->projectState().patterns[0].lanes[0].beats[0] == clicked,
              "bare arrow after a completed click does not transform the last beat");
        check(processor->projectEditor().undo()
                  && processor->projectState().patterns[0].lanes[0].beats[0] == original
                  && !processor->projectEditor().canUndo(),
              "bare arrow adds no history beyond the ordinary click");
    }
}

// Manual p17 and Samples & Sounds 2:23-2:40: the folder opens a chooser
// directly; X restores the factory sample. Exercise the actual async dialog
// on the isolated Linux display, where JUCE uses its built-in file browser.
class TutorialSampleChooserTests final : private juce::Timer
{
public:
    explicit TutorialSampleChooserTests(const juce::File& output) : output_(output)
    {
        const auto bytes = constantPcm16Wav(48000, 4096);
        sample_ = output.getChildFile("tutorial-chooser.wav");
        check(sample_.replaceWithData(bytes.data(), bytes.size()), "write synthetic chooser fixture");
        expectedHash_ = juce::SHA256(bytes.data(), bytes.size()).toHexString().toStdString();
        editor_ = std::make_unique<BeatScholarLinuxEditor>(processor_);
        editor_->setSize(1280, 720);
        window_.setContentNonOwned(editor_.get(), true);
    }

    ~TutorialSampleChooserTests() override { window_.clearContentComponent(); }

    void start(std::function<void()> done)
    {
        done_ = std::move(done);
        if (juce::FileChooser::isPlatformDialogAvailable())
        {
            std::cout << "SKIP: tutorial chooser requires JUCE's built-in dialog (no native picker)\n";
            done_();
            return;
        }
        before_ = processor_.projectState();
        revision_ = processor_.projectEditor().revision();
        window_.setVisible(true);
        window_.toFront(true);
        startTimer(100);
    }

private:
    static bool samePad(const bsl::PadState& actual, const bsl::PadState& expected)
    {
        auto a = bsl::ProjectState::makeDefault();
        auto b = a;
        a.kit.pads[0] = actual;
        b.kit.pads[0] = expected;
        return bsl::statecodec::encode(a) == bsl::statecodec::encode(b);
    }

    static bool samePads(const bsl::KitState& actual, const bsl::KitState& expected)
    {
        auto a = bsl::ProjectState::makeDefault();
        auto b = a;
        a.kit = actual;
        b.kit = expected;
        return bsl::statecodec::encode(a) == bsl::statecodec::encode(b);
    }

    static juce::FileBrowserComponent* findBrowser(juce::Component& component)
    {
        if (auto* browser = dynamic_cast<juce::FileBrowserComponent*>(&component)) return browser;
        for (auto* child : component.getChildren())
            if (auto* browser = findBrowser(*child)) return browser;
        return nullptr;
    }

    void finish()
    {
        stopTimer();
        window_.setVisible(false);
        done_();
    }

    void timerCallback() override
    {
        if (phase_ == 0)
        {
            auto* folder = childWithId<juce::TextButton>(*editor_, "sample.folder");
            check(folder != nullptr, "sample folder control exists");
            if (folder == nullptr) { finish(); return; }
            factoryFolderBounds_ = folder->getBounds();
            folder->onClick();
            phase_ = 1;
        }
        else if (phase_ == 1)
        {
            dialog_ = dynamic_cast<juce::FileChooserDialogBox*>(juce::Component::getCurrentlyModalComponent());
            auto* browser = dialog_ != nullptr ? findBrowser(*dialog_) : nullptr;
            check(browser != nullptr, "sample folder opens the file chooser directly without an extra menu");
            if (browser == nullptr)
            {
                juce::PopupMenu::dismissAllActiveMenus();
                finish();
                return;
            }
            if (case_ == 0) saveVisual(*dialog_, output_, "tutorial-sample-chooser.png");
            else
            {
                browser->setRoot(sample_.getParentDirectory());
                browser->setFileName(sample_.getFileName());
            }
            if (case_ == 2)
            {
                auto restored = before_;
                restored.kit.pads[0].pitchSemitones = 7.0f;
                const auto bytes = bsl::statecodec::encode(restored);
                processor_.setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
                before_ = processor_.projectState();
                revision_ = processor_.projectEditor().revision();
            }
            phase_ = 2;
        }
        else if (phase_ == 2)
        {
            if (case_ != 0)
            {
                auto* browser = dialog_ != nullptr ? findBrowser(*dialog_) : nullptr;
                check(browser != nullptr && browser->getSelectedFile(0) == sample_,
                      "chooser selects the synthetic WAV before accepting");
            }
            if (dialog_ != nullptr) dialog_->exitModalState(case_ == 0 ? 0 : 1);
            phase_ = 3;
        }
        else
        {
            const auto& pads = processor_.projectState().kit.pads;
            if (case_ == 1)
            {
                check(pads[0].customSamples[0].name == sample_.getFileName().toStdString()
                          && pads[0].customSamples[0].sha256 == expectedHash_
                          && !pads[0].customSamples[0].base64.empty(),
                      "accepting the folder chooser loads and embeds the selected sample");
                for (std::size_t index = 1; index < pads.size(); ++index)
                    check(samePad(pads[index], before_.kit.pads[index]), "folder import preserves every other pad");
                check(processor_.projectEditor().revision() == revision_ + 1,
                      "folder import adds one undo step");
                auto* clear = childWithId<juce::TextButton>(*editor_, "sample.clear");
                check(clear != nullptr && clear->isVisible(), "custom sample exposes the X removal control");
                auto* folder = childWithId<juce::TextButton>(*editor_, "sample.folder");
                // The original custom-sample layout shifts the folder 12 design pixels left.
                check(folder != nullptr && folder->isVisible()
                          && folder->getBounds() == factoryFolderBounds_.translated(-12, 0),
                      "imported sample uses the reference folder position beside the waveform");
                saveVisual(*editor_, output_, "tutorial-sample-loaded.png");
                editor_->setSize(960, 540);
                saveVisual(*editor_, output_, "tutorial-sample-loaded-960.png");
                editor_->setSize(1280, 720);
                if (clear != nullptr) clear->onClick();
                check(samePad(pads[0], before_.kit.pads[0]), "X restores the original factory sample settings");
                check(clear != nullptr && !clear->isVisible(), "removal hides X and restores the factory layout");
                saveVisual(*editor_, output_, "tutorial-sample-removed.png");
                auto* undo = childWithId<juce::TextButton>(*editor_, "toolbar.undo");
                auto* redo = childWithId<juce::TextButton>(*editor_, "toolbar.redo");
                check(undo != nullptr && redo != nullptr, "sample removal undo controls exist");
                if (undo != nullptr && redo != nullptr)
                {
                    undo->onClick();
                    check(processor_.projectState().kit.pads[0].customSamples[0].sha256 == expectedHash_,
                          "undo of X restores the imported sample");
                    redo->onClick();
                    check(samePad(processor_.projectState().kit.pads[0], before_.kit.pads[0]),
                          "redo of X restores factory settings again");
                }
            }
            else
                check(samePads(processor_.projectState().kit, before_.kit) && processor_.projectEditor().revision() == revision_,
                      case_ == 0 ? "cancelled chooser preserves samples and undo history"
                                 : "chooser opened before host restore cannot overwrite restored samples");
            if (++case_ == 3) { finish(); return; }
            phase_ = 0;
        }
    }

    juce::File output_, sample_;
    std::string expectedHash_;
    BeatScholarLinuxProcessor processor_;
    std::unique_ptr<BeatScholarLinuxEditor> editor_;
    juce::DocumentWindow window_ { "Tutorial sample import", juce::Colours::black,
                                   juce::DocumentWindow::closeButton };
    juce::Component::SafePointer<juce::FileChooserDialogBox> dialog_;
    bsl::ProjectState before_;
    juce::Rectangle<int> factoryFolderBounds_;
    std::uint64_t revision_ = 0;
    int case_ = 0, phase_ = 0;
    std::function<void()> done_;
};

bsl::ProjectState makeBypassTestProject(int padIndex);

class TutorialHeaderAndFactoryMenus final : private juce::Timer
{
public:
    explicit TutorialHeaderAndFactoryMenus(const juce::File& output) : output_(output) {}
    ~TutorialHeaderAndFactoryMenus() override { window_.clearContentComponent(); }
    void start(std::function<void()> done)
    {
        done_ = std::move(done);
        previousXdg_ = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
        const auto xdg = output_.getChildFile("factory-menu-xdg");
        const auto samples = xdg.getChildFile("BeatScholarLinux/Factory/Samples");
        check(samples.createDirectory().wasOk(), "create factory menu fixtures");
        juce::MemoryOutputStream wav;
        const auto fixture = makeBypassTestProject(0);
        check(juce::Base64::convertFromBase64(wav, juce::String(fixture.kit.pads[0].customSamples[0].base64.value())),
              "decode factory menu WAV fixture");
        for (const auto* name : {"test_INST-BD_TYPE-Body_NAME-Wav Body.wav",
                                 "test_INST-BD_TYPE-Hit_NAME-Wav Hit.WAV",
                                 "test_INST-BD_TYPE-Hit_NAME-SvN Kick.wav",
                                 "test_INST-BD_TYPE-Hit_NAME-Ungh.wav",
                                 "test_INST-FX_NAME-Finger Snap.wav",
                                 "test_INST-FX_NAME-MonkMealTime.wav",
                                 "test_INST-FX_NAME-Crackle.wav",
                                 "test_INST-SD_TYPE-Body_NAME-Wrong Pad.wav"})
            check(samples.getChildFile(name).replaceWithData(wav.getData(), wav.getDataSize()),
                  "write factory menu WAV fixture");
        samples.getChildFile("test_INST-BD_TYPE-Body_NAME-Not Audio.txt").replaceWithText("not audio");
        setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
        processor_.projectEditor().addPattern();
        processor_.projectState().activePattern = 0;
        processor_.projectState().ui.selectedPad = 0;
        processor_.projectState().ui.patternMode = true;
        editor_ = std::make_unique<BeatScholarLinuxEditor>(processor_);
        editor_->setSize(1280, 720);
        window_.setContentNonOwned(editor_.get(), true);
        window_.setVisible(true);
        window_.toFront(true);
        startTimer(75);
    }
private:
    static juce::AccessibilityHandler* item(juce::Component& component, const juce::String& title)
    {
        if (auto* h = component.getAccessibilityHandler(); h != nullptr && h->getTitle() == title) return h;
        for (auto* child : component.getChildren()) if (auto* h = item(*child, title)) return h;
        return nullptr;
    }
    void timerCallback() override
    {
        // Six reference choices at three scales, then no-op, cancel, host recall,
        // changed pattern identity, Bars mode, and both factory sample layers.
        const bool factory = step_ >= 23;
        const bool fx = step_ >= 25;
        const std::size_t layer = step_ == 24 ? 1 : 0;
        const int choice = step_ < 18 ? step_ % 6 : 0;
        const std::array<bsl::PatternQuantization, 6> values {
            bsl::PatternQuantization::whole, bsl::PatternQuantization::half,
            bsl::PatternQuantization::quarter, bsl::PatternQuantization::eighth,
            bsl::PatternQuantization::sixteenth, bsl::PatternQuantization::thirtySecond };
        const std::array<const char*, 6> labels {"4/4", "2/4", "1/4", "1/8", "1/16", "1/32"};
        const auto label = juce::String("header/factory menu case ") + juce::String(step_);
        if (phase_ == 0)
        {
            auto& state = processor_.projectState();
            state.ui.patternMode = step_ != 22;
            state.ui.selectedPad = fx ? static_cast<std::size_t>(step_ - 11) : 0;
            state.activePattern = step_ < 18 ? static_cast<std::size_t>(step_ % 2) : 0;
            state.patterns[0].quantization = bsl::PatternQuantization::off;
            state.patterns[1].quantization = bsl::PatternQuantization::thirtySecond;
            state.global.quantization = values[step_ == 18 ? choice : (choice + 1) % values.size()];
            const int width = step_ < 18 ? std::array<int, 3>{960, 1280, 1920}[step_ / 6] : 1280;
            editor_->setSize(width, width * 9 / 16);
            if (factory)
            {
                std::vector<juce::Button*> buttons;
                for (auto* child : editor_->getChildren())
                    if (child->getComponentID() == "sample.layer")
                        if (auto* button = dynamic_cast<juce::Button*>(child)) buttons.push_back(button);
                // Factory layers are stacked: Body above Hit; horizontal label offsets vary.
                std::sort(buttons.begin(), buttons.end(), [](auto* a, auto* b) { return a->getY() < b->getY(); });
                check(buttons.size() == 2, label + " exposes both sample knobs");
                if (buttons.size() == 2) buttons[layer]->onClick();
            }
            else
            {
                const juce::Point<float> point {1209.0f * width / 1280.0f, 107.0f * width / 1280.0f};
                juce::Desktop::setMousePosition(editor_->localPointToGlobal(point.toInt()));
                editor_->mouseDown(visualEvent(*editor_, point));
            }
            before_ = state;
            revision_ = processor_.projectEditor().revision();
            phase_ = 1;
        }
        else if (phase_ == 1)
        {
            auto* menu = juce::Component::getCurrentlyModalComponent();
            check((menu != nullptr) == (step_ != 22), label + " opens only the intended menu");
            if (step_ == 20)
            {
                auto recalled = before_;
                recalled.patterns[0].name = "Host recalled";
                const auto bytes = bsl::statecodec::encode(recalled);
                processor_.setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
                before_ = processor_.projectState();
                revision_ = processor_.projectEditor().revision();
            }
            else if (step_ == 21)
            {
                std::swap(processor_.projectState().patterns[0], processor_.projectState().patterns[1]);
                before_ = processor_.projectState();
            }
            if (menu != nullptr && step_ != 19)
            {
                const char* title = fx ? "Crackle" : factory ? (step_ == 23 ? "Wav Body" : "Wav Hit") : labels[choice];
                if (!factory)
                {
                    check(item(*menu, "Off") == nullptr, label + " excludes unsupported Off choice");
                    for (std::size_t i = 0; i < values.size(); ++i)
                    {
                        auto* entry = item(*menu, labels[i]);
                        check(entry != nullptr && entry->getCurrentState().isChecked()
                                  == (before_.global.quantization == values[i]),
                              label + " shows the shared value regardless of active pattern");
                    }
                }
                if (factory)
                {
                    check(item(*menu, "Wrong Pad") == nullptr && item(*menu, "Not Audio") == nullptr
                              && item(*menu, step_ == 23 ? "Wav Hit" : "Wav Body") == nullptr,
                          label + " excludes other pads, other layer and non-audio files");
                }
                if (fx)
                {
                    auto* first = item(*menu, "Finger Snap");
                    auto* second = item(*menu, "MonkMealTime");
                    auto* third = item(*menu, "Crackle");
                    check(first != nullptr && second != nullptr && third != nullptr
                              && first->getComponent().getScreenX() < second->getComponent().getScreenX()
                              && second->getComponent().getScreenX() < third->getComponent().getScreenX(),
                          label + " preserves all three original FX columns");
                }
                if (step_ == 24)
                {
                    auto* first = item(*menu, "SvN Kick");
                    auto* second = item(*menu, "Ungh");
                    check(first != nullptr && second != nullptr
                              && second->getComponent().getScreenX() > first->getComponent().getScreenX(),
                          "Kick Hit reference column starts at Ungh");
                }
                if (step_ == 0 || step_ == 6 || step_ == 12 || factory)
                    saveVisual(*menu, output_, ("tutorial-header-factory-menu-" + juce::String(step_) + ".png").toRawUTF8());
                auto* action = item(*menu, title);
                check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                      label + " selects the visible menu item");
                if (action == nullptr) juce::PopupMenu::dismissAllActiveMenus();
            }
            else juce::PopupMenu::dismissAllActiveMenus();
            phase_ = 2;
        }
        else
        {
            auto expected = before_;
            const bool edits = step_ < 18 || factory;
            if (step_ < 18) expected.global.quantization = values[choice];
            if (factory)
                expected.kit.pads[before_.ui.selectedPad].factorySampleIds[layer] = fx
                    ? "test_INST-FX_NAME-Crackle.wav" : step_ == 23
                    ? "test_INST-BD_TYPE-Body_NAME-Wav Body.wav" : "test_INST-BD_TYPE-Hit_NAME-Wav Hit.WAV";
            check(bsl::statecodec::encode(processor_.projectState()) == bsl::statecodec::encode(expected),
                  label + " changes exactly the selected setting or rejects stale/cancelled input");
            check(processor_.projectEditor().revision() == revision_ + (edits ? 1 : 0),
                  label + " records exactly the intended edit count");
            if (edits)
                check(processor_.projectEditor().undo()
                          && bsl::statecodec::encode(processor_.projectState()) == bsl::statecodec::encode(before_),
                      label + " restores all state with one undo");
            juce::PopupMenu::dismissAllActiveMenus();
            phase_ = 0;
            if (++step_ == 27)
            {
                stopTimer();
                window_.setVisible(false);
                if (previousXdg_.isEmpty()) unsetenv("XDG_DATA_HOME");
                else setenv("XDG_DATA_HOME", previousXdg_.toRawUTF8(), 1);
                done_();
            }
        }
    }
    juce::File output_;
    juce::String previousXdg_;
    BeatScholarLinuxProcessor processor_;
    std::unique_ptr<BeatScholarLinuxEditor> editor_;
    juce::DocumentWindow window_{"Tutorial header and sample menus", juce::Colours::black,
                                juce::DocumentWindow::closeButton};
    bsl::ProjectState before_;
    std::function<void()> done_;
    std::uint64_t revision_ = 0;
    int step_ = 0, phase_ = 0;
};

class NestedPresetMenuTests final : private juce::Timer
{
public:
    explicit NestedPresetMenuTests(const juce::File& output) : output_(output) {}
    ~NestedPresetMenuTests() override
    {
        stopTimer();
        juce::PopupMenu::dismissAllActiveMenus();
        window_.clearContentComponent();
        if (started_)
        {
            if (previousXdg_.isEmpty()) unsetenv("XDG_DATA_HOME");
            else setenv("XDG_DATA_HOME", previousXdg_.toRawUTF8(), 1);
        }
    }

    void start(std::function<void()> done)
    {
        done_ = std::move(done);
        previousXdg_ = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
        const auto xdg = output_.getChildFile("xdg");
        setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
        started_ = true;
        preset_ = bsl::dataRoot().getChildFile("User/Presets/Category/Subcategory/Leaf.bslpreset");
        check(preset_.getParentDirectory().createDirectory().wasOk(), "create nested User preset folders");
        auto state = bsl::ProjectState::makeMainInit();
        state.patterns[0].name = "Nested preset loaded";
        check(preset_.replaceWithText(bsl::statecodec::encodePresetJson(state)), "write nested preset fixture");
        beginCase();
        startTimer(75);
    }

private:
    static juce::AccessibilityHandler* item(juce::Component& component, const juce::String& title)
    {
        if (auto* h = component.getAccessibilityHandler(); h != nullptr && h->getTitle() == title) return h;
        for (auto* child : component.getChildren())
            if (auto* h = item(*child, title)) return h;
        return nullptr;
    }

    void beginCase()
    {
        window_.clearContentComponent();
        editor_.reset();
        const bool standalone = case_ < 2;
        const int width = case_ % 2 == 0 ? 960 : 1280;
        folder_ = output_.getChildFile(juce::String(standalone ? "standalone-" : "vst3-") + juce::String(width));
        folder_.createDirectory();
        processor_ = makeProcessorForWrapper(standalone ? juce::AudioProcessor::wrapperType_Standalone
                                                       : juce::AudioProcessor::wrapperType_VST3);
        processor_->projectState().patterns[0].name = "Before nested load";
        editor_ = std::make_unique<BeatScholarLinuxEditor>(*processor_);
        editor_->setSize(width, width * 9 / 16);
        window_.setContentNonOwned(editor_.get(), true);
        window_.setVisible(true);
        window_.toFront(true);
        phase_ = 0;
        deadline_ = juce::Time::getMillisecondCounterHiRes() + 2000.0;
    }

    void finish()
    {
        juce::PopupMenu::dismissAllActiveMenus();
        stopTimer();
        window_.setVisible(false);
        done_();
    }

    void timerCallback() override
    {
        if (phase_ == 0)
        {
            auto* button = childWithId<juce::TextButton>(*editor_, "toolbar.preset");
            check(button != nullptr, "nested presets are reachable from the main preset button");
            if (button == nullptr) { finish(); return; }
            button->onClick();
        }
        else if (phase_ <= 3)
        {
            const char* labels[] = { "Category", "Subcategory", "Leaf" };
            auto& desktop = juce::Desktop::getInstance();
            juce::Component* menu = nullptr;
            juce::AccessibilityHandler* action = nullptr;
            for (int i = desktop.getNumComponents(); --i >= 0;)
                if ((action = item(*desktop.getComponent(i), labels[phase_ - 1])) != nullptr)
                {
                    menu = desktop.getComponent(i);
                    break;
                }
            if (action == nullptr && juce::Time::getMillisecondCounterHiRes() < deadline_) return;
            check(action != nullptr, "nested preset menu displays " + juce::String(labels[phase_ - 1]));
            if (action == nullptr) { finish(); return; }
            const auto filename = "menu-" + juce::String(phase_) + ".png";
            saveVisual(*menu, folder_, filename.toRawUTF8());
            const bool invoked = action->getActions().invoke(juce::AccessibilityActionType::press);
            check(invoked, "nested preset menu activates " + juce::String(labels[phase_ - 1]));
            if (!invoked) { finish(); return; }
        }
        else
        {
            const auto& state = processor_->projectState();
            if (state.ui.presetFile != preset_.getFullPathName().toStdString()
                && juce::Time::getMillisecondCounterHiRes() < deadline_) return;
            check(state.ui.presetFile == preset_.getFullPathName().toStdString()
                      && state.patterns[0].name == "Nested preset loaded",
                  "nested menu loads the selected file and its distinctive pattern");
            auto* button = childWithId<juce::TextButton>(*editor_, "toolbar.preset");
            check(button != nullptr && button->getButtonText() == "Leaf", "loaded nested preset updates the toolbar identity");
            saveVisual(*editor_, folder_, "loaded.png");
            if (++case_ == 4) finish();
            else beginCase();
            return;
        }
        ++phase_;
        deadline_ = juce::Time::getMillisecondCounterHiRes() + 2000.0;
    }

    juce::File output_, folder_, preset_;
    juce::String previousXdg_;
    std::unique_ptr<BeatScholarLinuxProcessor> processor_;
    std::unique_ptr<BeatScholarLinuxEditor> editor_;
    juce::DocumentWindow window_ { "Nested preset menu regression", juce::Colours::black,
                                   juce::DocumentWindow::closeButton };
    std::function<void()> done_;
    int case_ = 0, phase_ = 0;
    double deadline_ = 0.0;
    bool started_ = false;
};

class InitPresetMenuTests final : private juce::Timer
{
public:
    explicit InitPresetMenuTests(const juce::File& output) : output_(output)
    {
        auto& state = processor_.projectState();
        state.patterns[0].name = "Edited pattern";
        state.ui.presetFile = "Edited Main.bslpreset";
        state.ui.kitFile = "Edited Kit.bslkit";
        state.kit.pads[0].name = "Edited kick";
        editor_ = std::make_unique<BeatScholarLinuxEditor>(processor_);
        editor_->setSize(1280, 720);
        window_.setContentNonOwned(editor_.get(), true);
    }

    ~InitPresetMenuTests() override { window_.clearContentComponent(); }

    void start(std::function<void()> done)
    {
        done_ = std::move(done);
        window_.setVisible(true);
        window_.toFront(true);
        startTimer(75);
    }

private:
    static juce::AccessibilityHandler* item(juce::Component& component, const juce::String& title)
    {
        if (auto* h = component.getAccessibilityHandler(); h != nullptr && h->getTitle() == title) return h;
        for (auto* child : component.getChildren())
            if (auto* h = item(*child, title)) return h;
        return nullptr;
    }

    void timerCallback() override
    {
        if (phase_ == 0)
        {
            auto* button = childWithId<juce::TextButton>(*editor_, "toolbar.preset");
            check(button != nullptr, "Main Init is reachable from the preset button");
            if (button != nullptr) button->onClick();
        }
        else if (phase_ == 1)
        {
            auto* menu = juce::Component::getCurrentlyModalComponent();
            check(menu != nullptr, "Main preset button opens its menu");
            if (menu != nullptr)
            {
                // Original main-menu.png: channel, display, theme, then enable.
                const char* orderedTitles[] = { "Show Preset Dir", "Open Source Libs", "MIDI Channel",
                                                "MIDI Display", "Dark Mode", "Enable", "User Data" };
                int previousY = -1;
                for (const auto* title : orderedTitles)
                {
                    auto* entry = item(*menu, title);
                    check(entry != nullptr, "Main menu contains " + juce::String(title));
                    if (entry != nullptr)
                    {
                        const auto y = entry->getComponent().getScreenY();
                        check(y > previousY, "Main menu reference order: " + juce::String(title));
                        previousY = y;
                    }
                }
                saveVisual(*menu, output_, "main-init-menu.png");
                auto* action = item(*menu, "Init Preset");
                check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                      "Main menu exposes an actionable Init Preset item");
                if (action == nullptr) juce::PopupMenu::dismissAllActiveMenus();
            }
        }
        else if (phase_ == 2)
        {
            auto* button = childWithId<juce::TextButton>(*editor_, "toolbar.preset");
            check(processor_.projectState().patterns[0].name == "A"
                      && button != nullptr && button->getButtonText() == "Init",
                  "Main menu action applies Init and clears its old identity");
            saveVisual(*editor_, output_, "main-init-state.png");
            auto& state = processor_.projectState();
            state.patterns[0].name = "Sequence survives kit init";
            state.ui.kitFile = "Edited Kit.bslkit";
            state.kit.pads[0].name = "Edited kick";
            auto* kit = childWithId<juce::TextButton>(*editor_, "kit.menu");
            check(kit != nullptr, "Kit Init is reachable from the kit button");
            if (kit != nullptr) kit->onClick();
        }
        else if (phase_ == 3)
        {
            auto* menu = juce::Component::getCurrentlyModalComponent();
            check(menu != nullptr, "Kit preset button opens its menu");
            if (menu != nullptr)
            {
                saveVisual(*menu, output_, "kit-init-menu.png");
                auto* action = item(*menu, "Init Preset");
                check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                      "Kit menu exposes an actionable Init Preset item");
                if (action == nullptr) juce::PopupMenu::dismissAllActiveMenus();
            }
        }
        else if (phase_ == 4)
        {
            auto* button = childWithId<juce::TextButton>(*editor_, "kit.menu");
            check(processor_.projectState().patterns[0].name == "Sequence survives kit init"
                      && button != nullptr && button->getButtonText() == "Init",
                  "Kit menu action preserves the sequence and clears its old identity");
            saveVisual(*editor_, output_, "kit-init-state.png");
        }
        else if (phase_ < 29)
        {
            const int toggle = (phase_ - 5) / 8;
            const int stage = (phase_ - 5) % 4;
            const char* titles[] = { "Middle C = C4", "Note Names", "Use Sharps" };
            auto& ui = processor_.projectState().ui;
            const bool checked = toggle == 0 ? ui.middleCOctave == 4
                               : toggle == 1 ? ui.midiNoteNames : !ui.midiFlats;
            if (stage == 0)
            {
                previousDisplayChecked_ = checked;
                revision_ = processor_.projectEditor().revision();
                auto* button = childWithId<juce::TextButton>(*editor_, "toolbar.preset");
                if (button != nullptr) button->onClick();
            }
            else if (stage == 1)
            {
                auto* menu = juce::Component::getCurrentlyModalComponent();
                auto* action = menu == nullptr ? nullptr : item(*menu, "MIDI Display");
                check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                      "Main menu opens MIDI Display");
            }
            else if (stage == 2)
            {
                juce::Component* submenu = nullptr;
                auto& desktop = juce::Desktop::getInstance();
                for (int i = desktop.getNumComponents(); --i >= 0;)
                    if (item(*desktop.getComponent(i), titles[0]) != nullptr)
                    { submenu = desktop.getComponent(i); break; }
                check(submenu != nullptr, "MIDI Display exposes direct reference toggles");
                if (submenu != nullptr)
                {
                    auto* action = item(*submenu, titles[toggle]);
                    check(action != nullptr && action->getCurrentState().isChecked() == checked,
                          "MIDI Display checkmark matches saved state");
                    if (phase_ == 7) saveVisual(*submenu, output_, "midi-display-menu.png");
                    check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                          "MIDI Display toggle is actionable");
                }
                else juce::PopupMenu::dismissAllActiveMenus();
            }
            else
            {
                check(checked != previousDisplayChecked_, "MIDI Display action toggles its setting");
                check(processor_.projectEditor().revision() == revision_,
                      "MIDI Display preference leaves undo history unchanged like original");
                juce::PopupMenu::dismissAllActiveMenus();
            }
        }
        else if (phase_ < 45)
        {
            const int toggle = (phase_ - 29) / 4;
            const int stage = (phase_ - 29) % 4;
            const char* titles[] = { "Sequencer", "Sampler", "AUX", "Master" };
            auto enabled = [&]() -> bool& {
                auto& global = processor_.projectState().global;
                if (toggle == 0) return global.sequencerEnabled;
                if (toggle == 1) return global.samplerEnabled;
                if (toggle == 2) return global.auxEnabled;
                return global.masterEnabled;
            };
            if (stage == 0)
            {
                auto& state = processor_.projectState();
                enabled() = false;
                state.patterns[0].name = "Before enable probe";
                processor_.projectEditor().checkpoint();
                state.patterns[0].name = "After musical edit";
                revision_ = processor_.projectEditor().revision();
                auto* button = childWithId<juce::TextButton>(*editor_, "toolbar.preset");
                if (button != nullptr) button->onClick();
            }
            else if (stage == 1)
            {
                auto* menu = juce::Component::getCurrentlyModalComponent();
                auto* action = menu == nullptr ? nullptr : item(*menu, "Enable");
                check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                      "Main menu opens Enable");
            }
            else if (stage == 2)
            {
                juce::AccessibilityHandler* action = nullptr;
                auto& desktop = juce::Desktop::getInstance();
                for (int i = desktop.getNumComponents(); --i >= 0 && action == nullptr;)
                    action = item(*desktop.getComponent(i), titles[toggle]);
                check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                      "Enable menu action is reachable: " + juce::String(titles[toggle]));
            }
            else
            {
                check(enabled(),
                      "Enable action enables " + juce::String(titles[toggle]));
                check(processor_.projectEditor().revision() == revision_,
                      "Enable leaves undo history unchanged: " + juce::String(titles[toggle]));
                check(processor_.projectEditor().undo()
                          && processor_.projectState().patterns[0].name == "Before enable probe"
                          && !enabled(),
                      "Undo skips Enable and restores the preceding musical snapshot");
                juce::PopupMenu::dismissAllActiveMenus();
            }
        }
        else if (phase_ < 113)
        {
            const int channel = (phase_ - 45) / 4;
            const int stage = (phase_ - 45) % 4;
            auto& state = processor_.projectState();
            if (stage == 0)
            {
                previousChannel_ = state.global.midiChannel;
                state.patterns[0].name = "Before channel probe";
                processor_.projectEditor().checkpoint();
                state.patterns[0].name = "After musical edit";
                revision_ = processor_.projectEditor().revision();
                auto* button = childWithId<juce::TextButton>(*editor_, "toolbar.preset");
                if (button != nullptr) button->onClick();
            }
            else if (stage == 1)
            {
                auto* menu = juce::Component::getCurrentlyModalComponent();
                auto* action = menu == nullptr ? nullptr : item(*menu, "MIDI Channel");
                check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                      "Main preset menu opens the MIDI Channel submenu");
            }
            else if (stage == 2)
            {
                juce::Component* submenu = nullptr;
                auto& desktop = juce::Desktop::getInstance();
                for (int i = desktop.getNumComponents(); --i >= 0;)
                    if (item(*desktop.getComponent(i), "Any") != nullptr)
                    {
                        submenu = desktop.getComponent(i);
                        break;
                    }
                check(submenu != nullptr, "MIDI Channel exposes its Any and fixed-channel choices");
                if (submenu != nullptr)
                {
                    for (int choice = 0; choice <= 16; ++choice)
                    {
                        const auto label = choice == 0 ? juce::String("Any") : juce::String(choice);
                        auto* action = item(*submenu, label);
                        check(action != nullptr && action->getCurrentState().isChecked() == (choice == previousChannel_),
                              "MIDI Channel displays the saved selection for " + label);
                    }
                    if (previousChannel_ == 7) saveVisual(*submenu, output_, "midi-channel-menu.png");
                    auto* action = item(*submenu, channel == 0 ? juce::String("Any") : juce::String(channel));
                    check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                          "MIDI Channel selects channel " + juce::String(channel));
                    if (action == nullptr) juce::PopupMenu::dismissAllActiveMenus();
                }
                else juce::PopupMenu::dismissAllActiveMenus();
            }
            else
            {
                check(state.global.midiChannel == channel
                          && processor_.projectEditor().revision() == revision_,
                      "MIDI Channel action adds no undo step for channel " + juce::String(channel));
                check(processor_.projectEditor().undo()
                          && processor_.projectState().patterns[0].name == "Before channel probe",
                      "Undo after MIDI Channel returns to the preceding musical edit");
                check(processor_.projectEditor().redo()
                          && processor_.projectState().patterns[0].name == "After musical edit"
                          && processor_.projectState().global.midiChannel == channel,
                      "Redo restores the musical state with its channel selection");
                juce::PopupMenu::dismissAllActiveMenus();
            }
        }
        else if (phase_ == 113)
        {
            auto* button = childWithId<juce::TextButton>(*editor_, "toolbar.preset");
            if (button != nullptr) button->onClick();
        }
        else if (phase_ == 114)
        {
            auto* menu = juce::Component::getCurrentlyModalComponent();
            auto* action = menu == nullptr ? nullptr : item(*menu, "User Data");
            check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                  "Main menu opens User Data");
        }
        else if (phase_ == 115)
        {
            juce::AccessibilityHandler* action = nullptr;
            auto& desktop = juce::Desktop::getInstance();
            for (int i = desktop.getNumComponents(); --i >= 0 && action == nullptr;)
            {
                auto* component = desktop.getComponent(i);
                action = item(*component, "Import");
                if (action != nullptr)
                {
                    check(item(*component, "Export") != nullptr, "User Data exposes working Export");
                    saveVisual(*component, output_, "user-data-menu.png");
                }
            }
            check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                  "User Data Import is actionable");
        }
        else if (phase_ == 116)
        {
            auto* dialog = dynamic_cast<juce::FileChooserDialogBox*>(juce::Component::getCurrentlyModalComponent());
            check(dialog != nullptr && dialog->getName() == "Save Beat Scholar Data",
                  "Import opens the reference-titled chooser");
            if (dialog != nullptr)
            {
                saveVisual(*dialog, output_, "user-data-import-chooser.png");
                dialog->exitModalState(0);
            }
        }
        else if (phase_ == 117)
        {
            check(juce::Component::getCurrentlyModalComponent() == nullptr,
                  "Import cancellation dismisses the chooser");
        }
        else if (phase_ == 118)
        {
            auto& state = processor_.projectState();
            state.ui.darkMode = true;
            state.patterns[0].name = "Before theme probe";
            processor_.projectEditor().checkpoint();
            state.patterns[0].name = "After musical edit";
            revision_ = processor_.projectEditor().revision();
            auto* button = childWithId<juce::TextButton>(*editor_, "toolbar.preset");
            if (button != nullptr) button->onClick();
        }
        else if (phase_ == 119)
        {
            auto* menu = juce::Component::getCurrentlyModalComponent();
            auto* action = menu == nullptr ? nullptr : item(*menu, "Dark Mode");
            check(action != nullptr && action->getActions().invoke(juce::AccessibilityActionType::press),
                  "Dark Mode menu action is reachable");
        }
        else
        {
            check(!processor_.projectState().ui.darkMode
                      && processor_.projectEditor().revision() == revision_,
                  "Dark Mode changes theme without an undo step");
            auto& preferences = processor_.projectState().ui;
            preferences.midiNoteNames = !preferences.midiNoteNames;
            preferences.midiFlats = !preferences.midiFlats;
            preferences.middleCOctave = preferences.middleCOctave == 4 ? 3 : 4;
            const auto expectedPreferences = preferences;
            check(processor_.projectEditor().undo()
                      && processor_.projectState().patterns[0].name == "Before theme probe"
                      && !processor_.projectState().ui.darkMode,
                  "Musical Undo preserves the selected theme like original");
            check(processor_.projectState().ui.midiNoteNames == expectedPreferences.midiNoteNames
                      && processor_.projectState().ui.midiFlats == expectedPreferences.midiFlats
                      && processor_.projectState().ui.middleCOctave == expectedPreferences.middleCOctave,
                  "Musical Undo preserves MIDI display preferences like original");
            processor_.projectState().ui.darkMode = true;
            check(processor_.projectEditor().redo()
                      && processor_.projectState().patterns[0].name == "After musical edit"
                      && processor_.projectState().ui.darkMode,
                  "Musical Redo preserves the current theme");
            check(processor_.projectState().ui.midiNoteNames == expectedPreferences.midiNoteNames
                      && processor_.projectState().ui.midiFlats == expectedPreferences.midiFlats
                      && processor_.projectState().ui.middleCOctave == expectedPreferences.middleCOctave,
                  "Musical Redo preserves current MIDI display preferences");
            juce::PopupMenu::dismissAllActiveMenus();
            stopTimer();
            window_.setVisible(false);
            done_();
            return;
        }
        ++phase_;
    }

    juce::File output_;
    BeatScholarLinuxProcessor processor_;
    std::unique_ptr<BeatScholarLinuxEditor> editor_;
    juce::DocumentWindow window_ { "Init preset menus", juce::Colours::black,
                                   juce::DocumentWindow::closeButton };
    std::function<void()> done_;
    std::uint64_t revision_ = 0;
    int previousChannel_ = 1;
    bool previousDisplayChecked_ = false;
    int phase_ = 0;
};

class SwingReferenceMenuTests final : private juce::Timer
{
public:
    explicit SwingReferenceMenuTests(const juce::File& output) : output_(output)
    {
        editor_ = std::make_unique<BeatScholarLinuxEditor>(processor_);
        editor_->setSize(960, 540);
        window_.setContentNonOwned(editor_.get(), true);
    }
    ~SwingReferenceMenuTests() override { window_.clearContentComponent(); }
    void start(std::function<void()> done)
    {
        done_ = std::move(done);
        window_.setVisible(true);
        window_.toFront(true);
        startTimer(75);
    }
private:
    static juce::AccessibilityHandler* item(juce::Component& component, const juce::String& title)
    {
        if (auto* h = component.getAccessibilityHandler(); h != nullptr && h->getTitle() == title) return h;
        for (auto* child : component.getChildren())
            if (auto* h = item(*child, title)) return h;
        return nullptr;
    }
    void finish()
    {
        juce::PopupMenu::dismissAllActiveMenus();
        stopTimer();
        window_.setVisible(false);
        done_();
    }
    void timerCallback() override
    {
        const char* labels[] = { "1/8", "1/4", "1/2" };
        const bsl::SwingReference values[] = { bsl::SwingReference::eighth,
            bsl::SwingReference::quarter, bsl::SwingReference::half };
        if (phase_ == 0)
        {
            auto* slider = childWithId<juce::Slider>(*editor_, "toolbar.swing");
            check(slider != nullptr, "Swing slider exposes its reference popup target");
            if (slider == nullptr) { finish(); return; }
            const auto point = slider->getBounds().getCentre().toFloat();
            juce::Desktop::setMousePosition(editor_->localPointToGlobal(point.toInt()));
            editor_->mouseDown(visualEvent(*editor_, point, juce::ModifierKeys::rightButtonModifier));
            phase_ = 1;
        }
        else if (phase_ == 1)
        {
            auto* menu = juce::Component::getCurrentlyModalComponent();
            check(menu != nullptr, "Right clicking Swing opens its reference menu");
            if (menu == nullptr) { finish(); return; }
            if (selection_ == 0)
            {
                check(menu->getWidth() == 131 && menu->getHeight() == 106,
                      "Swing reference menu preserves original 131x106 geometry");
                saveVisual(*menu, output_, "swing-reference-menu.png");
            }
            for (int i = 0; i < 3; ++i)
            {
                auto* action = item(*menu, labels[i]);
                check(action != nullptr, "Swing menu includes every original timing reference");
                if (action != nullptr)
                    check(action->getCurrentState().isChecked()
                              == (processor_.projectState().global.swingReference == values[i]),
                          "Swing menu checkmark reflects the active timing reference");
            }
            auto* action = item(*menu, labels[selection_]);
            const bool invoked = action != nullptr
                && action->getActions().invoke(juce::AccessibilityActionType::press);
            check(invoked, "Swing timing reference is actionable");
            if (!invoked) { finish(); return; }
            deadline_ = juce::Time::getMillisecondCounterHiRes() + 2000.0;
            phase_ = 2;
        }
        else
        {
            const bool applied = processor_.projectState().global.swingReference == values[selection_];
            if (!applied && juce::Time::getMillisecondCounterHiRes() < deadline_) return;
            check(applied, "Swing popup selection updates the timing reference");
            if (++selection_ == 3) { finish(); return; }
            phase_ = 0;
        }
    }
    juce::File output_;
    BeatScholarLinuxProcessor processor_;
    std::unique_ptr<BeatScholarLinuxEditor> editor_;
    juce::DocumentWindow window_ { "Swing reference menu", juce::Colours::black,
                                   juce::DocumentWindow::closeButton };
    std::function<void()> done_;
    double deadline_ = 0;
    int phase_ = 0;
    int selection_ = 0;
};

// Original 1.6.2 Save To Menu / Load from File, captured 2026-11-26.
// Drive the asynchronous menu and chooser, including failed/cancelled operations.
class RandomizerFileMenuTests final : private juce::Timer
{
public:
    explicit RandomizerFileMenuTests(const juce::File& output) : output_(output) {}
    ~RandomizerFileMenuTests() override
    {
        stopTimer();
        window_.clearContentComponent();
        editor_.reset();
        processor_.reset();
        if (started_)
        {
            if (hadXdg_) setenv("XDG_DATA_HOME", previousXdg_.toRawUTF8(), 1);
            else unsetenv("XDG_DATA_HOME");
        }
    }
    void start(std::function<void()> done)
    {
        done_ = std::move(done);
        hadXdg_ = std::getenv("XDG_DATA_HOME") != nullptr;
        previousXdg_ = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
        // Re-running into the same screenshot directory must not inherit saved
        // presets and turn the first-save checks into overwrite prompts.
        const auto xdg = output_.getNonexistentChildFile("randomizer-files-xdg", "");
        setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
        started_ = true;
        check(!juce::FileChooser::isPlatformDialogAvailable(), "Randomizer test uses isolated built-in chooser");
        beginWrapper();
        startTimer(100);
    }
private:
    template <typename T> static T* descendant(juce::Component& c)
    {
        if (auto* match = dynamic_cast<T*>(&c)) return match;
        for (auto* child : c.getChildren()) if (auto* match = descendant<T>(*child)) return match;
        return nullptr;
    }
    static juce::AccessibilityHandler* item(juce::Component& c, const juce::String& title)
    {
        if (auto* h = c.getAccessibilityHandler(); h && h->getTitle() == title) return h;
        for (auto* child : c.getChildren()) if (auto* h = item(*child, title)) return h;
        return nullptr;
    }
    template <typename T> T* control(const char* id)
    {
        auto* result = childWithId<T>(*editor_, id);
        if (result == nullptr)
            if (auto* overlay = editor_->findChildWithID("random.save.overlay"))
                result = childWithId<T>(*overlay, id);
        check(result != nullptr, juce::String("Randomizer control exists: ") + id);
        return result;
    }
    void remember()
    {
        before_ = bsl::statecodec::encode(processor_->projectState());
        revision_ = processor_->projectEditor().revision();
    }
    void unchanged(const char* why)
    {
        check(before_ == bsl::statecodec::encode(processor_->projectState())
                  && revision_ == processor_->projectEditor().revision(), why);
    }
    void action(std::function<void()> fn)
    { steps_.push_back([fn = std::move(fn)] { fn(); return true; }); }
    void menu(const char* title, const char* button = "random.preset")
    {
        action([this, button] { control<juce::TextButton>(button)->onClick(); });
        steps_.push_back([this, title] {
            auto* modal = juce::Component::getCurrentlyModalComponent();
            auto* target = modal ? item(*modal, title) : nullptr;
            if (!target) return false;
            if (juce::String(title) == "Default Preset")
                saveVisual(*modal, folder_, "default-preset-menu.png");
            return target->getActions().invoke(juce::AccessibilityActionType::press);
        });
    }
    void chooser(const juce::File& file, bool accept)
    {
        steps_.push_back([file] {
            auto* modal = juce::Component::getCurrentlyModalComponent();
            auto* dialog = dynamic_cast<juce::FileChooserDialogBox*>(modal);
            auto* browser = dialog ? descendant<juce::FileBrowserComponent>(*dialog) : nullptr;
            if (!browser) return false;
            browser->setRoot(file.getParentDirectory());
            browser->setFileName(file.getFileName());
            return true;
        });
        action([this, file, accept] {
            auto* dialog = dynamic_cast<juce::FileChooserDialogBox*>(juce::Component::getCurrentlyModalComponent());
            auto* browser = dialog ? descendant<juce::FileBrowserComponent>(*dialog) : nullptr;
            check(browser && browser->getSelectedFile(0) == file, "chooser selects requested randomizer file");
            if (dialog) dialog->exitModalState(accept ? 1 : 0);
        });
    }
    void beginWrapper()
    {
        steps_.clear(); step_ = 0;
        const auto mode = wrapper_ == 0 ? "standalone" : "vst3";
        folder_ = output_.getChildFile(mode);
        folder_.createDirectory();
        processor_ = makeProcessorForWrapper(wrapper_ == 0 ? juce::AudioProcessor::wrapperType_Standalone
                                                          : juce::AudioProcessor::wrapperType_VST3);
        editor_ = std::make_unique<BeatScholarLinuxEditor>(*processor_);
        editor_->setSize(960, 540);
        window_.setContentNonOwned(editor_.get(), true);
        window_.setVisible(true); window_.toFront(true);
        control<juce::TextButton>("brush.dice")->onClick();
        native_ = bsl::RandomizerSettings::makeInitPreset();
        native_.triggerChance = 0.37f;
        const auto nativeFile = folder_.getChildFile("Native.bslrandom");
        check(nativeFile.replaceWithText(bsl::statecodec::encodeRandomizerJson(native_)), "write native Randomizer fixture");
        const auto legacyFile = folder_.getChildFile("Original.json");
        check(legacyFile.replaceWithText(R"({"Randomize":{"noteNumbers":false,"noteOnOff":false,
            "onlyFillEmpty":true,"slice":false,"velocity":false,"spacing":0.75,"triggerChance":0.25,
            "possibleNotes":[{"value":3},{"value":5}],"possibleSlices":[{"value":7},{"value":13}],
            "velocityRange":{"start":0.3,"end":0.6}}})"), "write original Randomizer fixture");
        const auto invalidFile = folder_.getChildFile("Invalid.bslrandom");
        invalidFile.replaceWithText("not a randomizer");
        action([this] { remember(); });
        menu("Default Preset");
        action([this] { unchanged("Default Preset preserves initial settings/history/identity like original"); });
        menu("Load from File"); chooser(nativeFile, false);
        action([this] { unchanged("cancelled Randomizer load preserves state/history/identity"); });
        menu("Load from File"); chooser(nativeFile, true);
        action([this, nativeFile] {
            check(bsl::statecodec::encodeRandomizerJson(processor_->projectState().randomizer)
                      == bsl::statecodec::encodeRandomizerJson(native_)
                      && processor_->projectState().ui.randomizerFile == nativeFile.getFullPathName().toStdString(),
                  "native Randomizer load applies settings and identity");
        });
        menu("Load from File"); chooser(legacyFile, true);
        action([this, legacyFile] {
            const auto& settings = processor_->projectState().randomizer;
            check(settings.selectedPads == std::vector<std::uint8_t>({3, 5})
                      && settings.selectedSubdivisions == std::vector<std::size_t>({7, 13})
                      && !settings.slicingEnabled && settings.fillEmptyOnly
                      && std::abs(settings.triggerChance - 0.25f) < 1.0e-6f
                      && processor_->projectState().ui.randomizerFile == legacyFile.getFullPathName().toStdString(),
                  "original JSON load applies original Randomizer fields");
            remember();
        });
        menu("Default Preset");
        action([this] { unchanged("Default Preset preserves loaded settings/history/identity like original"); });
        menu("Load from File"); chooser(invalidFile, true);
        action([this] { unchanged("invalid Randomizer file preserves state/history/identity"); });
        menu("Save To Menu");
        action([this] {
            auto* overlay = control<juce::Component>("random.save.overlay");
            check(!overlay->keyPressed(juce::KeyPress(juce::KeyPress::tabKey)),
                  "Randomizer save overlay allows normal Tab focus traversal");
            auto* name = control<juce::TextEditor>("random.save.name");
            name->grabKeyboardFocus();
            name->moveKeyboardFocusToSibling(true);
            check(!name->hasKeyboardFocus(true), "Tab traversal leaves the Randomizer name field");
            auto* category = control<juce::ComboBox>("random.save.category");
            const auto oldText = category->getText();
            category->setText("A very long category name beside the dropdown arrow", juce::dontSendNotification);
            bool foundLabel = false;
            for (auto* child : category->getChildren())
                if (auto* label = dynamic_cast<juce::Label*>(child))
                {
                    foundLabel = true;
                    check(label->getRight() <= category->getWidth() - category->getHeight(),
                          "Randomizer category text reserves the dropdown arrow area");
                }
            check(foundLabel, "Randomizer category exposes its text label");
            saveVisual(*editor_, folder_, "save-form-long-category.png");
            category->setText(oldText, juce::dontSendNotification);
            saveVisual(*editor_, folder_, "save-form.png");
            overlay->mouseDown(visualEvent(*editor_, {20.0f, 20.0f}).getEventRelativeTo(overlay));
            check(!overlay->isVisible(), "outside click cancels Randomizer save form");
            unchanged("cancelled menu save preserves state/history/identity");
        });
        menu("Save To Menu");
        action([this] {
            control<juce::TextEditor>("random.save.name")->onEscapeKey();
            check(!control<juce::Component>("random.save.overlay")->isVisible(),
                  "Escape cancels Randomizer save form");
            unchanged("Escape preserves state/history/identity");
        });
        menu("Save To Menu");
        action([this] {
            auto* name = control<juce::TextEditor>("random.save.name");
            name->setText("../invalid");
            control<juce::TextButton>("random.save.accept")->onClick();
            check(control<juce::Component>("random.save.overlay")->isVisible(), "invalid name keeps save form open");
            unchanged("invalid menu name preserves project");
            control<juce::TextButton>("random.save.add-category")->onClick();
            saveVisual(*editor_, folder_, "new-category.png");
            auto* category = control<juce::TextEditor>("random.save.new-category");
            category->setText("Parity " + juce::String(wrapper_));
            category->onReturnKey();
            check(control<juce::ComboBox>("random.save.category")->getText() == "Parity " + juce::String(wrapper_),
                  "Enter returns to save form with new category selected");
            name->setText("Saved Randomizer");
            saved_ = bsl::dataRoot().getChildFile("User/Randomizers/Parity " + juce::String(wrapper_))
                         .getChildFile("Saved Randomizer.bslrandom");
            saveVisual(*editor_, folder_, "named-save.png");
            control<juce::TextButton>("random.save.accept")->onClick();
        });
        action([this] {
            savedBytes_ = saved_.loadFileAsString();
            check(savedBytes_ == bsl::statecodec::encodeRandomizerJson(processor_->projectState().randomizer)
                      && !control<juce::Component>("random.save.overlay")->isVisible(),
                  "Save To Menu writes the selected category and closes");
            processor_->resetRandomizerToInit();
            check(processor_->loadRandomizerFile(saved_), "saved menu preset reloads");
            check(control<juce::TextButton>("random.preset")->getButtonText() == "Saved Randomizer",
                  "menu save refreshes displayed preset name");
        });
        menu("Save To Menu");
        action([this] {
            auto* category = control<juce::ComboBox>("random.save.category");
            for (int i = 0; i < category->getNumItems(); ++i)
                if (category->getItemText(i) == "Parity " + juce::String(wrapper_))
                    category->setSelectedItemIndex(i, juce::dontSendNotification);
            check(category->getText() == "Parity " + juce::String(wrapper_), "saved category survives form reopening");
            control<juce::TextEditor>("random.save.name")->setText("Saved Randomizer");
            processor_->projectState().randomizer.triggerChance = 0.6f;
            remember();
            control<juce::TextButton>("random.save.accept")->onClick();
        });
        steps_.push_back([] {
            auto* alert = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
            if (!alert) return false;
            alert->triggerButtonClick("Cancel"); return true;
        });
        action([this] {
            check(saved_.loadFileAsString() == savedBytes_, "overwrite cancel preserves existing preset bytes");
            unchanged("overwrite cancel preserves project/history");
            control<juce::TextButton>("random.save.accept")->onClick();
        });
        steps_.push_back([] {
            auto* alert = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
            if (!alert) return false;
            alert->triggerButtonClick("Replace"); return true;
        });
        action([this] {
            check(saved_.loadFileAsString() == bsl::statecodec::encodeRandomizerJson(processor_->projectState().randomizer)
                      && saved_.loadFileAsString() != savedBytes_, "overwrite Replace writes updated settings");
            remember();
        });
        const auto exportFile = folder_.getNonexistentChildFile("Export", ".bslrandom");
        menu("Save to File"); chooser(exportFile, false);
        action([this, exportFile] {
            unchanged("cancelled file save preserves state/history/identity");
            check(!exportFile.exists(), "cancelled file save creates no preset");
        });
        menu("Save to File"); chooser(exportFile, true);
        action([this, exportFile] {
            check(exportFile.loadFileAsString() == bsl::statecodec::encodeRandomizerJson(processor_->projectState().randomizer),
                  "Save to File exports the current Randomizer settings");
        });
        for (const bool kit : {false, true})
        {
            const auto* button = kit ? "kit.menu" : "toolbar.preset";
            const auto name = juce::String(kit ? "Saved Kit " : "Saved Project ") + juce::String(wrapper_);
            const auto file = bsl::dataRoot().getChildFile(kit ? "User/Kits/User" : "User/Presets/User")
                .getNonexistentChildFile(name, kit ? ".bslkit" : ".bslpreset");
            action([this] { processor_->parameters().getParameter("pad1Attack")->setValueNotifyingHost(0.37f); });
            menu("Save To Menu", button);
            action([this, file, kit] {
                control<juce::TextEditor>("random.save.name")->setText(file.getFileNameWithoutExtension());
                saveVisual(*editor_, folder_, kit ? "kit-save-form.png" : "project-save-form.png");
                control<juce::TextButton>("random.save.accept")->onClick();
            });
            action([this, file, kit] {
                const auto& state = processor_->projectState();
                check(file.loadFileAsString() == (kit
                          ? bsl::statecodec::encodeKitJson(state.kit, state.master)
                          : bsl::statecodec::encodePresetJson(state)),
                      "menu save writes the correct preset family and contents");
                check(!control<juce::Component>("random.save.overlay")->isVisible(),
                      "project/kit save closes overlay");
                processor_->parameters().getParameter("pad1Attack")->setValueNotifyingHost(0.12f);
            });
            menu("Load from File", button); chooser(file, true);
            action([this] {
                check(std::abs(processor_->projectState().kit.pads[0].attackSeconds - 0.37f) < 1.0e-6f,
                      "project/kit file action restores saved pad settings");
            });
        }
        for (const bool kit : { false, true })
            for (const bool save : { false, true })
            {
                action([this] { remember(); });
                menu(save ? "Save to File" : "Load from File", kit ? "kit.menu" : "toolbar.preset");
                steps_.push_back([this, kit, save] {
                    auto* dialog = dynamic_cast<juce::FileChooserDialogBox*>(
                        juce::Component::getCurrentlyModalComponent());
                    auto* browser = dialog ? descendant<juce::FileBrowserComponent>(*dialog) : nullptr;
                    if (!browser) return false;
                    check(dialog->getName() == (save ? "Save Preset" : "Load Preset"),
                          "preset and kit chooser titles match reference");
                    check(browser->getRoot() == bsl::dataRoot().getChildFile(
                              kit ? "User/Kits" : "User/Presets"),
                          "file chooser starts in its user preset directory");
                    saveVisual(*dialog, folder_, (juce::String(kit ? "kit-" : "main-")
                        + (save ? "save-dialog.png" : "load-dialog.png")).toRawUTF8());
                    dialog->exitModalState(0);
                    return true;
                });
                action([this] { unchanged("cancelled file dialog preserves project and history"); });
            }
        action([this] { remember(); });
        menu("Default Preset", "kit.menu");
        action([this] { unchanged("kit Default preserves settings and history"); });
        action([this] {
            const auto file = bsl::dataRoot().getChildFile("Factory/Presets/Tutorial/This is Beat Scholar.json");
            file.getParentDirectory().createDirectory();
            auto state = processor_->projectState();
            state.kit.pads[0].attackSeconds = 0.63f;
            const auto bytes = bsl::statecodec::encode(state);
            check(file.replaceWithData(bytes.getData(), bytes.getSize()), "write default fixture");
        });
        menu("Default Preset", "toolbar.preset");
        action([this] {
            check(std::abs(processor_->projectState().kit.pads[0].attackSeconds - 0.63f) < 1.0e-6f,
                  "main Default loads factory tutorial preset");
        });
        deadline_ = juce::Time::getMillisecondCounterHiRes() + 3000.0;
    }
    void timerCallback() override
    {
        if (!steps_[step_]())
        {
            if (juce::Time::getMillisecondCounterHiRes() < deadline_) return;
            check(false, "Randomizer UI step timed out: " + juce::String(static_cast<int>(step_)));
            juce::PopupMenu::dismissAllActiveMenus();
            stopTimer(); window_.setVisible(false); done_(); return;
        }
        deadline_ = juce::Time::getMillisecondCounterHiRes() + 3000.0;
        if (++step_ != steps_.size()) return;
        window_.setVisible(false); window_.clearContentComponent();
        editor_.reset(); processor_.reset();
        if (++wrapper_ < 2) { beginWrapper(); return; }
        stopTimer(); done_();
    }
    juce::File output_, folder_, saved_;
    juce::String previousXdg_;
    bool started_ = false, hadXdg_ = false;
    juce::String savedBytes_;
    juce::MemoryBlock before_;
    std::uint64_t revision_ = 0;
    bsl::RandomizerSettings native_;
    std::unique_ptr<BeatScholarLinuxProcessor> processor_;
    std::unique_ptr<BeatScholarLinuxEditor> editor_;
    juce::DocumentWindow window_ { "Randomizer file actions", juce::Colours::black, juce::DocumentWindow::closeButton };
    std::vector<std::function<bool()>> steps_;
    std::function<void()> done_;
    double deadline_ = 0;
    std::size_t step_ = 0;
    int wrapper_ = 0;
};

void testTextEntryTabRouting(BeatScholarLinuxEditor& editor,
                             BeatScholarLinuxProcessor& processor,
                             const juce::File& output, const juce::String& wrapper)
{
    auto* slicer = childWithId<juce::TextButton>(editor, "brush.slicer");
    auto* drum = childWithId<juce::TextButton>(editor, "brush.drum");
    auto* sound = childWithId<juce::Slider>(editor, "sound.0");
    auto* peer = editor.getPeer();
    check(slicer != nullptr && drum != nullptr && sound != nullptr && peer != nullptr,
          "locate text-entry keyboard routing controls");
    if (slicer == nullptr || drum == nullptr || sound == nullptr || peer == nullptr) return;
    auto* previousBrush = drum->getToggleState() ? drum : slicer;
    slicer->onClick();
    const auto selectedPad = processor.projectState().ui.selectedPad;
    for (const bool reverse : { false, true })
    {
        editor.mouseDoubleClick(visualEvent(editor, sound->getBounds().getCentre().toFloat()));
        auto* entry = childWithId<juce::TextEditor>(editor, "control.value");
        check(entry != nullptr && entry->isVisible() && entry->hasKeyboardFocus(false),
              "numeric value receives real peer keyboard focus");
        if (entry == nullptr) break;
        entry->setText("0", false);
        entry->selectAll();
        // Dispatch through the peer: a direct editor.keyPressed() call would
        // bypass TextEditor's handling of printable and filtered characters.
        peer->handleKeyPress(juce::KeyPress('3', {}, '3'));
        peer->handleKeyPress(juce::KeyPress('q', {}, 'q'));
        check(entry->getText() == "3" && processor.projectState().ui.selectedPad == selectedPad
                  && slicer->getToggleState(),
              "numeric input consumes typed digits and filtered pad shortcuts");
        if (!reverse) saveVisual(editor, output, ("numeric-entry-" + wrapper + ".png").toRawUTF8());
        peer->handleKeyPress(juce::KeyPress(juce::KeyPress::tabKey,
            reverse ? juce::ModifierKeys::shiftModifier : juce::ModifierKeys::noModifiers, 0));
        check(!entry->hasKeyboardFocus(false),
              "Tab and Shift-Tab leave numeric entry through normal focus traversal");
        check(slicer->getToggleState() && !drum->getToggleState(),
              "Tab and Shift-Tab in numeric entry preserve the active brush");
        entry->onEscapeKey();
        editor.grabKeyboardFocus();
        slicer->onClick();
    }
    peer->handleKeyPress(juce::KeyPress(juce::KeyPress::tabKey));
    check(drum->getToggleState(), "Tab outside text entry still selects the Drum brush");
    peer->handleKeyPress(juce::KeyPress(juce::KeyPress::tabKey));
    check(slicer->getToggleState(), "Tab outside text entry restores the previous brush");
    previousBrush->onClick();
    editor.grabKeyboardFocus();
}

void testKeyboardFocus(const juce::File& output)
{
    NestedPresetMenuTests nestedPresets(output.getChildFile("nested-presets"));
    RandomizerFileMenuTests randomizerFiles(output.getChildFile("randomizer-file-menu"));
    SwingReferenceMenuTests swingReferenceMenus(output);
    InitPresetMenuTests initPresetMenus(output);
    TutorialHeaderAndFactoryMenus headerAndFactory(output);
    TutorialArrangementMenuTests arrangementMenus(output);
    PatternRenameTests patternRename;
    TutorialSampleChooserTests sampleChooser(output);
    bsl::ui::BeatScholarLookAndFeel look;
    juce::DocumentWindow parent("Beat Scholar focus regression", juce::Colours::black,
                                juce::DocumentWindow::closeButton);
    juce::TextButton button;
    juce::Slider rotary, linear;
    parent.setLookAndFeel(&look);
    parent.setBounds(0, 0, 300, 120);
    parent.setWantsKeyboardFocus(true);
    parent.setVisible(true);
    parent.toFront(true);
    button.setComponentID("toolbar.play");
    button.setBounds(10, 10, 60, 60);
    rotary.setBounds(90, 10, 60, 60);
    rotary.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    linear.setBounds(170, 10, 110, 60);
    linear.setSliderStyle(juce::Slider::LinearHorizontal);
    for (auto* slider : { &rotary, &linear })
        slider->setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    for (auto* control : std::array<juce::Component*, 3> { &button, &rotary, &linear })
    {
        parent.addAndMakeVisible(control);
        control->setWantsKeyboardFocus(true);
    }
    auto laneProcessor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_Standalone);
    laneProcessor->projectState().patterns[0].lanes = { bsl::LaneState::make(4) };
    auto laneEditor = std::make_unique<BeatScholarLinuxEditor>(*laneProcessor);
    laneEditor->setSize(1280, 720);
    const std::array<const char*, 3> keys { "Left", "Right", "Down" };
    const std::array<int, 3> keyCodes { juce::KeyPress::leftKey, juce::KeyPress::rightKey, juce::KeyPress::downKey };
    // X11 commands finish before JUCE necessarily receives the events. Let the
    // message loop deliver focus/key changes, and fail with a bounded deadline.
    juce::String inputBarrierDetail, lastInjectedKey;
    std::function<void(std::function<bool()>, std::function<void()>, juce::String, double)> poll;
    poll = [&](auto ready, auto next, auto label, double deadline) {
        const bool received = ready();
        if (received || juce::Time::getMillisecondCounterHiRes() >= deadline)
        {
            check(received, label + (received ? juce::String() : ": " + inputBarrierDetail));
            if (!received && label == "JUCE receives every injected key, mouse and menu action")
            {
               #if JUCE_LINUX
                if (juce::bslX11FailureSnapshot != nullptr)
                    std::cerr << juce::bslX11FailureSnapshot() << std::endl;
               #endif
                // Observe only after recording the timeout. A separate Xlib
                // connection cannot consume JUCE's queued input, and this never
                // turns a failed assertion into a retry or passing result.
                const auto probe = juce::SystemStats::getEnvironmentVariable("BSL_TEST_X11_STATE_PROBE", {});
                const auto python = juce::SystemStats::getEnvironmentVariable("BSL_TEST_PYTHON", {});
                juce::ChildProcess observation;
                if (probe.isNotEmpty() && python.isNotEmpty()
                    && observation.start(juce::StringArray { python, probe }))
                {
                    std::cerr << "Expected X11 focus window: "
                              << reinterpret_cast<std::uintptr_t>(parent.getPeer()->getNativeHandle())
                              << std::endl;
                    if (!observation.waitForProcessToFinish(2000))
                        observation.kill();
                    std::cerr << observation.readAllProcessOutput() << std::endl;
                }
            }
            // The editor also reflects momentary shortcuts in its 20 Hz timer.
            juce::Timer::callAfterDelay(65, next);
        }
        else
            juce::Timer::callAfterDelay(10, [&, ready, next, label, deadline] {
                poll(ready, next, label, deadline);
            });
    };
    const auto waitUntil = [&](std::function<bool()> ready, std::function<void()> next,
                               juce::String label) {
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + 1500.0;
        juce::Timer::callAfterDelay(10, [&, ready, next, label, deadline] {
            poll(ready, next, label, deadline);
        });
    };
    const auto focusEditor = [&](std::function<void()> next) {
        auto* content = parent.getContentComponent();
        juce::Desktop::setMousePosition(content->localPointToGlobal(juce::Point<int>{650, 400}));
        const auto window = juce::String(static_cast<juce::uint64>(
            reinterpret_cast<std::uintptr_t>(parent.getPeer()->getNativeHandle())));
        auto command = std::make_shared<juce::ChildProcess>();
        const bool started = command->start(juce::StringArray { "xdotool", "windowfocus", "--sync", window });
        check(started, "start editor focus only on isolated Xvfb display");
        waitUntil([&, command, started] {
            return started && !command->isRunning() && command->getExitCode() == 0
                && parent.getPeer()->isFocused();
        }, [&, content, next] {
            content->grabKeyboardFocus();
            waitUntil([content] { return content->hasKeyboardFocus(true); }, next,
                      "editor receives isolated keyboard focus");
        }, "X11 delivers focus to the editor peer");
    };
    std::map<juce::String, bool> expectedKeys;
    juce::StringArray pendingKeyActions;
    const auto sendKey = [&](const char* action, const char* key) {
        pendingKeyActions.add(action);
        pendingKeyActions.add(key);
        expectedKeys[key] = juce::String(action) == "keydown";
        lastInjectedKey = juce::String(action) + " " + key;
    };
    std::function<bool()> pendingUiInput;
    std::size_t momentaryStep = 0;
    juce::String pendingClickDetail;
    const auto afterInput = [&](std::function<void()> next) {
        const auto uiReady = std::move(pendingUiInput);
        pendingUiInput = nullptr;
        std::shared_ptr<juce::ChildProcess> keyCommand;
        bool keysStarted = true;
        if (!pendingKeyActions.isEmpty())
        {
            juce::StringArray command { "xdotool" };
            command.addArray(pendingKeyActions);
            pendingKeyActions.clear();
            keyCommand = std::make_shared<juce::ChildProcess>();
            keysStarted = keyCommand->start(command);
            check(keysStarted, "start keys only on isolated Xvfb display");
        }
        // Keep the message loop dispatching during injection, as for mouse
        // clicks. Batch adjacent key actions in one child to preserve order.
        waitUntil([&, uiReady, keyCommand, keysStarted] {
            if (keyCommand && (!keysStarted || keyCommand->isRunning() || keyCommand->getExitCode() != 0))
            {
                inputBarrierDetail = "key injection has not completed: " + lastInjectedKey;
                return false;
            }
            // Observe JUCE's delivered state without XQueryPointer. Realtime
            // queries can consume X input into Xlib's queue before the event FD
            // wakes JUCE, stranding the very key this barrier is waiting for.
            const auto mods = juce::ModifierKeys::getCurrentModifiers();
            for (const auto& [key, expected] : expectedKeys)
            {
                const int code = key == "Left" ? juce::KeyPress::leftKey
                               : key == "Right" ? juce::KeyPress::rightKey
                               : key == "Down" ? juce::KeyPress::downKey
                               : key == "slash" ? '/' : static_cast<int>(key[0]);
                const bool down = key == "Alt_L" ? mods.isAltDown()
                                : key == "Shift_L" ? mods.isShiftDown()
                                : juce::KeyPress::isKeyCurrentlyDown(code);
                if (down != expected)
                {
                    inputBarrierDetail = "after " + lastInjectedKey + ", " + key
                        + " expected=" + juce::String(expected ? 1 : 0)
                        + " actual=" + juce::String(down ? 1 : 0);
                    return false;
                }
            }
            if (uiReady && (!uiReady() || mods.isLeftButtonDown()))
            {
                inputBarrierDetail = "step " + juce::String(static_cast<int>(momentaryStep))
                    + ": " + pendingClickDetail + ", modal="
                    + juce::String(juce::Component::getNumCurrentlyModalComponents())
                    + ", leftDown=" + juce::String(mods.isLeftButtonDown() ? 1 : 0);
                return false;
            }
            return true;
        }, next, "JUCE receives every injected key, mouse and menu action");
    };
    auto shortcutProcessor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    shortcutProcessor->projectState().patterns[0].lanes = { bsl::LaneState::make(4) };
    auto shortcutEditor = std::make_unique<BeatScholarLinuxEditor>(*shortcutProcessor);
    shortcutEditor->setSize(1280, 720);
    struct ClickDeliveryTrace final : juce::MouseListener
    {
        explicit ClickDeliveryTrace(juce::Component& component) : editor(component)
        {
            editor.addMouseListener(this, true);
        }
        ~ClickDeliveryTrace() override { editor.removeMouseListener(this); }
        void mouseDown(const juce::MouseEvent& event) override
        {
            ++downs;
            const auto p = event.getEventRelativeTo(&editor).getPosition();
            lastDown = "down=" + juce::String(p.x) + "," + juce::String(p.y)
                + " modalAfterDown=" + juce::String(juce::Component::getNumCurrentlyModalComponents())
                + " peerFocused=" + juce::String(editor.getPeer() != nullptr && editor.getPeer()->isFocused() ? 1 : 0);
        }
        void mouseUp(const juce::MouseEvent&) override { ++ups; }
        juce::String describe() const
        {
            return " delivered=" + juce::String(downs) + "/" + juce::String(ups) + " " + lastDown;
        }
        juce::Component& editor;
        int downs = 0, ups = 0;
        juce::String lastDown;
    } clickDelivery(*shortcutEditor);
    const auto brushSelected = [&](const char* id) {
        auto* control = childWithId<juce::TextButton>(*shortcutEditor, id);
        return control != nullptr && control->getToggleState();
    };
    const auto chooseBrush = [&](const char* id) {
        auto* control = childWithId<juce::TextButton>(*shortcutEditor, id);
        check(control != nullptr, "momentary test locates brush");
        if (control != nullptr) control->onClick();
        shortcutEditor->grabKeyboardFocus();
    };
    const auto randomPanelVisible = [&] {
        auto* control = childWithId<juce::Slider>(*shortcutEditor, "random.0");
        return control != nullptr && control->isVisible();
    };
    // Use the real dropdown and X11 beat/lane clicks: selecting a brush alone
    // cannot establish that its temporary action or restored subdivision works.
    std::vector<bsl::BeatState> shortcutOriginalBeats;
    const auto clickShortcutEditor = [&](juce::Point<int> position, std::function<bool()> ready) {
        clickDelivery.downs = clickDelivery.ups = 0;
        clickDelivery.lastDown.clear();
        const auto screen = shortcutEditor->localPointToGlobal(position);
        auto command = std::make_shared<juce::ChildProcess>();
        const bool peerFocused = shortcutEditor->getPeer() != nullptr
            && shortcutEditor->getPeer()->isFocused();
        const int modalBefore = juce::Component::getNumCurrentlyModalComponents();
        const auto expectedWindow = juce::String(static_cast<juce::int64>(
            reinterpret_cast<std::uintptr_t>(shortcutEditor->getPeer()->getNativeHandle())));
        auto launched = std::make_shared<bool>(false);
        const auto launchClick = [&, command, launched] {
            *launched = command->start(juce::StringArray { "xdotool", "click", "1",
                                                          "getmouselocation", "--shell" });
            check(*launched, "start shortcut editor click only on isolated Xvfb display");
        };
        const auto launch = [&, screen, launchClick] {
            auto motion = std::make_shared<juce::ChildProcess>();
            const bool started = motion->start(juce::StringArray { "xdotool", "mousemove", "--sync",
                juce::String(screen.x), juce::String(screen.y) });
            check(started, "start shortcut editor pointer motion only on isolated Xvfb display");
            // Drain motion on a separate message-loop turn before pressing.
            // A single xdotool motion/click command can finish before JUCE
            // dispatches the motion, leaving its click target stale.
            waitUntil([motion, started] {
                return started && !motion->isRunning() && motion->getExitCode() == 0;
            }, launchClick, "X11 pointer motion completes before shortcut click");
        };
        // Deliver the click while JUCE can dispatch X11 events. Blocking its
        // message thread until xdotool exits can strand the input before the
        // menu has received it. Keep the child alive and observe both results.
        pendingUiInput = [&, command, screen, launched, peerFocused, modalBefore, expectedWindow,
                          ready = std::move(ready), sawModal = false, outputRead = false,
                          pointerDetail = juce::String()]() mutable {
            const bool running = *launched && command->isRunning();
            if (*launched && !running && !outputRead)
            {
                pointerDetail = command->readAllProcessOutput().replace("\n", " ").trim();
                outputRead = true;
            }
            sawModal = sawModal || juce::Component::getCurrentlyModalComponent() != nullptr;
            pendingClickDetail = "click at " + juce::String(screen.x) + ","
                + juce::String(screen.y) + ", xdotool="
                + (running ? juce::String("running") : juce::String(command->getExitCode()))
                + clickDelivery.describe() + " sawModal=" + juce::String(sawModal ? 1 : 0)
                + " peerFocusedBefore=" + juce::String(peerFocused ? 1 : 0)
                + " modalBefore=" + juce::String(modalBefore)
                + " launched=" + juce::String(*launched ? 1 : 0)
                + " expectedWindow=" + expectedWindow + " pointer=" + pointerDetail;
            return *launched && !running && command->getExitCode() == 0 && ready();
        };
        // Restore native focus and allow its events to drain before every
        // injected click; the earlier peer snapshot is diagnostic only.
        focusEditor(launch);
    };
    const auto clickShortcutGrid = [&](juce::Point<int> position) {
        const auto revision = shortcutProcessor->projectEditor().revision();
        clickShortcutEditor(position, [&, revision] {
            return shortcutProcessor->projectEditor().revision() > revision;
        });
    };
    const auto openSubdivisionMenu = [&] {
        clickShortcutEditor({894, 30}, [] {
            return juce::Component::getCurrentlyModalComponent() != nullptr;
        });
    };
    std::function<juce::AccessibilityHandler*(juce::Component&)> findFour;
    findFour = [&](juce::Component& component) -> juce::AccessibilityHandler* {
        if (auto* handler = component.getAccessibilityHandler();
            handler != nullptr && handler->getTitle() == "4") return handler;
        for (auto* child : component.getChildren())
            if (auto* item = findFour(*child)) return item;
        return nullptr;
    };
    const auto selectFour = [&] {
        auto* menu = juce::Component::getCurrentlyModalComponent();
        auto* item = menu != nullptr ? findFour(*menu) : nullptr;
        const bool selected = item != nullptr
            && item->getActions().invoke(juce::AccessibilityActionType::press);
        check(selected, "select four slices through the actual Slicer dropdown at step "
              + juce::String(static_cast<int>(momentaryStep)));
        if (!selected)
        {
            saveVisual(*shortcutEditor, output, "slicer-dropdown-failure.png");
            auto* hit = shortcutEditor->getComponentAt(894, 30);
            std::cerr << "Slicer dropdown failure: editor="
                      << shortcutEditor->getWidth() << "x" << shortcutEditor->getHeight()
                      << ", hit=" << (hit != nullptr ? hit->getComponentID().toStdString() : "none")
                      << ", editorHit=" << (hit == shortcutEditor.get())
                      << ", focused=" << shortcutEditor->hasKeyboardFocus(true) << std::endl;
            juce::PopupMenu::dismissAllActiveMenus();
        }
        pendingUiInput = [] { return juce::Component::getCurrentlyModalComponent() == nullptr; };
    };
    const auto undoShortcutEdit = [&] {
        check(shortcutProcessor->projectEditor().undo()
                  && shortcutProcessor->projectState().patterns[0].lanes[0].beats == shortcutOriginalBeats
                  && !shortcutProcessor->projectEditor().canUndo(),
              "one undo restores the complete pre-shortcut lane without extra history");
    };
    const auto randomizedTriple = [](const bsl::BeatState& beat) {
        return beat.slices.size() == 3
            && std::all_of(beat.slices.begin(), beat.slices.end(), [](const auto& slice) {
                return slice.enabled && slice.padIndex == 7 && slice.velocity == 0.5f
                    && slice.velocityAssigned;
            });
    };
    const auto testBooleanResets = [&] {
        check(juce::ModifierKeys::getCurrentModifiers().isAltDown(),
              "isolated editor observes held Alt for parameter resets");
        const auto reset = [&](const char* id, const char* label, auto value, bool defaultValue) {
            juce::TextButton* control = id == nullptr ? nullptr
                : childWithId<juce::TextButton>(*shortcutEditor, id);
            if (control == nullptr && label != nullptr)
                for (auto* child : shortcutEditor->getChildren())
                    if (auto* button = dynamic_cast<juce::TextButton*>(child);
                        button != nullptr && button->getButtonText() == label)
                        control = button;
            check(control != nullptr, "reset test locates boolean parameter");
            if (control == nullptr) return;
            value() = !defaultValue;
            if (id != nullptr && juce::String(id) == "sample.oneshot")
                shortcutProcessor->parameters().getParameter("pad1OneShot")
                    ->setValueNotifyingHost(value() ? 1.0f : 0.0f);
            control->onClick();
            check(value() == defaultValue, "Alt-click restores boolean default");
            control->onClick();
            check(value() == defaultValue, "Alt-click at boolean default does not toggle");
            check(shortcutProcessor->restoreProjectHistory(false) && value() == !defaultValue
                      && !shortcutProcessor->projectEditor().canUndo(),
                  "boolean reset is one undoable action and default reset adds no history");
        };
        reset("kit.audition", nullptr, [&]() -> bool& {
            return shortcutProcessor->projectState().global.auditionDuringPlayback; }, true);
        reset("kit.lock", nullptr, [&]() -> bool& {
            return shortcutProcessor->projectState().global.kitLocked; }, false);
        reset(nullptr, "S", [&]() -> bool& {
            return shortcutProcessor->projectState().kit.pads[0].solo; }, false);
        reset(nullptr, "M", [&]() -> bool& {
            return shortcutProcessor->projectState().kit.pads[0].muted; }, false);
        reset("sample.oneshot", nullptr, [&]() -> bool& {
            return shortcutProcessor->projectState().kit.pads[0].oneShot; }, true);
        reset("sample.mono", nullptr, [&]() -> bool& {
            return shortcutProcessor->projectState().kit.pads[0].mono; }, false);
        chooseBrush("brush.dice");
        for (int index = 0; index < 4; ++index)
            reset(("random.module." + juce::String(index)).toRawUTF8(), nullptr, [&]() -> bool& {
                auto& r = shortcutProcessor->projectState().randomizer;
                return *std::array<bool*, 4>{ &r.noteSelectionEnabled, &r.slicingEnabled,
                    &r.triggeringEnabled, &r.velocityEnabled }[static_cast<std::size_t>(index)];
            }, true);
        reset("random.fillEmpty", nullptr, [&]() -> bool& {
            return shortcutProcessor->projectState().randomizer.fillEmptyOnly; }, false);
        chooseBrush("brush.drum");
        for (int index = 0; index < 2; ++index)
        {
            const auto value = [&]() -> bool& {
                auto& lane = shortcutProcessor->projectState().patterns[0].lanes[0];
                return index == 0 ? lane.solo : lane.muted;
            };
            value() = true;
            const auto click = visualEvent(*shortcutEditor, {33.0f, index == 0 ? 275.5f : 295.5f},
                juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
            shortcutEditor->mouseDown(click);
            shortcutEditor->mouseUp(click);
            check(!value(), "Alt-click resets lane Solo or Mute");
            shortcutEditor->mouseDown(click);
            shortcutEditor->mouseUp(click);
            check(!value(), "Alt-click at default lane state does not toggle");
            check(shortcutProcessor->projectEditor().undo() && value()
                      && !shortcutProcessor->projectEditor().canUndo(),
                  "lane reset adds exactly one undo action");
        }
    };
    const std::vector<std::function<void()>> momentarySteps {
        [&] {
            parent.setContentNonOwned(shortcutEditor.get(), true);
            parent.toFront(true);
            juce::Desktop::setMousePosition(shortcutEditor->localPointToGlobal(juce::Point<int>{650, 400}));
            chooseBrush("brush.slicer");
        },
        [&] {
            // Let the window focus event arrive before injecting the first shortcut.
            check(shortcutEditor->hasKeyboardFocus(true), "shortcut editor receives keyboard focus");
            sendKey("keydown", "Alt_L");
        },
        [&] {
            check(juce::ModifierKeys::getCurrentModifiers().isAltDown(),
                  "Alt key event reaches the isolated editor test display");
            check(brushSelected("brush.velocity") && !brushSelected("brush.slicer"),
                  "holding Alt visibly selects Velocity instead of the previous brush");
            saveVisual(*shortcutEditor, output, "alt-velocity-brush.png");
            sendKey("keyup", "Alt_L");
        },
        [&] {
            check(brushSelected("brush.slicer"), "releasing Alt restores the Slicer brush");
            chooseBrush("brush.dice");
            sendKey("keydown", "Alt_L");
        },
        [&] {
            check(brushSelected("brush.velocity") && randomPanelVisible(),
                  "Alt selects Velocity while keeping randomizer controls available for reset");
            sendKey("keydown", "3");
        },
        [&] {
            check(brushSelected("brush.velocity"), "Alt takes priority over a held number shortcut");
            sendKey("keyup", "Alt_L");
        },
        [&] {
            check(brushSelected("brush.slicer"), "releasing Alt resumes the still-held number shortcut");
            sendKey("keyup", "3");
        },
        [&] {
            check(brushSelected("brush.dice") && randomPanelVisible(),
                  "releasing both momentary shortcuts restores Randomizer and its panel");
            chooseBrush("brush.drum");
            sendKey("keydown", "slash");
        },
        [&] {
            check(brushSelected("brush.dice") && randomPanelVisible(),
                  "holding slash selects Randomizer and its panel");
            sendKey("keydown", "Alt_L");
        },
        [&] {
            check(brushSelected("brush.velocity") && randomPanelVisible(),
                  "Alt temporarily overrides the slash brush without hiding its controls");
            sendKey("keyup", "slash");
        },
        [&] {
            check(brushSelected("brush.velocity") && !randomPanelVisible(),
                  "releasing slash preserves held Alt and restores the original panel");
            sendKey("keyup", "Alt_L");
        },
        [&] {
            check(brushSelected("brush.drum") && !shortcutProcessor->projectEditor().canUndo(),
                  "releasing every shortcut restores Drum without editing history");
            sendKey("keydown", "Alt_L");
        },
        [&] { testBooleanResets(); sendKey("keyup", "Alt_L"); },
        [&] { chooseBrush("brush.slicer"); sendKey("keydown", "Alt_L"); },
        [&] {
            check(brushSelected("brush.velocity"), "Alt is active before host state restoration");
            auto restored = shortcutProcessor->projectState();
            restored.ui.randomizerVisible = false;
            const auto bytes = bsl::statecodec::encode(restored);
            shortcutProcessor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        },
        [&] {
            check(brushSelected("brush.velocity"), "held Alt remains active across host state restoration");
            sendKey("keyup", "Alt_L");
        },
        [&] {
            check(brushSelected("brush.slicer"), "Alt release after restoration returns to the base brush");
            sendKey("keydown", "slash");
        },
        [&] {
            check(brushSelected("brush.dice") && randomPanelVisible(), "slash is active before restoration");
            auto restored = shortcutProcessor->projectState();
            restored.ui.randomizerVisible = false;
            const auto bytes = bsl::statecodec::encode(restored);
            shortcutProcessor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        },
        [&] {
            check(brushSelected("brush.dice") && randomPanelVisible(),
                  "held slash temporarily overrides the restored panel");
            sendKey("keyup", "slash");
        },
        [&] {
            check(brushSelected("brush.slicer") && !randomPanelVisible(),
                  "slash release restores the loaded panel and base brush");
            auto& state = shortcutProcessor->projectState();
            state.patterns[0].lanes = { bsl::LaneState::make(4) };
            shortcutOriginalBeats = state.patterns[0].lanes[0].beats;
            state.randomizer.selectedPads = {7};
            state.randomizer.selectedSubdivisions = {3};
            state.randomizer.noteSelectionEnabled = state.randomizer.slicingEnabled = true;
            state.randomizer.triggeringEnabled = state.randomizer.velocityEnabled = true;
            state.randomizer.fillEmptyOnly = false;
            state.randomizer.triggerChance = 1.0f;
            state.randomizer.minimumVelocity = state.randomizer.maximumVelocity = 0.5f;
            openSubdivisionMenu();
        },
        [&] { selectFour(); },
        [&] { clickShortcutGrid({196, 306}); },
        [&] {
            check(shortcutProcessor->projectState().patterns[0].lanes[0].beats[0].slices.size() == 4,
                  "dropdown selection establishes a persistent four-slice Slicer brush");
            undoShortcutEdit();
            sendKey("keydown", "slash");
        },
        [&] {
            check(brushSelected("brush.dice") && randomPanelVisible(),
                  "slash from Slicer displays the tutorial's momentary Randomizer panel");
            clickShortcutGrid({196, 306});
        },
        [&] {
            const auto& beats = shortcutProcessor->projectState().patterns[0].lanes[0].beats;
            check(randomizedTriple(beats[0])
                      && std::equal(beats.begin() + 1, beats.end(), shortcutOriginalBeats.begin() + 1),
                  "held slash plus beat click applies current Randomizer settings only to that beat");
            saveVisual(*shortcutEditor, output, "tutorial-slash-beat-held.png");
            undoShortcutEdit();
            clickShortcutGrid({33, 306});
        },
        [&] {
            const auto& beats = shortcutProcessor->projectState().patterns[0].lanes[0].beats;
            check(std::all_of(beats.begin(), beats.end(), randomizedTriple),
                  "held slash plus Lane Arrow randomizes every beat using current settings");
            saveVisual(*shortcutEditor, output, "tutorial-slash-lane-held.png");
            undoShortcutEdit();
            sendKey("keyup", "slash");
        },
        [&] {
            check(brushSelected("brush.slicer") && !randomPanelVisible(),
                  "slash release after beat and lane edits restores Slicer and sound controls");
            clickShortcutGrid({196, 306});
        },
        [&] {
            check(shortcutProcessor->projectState().patterns[0].lanes[0].beats[0].slices.size() == 4,
                  "slash release preserves the Slicer subdivision chosen in its dropdown");
            saveVisual(*shortcutEditor, output, "tutorial-slash-released-slicer.png");
            undoShortcutEdit();
            openSubdivisionMenu();
        },
        [&] { selectFour(); },
        [&] { sendKey("keydown", "Alt_L"); },
        [&] {
            check(brushSelected("brush.velocity"), "Alt temporarily replaces the four-slice Slicer");
            sendKey("keyup", "Alt_L");
        },
        [&] { clickShortcutGrid({196, 306}); },
        [&] {
            check(brushSelected("brush.slicer")
                      && shortcutProcessor->projectState().patterns[0].lanes[0].beats[0].slices.size() == 4,
                  "Alt release preserves the Slicer subdivision chosen in its dropdown");
            undoShortcutEdit();
            openSubdivisionMenu();
        },
        [&] { selectFour(); },
        [&] { sendKey("keydown", "2"); },
        [&] { clickShortcutGrid({196, 306}); },
        [&] {
            check(shortcutProcessor->projectState().patterns[0].lanes[0].beats[0].slices.size() == 2,
                  "held number temporarily overrides the dropdown's four-slice selection");
            undoShortcutEdit();
            sendKey("keyup", "2");
        },
        [&] { clickShortcutGrid({196, 306}); },
        [&] {
            check(brushSelected("brush.slicer")
                      && shortcutProcessor->projectState().patterns[0].lanes[0].beats[0].slices.size() == 4,
                  "number release restores the Slicer subdivision chosen before the shortcut");
            undoShortcutEdit();
            chooseBrush("brush.drum");
            sendKey("keydown", "Shift_L");
        },
        [&] {
            check(juce::ModifierKeys::getCurrentModifiers().isShiftDown(),
                  "isolated editor observes held Shift for lane reset");
            const auto view = shortcutEditor->createComponentSnapshot(shortcutEditor->getLocalBounds());
            check(similar(view.getPixelAt(33, 306), juce::Colour(look.palette().accentBright)),
                  "held Shift displays the manual's lane-wide action arrow");
            saveVisual(*shortcutEditor, output, "lane-shift-held.png");
            sendKey("keyup", "Shift_L");
        },
        [&] {
            const auto view = shortcutEditor->createComponentSnapshot(shortcutEditor->getLocalBounds());
            check(!similar(view.getPixelAt(33, 306), juce::Colour(look.palette().accentBright)),
                  "releasing lane shortcut restores the ordinary lane controls");
            arrangementMenus.start([&] {
                sampleChooser.start([&] {
                    headerAndFactory.start([&] {
                        initPresetMenus.start([&] {
                            swingReferenceMenus.start([&] {
                                patternRename.start([&] {
                                    randomizerFiles.start([&] {
                                        nestedPresets.start([] { juce::MessageManager::getInstance()->stopDispatchLoop(); });
                                    });
                                });
                            });
                        });
                    });
                });
            });
        }
    };
    std::function<void(std::size_t)> testMomentaryShortcuts;
    testMomentaryShortcuts = [&](std::size_t step) {
        momentaryStep = step;
        momentarySteps[step]();
        if (step == 0)
            focusEditor([&] {
                testTextEntryTabRouting(*shortcutEditor, *shortcutProcessor, output, "vst3");
                testMomentaryShortcuts(1);
            });
        else if (step + 1 < momentarySteps.size())
            afterInput([&, step] { testMomentaryShortcuts(step + 1); });
    };
    std::function<void(int)> testBarPaste;
    testBarPaste = [&](int meterCase) {
        auto& state = laneProcessor->projectState();
        state.ui.patternMode = false;
        state.activePattern = 0;
        const int copiedBeats = meterCase == 0 ? 4 : 3;
        const int copiedDenominator = meterCase == 0 ? 4 : 8;
        auto& source = state.patterns[0];
        source.bars = {{copiedBeats, copiedDenominator}};
        source.lanes = {bsl::LaneState::make(static_cast<std::size_t>(copiedBeats))};
        source.lanes[0].beats[0] = bsl::BeatState::withSubdivision(5, 2, 0.7f);
        source.lanes[0].beats[0].slices[1].enabled = false;
        const auto copied = source.lanes[0].beats;
        auto& destination = state.patterns[1];
        destination.bars = {{4, 4}, {2, 4}};
        destination.lanes = {bsl::LaneState::make(6), bsl::LaneState::make(6)};
        destination.lanes[1].name = "Extra lane";
        destination.lanes[1].muted = true;
        for (auto& beat : destination.lanes[1].beats)
            beat = bsl::BeatState::withSubdivision(3, 8, 0.4f);
        destination.lanes[0].beats[4] = bsl::BeatState::withSubdivision(7, 6, 0.9f);
        const auto before = destination;
        sendKey("keydown", "c");
        afterInput([&, meterCase, copiedBeats, copiedDenominator, copied, before] {
            laneEditor->mouseDown(visualEvent(*laneEditor, {180.0f, 80.0f}));
            laneProcessor->projectState().activePattern = 1;
            sendKey("keyup", "c");
            sendKey("keydown", "v");
            afterInput([&, meterCase, copiedBeats, copiedDenominator, copied, before] {
                laneEditor->mouseDown(visualEvent(*laneEditor, {180.0f, 80.0f}));
                sendKey("keyup", "v");
                const auto& pasted = laneProcessor->projectState().patterns[1];
                check(pasted.bars.size() == 2 && pasted.bars[0].numerator == copiedBeats
                          && pasted.bars[0].denominator == copiedDenominator,
                      "bar paste replaces the destination meter");
                check(pasted.lanes.size() == 2 && pasted.lanes[1].name == "Extra lane"
                          && pasted.lanes[1].muted,
                      "bar paste preserves destination lane topology and controls");
                check(std::equal(copied.begin(), copied.end(), pasted.lanes[0].beats.begin()),
                      "bar paste overwrites every copied beat attribute");
                bool extraLaneEmpty = true;
                for (int beat = 0; beat < copiedBeats; ++beat)
                    for (const auto& slice : pasted.lanes[1].beats[static_cast<std::size_t>(beat)].slices)
                        extraLaneEmpty &= !slice.enabled;
                check(extraLaneEmpty, "bar paste clears old hits in destination-only lanes");
                for (std::size_t lane = 0; lane < 2; ++lane)
                    check(pasted.lanes[lane].beats.size() == static_cast<std::size_t>(copiedBeats + 2)
                              && std::equal(before.lanes[lane].beats.begin() + 4,
                                            before.lanes[lane].beats.end(),
                                            pasted.lanes[lane].beats.begin() + copiedBeats),
                          "bar paste preserves all later bars across a meter change");
                saveVisual(*laneEditor, output, "bar-paste-cross-pattern.png");
                check(laneProcessor->projectEditor().undo(), "bar paste creates an undo step");
                const auto& restored = laneProcessor->projectState().patterns[1];
                check(restored.bars[0].numerator == 4 && restored.bars[0].denominator == 4
                          && restored.lanes[0].beats == before.lanes[0].beats
                          && restored.lanes[1].beats == before.lanes[1].beats,
                      "one undo restores the full destination bar and all lane content");
                afterInput([&, meterCase] {
                    if (meterCase == 0) testBarPaste(1);
                    else testMomentaryShortcuts(0);
                });
            });
        });
    };
    const auto testPatternPaste = [&] {
        check(laneProcessor->projectEditor().addPattern(), "add pattern paste destination");
        auto& state = laneProcessor->projectState();
        state.ui.patternMode = true;
        state.activePattern = 0;
        state.patterns[0].name = "Source";
        state.patterns[1].name = "Destination";
        state.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(5, 2, 0.7f);
        const auto destinationId = state.patterns[1].runtimeId;
        const auto destinationNote = state.patterns[1].triggerNote;
        sendKey("keydown", "c");
        afterInput([&, destinationId, destinationNote] {
            laneEditor->mouseDown(visualEvent(*laneEditor, {1205.0f, 146.0f}));
            sendKey("keyup", "c");
            sendKey("keydown", "v");
            afterInput([&, destinationId, destinationNote] {
                laneEditor->mouseDown(visualEvent(*laneEditor, {1205.0f, 218.0f}));
                sendKey("keyup", "v");
                const auto& patterns = laneProcessor->projectState().patterns;
                check(patterns[1].lanes[0].beats[0] == patterns[0].lanes[0].beats[0],
                      "C/V pattern-pad interaction pastes beat content");
                check(patterns[1].runtimeId == destinationId && destinationId != patterns[0].runtimeId
                          && patterns[1].triggerNote == destinationNote && patterns[1].name == "Destination",
                      "pattern paste preserves destination identity, MIDI trigger and name");
                check(laneProcessor->projectEditor().undo()
                          && laneProcessor->projectState().patterns[1].runtimeId == destinationId,
                      "undo pattern paste preserves destination identity");
                afterInput([&] { testBarPaste(0); });
            });
        });
    };
    const auto testVelocityBrushPaste = [&] {
        auto& pattern = laneProcessor->projectState().patterns[0];
        pattern.bars = {{4, 4}};
        pattern.lanes = { bsl::LaneState::make(4) };
        pattern.lanes[0].beats[0] = bsl::BeatState::withSubdivision(5, 2, 0.7f);
        pattern.lanes[0].beats[0].slices[1].enabled = false;
        pattern.lanes[0].beats[0].slices[2].velocity = 0.31f;
        pattern.lanes[0].beats[1] = bsl::BeatState::withSubdivision(3, 8, 0.4f);
        const auto before = pattern.lanes[0].beats;
        auto* velocity = childWithId<juce::TextButton>(*laneEditor, "brush.velocity");
        check(velocity != nullptr, "velocity brush is available for clipboard regression");
        if (velocity == nullptr) { testPatternPaste(); return; }
        velocity->onClick();
        sendKey("keydown", "c");
        afterInput([&, before] {
            check(juce::KeyPress::isKeyCurrentlyDown('c'), "isolated editor observes held C key");
            const auto copy = visualEvent(*laneEditor, {196.0f, 306.0f});
            laneEditor->mouseDown(copy);
            laneEditor->mouseUp(copy);
            check(laneProcessor->projectState().patterns[0].lanes[0].beats == before
                      && !laneProcessor->projectEditor().canUndo(),
                  "C-click with Velocity brush copies without editing or history");
            const auto baseline = laneEditor->createComponentSnapshot(laneEditor->getLocalBounds());
            saveVisual(*laneEditor, output, "held-v-before-preview.png");
            sendKey("keyup", "c");
            sendKey("keydown", "v");
            afterInput([&, before, baseline] {
                check(juce::KeyPress::isKeyCurrentlyDown('v'), "isolated editor observes held V key");
                const auto hover = visualEvent(*laneEditor, {463.0f, 306.0f}, juce::ModifierKeys::noModifiers);
                laneEditor->mouseMove(hover);
                const auto preview = laneEditor->createComponentSnapshot(laneEditor->getLocalBounds());
                int changedPixels = 0;
                for (int y = 220; y < 392; ++y)
                    for (int x = 380; x < 546; ++x)
                        changedPixels += preview.getPixelAt(x, y) != baseline.getPixelAt(x, y);
                check(changedPixels > 1000, "held V visibly previews the copied beat at the hovered destination");
                check(laneProcessor->projectState().patterns[0].lanes[0].beats == before
                          && !laneProcessor->projectEditor().canUndo(),
                      "paste preview changes neither the pattern nor undo history");
                saveVisual(*laneEditor, output, "held-v-preview.png");
                laneEditor->mouseExit(hover);
                const auto exited = laneEditor->createComponentSnapshot(laneEditor->getLocalBounds());
                bool restored = true;
                for (int y = 220; y < 392; ++y)
                    for (int x = 380; x < 546; ++x)
                        restored = restored && exited.getPixelAt(x, y) == baseline.getPixelAt(x, y);
                check(restored, "leaving the editor removes the paste preview");

                // A fresh editor has no clipboard: V must not fall through to the drum brush.
                {
                    BeatScholarLinuxProcessor emptyProcessor;
                    emptyProcessor.projectState().patterns[0].lanes = { bsl::LaneState::make(4) };
                    BeatScholarLinuxEditor emptyEditor(emptyProcessor);
                    const auto emptyBefore = emptyProcessor.projectState().patterns[0].lanes[0].beats;
                    const auto emptyPaste = visualEvent(emptyEditor, {463.0f, 306.0f});
                    emptyEditor.mouseDown(emptyPaste);
                    emptyEditor.mouseDrag(visualEvent(emptyEditor, {730.0f, 306.0f}));
                    emptyEditor.mouseUp(emptyPaste);
                    check(emptyProcessor.projectState().patterns[0].lanes[0].beats == emptyBefore
                              && !emptyProcessor.projectEditor().canUndo(),
                          "held V with an empty clipboard leaves beats and history unchanged");
                }
                const auto source = visualEvent(*laneEditor, {196.0f, 306.0f});
                laneEditor->mouseDown(source);
                laneEditor->mouseUp(source);
                check(!laneProcessor->projectEditor().canUndo(),
                      "pasting identical beat content does not create an undo action");

                laneEditor->mouseMove(hover);
                const auto paste = visualEvent(*laneEditor, {463.0f, 306.0f});
                laneEditor->mouseDown(paste);
                laneEditor->mouseDrag(visualEvent(*laneEditor, {730.0f, 306.0f}));
                laneEditor->mouseDrag(visualEvent(*laneEditor, {998.0f, 306.0f}));
                laneEditor->mouseDrag(visualEvent(*laneEditor, {730.0f, 306.0f}));
                laneEditor->mouseUp(paste);
                auto expected = before;
                expected[1] = expected[2] = expected[3] = before[0];
                check(laneProcessor->projectState().patterns[0].lanes[0].beats == expected,
                      "held V drag fills each visited beat with every copied attribute");
                sendKey("keyup", "v");
                afterInput([&, before] {
                    saveVisual(*laneEditor, output, "held-v-drag-filled.png");
                    const auto filled = laneProcessor->projectState().patterns[0].lanes[0].beats;
                    check(laneEditor->keyPressed(juce::KeyPress('z', juce::ModifierKeys::ctrlModifier, 26))
                              && laneProcessor->projectState().patterns[0].lanes[0].beats == before
                              && !laneProcessor->projectEditor().canUndo(),
                          "X11 Ctrl+Z restores a multi-beat paste drag in one undo");
                    check(laneEditor->keyPressed(juce::KeyPress('y', juce::ModifierKeys::ctrlModifier, 25))
                              && laneProcessor->projectState().patterns[0].lanes[0].beats == filled,
                          "X11 Ctrl+Y restores every pasted beat");
                    check(laneEditor->keyPressed(juce::KeyPress('Z', juce::ModifierKeys::ctrlModifier, 26))
                              && laneProcessor->projectState().patterns[0].lanes[0].beats == before
                              && !laneProcessor->projectEditor().canUndo(),
                          "uppercase command key code also restores the complete drag");
                    testPatternPaste();
                });
            });
        });
    };
    std::function<void(int)> testFillMenu;
    testFillMenu = [&](int index) {
        // Exercise every context-menu transform and both ends of each slice group.
        static const std::array<const char*, 13> labels {
            "Fill", "Clear", "Mirror", "Shift Right", "Shift Left",
            "1", "9", "10", "19", "20", "29", "30", "45"};
        static const std::array<int, 8> counts {1, 9, 10, 19, 20, 29, 30, 45};
        auto& state = laneProcessor->projectState();
        auto& beat = state.patterns[0].lanes[0].beats[0];
        beat = bsl::BeatState::withSubdivision(3, 7, 0.3f);
        beat.slices[1].enabled = false;
        beat.slices[2].padIndex = 4;
        beat.slices[2].velocity = 0.8f;
        const auto before = state;
        auto expected = before;
        auto& target = expected.patterns[0].lanes[0].beats[0];
        if (index < 2)
            for (auto& slice : target.slices) slice.enabled = index == 0;
        else if (index == 2)
            std::reverse(target.slices.begin(), target.slices.end());
        else if (index == 3)
            std::rotate(target.slices.begin(), target.slices.end() - 1, target.slices.end());
        else if (index == 4)
            std::rotate(target.slices.begin(), target.slices.begin() + 1, target.slices.end());
        else
            target.setSubdivision(static_cast<std::size_t>(counts[index - 5]));
        const auto revision = laneProcessor->projectEditor().revision();
        const juce::Point<float> point {597.0f, 306.0f};
        juce::Desktop::setMousePosition(laneEditor->localPointToGlobal(point.toInt()));
        laneEditor->mouseDown(visualEvent(*laneEditor, point, juce::ModifierKeys::rightButtonModifier));
        juce::Timer::callAfterDelay(75, [&, index, before, expected, revision] {
            auto press = [](const juce::String& title) {
                std::function<juce::AccessibilityHandler*(juce::Component&)> find;
                find = [&](juce::Component& component) -> juce::AccessibilityHandler* {
                    if (auto* handler = component.getAccessibilityHandler();
                        handler != nullptr && handler->getTitle() == title) return handler;
                    for (auto* child : component.getChildren())
                        if (auto* item = find(*child)) return item;
                    return nullptr;
                };
                auto& desktop = juce::Desktop::getInstance();
                for (int i = desktop.getNumComponents(); --i >= 0;)
                    if (auto* item = find(*desktop.getComponent(i)))
                        return item->getActions().invoke(juce::AccessibilityActionType::press);
                return false;
            };
            auto* menu = juce::Component::getCurrentlyModalComponent();
            check(menu != nullptr, "tutorial beat context menu opens");
            if (index == 0 && menu != nullptr) saveVisual(*menu, output, "tutorial-beat-menu.png");
            if (index >= 5)
            {
                const int count = counts[index - 5];
                const auto group = count < 10 ? "Slice 1-9" : count < 20 ? "Slice 10-19"
                    : count < 30 ? "Slice 20-29" : "Slice 30-45";
                check(press(group), juce::String(group) + " submenu opens");
            }
            juce::Timer::callAfterDelay(75, [&, index, before, expected, revision, press] {
                check(press(labels[index]), juce::String("beat menu selects ") + labels[index]);
                juce::Timer::callAfterDelay(75, [&, index, before, expected, revision] {
                    check(bsl::statecodec::encode(laneProcessor->projectState()) == bsl::statecodec::encode(expected),
                          juce::String("beat menu changes only the target: ") + labels[index]);
                    check(laneProcessor->projectEditor().revision() == revision + 1,
                          "beat context-menu action makes exactly one edit");
                    check(laneProcessor->projectEditor().undo()
                              && bsl::statecodec::encode(laneProcessor->projectState()) == bsl::statecodec::encode(before),
                          "one undo restores the complete beat menu edit");
                    juce::PopupMenu::dismissAllActiveMenus();
                    if (index + 1 < static_cast<int>(labels.size())) testFillMenu(index + 1);
                    else focusEditor(testVelocityBrushPaste);
                });
            });
        });
    };
    std::function<void(int)> testArrow;
    testArrow = [&](int index) {
        if (index >= 3)
        {
            // Exercise both a removed beat and a still-valid same-numbered beat.
            const auto event = visualEvent(*laneEditor, { index == 3 ? 998.0f : 597.0f, 306.0f }, juce::ModifierKeys::rightButtonModifier);
            laneEditor->mouseDown(event);
            auto shorter = bsl::ProjectState::makeDefault();
            shorter.patterns[0].bars = {{1, 4}};
            shorter.patterns[0].lanes = {bsl::LaneState::make(1)};
            const auto bytes = bsl::statecodec::encode(shorter);
            laneProcessor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
            juce::Timer::callAfterDelay(75, [&, index] {
                auto* menu = juce::Component::getCurrentlyModalComponent();
                check(menu != nullptr, "beat menu remains open across host state recall");
                if (menu != nullptr)
                {
                    // Select Fill, skipping disabled Paste, so this really attempts an edit.
                    for (int key = 0; key < 3; ++key)
                        menu->keyPressed(juce::KeyPress(juce::KeyPress::downKey));
                    menu->keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
                }
                juce::Timer::callAfterDelay(75, [&, index] {
                    check(!laneProcessor->projectEditor().canUndo(),
                          index == 3 ? "stale beat menu action after shorter host recall is a no-op"
                                     : "same-index beat menu action after host recall is a no-op");
                    check(laneProcessor->projectState().patterns[0].lanes[0].beats.size() == 1,
                          "stale menu preserves recalled pattern dimensions");
                    juce::PopupMenu::dismissAllActiveMenus();
                    if (index == 3) testArrow(4);
                    else testFillMenu(0);
                });
            });
            return;
        }
        auto& beats = laneProcessor->projectState().patterns[0].lanes[0].beats;
        for (auto& beat : beats)
        {
            beat = bsl::BeatState::withSubdivision(3, 0, 0.8f);
            for (std::size_t slice = 0; slice < 3; ++slice)
                beat.slices[slice].padIndex = static_cast<std::uint8_t>(slice);
        }
        sendKey("keydown", keys[static_cast<std::size_t>(index)]);
        afterInput([&, index] {
            check(juce::KeyPress::isKeyCurrentlyDown(keyCodes[static_cast<std::size_t>(index)]),
                  "isolated editor observes held arrow key " + juce::String(keys[static_cast<std::size_t>(index)]));
            const auto arrowView = laneEditor->createComponentSnapshot(laneEditor->getLocalBounds());
            check(similar(arrowView.getPixelAt(33, 306), juce::Colour(look.palette().accentBright)),
                  "held arrow displays the manual's lane-wide action arrow");
            if (index == 0) saveVisual(*laneEditor, output, "lane-arrow-held.png");
            const auto original = laneProcessor->projectState().patterns[0].lanes[0].beats;
            auto expected = original;
            for (auto& beat : expected)
                if (index < 2) beat.rotate(index == 0 ? -1 : 1); else beat.mirror();
            const auto event = visualEvent(*laneEditor, { 20.0f, 306.0f }, juce::ModifierKeys::leftButtonModifier);
            laneEditor->mouseDown(event);
            laneEditor->mouseUp(event);
            check(laneProcessor->projectState().patterns[0].lanes[0].beats == expected,
                  "held arrow plus lane click transforms every beat");
            check(laneProcessor->projectEditor().undo()
                      && laneProcessor->projectState().patterns[0].lanes[0].beats == original,
                  "lane transform is one undoable action");
            sendKey("keyup", keys[static_cast<std::size_t>(index)]);
            afterInput([&, index] { testArrow(index + 1); });
        });
    };
    // Let X11 map the peer and deliver focus before asserting keyboard state.
    juce::Timer::callAfterDelay(200, [&] {
      for (auto* control : std::array<juce::Component*, 3> { &button, &rotary, &linear })
      {
        parent.grabKeyboardFocus();
        const auto before = control->createComponentSnapshot(control->getLocalBounds());
        control->grabKeyboardFocus();
        check(control->hasKeyboardFocus(false), "keyboard can focus the control");
        const auto after = control->createComponentSnapshot(control->getLocalBounds());
        int different = 0;
        for (int y = 0; y < before.getHeight(); ++y)
            for (int x = 0; x < before.getWidth(); ++x)
                different += before.getPixelAt(x, y) != after.getPixelAt(x, y);
        check(different > 4, "keyboard focus has a visible indicator");
      }
      if (juce::SystemStats::getEnvironmentVariable("BSL_ISOLATED_GUI_TESTS", "") == "1")
      {
          // The focus-indicator controls are direct window children, not
          // content. Remove them before testing the isolated editor's keys.
          for (auto* control : std::array<juce::Component*, 3> { &button, &rotary, &linear })
              parent.removeChildComponent(control);
          parent.setContentNonOwned(laneEditor.get(), true);
          parent.toFront(true);
          focusEditor([&] {
              testTextEntryTabRouting(*laneEditor, *laneProcessor, output, "standalone");
              testArrow(0);
          });
      }
      else
      {
          std::cout << "Isolated keyboard injection skipped outside the Xvfb harness\n";
          juce::MessageManager::getInstance()->stopDispatchLoop();
      }
    });
    juce::MessageManager::getInstance()->runDispatchLoop();
    parent.clearContentComponent();
    parent.setLookAndFeel(nullptr);
}

juce::String bypassParameterId(int pad, const char* effect)
{
    return "pad" + juce::String(pad + 1) + effect + "Bypass";
}

bsl::ProjectState makeBypassTestProject(int padIndex)
{
    auto state = bsl::ProjectState::makeDefault();
    state.global.sequencerEnabled = false;
    juce::AudioBuffer<float> source(1, 4096);
    for (int frame = 0; frame < source.getNumSamples(); ++frame)
        source.setSample(0, frame, 0.3f + 0.2f * std::sin(float(frame) * 0.71f));
    juce::MemoryBlock wav;
    juce::WavAudioFormat format;
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(format.createWriterFor(
        new juce::MemoryOutputStream(wav, false), 48000, 1, 24, {}, 0));
    check(writer != nullptr && writer->writeFromAudioSampleBuffer(source, 0, source.getNumSamples()),
          "create bypass test sample");
    writer.reset();
    // Pad zero also anchors the custom kit so preparation never imports a
    // private factory kit into this deterministic processor test.
    for (const auto pad : { 0, padIndex })
    {
        auto& sound = state.kit.pads[static_cast<std::size_t>(pad)];
        sound.customSamples[0].name = "automation-test.wav";
        sound.customSamples[0].sha256 = juce::SHA256(wav).toHexString().toStdString();
        sound.customSamples[0].base64 = juce::Base64::toBase64(wav.getData(), wav.getSize()).toStdString();
    }
    return state;
}


void testModuleSwitchesReachEditorAndProcessor(const juce::File& output)
{
    std::array<float, 4> peaks {};
    std::size_t index = 0;
    for (const bool aux : { false, true })
        for (const bool master : { false, true })
        {
            auto processor = std::make_unique<BeatScholarLinuxProcessor>();
            auto state = makeBypassTestProject(0);
            state.global.auxEnabled = aux;
            state.global.masterEnabled = master;
            state.master.cutoff = 0.15f;
            state.master.gain = 0.25f;
            auto& pad = state.kit.pads[0];
            pad.oneShot = false; // Isolate module gain from the One Shot length envelope.
            pad.filterEnabled = false;
            pad.hpfBypass = true; // Isolate module gain from the always-on 10 Hz HPF.
            pad.independentDistortion = true;
            pad.distortionMix = 0.7f;
            pad.distortionDrive = 0.8f;
            const auto bytes = bsl::statecodec::encode(state);
            processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
            processor->setRateAndBufferSizeDetails(48000, 64);
            processor->prepareToPlay(48000, 64);
            BeatScholarLinuxProcessorTestAccess::prepareDistortion(*processor);
            auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
            editor->setSize(1280, 720);
            for (int control = 0; control < 10; ++control)
            {
                auto* slider = childWithId<juce::Slider>(*editor, ("effect." + juce::String(control)).toRawUTF8());
                check(slider != nullptr && slider->isEnabled() == (control < 6 || aux),
                      "AUX switch enables its controls without disabling pad inserts");
            }
            for (int control = 0; control < 5; ++control)
            {
                auto* slider = childWithId<juce::Slider>(*editor, ("master." + juce::String(control)).toRawUTF8());
                check(slider != nullptr && slider->isEnabled() == (control == 4 || master),
                      "Master switch disables processing controls while keeping volume active");
            }
            auto* routing = childWithId<juce::TextButton>(*editor, "routing.mode");
            check(routing != nullptr && !routing->getToggleState()
                      && !processor->projectState().global.multiOutput,
                  "all AUX/Master switch combinations preserve Stereo routing");
            juce::AudioBuffer<float> audio(processor->getTotalNumOutputChannels(), 64);
            juce::MidiBuffer midi;
            for (int silentBlock = 0; silentBlock < 75; ++silentBlock)
                processor->processBlock(audio, midi);
            midi.addEvent(juce::MidiMessage::noteOn(1, 36, juce::uint8(127)), 0);
            processor->processBlock(audio, midi);
            peaks[index++] = audio.getMagnitude(0, 0, 64);
            const auto screenshotName = "modules-aux-" + juce::String(aux ? 1 : 0)
                                            + "-master-" + juce::String(master ? 1 : 0) + ".png";
            saveVisual(*editor, output, screenshotName.toRawUTF8());
            editor.reset();
            processor->releaseResources();
        }
    // This block's sampled sine peak passes through the measured native +6 dB
    // pre-compressor gain, 0.3 pad trim, centre pan and 0.25 master volume.
    float sourcePeak = 0.0f;
    for (int frame = 0; frame < 64; ++frame)
        sourcePeak = std::max(sourcePeak, 0.3f + 0.2f * std::sin(float(frame) * 0.71f));
    std::cout << "Module-switch peaks: " << peaks[0] << ", " << peaks[1]
              << ", " << peaks[2] << ", " << peaks[3] << '\n';
    check(std::abs(peaks[0] - sourcePeak * std::pow(10.0f, 6.0f / 20.0f) * 0.3f * std::sqrt(0.5f) * 0.25f) < 0.0001f
              && peaks[1] < peaks[0] * 0.1f,
          "restored Master flag bypasses the real processor LPF and retains volume");
    check(peaks[2] > peaks[0] * 1.1f,
          "restored AUX flag independently reaches the real processor parallel path");
    check(peaks[3] < peaks[2] * 0.1f,
          "Master remains independent when AUX is active");
}

void testSamplerDisableClearsVoicesAndTails()
{
    for (const bool oneShot : { false, true })
        for (const bool wet : { false, true })
        {
            auto processor = std::make_unique<BeatScholarLinuxProcessor>();
            auto state = makeBypassTestProject(0);
            state.kit.pads[0].oneShot = oneShot;
            if (wet)
            {
                state.kit.pads[0].room = 1.0f;
                state.kit.pads[0].reverb = 1.0f;
            }
            const auto bytes = bsl::statecodec::encode(state);
            processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
            processor->setRateAndBufferSizeDetails(48000, 64);
            processor->prepareToPlay(48000, 64);
            if (wet)
            {
                BeatScholarLinuxProcessorTestAccess::prepareAmbience(*processor);
                check(processor->hasFactoryAmbience(), "synthetic Room and Plate are ready");
            }
            settleMainGain(*processor, 64);
            juce::AudioBuffer<float> audio(processor->getTotalNumOutputChannels(), 64);
            juce::MidiBuffer midi;
            const auto magnitude = [&] { return audio.getMagnitude(0, 0, 64); };
            const auto setSampler = [&](bool enabled) {
                processor->projectState().global.samplerEnabled = enabled;
                processor->markProjectDirty();
                processor->publishProjectStateIfNeeded();
            };
            const auto label = juce::String(oneShot ? "one-shot" : "gated")
                               + (wet ? " wet tail" : " active voice");
            midi.addEvent(juce::MidiMessage::noteOn(1, 36, juce::uint8(127)), 0);
            processor->processBlock(audio, midi);
            check(magnitude() > 0.1f, "sampler starts the test note: " + label);
            // For the wet case let the source finish, leaving only effect history.
            for (int block = 1; wet && block < 64; ++block)
            {
                midi.clear();
                processor->processBlock(audio, midi);
            }
            if (wet)
            {
                // Cross the sample boundary and release a gated note before
                // disabling the sampler, so this case exercises effect history
                // independently of the active-voice case above.
                midi.clear();
                midi.addEvent(juce::MidiMessage::noteOff(1, 36), 0);
                processor->processBlock(audio, midi);
                check(magnitude() > 0.001f, "effect tail remains after the source ends: " + label);
            }
            setSampler(false);
            float disabledPeak = 0.0f;
            for (int block = 0; block < 4; ++block)
            {
                midi.clear();
                if (block == 0)
                    midi.addEvent(juce::MidiMessage::noteOff(1, 36), 0);
                processor->processBlock(audio, midi);
                disabledPeak = std::max(disabledPeak, magnitude());
            }
            check(disabledPeak == 0.0f, "disabled sampler is silent: " + label);
            setSampler(true);
            float resumedPeak = 0.0f;
            for (int block = 0; block < (wet ? 512 : 128); ++block)
            {
                midi.clear();
                processor->processBlock(audio, midi);
                resumedPeak = std::max(resumedPeak, magnitude());
            }
            check(resumedPeak == 0.0f, "re-enabled sampler does not revive old audio: " + label);
            midi.clear();
            midi.addEvent(juce::MidiMessage::noteOn(1, 36, juce::uint8(127)), 0);
            processor->processBlock(audio, midi);
            check(magnitude() > 0.1f, "re-enabled sampler responds to a fresh note: " + label);
            processor->releaseResources();
        }
}

std::unique_ptr<BeatScholarLinuxProcessor> makeProcessorForWrapper(juce::AudioProcessor::WrapperType wrapper);

void testSequencerMappedSamplerRouting()
{
    struct Clock final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    };
    for (const int mappedNote : {38, 60})
    {
        Clock clock;
        clock.info.setIsPlaying(true);
        clock.info.setTimeInSamples(0);
        clock.info.setPpqPosition(0.0);
        clock.info.setBpm(120.0);
        auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
        auto state = makeBypassTestProject(1);
        state.global.sequencerEnabled = true;
        state.global.multiOutput = true;
        state.kit.pads[0].midiNote = static_cast<std::uint8_t>(mappedNote);
        state.patterns[0].lanes = { bsl::LaneState::make(4) };
        for (auto& beat : state.patterns[0].lanes[0].beats)
            beat.slices[0].enabled = false;
        auto& beat = state.patterns[0].lanes[0].beats[0];
        beat = bsl::BeatState::withSubdivision(1, 0, 1.0f);
        beat.slices[0].enabled = true;
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        auto layout = processor->getBusesLayout();
        layout.outputBuses.getReference(1) = juce::AudioChannelSet::stereo();
        layout.outputBuses.getReference(2) = juce::AudioChannelSet::stereo();
        check(processor->setBusesLayout(layout), "mapped-note fixture enables both pad buses");
        processor->setRateAndBufferSizeDetails(48000, 64);
        processor->prepareToPlay(48000, 64);
        processor->setPlayHead(&clock);
        juce::AudioBuffer<float> audio(processor->getTotalNumOutputChannels(), 64);
        juce::MidiBuffer midi;
        processor->processBlock(audio, midi);
        bool emitted = false;
        for (const auto metadata : midi)
            if (metadata.getMessage().isNoteOn())
                emitted |= metadata.getMessage().getNoteNumber() == mappedNote;
        check(emitted, "sequencer preserves mapped output MIDI note");
        check(audio.getMagnitude(2, 0, 64) > 0.01f,
              "output remapping preserves internal source drum audio after state recall");
        check(audio.getMagnitude(4, 0, 64) == 0.0f,
              "output remapping never redirects audio to another drum");
        processor->setPlayHead(nullptr);
        processor->releaseResources();
    }
}

void testSparseMultiOutputBusMapping()
{
    for (const int pad : {0, 7, 15})
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto state = makeBypassTestProject(pad);
        state.global.multiOutput = true;
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        auto layout = processor->getBusesLayout();
        layout.outputBuses.getReference(pad + 1) = juce::AudioChannelSet::stereo();
        check(processor->setBusesLayout(layout), "host can activate one isolated drum output");
        processor->setRateAndBufferSizeDetails(48000, 64);
        processor->prepareToPlay(48000, 64);
        check(processor->getTotalNumOutputChannels() == 4, "sparse multi layout packs active channels only");
        juce::AudioBuffer<float> audio(4, 64);
        juce::MidiBuffer midi;
        processor->triggerPad(static_cast<std::size_t>(pad), 1.0f);
        processor->processBlock(audio, midi);
        check(audio.getMagnitude(0, 0, 64) == 0.0f && audio.getMagnitude(1, 0, 64) == 0.0f,
              "multi mode leaves master bus silent");
        check(audio.getMagnitude(2, 0, 64) > 0.1f && audio.getMagnitude(3, 0, 64) > 0.1f,
              "isolated host bus receives its own pad with earlier buses disabled: " + juce::String(pad + 1));
        processor->releaseResources();
    }
}

std::vector<float> renderBypassTest(bsl::ProjectState state, int pad, const juce::String& parameter,
                                   float normalizedValue, int blockCount = 4, bool withAmbience = false, bool withDistortion = false)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    processor->setRateAndBufferSizeDetails(48000, 64);
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    processor->prepareToPlay(48000, 64);
    if (withAmbience)
        BeatScholarLinuxProcessorTestAccess::prepareAmbience(*processor);
    if (withDistortion)
        BeatScholarLinuxProcessorTestAccess::prepareDistortion(*processor);
    if (auto* toggle = processor->parameters().getParameter(parameter))
        toggle->setValueNotifyingHost(normalizedValue);
    std::vector<float> result;
    juce::AudioBuffer<float> buffer(processor->getTotalNumOutputChannels(), 64);
    juce::MidiBuffer midi;
    for (int block = 0; block < blockCount; ++block)
    {
        midi.clear();
        if (block == 0)
        {
            // Native sampler input mapping is independent of output-note settings.
            constexpr std::array inputNotes { 36, 38, 37, 39, 42, 46, 49, 51,
                                              57, 55, 43, 41, 54, 40, 53, 56 };
            midi.addEvent(juce::MidiMessage::noteOn(1, inputNotes[static_cast<std::size_t>(pad)],
                                                  juce::uint8(127)), 0);
        }
        processor->processBlock(buffer, midi);
        result.insert(result.end(), buffer.getReadPointer(0), buffer.getReadPointer(0) + 64);
    }
    processor->releaseResources();
    return result;
}


void testMasterResonanceAltReset()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto state = processor->projectState();
    state.master.resonance = 0.9f;
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* resonance = childWithId<juce::Slider>(*editor, "master.1");
    check(resonance != nullptr && resonance->isVisible(), "master resonance reset control exists");
    if (resonance == nullptr) return;
    const auto click = visualEvent(*editor, resonance->getBounds().getCentre().toFloat(),
        juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
    editor->mouseDown(click);
    editor->mouseUp(click);
    check(std::abs(processor->projectState().master.resonance - 7.0f / 24.0f) < 1.0e-7f
              && std::abs(resonance->getValue() - 7.0 / 24.0) < 1.0e-7,
          "Alt-click restores native master Q 0.8 without slider quantization");
    check(processor->restoreProjectHistory(false)
              && processor->projectState().master.resonance == 0.9f
              && processor->parameters().getParameter("masterResonance")->getValue() == 0.9f,
          "master resonance reset is undoable");
}

void testPadResonanceAltReset()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto state = processor->projectState();
    state.kit.pads[0].resonance = 0.9f;
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* resonance = childWithId<juce::Slider>(*editor, "effect.2");
    check(resonance != nullptr && resonance->isVisible(), "pad resonance reset control exists");
    if (resonance == nullptr) return;
    const auto click = visualEvent(*editor, resonance->getBounds().getCentre().toFloat(),
        juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
    editor->mouseDown(click);
    editor->mouseUp(click);
    check(std::abs(processor->projectState().kit.pads[0].resonance
                       - bsl::defaultFilterResonance) < 1.0e-7f,
          "Alt-click restores the native pad Q 0.8 resonance default");
    check(processor->restoreProjectHistory(false)
              && processor->projectState().kit.pads[0].resonance == 0.9f
              && processor->parameters().getParameter("pad1Resonance")->getValue() == 0.9f,
          "pad resonance reset is undoable in project and host state");
}

// Focused parity gate for the original's automatable Volume and Pan controls.
// Keep this available independently while the integration repair is in progress.
void testPadMixAutomationExposure()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 1; pad <= 16; ++pad)
        for (const auto* suffix : { "Gain", "Pan", "Pitch", "Fine" })
        {
            const auto id = "pad" + juce::String(pad) + suffix;
            auto* parameter = processor->parameters().getParameter(id);
            check(parameter != nullptr && parameter->isAutomatable(),
                  "original pad mix control is host automatable: " + id);
            if (parameter == nullptr) continue;
            const bool gain = juce::String(suffix) == "Gain";
            const bool pitch = juce::String(suffix) == "Pitch";
            const bool fine = juce::String(suffix) == "Fine";
            const float low = parameter->convertFrom0to1(0.0f);
            const float high = parameter->convertFrom0to1(1.0f);
            check(std::abs(low - (gain ? 0.0f : pitch ? -12.0f : fine ? -100.0f : -1.0f)) < 1.0e-6f
                      && std::abs(high - (gain ? 1.9952623844146729f : pitch ? 12.0f : fine ? 100.0f : 1.0f)) < 1.0e-6f,
                  "pad mix range matches reference in engine units: " + id);
            const float midpoint = parameter->convertFrom0to1(0.5f);
            check(std::abs(midpoint - (gain ? 0.2511886432f : 0.0f)) < 1.0e-5f,
                  "pad mix midpoint matches reference: " + id);
        }
    auto* gain = processor->parameters().getParameter("pad1Gain");
    auto* pan = processor->parameters().getParameter("pad1Pan");
    auto* other = processor->parameters().getParameter("pad2Gain");
    if (gain && pan && other)
    {
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        auto* slider = childWithId<juce::Slider>(*editor, "sound.5");
        auto* panSlider = childWithId<juce::Slider>(*editor, "sound.6");
        check(slider && panSlider, "pad mix editor controls exist");
        if (slider && panSlider)
        {
            gain->setValueNotifyingHost(gain->convertTo0to1(0.6f));
            pan->setValueNotifyingHost(pan->convertTo0to1(-0.4f));
            BeatScholarLinuxEditorTestAccess::tick(*editor);
            check(std::abs(slider->getValue() - 0.6) < 1e-4
                      && std::abs(panSlider->getValue() + 0.4) < 1e-4,
                  "host automation updates visible pad mix controls");
            slider->onDragStart();
            slider->setValue(1.2, juce::sendNotificationSync);
            slider->onDragEnd();
            other->setValueNotifyingHost(other->convertTo0to1(0.35f));
            processor->projectState().ui.selectedPad = 1;
            check(processor->restoreProjectHistory(false), "pad gain undo exists");
            check(std::abs(gain->convertFrom0to1(gain->getValue()) - 0.6f) < 1e-5f
                      && std::abs(other->convertFrom0to1(other->getValue()) - 0.35f) < 1e-5f,
                  "pad gain undo restores target and preserves another pad automation");
            check(processor->restoreProjectHistory(true), "pad gain redo exists");
            check(std::abs(gain->convertFrom0to1(gain->getValue()) - 1.2f) < 1e-4f
                      && std::abs(other->convertFrom0to1(other->getValue()) - 0.35f) < 1e-5f,
                  "pad gain redo retains original target after selection changes");
            juce::MemoryBlock saved;
            processor->getStateInformation(saved);
            gain->setValueNotifyingHost(0.0f);
            pan->setValueNotifyingHost(1.0f);
            processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
            check(std::abs(gain->convertFrom0to1(gain->getValue()) - 1.2f) < 1e-4f
                      && std::abs(pan->convertFrom0to1(pan->getValue()) + 0.4f) < 1e-5f,
                  "host state recall restores automated pad mix values");
        }
    }
    for (const bool fine : { false, true })
    {
        auto* tuning = processor->parameters().getParameter(fine ? "pad1Fine" : "pad1Pitch");
        if (tuning == nullptr) continue;
        processor->projectState().ui.selectedPad = 0;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        auto* slider = childWithId<juce::Slider>(*editor, fine ? "sound.3" : "sound.2");
        check(slider != nullptr, "pitch automation editor exists");
        if (slider == nullptr) continue;
        tuning->setValueNotifyingHost(0.75f);
        BeatScholarLinuxEditorTestAccess::tick(*editor);
        const float initial = fine ? 50.0f : 6.0f;
        check(std::abs(slider->getValue() - initial) < 1e-4, "pitch automation refreshes editor");
        slider->onDragStart();
        slider->setValue(-initial, juce::sendNotificationSync);
        slider->onDragEnd();
        processor->projectState().ui.selectedPad = 15;
        check(processor->restoreProjectHistory(false)
                  && std::abs(tuning->convertFrom0to1(tuning->getValue()) - initial) < 1e-4,
              "pitch undo retains original pad target");
        check(processor->restoreProjectHistory(true)
                  && std::abs(tuning->convertFrom0to1(tuning->getValue()) + initial) < 1e-4,
              "pitch redo retains original pad target");
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        tuning->setValueNotifyingHost(0.5f);
        processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        check(std::abs(tuning->convertFrom0to1(tuning->getValue()) + initial) < 1e-4,
              "host recall restores tuning automation");
    }
    for (const int pad : { 0, 15 })
    {
        const auto source = makeBypassTestProject(pad);
        const auto dry = renderBypassTest(source, pad, {}, 0.0f);
        check(std::any_of(dry.begin(), dry.end(), [](float v) { return std::abs(v) > 1e-6f; }),
              "pad mix audio fixture is non-silent");
        const auto id = "pad" + juce::String(pad + 1);
        for (const bool fine : { false, true })
        {
            auto tuned = source;
            if (fine) tuned.kit.pads[static_cast<std::size_t>(pad)].fineCents = 50.0f;
            else tuned.kit.pads[static_cast<std::size_t>(pad)].pitchSemitones = 6.0f;
            const auto expectedTune = renderBypassTest(tuned, pad, {}, 0.0f);
            check(expectedTune != dry
                      && renderBypassTest(source, pad, id + (fine ? "Fine" : "Pitch"), 0.75f) == expectedTune,
                  "host pitch automation matches state-defined tuning");
        }
        const auto muted = renderBypassTest(source, pad, id + "Gain", 0.0f);
        check(std::all_of(muted.begin(), muted.end(), [](float v) { return v == 0.0f; }),
              "host pad gain automation mutes rendered audio");
        auto panned = source;
        panned.kit.pads[static_cast<std::size_t>(pad)].pan = 1.0f;
        const auto expected = renderBypassTest(panned, pad, {}, 0.0f);
        check(expected != dry && renderBypassTest(source, pad, id + "Pan", 1.0f) == expected,
              "host pan automation matches state-defined audio pan");
    }
    check(processor->parameters().getParameter("swing")->getParameterIndex() == 0
              && processor->parameters().getParameter("masterGain")->getParameterIndex() == 3
              && processor->parameters().getParameter("pad16CrushBypass")->getParameterIndex() == 67
              && processor->parameters().getParameter("pad16Pan")->getParameterIndex() == 99,
          "pad mix additions preserve existing automation indices");
}

void testPadFilterAutomation()
{
    constexpr std::array suffixes { "HighPass", "Cutoff", "Resonance" };
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 1; pad <= 16; ++pad)
        for (const auto* suffix : suffixes)
        {
            const auto id = "pad" + juce::String(pad) + suffix;
            auto* parameter = processor->parameters().getParameter(id);
            check(parameter != nullptr && parameter->isAutomatable(), "host filter exposed: " + id);
        }
    const std::array midpoints { "400 Hz", "2.00 kHz", "1.30" };
    for (std::size_t filter = 0; filter < suffixes.size(); ++filter)
    {
        auto* parameter = processor->parameters().getParameter("pad1" + juce::String(suffixes[filter]));
        if (parameter == nullptr) continue;
        check(parameter->getText(0.5f, 32) == midpoints[filter], "host filter midpoint matches original display");
        check(std::abs(parameter->getValueForText(midpoints[filter]) - 0.5f) < 1e-5f,
              "host filter text entry follows the original range");
        processor->projectState().ui.selectedPad = 0;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        auto* slider = childWithId<juce::Slider>(*editor, ("effect." + juce::String(static_cast<int>(filter))).toRawUTF8());
        check(slider != nullptr, "filter editor control exists");
        if (slider == nullptr) continue;
        parameter->setValueNotifyingHost(0.75f);
        BeatScholarLinuxEditorTestAccess::tick(*editor);
        check(std::abs(slider->getValue() - 0.75) < 1e-5, "filter automation refreshes visible control");
        slider->onDragStart();
        slider->setValue(0.25, juce::sendNotificationSync);
        slider->onDragEnd();
        check(std::abs(parameter->getValue() - 0.25f) < 1e-5f, "filter gesture updates host parameter");
        processor->projectState().ui.selectedPad = 15;
        check(processor->restoreProjectHistory(false) && std::abs(parameter->getValue() - 0.75f) < 1e-5f,
              "filter undo retains original pad after selection changes");
        check(processor->restoreProjectHistory(true) && std::abs(parameter->getValue() - 0.25f) < 1e-5f,
              "filter redo retains original pad after selection changes");
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        parameter->setValueNotifyingHost(0.0f);
        processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        check(std::abs(parameter->getValue() - 0.25f) < 1e-5f, "filter automation survives state recall");
    }
    for (const int pad : { 0, 15 })
        for (std::size_t filter = 0; filter < suffixes.size(); ++filter)
        {
            auto source = makeBypassTestProject(pad);
            // Put resonance in an audible filter range in both references.
            source.kit.pads[static_cast<std::size_t>(pad)].cutoff = 0.4f;
            auto filtered = source;
            auto& sound = filtered.kit.pads[static_cast<std::size_t>(pad)];
            if (filter == 0) sound.highPass = 0.85f;
            if (filter == 1) sound.cutoff = 0.85f;
            if (filter == 2) sound.resonance = 0.85f;
            const auto expected = renderBypassTest(filtered, pad, {}, 0.0f);
            const auto id = "pad" + juce::String(pad + 1) + suffixes[filter];
            check(expected != renderBypassTest(source, pad, {}, 0.0f), "filter audio fixture distinguishes change");
            check(expected == renderBypassTest(source, pad, id, 0.85f),
                  "filter automation matches state-defined audio: " + id);
        }
    check(processor->parameters().getParameter("pad16Fine")->getParameterIndex() == 131,
          "filter additions preserve earlier parameter indices");
}

void testMasterRoomReturnAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto* parameter = processor->parameters().getParameter("masterRoomReturn");
    check(parameter != nullptr && parameter->isAutomatable(), "Room return exposed to host");
    if (parameter == nullptr) return;
    check(parameter->getParameterIndex() == 244, "Room return appends without shifting existing controls");
    check(parameter->getValue() == 1.0f, "Room return defaults to unity for old folded sends");
    check(parameter->getText(0.5f, 32) == "50.0%"
              && parameter->getValueForText("25%") == 0.25f,
          "Room return uses native percentage display");
    parameter->setValueNotifyingHost(0.25f);
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    parameter->setValueNotifyingHost(0.0f);
    processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    check(parameter->getValue() == 0.25f && processor->projectState().master.roomReturn == 0.25f,
          "Room return automation survives state recall");
    auto source = makeBypassTestProject(0);
    source.kit.pads[0].room = 1.0f;
    source.master.roomReturn = 1.0f;
    auto muted = source;
    muted.master.roomReturn = 0.0f;
    const auto expected = renderBypassTest(muted, 0, {}, 0.0f, 128, true);
    check(expected != renderBypassTest(source, 0, {}, 0.0f, 128, true), "Room fixture distinguishes wet output");
    check(expected == renderBypassTest(source, 0, "masterRoomReturn", 0.0f, 128, true),
          "Room return host automation reaches audio");
}

void testMasterReverbReturnAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto* parameter = processor->parameters().getParameter("masterReverbReturn");
    check(parameter != nullptr && parameter->isAutomatable(), "Reverb return exposed to host");
    if (parameter == nullptr) return;
    check(parameter->getParameterIndex() == 245, "Reverb return appends without shifting existing controls");
    check(parameter->getValue() == 1.0f, "Reverb return defaults to unity for old folded sends");
    check(parameter->getText(0.5f, 32) == "50.0%"
              && parameter->getValueForText("25%") == 0.25f,
          "Reverb return uses native percentage display");
    parameter->setValueNotifyingHost(0.25f);
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    parameter->setValueNotifyingHost(0.0f);
    processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    check(parameter->getValue() == 0.25f && processor->projectState().master.reverbReturn == 0.25f,
          "Reverb return automation survives state recall");
    auto source = makeBypassTestProject(0);
    source.kit.pads[0].reverb = 1.0f;
    source.master.reverbReturn = 1.0f;
    auto muted = source;
    muted.master.reverbReturn = 0.0f;
    const auto expected = renderBypassTest(muted, 0, {}, 0.0f, 256, true);
    check(expected != renderBypassTest(source, 0, {}, 0.0f, 256, true), "Reverb fixture distinguishes wet output");
    check(expected == renderBypassTest(source, 0, "masterReverbReturn", 0.0f, 256, true),
          "Reverb return host automation reaches audio");
}

void testSharedDistortionAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto* parameter = processor->parameters().getParameter("masterDistortionDrive");
    check(parameter != nullptr, "shared distortion exposes native Master DistDrive automation");
    if (parameter == nullptr) return;
    check(parameter->isAutomatable() && parameter->getParameterIndex() == 298,
          "shared distortion appends stable automation index");
    for (float value : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f})
        check(parameter->getText(value, 32) == juce::String(value, 2)
                  && std::abs(parameter->getValueForText(juce::String(value, 2)) - value) < 1e-7f,
              "shared distortion matches native text and range");
    parameter->setValueNotifyingHost(0.75f);
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    parameter->setValueNotifyingHost(0.0f);
    processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    check(parameter->getValue() == 0.75f, "shared distortion recalls automated state");
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* slider = childWithId<juce::Slider>(*editor, "effect.9");
    check(slider != nullptr, "shared distortion Gain control exists");
    if (slider == nullptr) return;
    BeatScholarLinuxEditorTestAccess::tick(*editor);
    check(std::abs(slider->getValue() - 0.75) < 1e-7, "shared Gain follows host automation");
    slider->onDragStart();
    slider->setValue(0.25, juce::sendNotificationSync);
    slider->onDragEnd();
    check(parameter->getValue() == 0.25f, "shared Gain reports host automation");
    auto* unrelated = processor->parameters().getParameter("masterCrush");
    unrelated->setValueNotifyingHost(0.625f);
    check(processor->restoreProjectHistory(false) && parameter->getValue() == 0.75f,
          "shared Gain undo restores host value");
    check(unrelated->getValue() == 0.625f, "shared Gain undo preserves unrelated automation");
    check(processor->restoreProjectHistory(true) && parameter->getValue() == 0.25f,
          "shared Gain redo restores host value");
    check(std::all_of(processor->projectState().kit.pads.begin(), processor->projectState().kit.pads.end(),
                     [](const auto& pad) { return pad.distortionDrive == 0.25f; }),
          "shared Gain synchronizes every pad representation");
    for (const int pad : { 0, 15 })
    {
        auto dry = makeBypassTestProject(pad);
        dry.kit.pads[pad].independentDistortion = true;
        dry.kit.pads[pad].distortionMix = 1.0f;
        auto wet = dry;
        for (auto& sound : wet.kit.pads) sound.distortionDrive = 0.85f;
        const auto expected = renderBypassTest(wet, pad, {}, 0.0f, 64, false, true);
        check(expected != renderBypassTest(dry, pad, {}, 0.0f, 64, false, true), "shared Gain fixture is audible");
        check(expected == renderBypassTest(dry, pad, "masterDistortionDrive", 0.85f, 64, false, true),
              "shared Gain automation reaches audio for first and last pads");
    }
}

void testPadLengthAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 0; pad < 16; ++pad)
    {
        auto* parameter = processor->parameters().getParameter("pad" + juce::String(pad + 1) + "Length");
        check(parameter != nullptr, "pad length exposed");
        if (parameter == nullptr) continue;
        check(parameter->isAutomatable() && parameter->getParameterIndex() == 316 + pad,
              "pad length preserves existing parameter indices");
        for (int i = 0; i < 5; ++i)
            check(parameter->getText(i * 0.25f, 32) == juce::String(i * 0.25f, 2),
                  "pad length matches original range text");
        parameter->setValueNotifyingHost(0.75f);
    }
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    auto recalled = std::make_unique<BeatScholarLinuxProcessor>();
    recalled->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    for (int pad = 0; pad < 16; ++pad)
    {
        check(recalled->projectEditor().state().kit.pads[pad].damp == 0.75f,
              "pad length survives recall");
        check(recalled->parameters().getParameter("pad" + juce::String(pad + 1) + "Length")->getValue() == 0.75f,
              "pad length restores host parameter");
    }
    for (const int pad : { 0, 15 })
    {
        auto original = makeBypassTestProject(pad);
        original.kit.pads[pad].oneShot = true;
        original.kit.pads[pad].damp = 0.0f;
        auto shortened = original;
        shortened.kit.pads[pad].damp = 0.85f;
        const auto dry = renderBypassTest(original, pad, {}, 0.0f);
        const auto shortAudio = renderBypassTest(shortened, pad, {}, 0.0f);
        check(dry != shortAudio, "length fixture changes audible envelope");
        check(shortAudio == renderBypassTest(original, pad, "pad" + juce::String(pad + 1) + "Length", 0.85f),
              "host length controls sample envelope");
    }
}

void testPadAttackAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 0; pad < 16; ++pad)
    {
        auto* parameter = processor->parameters().getParameter("pad" + juce::String(pad + 1) + "Attack");
        check(parameter != nullptr, "pad attack exposed");
        if (parameter == nullptr) continue;
        check(parameter->isAutomatable() && parameter->getParameterIndex() == 332 + pad,
              "pad attack preserves existing parameter indices");
        for (int i = 0; i < 5; ++i)
            check(parameter->getText(i * 0.25f, 32) == juce::String(i * 0.25f, 2),
                  "pad attack matches original range text");
        parameter->setValueNotifyingHost(0.024f);
        check(std::abs(parameter->getValue() - 0.02f) < 1e-6f,
              "pad attack rounds down to native hundredths");
        parameter->setValueNotifyingHost(0.025f);
        check(std::abs(parameter->getValue() - 0.03f) < 1e-6f,
              "pad attack rounds midpoint up to native hundredths");
        parameter->setValueNotifyingHost(0.75f);
    }
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    auto recalled = std::make_unique<BeatScholarLinuxProcessor>();
    recalled->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    for (int pad = 0; pad < 16; ++pad)
    {
        check(recalled->projectEditor().state().kit.pads[pad].attackSeconds == 0.75f,
              "pad attack survives recall");
        check(recalled->parameters().getParameter("pad" + juce::String(pad + 1) + "Attack")->getValue() == 0.75f,
              "pad attack restores host parameter");
    }
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* slider = childWithId<juce::Slider>(*editor, "sound.0");
    auto* attack = processor->parameters().getParameter("pad1Attack");
    check(slider != nullptr && attack != nullptr, "attack automation editor exists");
    if (slider != nullptr && attack != nullptr)
    {
        BeatScholarLinuxEditorTestAccess::tick(*editor);
        check(std::abs(slider->getValue() - 0.75) < 1e-6 && slider->getMaximum() == 1.0,
              "attack automation refreshes editor and native range");
        slider->onDragStart();
        slider->setValue(0.25, juce::sendNotificationSync);
        slider->onDragEnd();
        processor->projectState().ui.selectedPad = 15;
        check(processor->restoreProjectHistory(false) && attack->getValue() == 0.75f,
              "attack undo targets original pad");
        check(processor->restoreProjectHistory(true) && attack->getValue() == 0.25f,
              "attack redo targets original pad");
    }
    for (const int pad : { 0, 15 })
    {
        auto original = makeBypassTestProject(pad);
        original.kit.pads[pad].oneShot = true;
        original.kit.pads[pad].attackSeconds = 0.0f;
        auto shortened = original;
        shortened.kit.pads[pad].attackSeconds = 0.85f;
        const auto dry = renderBypassTest(original, pad, {}, 0.0f);
        const auto shortAudio = renderBypassTest(shortened, pad, {}, 0.0f);
        check(dry != shortAudio, "attack fixture changes audible envelope");
        check(shortAudio == renderBypassTest(original, pad, "pad" + juce::String(pad + 1) + "Attack", 0.85f),
              "host attack controls sample envelope");
    }
}

void testPadRemainingEnvelopeAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    constexpr std::array names { "Decay", "Sustain", "Release" };
    constexpr std::array members { &bsl::PadState::decaySeconds,
                                  &bsl::PadState::sustainLevel, &bsl::PadState::releaseSeconds };
    for (int control = 0; control < 3; ++control)
        for (int pad = 0; pad < 16; ++pad)
        {
            auto* parameter = processor->parameters().getParameter(
                "pad" + juce::String(pad + 1) + names[control]);
            check(parameter != nullptr, "remaining envelope parameter exists");
            if (!parameter) continue;
            check(parameter->isAutomatable() && parameter->getParameterIndex() == 348 + control * 16 + pad,
                  "remaining envelope parameters append without renumbering");
            parameter->setValueNotifyingHost(0.024f);
            check(std::abs(parameter->getValue() - 0.02f) < 1e-6f,
                  "remaining envelope rounds down to native hundredths");
            parameter->setValueNotifyingHost(0.025f);
            check(std::abs(parameter->getValue() - 0.03f) < 1e-6f,
                  "remaining envelope rounds midpoint up to native hundredths");
            parameter->setValueNotifyingHost(0.15f + control * 0.25f);
        }
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    auto recalled = std::make_unique<BeatScholarLinuxProcessor>();
    recalled->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    for (int control = 0; control < 3; ++control)
        for (int pad = 0; pad < 16; ++pad)
            check(std::abs(recalled->projectState().kit.pads[pad].*members[control]
                           - (0.15f + control * 0.25f)) < 1e-6f,
                  "remaining envelope automation survives state recall");
}

void testPadEnableAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 0; pad < 16; ++pad)
    {
        const auto id = "pad" + juce::String(pad + 1) + "FilterEnabled";
        auto* parameter = processor->parameters().getParameter(id);
        check(parameter != nullptr, "pad filter enable exposed: " + id);
        if (parameter == nullptr) continue;
        check(parameter->isAutomatable() && parameter->getParameterIndex() == 300 + pad,
              "pad filter enables preserve previous host indices");
        for (int i = 0; i < 5; ++i)
            check(parameter->getText(i * 0.25f, 32) == (i < 2 ? "Off" : "On"),
                  "pad filter enable matches original threshold and labels");
        parameter->setValueNotifyingHost(0.0f);
    }
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    auto recalled = std::make_unique<BeatScholarLinuxProcessor>();
    recalled->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    for (int pad = 0; pad < 16; ++pad)
    {
        check(!recalled->projectEditor().state().kit.pads[pad].filterEnabled,
              "pad filter enables survive state recall");
        check(recalled->parameters().getParameter("pad" + juce::String(pad + 1) + "FilterEnabled")->getValue() == 0.0f,
              "pad filter enables restore host parameters");
    }
    for (const int pad : { 0, 15 })
    {
        const auto id = "pad" + juce::String(pad + 1) + "FilterEnabled";
        auto enabled = makeBypassTestProject(pad);
        enabled.kit.pads[pad].filterEnabled = true;
        enabled.kit.pads[pad].cutoff = 0.25f;
        enabled.kit.pads[pad].lpfBypass = false;
        auto disabled = enabled;
        disabled.kit.pads[pad].filterEnabled = false;
        const auto on = renderBypassTest(enabled, pad, {}, 0.0f);
        const auto off = renderBypassTest(disabled, pad, {}, 0.0f);
        check(on != off, "pad filter enable fixture audible");
        check(off == renderBypassTest(enabled, pad, id, 0.0f), "host disables pad filter");
        check(on == renderBypassTest(disabled, pad, id, 1.0f), "host enables pad filter");
        enabled.kit.pads[pad].lpfBypass = true;
        check(off == renderBypassTest(enabled, pad, id, 1.0f), "bypass overrides enable without resetting it");
    }
}

void testMasterFilterEnableAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto* parameter = processor->parameters().getParameter("masterFilterEnabled");
    check(parameter != nullptr, "master filter enable exposed");
    if (parameter == nullptr) return;
    check(parameter->isAutomatable() && parameter->getParameterIndex() == 299,
          "master filter enable appended without moving existing parameters");
    for (int i = 0; i < 5; ++i)
        check(parameter->getText(i * 0.25f, 32) == (i < 2 ? "Off" : "On"),
              "master filter enable matches original threshold and labels");
    parameter->setValueNotifyingHost(0.0f);
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    parameter->setValueNotifyingHost(1.0f);
    processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    check(parameter->getValue() == 0.0f && !processor->projectEditor().state().master.filterEnabled,
          "disabled master filter survives state recall");
    for (const int pad : { 0, 15 })
    {
        auto enabled = makeBypassTestProject(pad);
        enabled.master.cutoff = 0.25f;
        enabled.master.filterEnabled = true;
        auto disabled = enabled;
        disabled.master.filterEnabled = false;
        const auto on = renderBypassTest(enabled, pad, {}, 0.0f);
        const auto off = renderBypassTest(disabled, pad, {}, 0.0f);
        check(on != off, "master filter enable fixture audible");
        check(off == renderBypassTest(enabled, pad, "masterFilterEnabled", 0.0f),
              "host can disable master filter");
        check(on == renderBypassTest(disabled, pad, "masterFilterEnabled", 1.0f),
              "host can enable master filter");
    }
}

void testMasterFilterAutomationExposure()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    const std::array<const char*, 2> ids { "masterCutoff", "masterResonance" };
    const std::array<const char*, 5> cutoffText { "10 Hz", "208 Hz", "2.00 kHz", "7.68 kHz", "20.00 kHz" };
    const std::array<const char*, 5> resonanceText { "0.10", "0.70", "1.30", "1.90", "2.50" };
    for (int control = 0; control < 2; ++control)
    {
        auto* parameter = processor->parameters().getParameter(ids[control]);
        check(parameter != nullptr, "master filter exposes " + juce::String(ids[control]));
        if (parameter == nullptr) continue;
        check(parameter->isAutomatable(), "master filter is automatable");
        check(parameter->getParameterIndex() == 296 + control, "master filter preserves prior indices");
        for (int position = 0; position < 5; ++position)
        {
            const auto normalized = position * 0.25f;
            const auto* text = control == 0 ? cutoffText[position] : resonanceText[position];
            check(parameter->getText(normalized, 32) == text, "master filter matches original formatted range: " + juce::String(ids[control])
                  + " at " + juce::String(normalized) + " got " + parameter->getText(normalized, 32)
                  + " expected " + text);
            check(std::abs(parameter->getValueForText(text) - normalized) < 0.001f,
                  "master filter parses original units");
        }
        parameter->setValueNotifyingHost(0.75f);
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        parameter->setValueNotifyingHost(0.0f);
        processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        check(parameter->getValue() == 0.75f, "master filter recalls automation");
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        auto* slider = childWithId<juce::Slider>(*editor, control == 0 ? "master.0" : "master.1");
        check(slider != nullptr, "master filter knob exists");
        if (slider == nullptr) continue;
        BeatScholarLinuxEditorTestAccess::tick(*editor);
        check(std::abs(slider->getValue() - 0.75) < 1e-7, "master filter knob follows host");
        slider->onDragStart();
        slider->setValue(0.25, juce::sendNotificationSync);
        slider->onDragEnd();
        check(parameter->getValue() == 0.25f, "master filter knob reports host");
        auto* unrelated = processor->parameters().getParameter("masterCrush");
        unrelated->setValueNotifyingHost(0.625f);
        check(processor->restoreProjectHistory(false) && parameter->getValue() == 0.75f,
              "master filter undo restores host");
        check(unrelated->getValue() == 0.625f, "master filter undo preserves unrelated automation");
        check(processor->restoreProjectHistory(true) && parameter->getValue() == 0.25f,
              "master filter redo restores host");
        for (const int pad : { 0, 15 })
        {
            auto dry = makeBypassTestProject(pad);
            dry.master.cutoff = 0.5f;
            auto wet = dry;
            if (control == 0) wet.master.cutoff = 0.25f;
            else wet.master.resonance = 0.85f;
            const auto expected = renderBypassTest(wet, pad, {}, 0.0f);
            check(expected != renderBypassTest(dry, pad, {}, 0.0f), "master filter fixture is audible");
            check(expected == renderBypassTest(dry, pad, ids[control], control == 0 ? 0.25f : 0.85f),
                  "master filter automation reaches audio");
        }
    }
}

void testMasterDynamicsAutomationExposure()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    const std::array<juce::String, 2> ids { "masterCrush", "masterCompression" };
    for (std::size_t index = 0; index < ids.size(); ++index)
    {
        auto* parameter = processor->parameters().getParameter(ids[index]);
        check(parameter != nullptr, "master dynamics exposes " + ids[index]);
        if (parameter == nullptr) continue;
        check(parameter->isAutomatable(), "master dynamics is automatable " + ids[index]);
        check(parameter->getParameterIndex() == 294 + static_cast<int>(index),
              "master dynamics appends stable parameter index " + ids[index]);
        for (const auto value : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
        {
            check(std::abs(parameter->convertFrom0to1(value) - value) < 1.0e-7f,
                  "master dynamics matches native linear range " + ids[index]);
            check(std::abs(parameter->getValueForText(juce::String(value, 2)) - value) < 1.0e-7f,
                  "master dynamics parses native decimal " + ids[index]);
        }
    }
    if (auto* compression = processor->parameters().getParameter("masterCompression"))
    {
        // Captured original runtime values: rounding to the hundredth grid
        // also preserves the float multiplication used to construct that grid.
        for (const auto input : { 0.54f, 0.5431f })
        {
            compression->setValueNotifyingHost(input);
            check(processor->parameters().getRawParameterValue("masterCompression")->load() == 54.0f * 0.01f,
                  "master compression rounds to captured lower grid point exactly");
        }
        compression->setValueNotifyingHost(0.5471f);
        check(processor->parameters().getRawParameterValue("masterCompression")->load() == 55.0f * 0.01f,
              "master compression rounds up rather than truncating off-grid input");
    }
    for (int index = 0; index < 2; ++index)
    {
        auto* parameter = processor->parameters().getParameter(ids[index]);
        if (parameter == nullptr) continue;
        parameter->setValueNotifyingHost(0.75f);
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        parameter->setValueNotifyingHost(0.0f);
        processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        check(std::abs(parameter->getValue() - 0.75f) < 1e-7f, "master dynamics recalls automation");
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        auto* slider = childWithId<juce::Slider>(*editor, index == 0 ? "master.2" : "master.3");
        check(slider != nullptr, "master dynamics control exists");
        if (slider == nullptr) continue;
        BeatScholarLinuxEditorTestAccess::tick(*editor);
        check(std::abs(slider->getValue() - 0.75) < 1e-7, "master dynamics knob follows automation");
        slider->onDragStart();
        slider->setValue(0.25, juce::sendNotificationSync);
        slider->onDragEnd();
        check(std::abs(parameter->getValue() - 0.25f) < 1e-7f, "master dynamics knob reports host");
        check(processor->restoreProjectHistory(false) && std::abs(parameter->getValue() - 0.75f) < 1e-7f,
              "master dynamics undo restores host value");
        check(processor->restoreProjectHistory(true) && std::abs(parameter->getValue() - 0.25f) < 1e-7f,
              "master dynamics redo restores host value");
        for (const int pad : { 0, 15 })
        {
            auto dry = makeBypassTestProject(pad);
            auto wet = dry;
            if (index == 0) wet.master.crush = 0.85f;
            else wet.master.compression = 0.85f;
            const auto expected = renderBypassTest(wet, pad, {}, 0.0f);
            check(expected != renderBypassTest(dry, pad, {}, 0.0f), "master dynamics fixture is audible");
            check(expected == renderBypassTest(dry, pad, ids[index], 0.85f),
                  "master dynamics automation reaches audio");
        }
    }

}

void testPadAux3AutomationExposure()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 1; pad <= 16; ++pad)
    {
        auto* parameter = processor->parameters().getParameter("pad" + juce::String(pad) + "Aux3");
        check(parameter != nullptr && parameter->isAutomatable(),
              "Pad Aux3 distortion send exposed to host");
        if (parameter == nullptr) continue;
        check(parameter->getParameterIndex() == 278 + pad - 1,
              "Aux3 sends append without renumbering existing parameters");
        check(std::abs(parameter->getValueForText("75%") - 0.75f) < 1e-5f,
              "Aux3 send accepts native percentage text");
    }
    auto* parameter = processor->parameters().getParameter("pad1Aux3");
    if (parameter == nullptr) return;
    auto legacy = processor->projectState();
    legacy.kit.pads[0].independentDistortion = false;
    legacy.kit.pads[0].distortionMix = 0.35f;
    const auto encoded = bsl::statecodec::encode(legacy);
    processor->setStateInformation(encoded.getData(), static_cast<int>(encoded.getSize()));
    processor->syncAutomatedValuesToProject();
    check(!processor->projectState().kit.pads[0].independentDistortion
              && std::abs(parameter->getValue() - 0.35f) < 1e-5f,
          "Legacy recall preserves insert distortion route and value");
    parameter->setValueNotifyingHost(0.75f);
    processor->syncAutomatedValuesToProject();
    check(processor->projectState().kit.pads[0].independentDistortion,
          "Explicit Aux3 automation selects independent send");
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    parameter->setValueNotifyingHost(0.0f);
    processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    check(std::abs(parameter->getValue() - 0.75f) < 1e-5f
              && processor->projectState().kit.pads[0].independentDistortion,
          "Aux3 send and route survive state recall");
    processor->projectState().ui.selectedPad = 0;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* slider = childWithId<juce::Slider>(*editor, "effect.8");
    check(slider != nullptr, "Aux3 knob exists");
    if (slider == nullptr) return;
    BeatScholarLinuxEditorTestAccess::tick(*editor);
    check(std::abs(slider->getValue() - 0.75) < 1e-5, "Aux3 automation refreshes knob");
    slider->onDragStart();
    slider->setValue(0.25, juce::sendNotificationSync);
    slider->onDragEnd();
    check(std::abs(parameter->getValue() - 0.25f) < 1e-5f, "Aux3 knob reports host value");
    processor->projectState().ui.selectedPad = 15;
    check(processor->restoreProjectHistory(false) && std::abs(parameter->getValue() - 0.75f) < 1e-5f,
          "Aux3 undo targets edited pad");
    check(processor->restoreProjectHistory(true) && std::abs(parameter->getValue() - 0.25f) < 1e-5f,
          "Aux3 redo targets edited pad");
    for (const int pad : { 0, 15 })
    {
        auto dry = makeBypassTestProject(pad);
        dry.kit.pads[pad].independentDistortion = true;
        dry.kit.pads[pad].distortionMix = 0.0f;
        auto sent = dry;
        sent.kit.pads[pad].distortionMix = 0.85f;
        const auto expected = renderBypassTest(sent, pad, {}, 0.0f, 256, true, true);
        check(expected != renderBypassTest(dry, pad, {}, 0.0f, 256, true, true),
              "Aux3 fixture has audible send output");
        check(expected == renderBypassTest(dry, pad, "pad" + juce::String(pad + 1) + "Aux3", 0.85f, 256, true, true),
              "Aux3 automation reaches first and last pad audio");
    }

}

void testPadAmbienceAutomationExposure()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 1; pad <= 16; ++pad)
        for (const auto* suffix : { "Room", "Reverb" })
        {
            auto* parameter = processor->parameters().getParameter(
                "pad" + juce::String(pad) + suffix);
            check(parameter != nullptr && parameter->isAutomatable(),
                  "Raw pad ambience send exposed to host");
            if (parameter == nullptr) continue;
            check(std::abs(parameter->getValueForText("75%") - 0.75f) < 1e-5f,
                  "Pad ambience send accepts percentage text");
            for (int step = 0; step < 5; ++step)
                check(std::abs(parameter->getText(step * 0.25f, 32).getFloatValue()
                               - step * 25.0f) < 0.01f,
                      "Pad ambience send displays native percent mapping");
        }
    for (const auto* suffix : { "Room", "Reverb" })
    {
        const bool room = juce::String(suffix) == "Room";
        for (int pad = 1; pad <= 16; ++pad)
        {
            auto* parameter = processor->parameters().getParameter("pad" + juce::String(pad) + suffix);
            if (parameter == nullptr) return;
            check(parameter->getParameterIndex() == 246 + (pad - 1) * 2 + (room ? 0 : 1),
                  "Ambience sends preserve existing parameter indices");
            parameter->setValueNotifyingHost(0.75f);
        }
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        for (int pad = 1; pad <= 16; ++pad)
            processor->parameters().getParameter("pad" + juce::String(pad) + suffix)->setValueNotifyingHost(0.0f);
        processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        for (int pad = 1; pad <= 16; ++pad)
            check(std::abs(processor->parameters().getParameter("pad" + juce::String(pad) + suffix)->getValue() - 0.75f) < 1e-5f,
                  "Ambience sends survive all-pad state recall");
        processor->projectState().ui.selectedPad = 0;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        auto* slider = childWithId<juce::Slider>(*editor, room ? "effect.7" : "effect.6");
        check(slider != nullptr, "Ambience send knob exists");
        if (slider == nullptr) return;
        auto* parameter = processor->parameters().getParameter("pad1" + juce::String(suffix));
        BeatScholarLinuxEditorTestAccess::tick(*editor);
        check(std::abs(slider->getValue() - 0.75) < 1e-5, "Host send automation refreshes knob");
        slider->onDragStart();
        slider->setValue(0.25, juce::sendNotificationSync);
        slider->onDragEnd();
        check(std::abs(parameter->getValue() - 0.25f) < 1e-5f, "Ambience knob sends host change");
        processor->projectState().ui.selectedPad = 15;
        check(processor->restoreProjectHistory(false) && std::abs(parameter->getValue() - 0.75f) < 1e-5f,
              "Ambience undo targets original pad");
        check(processor->restoreProjectHistory(true) && std::abs(parameter->getValue() - 0.25f) < 1e-5f,
              "Ambience redo targets original pad");
        for (const int pad : { 0, 15 })
        {
            auto source = makeBypassTestProject(pad);
            source.kit.pads[pad].room = 0.0f;
            source.kit.pads[pad].reverb = 0.0f;
            auto sent = source;
            (room ? sent.kit.pads[pad].room : sent.kit.pads[pad].reverb) = 0.85f;
            const auto expected = renderBypassTest(sent, pad, {}, 0.0f, 256, true);
            check(expected != renderBypassTest(source, pad, {}, 0.0f, 256, true),
                  "Ambience send fixture produces audible wet output");
            check(expected == renderBypassTest(source, pad, "pad" + juce::String(pad + 1) + suffix, 0.85f, 256, true),
                  "Ambience send host automation reaches first and last pad audio");
        }
    }

}

void testPadAuxGainAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 1; pad <= 16; ++pad)
    {
        auto* parameter = processor->parameters().getParameter("pad" + juce::String(pad) + "AuxGain");
        check(parameter != nullptr && parameter->isAutomatable(), "Aux4 exposed to host");
        if (parameter == nullptr) continue;
        check(parameter->getParameterIndex() == 227 + pad, "Aux4 preserves existing parameter indices");
        for (int step = 0; step < 5; ++step)
            check(std::abs(parameter->getText(step * 0.25f, 32).getFloatValue() - step * 25.0f) < 0.01f,
                  "Aux4 display matches original percent mapping");
        check(std::abs(parameter->getValueForText("75%") - 0.75f) < 1e-5f, "Aux4 accepts percentage text");
        parameter->setValueNotifyingHost(0.75f);
    }
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    processor->parameters().getParameter("pad16AuxGain")->setValueNotifyingHost(0.0f);
    processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    for (int pad = 1; pad <= 16; ++pad)
        check(std::abs(processor->parameters().getParameter("pad" + juce::String(pad) + "AuxGain")->getValue() - 0.75f) < 1e-5f,
              "Aux4 automation survives state recall on every pad");
    for (const int pad : { 0, 15 })
    {
        auto source = makeBypassTestProject(pad);
        source.kit.pads[pad].auxGain = 0.0f;
        auto sent = source;
        sent.kit.pads[pad].auxGain = 0.85f;
        const auto expected = renderBypassTest(sent, pad, {}, 0.0f);
        check(expected != renderBypassTest(source, pad, {}, 0.0f), "Aux4 fixture distinguishes audible send");
        check(expected == renderBypassTest(source, pad, "pad" + juce::String(pad + 1) + "AuxGain", 0.85f),
              "Aux4 automation reaches audio on first and last pads");
    }
}

void testPadDriveAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 1; pad <= 16; ++pad)
    {
        auto* parameter = processor->parameters().getParameter("pad" + juce::String(pad) + "Drive");
        check(parameter != nullptr && parameter->isAutomatable(), "Drive gain exposed to host");
        if (parameter == nullptr) continue;
        const std::array expected { 0.0f, 4.07f, 12.0f, 18.72f, 24.0f };
        for (int step = 0; step < 5; ++step)
            check(std::abs(parameter->getText(step * 0.25f, 32).getFloatValue() - expected[step]) < 0.015f,
                  "Drive host display follows original nonlinear range");
        check(parameter->getParameterIndex() == 211 + pad, "Drive appended without shifting existing indices");
    }
    auto* parameter = processor->parameters().getParameter("pad1Drive");
    if (parameter == nullptr) return;
    check(parameter->convertTo0to1(8.81f) == 0.3980114758014679f,
          "Audience Drive matches the captured native normalized value");
    for (const auto [db, normalized] : std::array {
             std::pair { 4.08f, 0.2501942813396454f },
             std::pair { 19.74f, 0.7941103577613831f },
             std::pair { 21.96f, 0.8965911269187927f } })
        check(parameter->convertTo0to1(db) == normalized,
              "Drive range matches captured native normalization");
    // Factory Drive values must survive the parameter's normalized/dB round trip.
    for (int hundredths = 0; hundredths <= 2400; ++hundredths)
    {
        const auto normalized = parameter->convertTo0to1(hundredths / 100.0f);
        const auto restored = parameter->convertTo0to1(parameter->convertFrom0to1(normalized));
        check(restored == normalized, "Drive dB grid preserves normalized value");
    }

    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* slider = childWithId<juce::Slider>(*editor, "effect.3");
    check(slider != nullptr, "Drive editor control exists");
    if (slider == nullptr) return;
    parameter->setValueNotifyingHost(0.5f);
    BeatScholarLinuxEditorTestAccess::tick(*editor);
    check(std::abs(slider->getValue() - 12.0) < 0.01, "Drive host automation refreshes knob");
    slider->onDragStart();
    slider->setValue(24.0, juce::sendNotificationSync);
    slider->onDragEnd();
    check(std::abs(parameter->getValue() - 1.0f) < 1e-5f, "Drive knob notifies host using nonlinear conversion");
    processor->projectState().ui.selectedPad = 15;
    check(processor->restoreProjectHistory(false) && std::abs(parameter->getValue() - 0.5f) < 1e-5f,
          "Drive undo restores original pad");
    check(processor->restoreProjectHistory(true) && std::abs(parameter->getValue() - 1.0f) < 1e-5f,
          "Drive redo restores original pad");
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    parameter->setValueNotifyingHost(0.0f);
    processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    check(std::abs(parameter->getValue() - 1.0f) < 1e-5f, "Drive automation survives state recall");
    for (const int pad : { 0, 15 })
    {
        auto source = makeBypassTestProject(pad);
        source.kit.pads[pad].driveEnabled = true;
        source.kit.pads[pad].nativeDriveInsert = true;
        auto driven = source;
        driven.kit.pads[pad].driveGainDb = 24.0f;
        const auto expected = renderBypassTest(driven, pad, {}, 0.0f);
        check(expected != renderBypassTest(source, pad, {}, 0.0f), "Drive fixture distinguishes audible gain change");
        check(expected == renderBypassTest(source, pad, "pad" + juce::String(pad + 1) + "Drive", 1.0f),
              "Drive host automation reaches audio on first and last pads");
    }
}

void testPadDynamicsAutomation()
{
    constexpr std::array suffixes { "Compression", "Crush" };
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    for (int pad = 1; pad <= 16; ++pad)
        for (const auto* suffix : suffixes)
        {
            const auto id = "pad" + juce::String(pad) + suffix;
            auto* parameter = processor->parameters().getParameter(id);
            check(parameter != nullptr && parameter->isAutomatable(), "host dynamics exposed: " + id);
        }
    const std::array midpoints { "0.50", "0.50" };
    for (std::size_t filter = 0; filter < suffixes.size(); ++filter)
    {
        auto* parameter = processor->parameters().getParameter("pad1" + juce::String(suffixes[filter]));
        if (parameter == nullptr) continue;
        check(std::abs(parameter->getText(0.5f, 32).getFloatValue() - 0.5f) < 1e-5f, "host dynamics midpoint matches original display");
        check(std::abs(parameter->getValueForText(midpoints[filter]) - 0.5f) < 1e-5f,
              "host dynamics text entry follows the original range");
        processor->projectState().ui.selectedPad = 0;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        auto* slider = childWithId<juce::Slider>(*editor, ("effect." + juce::String(static_cast<int>(filter + 4))).toRawUTF8());
        check(slider != nullptr, "dynamics editor control exists");
        if (slider == nullptr) continue;
        parameter->setValueNotifyingHost(0.75f);
        BeatScholarLinuxEditorTestAccess::tick(*editor);
        check(std::abs(slider->getValue() - 0.75) < 1e-5, "dynamics automation refreshes visible control");
        slider->onDragStart();
        slider->setValue(0.25, juce::sendNotificationSync);
        slider->onDragEnd();
        check(std::abs(parameter->getValue() - 0.25f) < 1e-5f, "dynamics gesture updates host parameter");
        processor->projectState().ui.selectedPad = 15;
        check(processor->restoreProjectHistory(false) && std::abs(parameter->getValue() - 0.75f) < 1e-5f,
              "dynamics undo retains original pad after selection changes");
        check(processor->restoreProjectHistory(true) && std::abs(parameter->getValue() - 0.25f) < 1e-5f,
              "dynamics redo retains original pad after selection changes");
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        parameter->setValueNotifyingHost(0.0f);
        processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        check(std::abs(parameter->getValue() - 0.25f) < 1e-5f, "dynamics automation survives state recall");
    }
    for (const int pad : { 0, 15 })
        for (std::size_t filter = 0; filter < suffixes.size(); ++filter)
        {
            auto source = makeBypassTestProject(pad);
            // Use the same filtered source for both automation and saved-state renders.
            source.kit.pads[static_cast<std::size_t>(pad)].cutoff = 0.4f;
            auto filtered = source;
            auto& sound = filtered.kit.pads[static_cast<std::size_t>(pad)];
            if (filter == 0) sound.compression = 0.85f;
            if (filter == 1) sound.crush = 0.85f;
            const auto expected = renderBypassTest(filtered, pad, {}, 0.0f);
            const auto id = "pad" + juce::String(pad + 1) + suffixes[filter];
            check(expected != renderBypassTest(source, pad, {}, 0.0f), "dynamics audio fixture distinguishes change");
            check(expected == renderBypassTest(source, pad, id, 0.85f),
                  "dynamics automation matches state-defined audio: " + id);
        }
    check(processor->parameters().getParameter("pad16Resonance")->getParameterIndex() == 179,
          "dynamics additions preserve earlier parameter indices");
}

void testDocumentedPadBypassAutomation(const juce::File& output)
{
    constexpr std::array effects { "Lpf", "Hpf", "Drive", "Crush" };
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    bool allPresent = true;
    for (int pad = 0; pad < 16; ++pad)
        for (const auto* effect : effects)
        {
            auto* parameter = processor->parameters().getParameter(bypassParameterId(pad, effect));
            check(parameter != nullptr && parameter->isAutomatable() && parameter->isBoolean(),
                  "documented host bypass exists: " + bypassParameterId(pad, effect));
            allPresent &= parameter != nullptr;
        }
    if (!allPresent) return;
    check(processor->parameters().getParameter("swing")->getParameterIndex() == 0
              && processor->parameters().getParameter("masterGain")->getParameterIndex() == 3,
          "new bypass parameters preserve existing host parameter ordering");

    for (const int pad : { 0, 15 })
    {
        const auto source = makeBypassTestProject(pad);
        const auto dry = renderBypassTest(source, pad, {}, false);
        for (int effect = 0; effect < 4; ++effect)
        {
            auto processed = source;
            auto& sound = processed.kit.pads[static_cast<std::size_t>(pad)];
            if (effect == 0) sound.cutoff = 0.08f;
            if (effect == 1) sound.highPass = 0.95f;
            if (effect == 2) { sound.driveEnabled = true; sound.independentDistortion = true; sound.driveGainDb = 18.0f; }
            if (effect == 3) sound.crush = 0.85f;
            const auto id = bypassParameterId(pad, effects[static_cast<std::size_t>(effect)]);
            check(renderBypassTest(processed, pad, id, false) != dry,
                  id + " has an audible effect when enabled");
            // The default LPF and HPF are active at 20 kHz and 10 Hz.
            // A bypass reference must bypass the corresponding default filter.
            const auto bypassReference = effect == 0 || effect == 1
                ? renderBypassTest(source, pad, id, true) : dry;
            check(renderBypassTest(processed, pad, id, true) == bypassReference,
                  id + " provides sample-exact bypass without changing effect values");
            check(renderBypassTest(processed, pad, bypassParameterId((pad + 1) % 16,
                      effects[static_cast<std::size_t>(effect)]), true) != dry,
                  id + " is not bypassed by another pad's automation");
        }
    }

    const auto source = makeBypassTestProject(0);
    const auto bytes = bsl::statecodec::encode(source);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    for (int pad = 0; pad < 16; ++pad)
        for (const auto* effect : effects)
            processor->parameters().getParameter(bypassParameterId(pad, effect))
                ->setValueNotifyingHost(pad % 2 == 0 ? 1.0f : 0.0f);
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    auto restored = std::make_unique<BeatScholarLinuxProcessor>();
    restored->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    const auto checkRestored = [&effects](BeatScholarLinuxProcessor& candidate, const char* medium) {
        for (int pad = 0; pad < 16; ++pad)
            for (const auto* effect : effects)
                check(candidate.parameters().getRawParameterValue(bypassParameterId(pad, effect))->load()
                          == (pad % 2 == 0 ? 1.0f : 0.0f),
                      juce::String(medium) + " retains each automated bypass state");
    };
    checkRestored(*restored, "host state");
    const auto preset = output.getChildFile("bypass-roundtrip.bslpreset");
    const auto kit = output.getChildFile("bypass-roundtrip.bslkit");
    check(processor->savePresetFile(preset) && restored->loadPresetFile(preset), "bypass preset round trip");
    checkRestored(*restored, "preset");
    check(processor->saveKitFile(kit), "save automated bypass kit");
    restored->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    check(restored->loadKitFile(kit), "load automated bypass kit");
    checkRestored(*restored, "kit");
    restored->projectState().global.kitLocked = true;
    const auto neutralPreset = output.getChildFile("neutral-bypass.bslpreset");
    neutralPreset.replaceWithText(bsl::statecodec::encodePresetJson(source));
    check(restored->loadPresetFile(neutralPreset), "load preset while kit locked");
    checkRestored(*restored, "kit lock");
}



void testBeatDragPublishesEachChangeAndOwnsOneUndo()
{
    struct PlayHead final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    };
    for (const bool velocityDrag : { false, true })
    for (const bool move : { false, true })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto state = makeBypassTestProject(0);
        state.global.sequencerEnabled = true;
        state.global.samplerEnabled = false;
        state.patterns[0].lanes = { bsl::LaneState::make(4) };
        for (auto& beat : state.patterns[0].lanes[0].beats)
            beat.slices[0].enabled = false;
        state.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(1, 0, 0.5f);
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->setRateAndBufferSizeDetails(48000.0, 24000);
        processor->prepareToPlay(48000.0, 24000);
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        const juce::ModifierKeys modifiers(juce::ModifierKeys::leftButtonModifier
            | (velocityDrag ? juce::ModifierKeys::altModifier : juce::ModifierKeys::commandModifier));
        const juce::Point<float> start { 196.0f, 306.0f };
        editor->mouseDown(visualEvent(*editor, start, modifiers));
        processor->publishProjectStateIfNeeded(); // A timer tick may precede the first movement.
        if (move)
            for (int step = 1; step <= 2; ++step)
            {
                // A single lane has a 300-pixel BeatPizza component, even
                // though its painted circle is narrower. Advance one slice
                // per movement under the original height-based drag law.
                editor->mouseDrag(visualEvent(*editor,
                    { start.x, start.y - float(step * (velocityDrag ? 14 : 147)) }, modifiers));
                processor->publishProjectStateIfNeeded(); // Each movement must reach the audio thread.
            }
        editor->mouseUp(visualEvent(*editor, start, modifiers));
        if (!move)
            check(!processor->projectEditor().canUndo(),
                  "modifier click without a changed beat creates no empty Undo step");
        else
        {
            PlayHead playHead;
            playHead.info.setIsPlaying(true);
            playHead.info.setTimeInSamples(0);
            playHead.info.setPpqPosition(0.0);
            playHead.info.setBpm(120.0);
            processor->setPlayHead(&playHead);
            juce::AudioBuffer<float> audio(2, 24000);
            juce::MidiBuffer midi;
            processor->processBlock(audio, midi);
            int noteCount = 0;
            for (const auto event : midi)
                if (event.getMessage().isNoteOn())
                {
                    ++noteCount;
                    if (velocityDrag)
                        check(event.getMessage().getVelocity() == 89,
                              "playback uses the final velocity after multiple published drag updates");
                }
            check(noteCount == (velocityDrag ? 1 : 3),
                  "playback uses the final subdivision after multiple published drag updates");
            processor->setPlayHead(nullptr);
            check(processor->projectEditor().undo(), "beat drag is undoable");
            const auto& original = processor->projectState().patterns[0].lanes[0].beats[0];
            check(original.slices.size() == 1 && original.slices[0].velocity == 0.5f
                      && !processor->projectEditor().canUndo(),
                  "one Undo restores the complete beat drag gesture");
            check(processor->projectEditor().redo(), "beat drag is redoable");
            const auto& changed = processor->projectState().patterns[0].lanes[0].beats[0];
            check(velocityDrag ? std::abs(changed.slices[0].velocity - 0.7f) < 1e-6f
                               : changed.slices.size() == 3,
                  "one Redo restores the final dragged value");
        }
        processor->releaseResources();
    }
}

// Original 1.6.2 Ctrl-drag captures at 960x540 and 1280x720, 2026-11-26.
void testSubdivisionDragReference(const juce::File& output)
{
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    for (const int width : { 960, 1280 })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        auto& state = processor->projectState();
        state = bsl::ProjectState::makeMainInit();
        state.patterns[0].lanes = { bsl::LaneState::make(4), bsl::LaneState::make(4),
                                   bsl::LaneState::make(4) };
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 720 / 1280);
        const float scale = width / 1280.0f;
        const auto start = juce::Point<float>(200.0f, 179.0f) * scale;
        const juce::ModifierKeys mods(juce::ModifierKeys::leftButtonModifier
                                     | juce::ModifierKeys::commandModifier);
        auto& beat = state.patterns[0].lanes[0].beats[0];
        for (const std::size_t slices : { 43u, 44u, 45u })
        {
            beat = bsl::BeatState::withSubdivision(slices, 0, 0.8f);
            editor->mouseDown(visualEvent(*editor, start, mods));
            editor->mouseDrag(visualEvent(*editor, start, mods));
            editor->mouseUp(visualEvent(*editor, start, mods));
            check(beat.slices.size() == slices && !processor->projectEditor().canUndo(),
                  "zero-motion Ctrl-drag preserves toolbar subdivisions above 42 without history");
        }
        beat = bsl::BeatState::withSubdivision(1, 0, 0.8f);
        editor->mouseDown(visualEvent(*editor, start, mods));
        auto move = [&](float dy) {
            editor->mouseDrag(visualEvent(*editor, { start.x, start.y + dy }, mods));
            processor->publishProjectStateIfNeeded();
        };
        move(-12.0f);
        check(beat.slices.size() == 1 && !processor->projectEditor().canUndo(),
              "short upward Ctrl-drag does not subdivide or create history like original");
        if (width == 1280)
        {
            move(-47.0f);
            check(beat.slices.size() == 1,
                  "original 1280-wide three-lane drag remains unchanged at 47 pixels");
        }
        move(-48.0f * scale);
        check(beat.slices.size() == 2, "Ctrl-drag sensitivity scales with the pie size");
        move(-96.0f * scale);
        check(beat.slices.size() == 3, "continued Ctrl-drag publishes the third slice");
        const auto folder = output.getChildFile((wrapper == juce::AudioProcessor::wrapperType_VST3
                                                ? "vst3-" : "standalone-") + juce::String(width));
        folder.createDirectory();
        saveVisual(*editor, folder, "three-slices.png");
        editor->mouseUp(visualEvent(*editor, start, mods));
        check(processor->projectEditor().undo()
                  && state.patterns[0].lanes[0].beats[0].slices.size() == 1
                  && !processor->projectEditor().canUndo(), "one Undo restores the size-scaled subdivision gesture");
        check(processor->projectEditor().redo(), "subdivision gesture can be redone");
        // Undo/redo replaces project storage, so acquire the beat again below.
        editor->mouseDown(visualEvent(*editor, start, mods));
        move(1.0f);
        check(state.patterns[0].lanes[0].beats[0].slices.size() == 2,
              "one downward pixel immediately decrements subdivision like original");
        move(10000.0f);
        check(state.patterns[0].lanes[0].beats[0].slices.size() == 1,
              "downward Ctrl-drag clamps at one slice");
        move(-10000.0f);
        check(state.patterns[0].lanes[0].beats[0].slices.size() == 42,
              "original Ctrl-drag range ends at 42 while toolbar still permits 45");
        editor->mouseUp(visualEvent(*editor, start, mods));
    }

    // Original heap captures: four-lane BeatPizza height is 54 at 960 and
    // 72 at 1280. The drag divisor is its height, independent of beat width.
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    for (const int width : { 960, 1280 })
    for (const int beatCount : { 8, 16 })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        auto& state = processor->projectState();
        state = bsl::ProjectState::makeMainInit();
        state.patterns[0].bars = { bsl::BarState::make(beatCount, 4) };
        state.patterns[0].lanes.assign(4, bsl::LaneState::make(beatCount));
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 720 / 1280);
        const float scale = width / 1280.0f;
        const auto start = juce::Point<float>(
            std::round((67.0f + 1067.0f / (2.0f * beatCount)) * scale),
            std::round(164.0f * scale));
        const juce::ModifierKeys mods(juce::ModifierKeys::leftButtonModifier
                                     | juce::ModifierKeys::commandModifier);
        auto& beat = state.patterns[0].lanes[0].beats[0];
        const float threshold = width == 960 ? 27.0f : 36.0f;
        editor->mouseDown(visualEvent(*editor, start, mods));
        editor->mouseDrag(visualEvent(*editor, { start.x, start.y - threshold + 1.0f }, mods));
        check(beat.slices.size() == 1 && !processor->projectEditor().canUndo(),
              "narrow beats retain the original component-height subdivision threshold");
        editor->mouseDrag(visualEvent(*editor, { start.x, start.y - threshold }, mods));
        check(beat.slices.size() == 2,
              "four-lane subdivision starts at the original component-height threshold");
        editor->mouseUp(visualEvent(*editor, start, mods));
    }
}

void testRandomizerPaintStroke(const juce::File& output)
{
    // Hit testing must reject incomplete lane data before a stroke can mutate it.
    for (const bool emptySlices : { false, true })
    {
        auto incomplete = std::make_unique<BeatScholarLinuxProcessor>();
        auto& incompleteState = incomplete->projectState();
        incompleteState = bsl::ProjectState::makeDefault();
        incompleteState.patterns[0].lanes = { bsl::LaneState::make(1) };
        if (emptySlices)
            incompleteState.patterns[0].lanes[0].beats[0].slices.clear();
        auto incompleteEditor = std::make_unique<BeatScholarLinuxEditor>(*incomplete);
        incompleteEditor->setSize(1280, 720);
        childWithId<juce::TextButton>(*incompleteEditor, "brush.dice")->onClick();
        const auto before = incompleteState.patterns[0].lanes[0].beats;
        const juce::Point<float> point { emptySlices ? 196.0f : 730.0f, 306.0f };
        incompleteEditor->mouseDown(visualEvent(*incompleteEditor, point));
        incompleteEditor->mouseUp(visualEvent(*incompleteEditor, point));
        check(incompleteState.patterns[0].lanes[0].beats == before
                  && !incomplete->projectEditor().canUndo(),
              "Randomizer ignores missing beats and empty slices without creating history");
    }
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    // Factory content may open a multi-bar tutorial; this fixture uses four beats.
    state = bsl::ProjectState::makeDefault();
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    const auto original = state.patterns[0].lanes[0].beats;
    auto& settings = state.randomizer;
    settings.selectedPads = {7};
    settings.selectedSubdivisions = {3};
    settings.noteSelectionEnabled = settings.slicingEnabled = true;
    settings.triggeringEnabled = settings.velocityEnabled = true;
    settings.fillEmptyOnly = false;
    settings.triggerChance = 1.0f;
    settings.minimumVelocity = settings.maximumVelocity = 0.5f;
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    childWithId<juce::TextButton>(*editor, "brush.dice")->onClick();
    editor->mouseDown(visualEvent(*editor, {196, 306}));
    processor->publishProjectStateIfNeeded();
    editor->mouseDrag(visualEvent(*editor, {463, 306}));
    processor->publishProjectStateIfNeeded();
    editor->mouseDrag(visualEvent(*editor, {730, 306}));
    processor->publishProjectStateIfNeeded();
    // A revisited pie is not rerolled, even across a different newly made slice.
    settings.selectedPads = {8};
    editor->mouseDrag(visualEvent(*editor, {423, 306}));
    editor->mouseUp(visualEvent(*editor, {423, 306}));
    const auto painted = state.patterns[0].lanes[0].beats;
    check(std::all_of(painted.begin(), painted.begin() + 3, [](const auto& beat) {
        return beat.slices.size() == 3
            && std::all_of(beat.slices.begin(), beat.slices.end(), [](const auto& slice) {
                return slice.enabled && slice.padIndex == 7 && slice.velocity == 0.5f;
            });
    }) && painted[3] == original[3],
        "Randomizer drag paints each entered beat once and leaves unvisited beats unchanged");
    saveVisual(*editor, output, "tutorial-randomizer-drag.png");
    check(processor->projectEditor().undo()
              && state.patterns[0].lanes[0].beats == original
              && !processor->projectEditor().canUndo(),
          "one Undo restores the entire Randomizer stroke");
    check(processor->projectEditor().redo()
              && state.patterns[0].lanes[0].beats == painted,
          "one Redo restores the entire Randomizer stroke");
    editor->mouseDown(visualEvent(*editor, {196, 306}));
    editor->mouseUp(visualEvent(*editor, {196, 306}));
    check(state.patterns[0].lanes[0].beats[0].slices[0].padIndex == 8,
          "a fresh Randomizer stroke can visit a previously painted beat again");
    auto recalled = bsl::ProjectState::makeDefault();
    recalled.patterns[0].lanes = { bsl::LaneState::make(4) };
    editor->mouseDown(visualEvent(*editor, {196, 306}));
    const auto bytes = bsl::statecodec::encode(recalled);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    editor->mouseDrag(visualEvent(*editor, {463, 306}));
    editor->mouseUp(visualEvent(*editor, {463, 306}));
    check(processor->projectState().patterns[0].lanes[0].beats
              == recalled.patterns[0].lanes[0].beats
              && !processor->projectEditor().canUndo(),
          "host recall cancels an in-progress Randomizer stroke before its next drag");
}

void testHostRecallCancelsStalePatternInteractions()
{
    for (const bool velocityDrag : { false, true })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        processor->projectState().patterns[0].lanes = { bsl::LaneState::make(4) };
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        if (velocityDrag)
            childWithId<juce::TextButton>(*editor, "brush.velocity")->onClick();
        editor->mouseDown(visualEvent(*editor, {196.0f, 306.0f}));
        auto recalled = bsl::ProjectState::makeDefault();
        recalled.patterns[0].lanes = { bsl::LaneState::make(4) };
        recalled.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(3, 2, 0.35f);
        const auto bytes = bsl::statecodec::encode(recalled);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        if (velocityDrag)
            editor->mouseDrag(visualEvent(*editor, {196.0f, 220.0f}));
        else
            editor->keyPressed(juce::KeyPress(juce::KeyPress::leftKey));
        const auto& beat = processor->projectState().patterns[0].lanes[0].beats[0];
        check(!processor->projectEditor().canUndo(),
              "host recall cancels the old keyboard transform target before the timer tick");
        check(std::abs(beat.slices[0].velocity - 0.35f) < 1e-6f,
              "host recall cancels an old velocity drag before the timer tick");
    }
}

void testRandomizerPanelRecall()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    {
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        childWithId<juce::TextButton>(*editor, "brush.dice")->onClick();
    }
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* random = childWithId<juce::Slider>(*editor, "random.2");
    check(random != nullptr && random->isVisible(), "randomizer panel survives editor reopen");
    juce::MemoryBlock bytes;
    processor->getStateInformation(bytes);
    auto restored = std::make_unique<BeatScholarLinuxProcessor>();
    auto restoredEditor = std::make_unique<BeatScholarLinuxEditor>(*restored);
    restoredEditor->setSize(1280, 720);
    restored->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    // A keyboard event must synchronize the newly recalled panel immediately.
    restoredEditor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    random = childWithId<juce::Slider>(*restoredEditor, "random.2");
    check(random != nullptr && random->isVisible(), "host recall restores the saved randomizer panel");
}

void testRandomizerInitUndoAndHostRecall(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.randomizer.selectedPads = { 3, 5 };
    state.randomizer.selectedSubdivisions = { 7, 13 };
    state.randomizer.noteSelectionEnabled = false;
    state.randomizer.slicingEnabled = false;
    state.randomizer.triggeringEnabled = false;
    state.randomizer.velocityEnabled = false;
    state.randomizer.fillEmptyOnly = true;
    state.randomizer.triggerChance = 0.25f;
    state.randomizer.spacing = 0.75f;
    state.randomizer.minimumVelocity = 0.3f;
    state.randomizer.maximumVelocity = 0.6f;
    state.ui.randomizerFile = "Edited Randomizer.bslrandom";
    state.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(3, 5, 0.6f);
    state.kit.pads[0].name = "Keep this sound";
    const auto previous = bsl::statecodec::encodeRandomizerJson(state.randomizer);
    const auto expected = bsl::statecodec::encodeRandomizerJson(bsl::RandomizerSettings::makeInitPreset());
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    childWithId<juce::TextButton>(*editor, "brush.dice")->onClick();
    processor->resetRandomizerToInit();
    editor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    const auto checkInit = [&](BeatScholarLinuxProcessor& p, BeatScholarLinuxEditor& e) {
        check(bsl::statecodec::encodeRandomizerJson(p.projectState().randomizer) == expected
                  && p.projectState().ui.randomizerFile.empty(),
              "Randomizer Init resets every setting and clears the old preset identity");
        auto* button = childWithId<juce::TextButton>(e, "random.preset");
        check(button != nullptr && button->getButtonText() == "Init",
              "Randomizer Init displays its name after reset and host recall");
        const auto& beat = p.projectState().patterns[0].lanes[0].beats[0];
        check(beat.slices.size() == 3 && beat.slices[0].padIndex == 5
                  && p.projectState().kit.pads[0].name == "Keep this sound",
              "Randomizer Init preserves the pattern and kit");
    };
    checkInit(*processor, *editor);
    saveVisual(*editor, output, "randomizer-init.png");
    juce::MemoryBlock bytes;
    processor->getStateInformation(bytes);
    auto recalled = std::make_unique<BeatScholarLinuxProcessor>();
    recalled->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    auto recalledEditor = std::make_unique<BeatScholarLinuxEditor>(*recalled);
    recalledEditor->setSize(1280, 720);
    checkInit(*recalled, *recalledEditor);
    childWithId<juce::TextButton>(*editor, "toolbar.undo")->onClick();
    check(bsl::statecodec::encodeRandomizerJson(processor->projectState().randomizer) == previous
              && processor->projectState().ui.randomizerFile == "Edited Randomizer.bslrandom"
              && childWithId<juce::TextButton>(*editor, "random.preset")->getButtonText() == "Edited Randomizer",
          "one Undo restores the pre-Init settings and preset identity");
    childWithId<juce::TextButton>(*editor, "toolbar.redo")->onClick();
    checkInit(*processor, *editor);
}

void testPresetNamesSurviveEditorAndHostRecall(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    const auto kitA = output.getChildFile("Named Kit A.bslkit");
    const auto kitB = output.getChildFile("Named Kit B.bslkit");
    const auto preset = output.getChildFile("Named Preset.bslpreset");
    const auto random = output.getChildFile("Named Randomizer.bslrandom");
    check(processor->saveKitFile(kitA) && processor->saveRandomizerFile(random)
          && processor->savePresetFile(preset), "save named content for editor recall");
    const auto blockingParent = output.getChildFile("preset-parent-is-a-file");
    check(blockingParent.replaceWithText("fixture")
          && !processor->savePresetFile(blockingParent.getChildFile("cannot-save.bslpreset")),
          "failed preset save does not replace content identity");
    const auto checkNames = [](BeatScholarLinuxEditor& editor) {
        auto* presetButton = childWithId<juce::TextButton>(editor, "toolbar.preset");
        auto* kitButton = childWithId<juce::TextButton>(editor, "kit.menu");
        check(presetButton != nullptr && presetButton->getButtonText() == "Named Preset",
              "preset identity survives creation of a fresh editor");
        check(kitButton != nullptr && kitButton->getButtonText() == "Named Kit A",
              "kit identity survives creation of a fresh editor");
        childWithId<juce::TextButton>(editor, "brush.dice")->onClick();
        auto* randomButton = childWithId<juce::TextButton>(editor, "random.preset");
        check(randomButton != nullptr && randomButton->getButtonText() == "Named Randomizer",
              "randomizer preset identity survives editor reopen and host recall");
    };
    {
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        checkNames(*editor);
    }
    juce::MemoryBlock bytes;
    processor->getStateInformation(bytes);
    auto restored = std::make_unique<BeatScholarLinuxProcessor>();
    restored->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*restored);
    editor->setSize(1280, 720);
    checkNames(*editor);
    // A host state must retain a useful name even when its external preset file
    // is no longer present; all playable state is already embedded.
    check(preset.deleteFile(), "remove only the test-owned external preset fixture");
    editor.reset();
    editor = std::make_unique<BeatScholarLinuxEditor>(*restored);
    editor->setSize(1280, 720);
    checkNames(*editor);
    check(restored->saveKitFile(kitB) && restored->loadKitFile(kitA)
          && restored->loadKitFile(kitB), "load second named kit for undo");
    auto* undo = childWithId<juce::TextButton>(*editor, "toolbar.undo");
    if (undo != nullptr) undo->onClick();
    checkNames(*editor);
}

void testOpenSourceLicenses(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* window = BeatScholarLinuxEditorTestAccess::showLicenses(*editor);
    check(window != nullptr && window->isVisible(), "license window opens");
    if (window == nullptr) return;
    auto* content = window->getContentComponent();
    check(content != nullptr && content->getWidth() == 600 && content->getHeight() == 400,
          "license window matches original client dimensions");
    if (content == nullptr) return;
    auto capture = [&](const juce::String& name) {
        const auto snapshot = content->createComponentSnapshot(content->getLocalBounds());
        auto stream = output.getChildFile(name).createOutputStream();
        if (stream != nullptr) { stream->setPosition(0); stream->truncate(); }
        check(stream != nullptr && juce::PNGImageFormat().writeImageToStream(snapshot, *stream),
              "write license screenshot");
    };
    capture("open-source-licenses.png");
    std::vector<juce::TextButton*> links;
    juce::TextButton* back = nullptr;
    juce::TextEditor* text = nullptr;
    for (auto* child : content->getChildren())
    {
        if (auto* button = dynamic_cast<juce::TextButton*>(child))
        {
            if (button->getButtonText() == "License") links.push_back(button);
            if (button->getButtonText() == "Back") back = button;
        }
        if (auto* field = dynamic_cast<juce::TextEditor*>(child)) text = field;
    }
    check(links.size() == 3 && back != nullptr && text != nullptr,
          "all shipped dependency notice controls exist");
    if (links.size() != 3 || back == nullptr || text == nullptr) return;
    const auto logPath = juce::SystemStats::getEnvironmentVariable("BSL_TEST_OPEN_LOG", "");
    if (logPath.isNotEmpty()) // Never launch a real browser outside the isolated runner.
    {
        const juce::File log(logPath);
        log.deleteFile();
        links[0]->onClick();
        for (int attempt = 0; attempt < 100 && !log.existsAsFile(); ++attempt)
            juce::Thread::sleep(10);
        check(log.loadFileAsString().trim() == "https://juce.com/legal/juce-8-licence/",
              "JUCE License dispatches this build's licence URL to the browser");
        check(!text->isVisible() && links[0]->isVisible(),
              "browser dispatch leaves the original-style license list open");
        capture("open-source-licenses-after-link.png");
    }
    const std::array<juce::String, 3> expected { "JUCE", "MIT License", "SIL OPEN FONT LICENSE" };
    for (std::size_t i = 1; i < links.size(); ++i)
    {
        links[i]->onClick();
        check(text->isVisible() && text->isReadOnly() && text->getText().contains(expected[i])
              && text->getText().length() > 500, "license link opens its complete bundled notice");
        if (i == 1) capture("open-source-license-text.png");
        back->onClick();
        check(!text->isVisible() && links[i]->isVisible(), "return to license list");
    }
    window->closeButtonPressed();
    check(!window->isVisible(), "license close hides window");
    check(BeatScholarLinuxEditorTestAccess::showLicenses(*editor) == window && window->isVisible(),
          "license window reopens without duplication");
    juce::Component::SafePointer<juce::DocumentWindow> safe(window);
    editor.reset();
    check(safe == nullptr, "closing plugin editor releases license window");
}

void testLegacyPresetKitIdentity(const juce::File& output)
{
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("legacy-kit-identity-xdg");
    check(xdg.deleteRecursively(), "clear test-owned kit metadata from prior runs");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    const auto kits = bsl::dataRoot().getChildFile("Factory/Kits/Classic");
    check(kits.createDirectory().wasOk(), "create isolated legacy kit metadata");
    const auto kit = kits.getChildFile("Tutorial Kit.json");
    // Tutorial preset and kit names can disagree internally; the id is stable.
    const juce::String metadata = R"json({"id":"tutorial-kit-id","name":"Internal Name",
      "Pads":{"Pads":[{"name":"Do not replace preset sounds"}]}})json";
    check(kit.replaceWithText(metadata), "write synthetic factory kit");
    const auto preset = output.getChildFile("Tutorial Identity.json");
    const juce::String json = R"json({"Sampler":{"id":"tutorial-kit-id","name":"Old Name",
      "Pads":{"Pads":[{"name":"Preset Kick","Params":{"Aux":{"Aux1":"41%","Aux2":"17%"}}}]}},
      "Seq":{"Patterns":{"Patterns":[{"name":"Tutorial","Events":{
        "LoopTime":{"Bars":[{"num":1,"denum":4}]},
        "Sequences":[{"Sequences":[{"Steps":[{"enabled":true,"Event":{"noteNum":36,"velocity":0.8}}]}]}]
      }}]}}})json";
    check(preset.replaceWithText(json), "write synthetic tutorial preset");
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    processor->projectState().ui.darkMode = true;
    processor->projectState().ui.midiFlats = false;
    processor->projectState().ui.middleCOctave = 3;
    processor->projectState().ui.midiNoteNames = false;
    auto& enable = processor->projectState().global;
    enable.sequencerEnabled = enable.samplerEnabled = enable.auxEnabled = enable.masterEnabled = false;
    check(processor->loadPresetFile(preset), "load legacy tutorial identity");
    const auto& restoredEnable = processor->projectState().global;
    check(!restoredEnable.sequencerEnabled && !restoredEnable.samplerEnabled
              && !restoredEnable.auxEnabled && !restoredEnable.masterEnabled,
          "legacy preset load retains all four application Enable switches");
    check(!processor->projectState().ui.midiFlats
              && processor->projectState().ui.middleCOctave == 3
              && !processor->projectState().ui.midiNoteNames,
          "legacy preset load retains sharps, C3 and numeric display as in the original");
    check(processor->projectState().ui.darkMode,
          "legacy preset load retains Dark Mode as in the original");
    check(processor->projectState().ui.kitFile == kit.getFullPathName().toStdString(),
          "legacy preset resolves kit identity by id despite differing names");
    check(processor->projectState().kit.pads[0].name == "Preset Kick"
              && std::abs(processor->projectState().kit.pads[0].room - 0.41f) < 1e-6f
              && std::abs(processor->projectState().kit.pads[0].reverb - 0.17f) < 1e-6f,
          "kit identity lookup preserves preset sounds and tutorial Room/Reverb values");
    juce::MemoryBlock bytes;
    processor->getStateInformation(bytes);
    auto recalled = std::make_unique<BeatScholarLinuxProcessor>();
    recalled->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*recalled);
    editor->setSize(1280, 720);
    auto* menu = childWithId<juce::TextButton>(*editor, "kit.menu");
    check(menu != nullptr && menu->getButtonText() == "Tutorial Kit",
          "resolved legacy kit header survives host recall");
    processor->projectState().global.kitLocked = true;
    processor->projectState().ui.kitFile = "Locked Kit.bslkit";
    processor->projectState().kit.pads[0].name = "Locked Kick";
    check(processor->loadPresetFile(preset)
              && processor->projectState().ui.kitFile == "Locked Kit.bslkit"
              && processor->projectState().kit.pads[0].name == "Locked Kick",
          "kit lock keeps current identity and sounds on legacy preset load");
    processor->projectState().global.kitLocked = false;
    const auto duplicate = kits.getChildFile("Duplicate.json");
    check(duplicate.replaceWithText(metadata) && processor->loadPresetFile(preset)
              && processor->projectState().ui.kitFile.empty(),
          "ambiguous legacy kit id does not invent a kit identity");
    check(duplicate.deleteFile() && kit.deleteFile() && processor->loadPresetFile(preset)
              && processor->projectState().ui.kitFile.empty(),
          "missing legacy kit keeps a playable preset without a false identity");
    const auto fallback = kits.getChildFile("Old Name.json");
    check(fallback.replaceWithText(metadata.replace("tutorial-kit-id", "different-id"))
              && processor->loadPresetFile(preset)
              && processor->projectState().ui.kitFile == fallback.getFullPathName().toStdString(),
          "unique legacy sampler name falls back to an existing kit basename");
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);
}

void testContentNavigationSkipsMalformedFiles(const juce::File& output)
{
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("navigation-xdg");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    using FileOperation = bool (BeatScholarLinuxProcessor::*)(const juce::File&);
    struct Content
    {
        const char* factory;
        const char* user;
        const char* extension;
        const char* title;
        FileOperation save;
        FileOperation load;
        std::string bsl::UiState::* identity;
    };
    const std::array contents {
        Content {"Factory/Presets", "User/Presets", ".bslpreset", "preset",
                 &BeatScholarLinuxProcessor::savePresetFile, &BeatScholarLinuxProcessor::loadPresetFile,
                 &bsl::UiState::presetFile},
        Content {"Factory/Kits", "User/Kits", ".bslkit", "kit",
                 &BeatScholarLinuxProcessor::saveKitFile, &BeatScholarLinuxProcessor::loadKitFile,
                 &bsl::UiState::kitFile},
        Content {"Factory/Step Randomizer", "User/Randomizers", ".bslrandom", "randomizer preset",
                 &BeatScholarLinuxProcessor::saveRandomizerFile, &BeatScholarLinuxProcessor::loadRandomizerFile,
                 &bsl::UiState::randomizerFile}
    };
    for (const auto& content : contents)
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        const auto factory = bsl::dataRoot().getChildFile(content.factory).getChildFile("Nested category");
        const auto user = bsl::dataRoot().getChildFile(content.user);
        check(factory.createDirectory().wasOk() && user.createDirectory().wasOk(), "create navigation fixtures");
        const auto first = factory.getChildFile(juce::String("A valid") + content.extension);
        const auto middle = factory.getChildFile(juce::String("B malformed") + content.extension);
        const auto last = user.getChildFile(juce::String("C valid") + content.extension);
        const auto tail = user.getChildFile(juce::String("D malformed") + content.extension);
        check((processor.get()->*content.save)(first) && (processor.get()->*content.save)(last)
                  && middle.replaceWithText("not valid JSON") && tail.replaceWithText("not valid JSON"),
              "write valid and malformed content navigation fixtures");
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        const auto navigate = [&](bool forward) {
            const auto title = juce::String(forward ? "Next " : "Previous ") + content.title;
            juce::TextButton* arrow = nullptr;
            for (auto* child : editor->getChildren())
                if (auto* button = dynamic_cast<juce::TextButton*>(child);
                    button != nullptr && button->getTitle() == title)
                    arrow = button;
            check(arrow != nullptr, "find navigation arrow: " + title);
            if (arrow != nullptr) arrow->onClick();
        };
        const auto expectFile = [&](const juce::File& expected, const char* message) {
            check(juce::File(processor->projectState().ui.*content.identity) == expected,
                  juce::String(content.title) + ": " + message);
        };
        check((processor.get()->*content.load)(first), "load first navigation fixture");
        navigate(true);
        expectFile(last, "Next skips malformed file and reaches the user category");
        check((processor.get()->*content.load)(last), "load last navigation fixture");
        navigate(false);
        expectFile(first, "Previous skips malformed file and reaches a nested factory category");
        check((processor.get()->*content.load)(last), "reload last navigation fixture");
        navigate(true);
        expectFile(first, "Next skips malformed tail and wraps to first usable file");
        check((processor.get()->*content.load)(first), "reload first navigation fixture");
        navigate(false);
        expectFile(last, "Previous wraps past malformed tail to last usable file");
        check(first.replaceWithText("not valid JSON") && last.replaceWithText("not valid JSON"),
              "make every navigation fixture malformed");
        const auto before = bsl::statecodec::encode(processor->projectState());
        navigate(true);
        navigate(false);
        check(bsl::statecodec::encode(processor->projectState()) == before,
              "an all-invalid content category leaves the complete project unchanged");
        processor->projectState().ui.*content.identity = {};
        check((processor.get()->*content.save)(last), "restore last usable navigation fixture");
        processor->projectState().ui.*content.identity = {};
        navigate(true);
        expectFile(last, "unset identity skips initial malformed files");
    }
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);
}

void testRandomizerVelocityEndpointsStayVisibleAndOrdered()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    childWithId<juce::TextButton>(*editor, "brush.dice")->onClick();
    auto* minimum = childWithId<juce::Slider>(*editor, "random.2");
    auto* maximum = childWithId<juce::Slider>(*editor, "random.3");
    check(minimum != nullptr && maximum != nullptr, "randomizer velocity endpoints exist");
    if (minimum == nullptr || maximum == nullptr) return;
    maximum->setValue(0.2, juce::sendNotificationSync);
    check(std::abs(processor->projectState().randomizer.minimumVelocity - 0.2f) < 1e-6f
          && std::abs(processor->projectState().randomizer.maximumVelocity - 0.2f) < 1e-6f
          && std::abs(minimum->getValue() - 0.2) < 1e-6,
          "lowering Max below Min moves Min and keeps both displayed values truthful");
    minimum->setValue(0.9, juce::sendNotificationSync);
    check(std::abs(processor->projectState().randomizer.maximumVelocity - 0.9f) < 1e-6f
          && std::abs(maximum->getValue() - 0.9) < 1e-6,
          "raising Min above Max updates the displayed Max as well as the model");
    childWithId<juce::TextButton>(*editor, "toolbar.undo")->onClick();
    check(std::abs(minimum->getValue() - 0.2) < 1e-6 && std::abs(maximum->getValue() - 0.2) < 1e-6,
          "one undo restores both velocity endpoints");
}

void testTutorialRandomizerNumericUnits(const juce::File& output)
{
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                                juce::AudioProcessor::wrapperType_VST3 })
    for (const int width : { 960, 1280 })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        auto& state = processor->projectState();
        state.ui.darkMode = width == 960;
        state.randomizer.triggerChance = 0.91f;
        state.randomizer.minimumVelocity = 70.0f / 127.0f;
        state.randomizer.maximumVelocity = 120.0f / 127.0f;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 9 / 16);
        editor->setVisible(true);
        childWithId<juce::TextButton>(*editor, "brush.dice")->onClick();
        auto* chance = childWithId<juce::Slider>(*editor, "random.0");
        auto* minimum = childWithId<juce::Slider>(*editor, "random.2");
        auto* maximum = childWithId<juce::Slider>(*editor, "random.3");
        auto* velocity = childWithId<juce::Slider>(*editor, "toolbar.velocity");
        check(chance->getTextFromValue(chance->getValue()) == "91%",
              "Trigger Chance displays tutorial percentage units");
        check(minimum->getTextFromValue(minimum->getValue()) == "70"
              && maximum->getTextFromValue(maximum->getValue()) == "120"
              && maximum->getTextFromValue(1.0) == "127",
              "Randomizer Min and Max display MIDI velocity units through 127");
        auto* entry = childWithId<juce::TextEditor>(*editor, "control.value");
        const auto typeValue = [&](juce::Slider& control, const juce::String& text,
                                   const juce::String& expectedInitial) {
            editor->mouseDoubleClick(visualEvent(*editor, control.getBounds().getCentre().toFloat()));
            check(entry->isVisible() && entry->getText() == expectedInitial,
                  "numeric entry starts in the displayed units");
            entry->setText(text);
            entry->onReturnKey();
        };
        typeValue(*minimum, "97", "70");
        check(std::abs(state.randomizer.minimumVelocity - 97.0f / 127.0f) < 1e-6f,
              "typed MIDI velocity reaches the normalized model without percent rounding");
        childWithId<juce::TextButton>(*editor, "toolbar.undo")->onClick();
        check(std::abs(state.randomizer.minimumVelocity - 70.0f / 127.0f) < 1e-6f,
              "one undo restores the original fractional MIDI velocity");
        typeValue(*chance, "40", "91");
        check(std::abs(state.randomizer.triggerChance - 0.4f) < 1e-6f,
              "typed Trigger Chance percentage reaches the normalized model");
        childWithId<juce::TextButton>(*editor, "toolbar.undo")->onClick();
        check(velocity->getMinimum() == 15 && velocity->getMaximum() == 127
                  && velocity->getTextValueSuffix().isEmpty() && velocity->getValue() == 100,
              "toolbar brush velocity starts at 100 within the original's 15-127 MIDI range");
        typeValue(*velocity, "0", "100");
        check(velocity->getValue() == 15
                  && std::abs(state.global.defaultVelocity - 15.0f / 127.0f) < 1e-6f,
              "typed toolbar velocity respects the original lower bound");
        typeValue(*velocity, "100", "15");
        check(std::abs(state.global.defaultVelocity - 100.0f / 127.0f) < 1e-6f,
              "typed toolbar velocity uses the same MIDI units as Randomizer");
        const auto prefix = juce::String(wrapper == juce::AudioProcessor::wrapperType_Standalone
                                            ? "" : "vst3-");
        const auto filename = prefix + "randomizer-tutorial-units-" + juce::String(width) + ".png";
        saveVisual(*editor, output, filename.toRawUTF8());
        typeValue(*velocity, "102", "100");
        const auto reset = visualEvent(*editor, velocity->getBounds().getCentre().toFloat(),
            juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
        editor->mouseDown(reset);
        editor->mouseUp(reset);
        check(state.global.defaultVelocity == bsl::GlobalState{}.defaultVelocity
              && velocity->getValue() == 100.0,
              "Alt-reset restores the original's MIDI velocity 100");
        editor->mouseDown(reset);
        editor->mouseUp(reset);
        childWithId<juce::TextButton>(*editor, "toolbar.undo")->onClick();
        check(std::abs(state.global.defaultVelocity - 102.0f / 127.0f) < 1e-6f,
              "one undo restores velocity before reset and a repeated reset adds no empty edit");
        editor->keyPressed(juce::KeyPress(juce::KeyPress::tabKey));
        auto* attack = childWithId<juce::Slider>(*editor, "sound.0");
        typeValue(*attack, "0.625", "0.00");
        check(std::abs(state.kit.pads[0].attackSeconds - 0.63f) < 1e-6f,
              "leaving Randomizer restores the sound control's ordinary units");
    }
}

void testGainNumericDecibels(const juce::File& output)
{
    for (const bool padLevel : { false, true })
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                                juce::AudioProcessor::wrapperType_VST3 })
    for (const int width : { 960, 1280 })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 9 / 16);
        const juce::String label = padLevel ? "Pad Level" : "Master";
        // A parentless snapshot cannot take keyboard focus and paints the
        // numeric entry with JUCE's inactive outline and selection colours.
        juce::DocumentWindow window("Gain numeric reference", juce::Colours::black,
                                    juce::DocumentWindow::closeButton);
        window.setContentNonOwned(editor.get(), true);
        window.setVisible(true);
        window.toFront(true);
        auto* control = childWithId<juce::Slider>(*editor, padLevel ? "sound.5" : "master.4");
        auto* entry = childWithId<juce::TextEditor>(*editor, "control.value");
        auto* raw = processor->parameters().getRawParameterValue(padLevel ? "pad1Gain" : "masterGain");
        const auto openEntry = [&] {
            editor->mouseDoubleClick(visualEvent(*editor, control->getBounds().getCentre().toFloat()));
            check(entry->isVisible(), label + " double-click opens numeric entry");
            check(entry->hasKeyboardFocus(false), label + " numeric capture has keyboard focus");
        };
        const auto typeGain = [&](const juce::String& text, float expected) {
            entry->selectAll();
            entry->insertTextAtCaret(text);
            entry->onReturnKey();
            check(!entry->isVisible(), label + " valid dB entry closes the editor");
            check(std::abs(control->getValue() - expected) < 1e-6
                      && std::abs((padLevel ? processor->projectState().kit.pads[0].gain
                                            : processor->projectState().master.gain) - expected) < 1e-6f
                      && std::abs(raw->load() - expected) < 1e-6f,
                  label + " numeric dB reaches the slider, project and host as linear gain");
        };
        openEntry();
        check(entry->getText() == "0.00 dB", label + " unity displays 0.00 dB");
        if (padLevel)
        {
            const auto expectedBounds = juce::Rectangle<float>(987.0f, 530.0f, 79.0f, 40.0f)
                                            * (static_cast<float>(width) / 1280.0f);
            const auto actualBounds = editor->getLocalArea(entry, entry->getLocalBounds().toFloat());
            check(std::abs(actualBounds.getX() - expectedBounds.getX()) < 0.001f
                      && std::abs(actualBounds.getY() - expectedBounds.getY()) < 0.001f
                      && std::abs(actualBounds.getWidth() - expectedBounds.getWidth()) < 0.001f
                      && std::abs(actualBounds.getHeight() - expectedBounds.getHeight()) < 0.001f
                      && entry->getJustificationType() == juce::Justification::centred,
                  "Pad Level entry preserves captured fractional geometry above its label at both sizes");
        }
        entry->onReturnKey();
        check(!entry->isVisible() && raw->load() == 1.0f,
              label + " Return accepts the unchanged value including its dB suffix");
        openEntry();
        typeGain("-6", 0.5011872053146362f);
        openEntry();
        check(entry->getText() == "-6.00 dB", label + " negative gain displays decibels");
        if (padLevel)
        {
            juce::MemoryBlock saved;
            processor->getStateInformation(saved);
            auto restored = makeProcessorForWrapper(wrapper);
            restored->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
            auto restoredEditor = std::make_unique<BeatScholarLinuxEditor>(*restored);
            restoredEditor->setSize(width, width * 9 / 16);
            restoredEditor->setVisible(true);
            auto* restoredControl = childWithId<juce::Slider>(*restoredEditor, "sound.5");
            auto* restoredEntry = childWithId<juce::TextEditor>(*restoredEditor, "control.value");
            check(std::abs(restored->projectState().kit.pads[0].gain - 0.5011872053146362f) < 1e-6f
                      && std::abs(restored->parameters().getRawParameterValue("pad1Gain")->load()
                                  - 0.5011872053146362f) < 1e-6f
                      && std::abs(restoredControl->getValue() - 0.5011872053146362f) < 1e-6,
                  "Pad Level recall preserves linear gain in model, host and slider");
            restoredEditor->mouseDoubleClick(visualEvent(
                *restoredEditor, restoredControl->getBounds().getCentre().toFloat()));
            check(restoredEntry->isVisible() && restoredEntry->getText() == "-6.00 dB",
                  "Pad Level recall displays the saved gain in decibels");
            restoredEntry->onEscapeKey();
        }
        for (const auto* invalid : { "", "--6", "1e999", "2%" })
        {
            entry->setText(invalid);
            entry->onReturnKey();
            check(entry->isVisible() && std::abs(raw->load() - 0.5011872053146362f) < 1e-6f,
                  label + " invalid entry leaves its value unchanged and stays editable");
        }
        typeGain("0 dB", 1.0f);
        openEntry();
        typeGain("+6 DB", 1.9952623844146729f);
        openEntry();
        check(entry->getText() == "6.00 dB", label + " maximum displays 6.00 dB");
        typeGain("-100", 0.0f);
        openEntry();
        check(entry->getText() == "-100.00 dB", label + " minimum displays -100.00 dB");
        typeGain("0", 1.0f);
        openEntry();
        const auto filename = juce::String(wrapper == juce::AudioProcessor::wrapperType_Standalone
                                               ? "standalone-" : "vst3-")
                              + juce::String(width) + (padLevel ? "-pad-numeric.png" : "-master-numeric.png");
        saveVisual(*editor, output, filename.toRawUTF8());
        entry->onEscapeKey();
        if (padLevel)
        {
            processor->projectState().ui.darkMode = true;
            childWithId<juce::TextButton>(*editor, "brush.drum")->onClick();
            openEntry();
            const auto darkFilename = filename.replace("-numeric.png", "-numeric-dark.png");
            check(entry->createComponentSnapshot(entry->getLocalBounds()).getPixelAt(4, 4)
                      == juce::Colour(0xff0f0f0f),
                  "dark Pad Level entry paints the captured panel background");
            check(entry->findColour(juce::CaretComponent::caretColourId) == juce::Colours::white,
                  "dark Pad Level entry uses the original white caret");
            saveVisual(*editor, output, darkFilename.toRawUTF8());
            entry->onEscapeKey();
            childWithId<juce::TextButton>(*editor, "brush.dice")->onClick();
            auto* randomControl = childWithId<juce::Slider>(*editor, "random.5");
            check(randomControl != nullptr && !randomControl->textFromValueFunction
                      && !randomControl->valueFromTextFunction,
                  "switching to Randomizer clears the reused Pad Level dB converters");
            // random.5 is the hidden, reused Pad Level slot. Open the visible
            // Trigger Chance field to exercise normal Randomizer numeric entry.
            auto* randomChance = childWithId<juce::Slider>(*editor, "random.0");
            editor->mouseDoubleClick(visualEvent(*editor, randomChance->getBounds().getCentre().toFloat()));
            check(entry->isVisible() && !entry->isColourSpecified(juce::CaretComponent::caretColourId)
                      && !entry->isTransformed(),
                  "Randomizer numeric entry restores its inherited caret colour and untransformed bounds");
            entry->onEscapeKey();
            childWithId<juce::TextButton>(*editor, "brush.drum")->onClick();
            openEntry();
            check(entry->getText() == "0.00 dB", "returning to sound restores Pad Level dB entry");
            entry->onEscapeKey();
        }
        window.clearContentComponent();
    }
}

void testMasterGainReportsHostGestures()
{
    struct Listener final : juce::AudioProcessorParameter::Listener
    {
        std::vector<bool> gestures;
        int values = 0;
        void parameterValueChanged(int, float) override { ++values; }
        void parameterGestureChanged(int, bool starting) override { gestures.push_back(starting); }
    } listener;
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* parameter = processor->parameters().getParameter("masterGain");
    auto* control = childWithId<juce::Slider>(*editor, "master.4");
    check(std::abs(control->valueToProportionOfLength(1.0) - 0.79370051622391) < 1e-6,
          "Master unity travel matches original host measurement");
    for (const auto& point : std::array<std::pair<float, float>, 3> {{{0.25f, -30.0f}, {0.5f, -12.0f}, {1.0f, 6.0f}}})
    {
        const auto gain = parameter->convertFrom0to1(point.first);
        check(std::abs(juce::Decibels::gainToDecibels(gain) - point.second) < 0.001f,
              "Master host gain mapping matches original measured dB points");
        check(std::abs(control->proportionOfLengthToValue(point.first) - gain) < 1e-6,
              "Master visual and host mapping agree");
    }
    parameter->addListener(&listener);
    control->onDragStart();
    control->setValue(0.8, juce::sendNotificationSync);
    control->setValue(0.6, juce::sendNotificationSync);
    control->onDragEnd();
    check(listener.gestures == std::vector<bool>({true, false}) && listener.values >= 2,
          "master drag reports one begin/end touch gesture to the host");
    listener.gestures.clear();
    control->setValue(0.9, juce::sendNotificationSync);
    check(listener.gestures == std::vector<bool>({true, false}),
          "numeric or reset master edit reports a complete host gesture");
    listener.gestures.clear();
    control->onDragStart();
    editor.reset();
    check(listener.gestures == std::vector<bool>({true, false}),
          "closing the editor during a master drag releases host touch automation");
    parameter->removeListener(&listener);
}

void testLegacyAttackFallbackRemainsAudibleAfterEditing()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto state = makeBypassTestProject(0);
    state.kit.pads[0].attackSeconds = 0.0f;
    state.kit.pads[0].attackNormalized = 0.35f;
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* attack = childWithId<juce::Slider>(*editor, "sound.0");
    auto* pan = childWithId<juce::Slider>(*editor, "sound.6");
    check(attack != nullptr && pan != nullptr, "legacy attack and pan controls exist");
    if (attack == nullptr || pan == nullptr) return;
    check(std::abs(attack->getValue() - 0.35) < 1e-5,
          "attack displays the same effective fallback value that the audio engine uses");
    pan->setValue(0.2, juce::sendNotificationSync);
    const auto& pad = processor->projectState().kit.pads[0];
    const float effectiveAttack = pad.attackSeconds > 0.0f ? pad.attackSeconds : pad.attackNormalized;
    check(std::abs(effectiveAttack - 0.35f) < 1e-6f,
          "editing an unrelated sound control preserves an older normalized attack");
}

void testDefaultVelocityDragUndo()
{
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    for (const int width : { 960, 1280 })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 9 / 16);
        auto* velocity = childWithId<juce::Slider>(*editor, "toolbar.velocity");
        auto* undo = childWithId<juce::TextButton>(*editor, "toolbar.undo");
        check(velocity != nullptr && undo != nullptr, "default velocity and undo controls exist");
        if (velocity == nullptr || undo == nullptr) continue;
        const auto before = processor->projectState().global.defaultVelocity;
        const auto start = juce::Point<float>(velocity->getPositionOfValue(velocity->getValue()),
                                            velocity->getHeight() * 0.5f);
        const auto down = visualEvent(*editor, velocity->getPosition().toFloat() + start)
            .getEventRelativeTo(velocity);
        velocity->mouseDown(down);
        const auto first = down.withNewPosition(start - juce::Point<float>(width * 0.01f, 0.0f));
        velocity->mouseDrag(first);
        const auto intermediate = velocity->getValue();
        const auto last = down.withNewPosition(start - juce::Point<float>(width * 0.02f, 0.0f));
        velocity->mouseDrag(last);
        check(intermediate < std::round(before * 127.0) && velocity->getValue() < intermediate,
              "manual toolbar velocity gesture responds to successive pointer drag positions");
        check(std::abs(processor->projectState().global.defaultVelocity - velocity->getValue() / 127.0) < 1e-6,
              "real velocity mouse drag publishes its displayed MIDI value to the model");
        velocity->mouseUp(last);
        undo->onClick();
        check(std::abs(processor->projectState().global.defaultVelocity - before) < 1e-6f
              && std::abs(velocity->getValue() - std::round(before * 127.0)) < 1e-5,
              "one undo restores the complete default-velocity drag and its displayed value");
        check(!processor->projectEditor().canUndo(), "default-velocity drag owns exactly one undo step");
    }
}

void testAutonomousManualRegressions()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* gain = childWithId<juce::Slider>(*editor, "master.4");
    check(gain != nullptr && std::abs(gain->getMaximum() - 1.9952623844146729) < 1e-6,
          "master fader matches the measured original +6 dB maximum");
    auto* attack = childWithId<juce::Slider>(*editor, "sound.0");
    check(attack != nullptr, "attack control exists for undo test");
    if (attack != nullptr)
    {
        if (attack->onDragStart) attack->onDragStart();
        if (attack->onDragEnd) attack->onDragEnd();
        check(!processor->projectEditor().canUndo(), "unchanged knob gesture does not allocate an undo entry");
        processor->projectEditor().addLane(0);
        const auto lanes = processor->projectState().patterns[0].lanes.size();
        const auto previous = attack->getValue();
        if (attack->onDragStart) attack->onDragStart();
        attack->setValue(0.7, juce::sendNotificationSync);
        attack->setValue(0.8, juce::sendNotificationSync);
        if (attack->onDragEnd) attack->onDragEnd();
        check(processor->projectEditor().undo(), "slider drag creates undo step");
        check(processor->projectState().patterns[0].lanes.size() == lanes,
              "undoing slider retains prior unrelated lane edit");
        check(std::abs(processor->projectState().kit.pads[0].attackSeconds - previous) < 1e-5,
              "undoing drag restores pre-gesture value");
    }
    editor->keyPressed(juce::KeyPress('/', {}, '/'));
    check(processor->projectState().ui.randomizerVisible,
          "momentary randomizer brush reveals its controls");
    editor->keyStateChanged(false);
    check(!processor->projectState().ui.randomizerVisible,
          "releasing momentary randomizer restores sound controls");
}






std::unique_ptr<BeatScholarLinuxProcessor> makeProcessorForWrapper(juce::AudioProcessor::WrapperType wrapper);

void testMainInitRetainsLiveControls(const juce::File& output)
{
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("init-live-controls-xdg");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        auto& state = processor->projectState();
        state.ui.presetFile = "Edited.bslpreset";
        state.ui.kitFile = "Edited.bslkit";
        state.ui.randomizerFile = "Retained.bslrandomizer";
        state.global.kitLocked = false;
        state.global.quantization = bsl::PatternQuantization::eighth;
        state.global.midiChannel = 7;
        state.global.sequencerEnabled = false;
        state.global.samplerEnabled = false;
        state.global.auxEnabled = false;
        state.global.masterEnabled = false;
        state.randomizer.selectedPads = { 2, 9, 15 };
        state.randomizer.selectedSubdivisions = { 3, 7 };
        state.randomizer.noteSelectionEnabled = false;
        state.randomizer.slicingEnabled = false;
        state.randomizer.triggeringEnabled = false;
        state.randomizer.velocityEnabled = false;
        state.randomizer.fillEmptyOnly = true;
        state.randomizer.triggerChance = 0.17f;
        state.randomizer.spacing = 0.23f;
        state.randomizer.minimumVelocity = 0.21f;
        state.randomizer.maximumVelocity = 0.81f;
        const auto randomizer = bsl::statecodec::encodeRandomizerJson(state.randomizer);
        for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        {
            state.kit.pads[pad].muted = pad % 2 == 0;
            state.kit.pads[pad].solo = pad % 3 == 0;
        }
        state.kit.pads[0].midiNote = 48;
        state.kit.pads[0].pitchSemitones = 7.0f;
        state.global.swingReference = bsl::SwingReference::eighth;
        auto* bpm = processor->parameters().getParameter("bpm");
        auto* swing = processor->parameters().getParameter("swing");
        bpm->setValueNotifyingHost(bpm->convertTo0to1(137.0f));
        swing->setValueNotifyingHost(swing->convertTo0to1(42.0f));
        processor->resetPresetToInit();
        const auto& initialized = processor->projectState();
        check(bsl::statecodec::encodeRandomizerJson(initialized.randomizer) == randomizer
                  && initialized.ui.randomizerFile == "Retained.bslrandomizer",
              "Main Init retains randomizer settings and identity in both wrappers");
        check(!initialized.global.sequencerEnabled && !initialized.global.samplerEnabled
                  && !initialized.global.auxEnabled && !initialized.global.masterEnabled
                  && initialized.global.quantization == bsl::PatternQuantization::eighth
                  && initialized.global.midiChannel == 7,
              "Main Init retains module switches, quantization and MIDI channel in both wrappers");
        for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
            check(initialized.kit.pads[pad].muted == (pad % 2 == 0)
                      && initialized.kit.pads[pad].solo == (pad % 3 == 0),
                  "Unlocked Main Init retains every drum mute and solo state");
        check(initialized.ui.presetFile.empty() && initialized.ui.kitFile.empty()
                  && initialized.kit.pads[0].midiNote == 36
                  && initialized.kit.pads[0].pitchSemitones == 0.0f
                  && initialized.global.swingReference == bsl::SwingReference::quarter
                  && processor->parameters().getRawParameterValue("bpm")->load() == 100.0f
                  && processor->parameters().getRawParameterValue("swing")->load() == 0.0f,
              "Retained live controls do not prevent Main Init from resetting musical content");
        const auto expected = bsl::statecodec::encode(initialized);
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        auto recalled = makeProcessorForWrapper(wrapper);
        recalled->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        check(bsl::statecodec::encode(recalled->projectState()) == expected,
              "Main Init live controls survive standalone and VST3 state recall");
    }
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);
}

void testMainAndKitInitContract(const juce::File& output)
{
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("init-contract-xdg");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.ui.selectedPad = 2;
    state.ui.presetFile = "Edited.bslpreset";
    state.ui.kitFile = "Locked.bslkit";
    state.kit.pads[0].name = "Locked drum";
    state.global.kitLocked = true;
    state.master.room = 0.8f;
    state.patterns[0].lanes[0].beats[0].slices[0].enabled = true;
    auto* bypass = processor->parameters().getParameter("pad1LpfBypass");
    auto* master = processor->parameters().getParameter("masterGain");
    auto* swing = processor->parameters().getParameter("swing");
    bypass->setValueNotifyingHost(1.0f);
    master->setValueNotifyingHost(master->convertTo0to1(0.6f));
    swing->setValueNotifyingHost(swing->convertTo0to1(42.0f));
    processor->resetPresetToInit();
    const auto& initialized = processor->projectState();
    check(initialized.isValid() && initialized.patterns.size() == 1
              && initialized.patterns[0].bars.size() == 1
              && initialized.patterns[0].lanes.size() == 3
              && initialized.patterns[0].name == "A" && initialized.patterns[0].triggerNote == 60,
          "Main Init restores the observed one-pattern three-lane layout");
    bool empty = true;
    for (const auto& lane : initialized.patterns[0].lanes)
        for (const auto& beat : lane.beats)
            for (const auto& slice : beat.slices) empty = empty && !slice.enabled;
    check(empty && initialized.ui.presetFile.empty() && initialized.ui.selectedPad == 2,
          "Main Init clears notes and identity while retaining selected drum");
    check(initialized.global.kitLocked && initialized.ui.kitFile == "Locked.bslkit"
              && initialized.kit.pads[0].name == "Locked drum" && initialized.kit.pads[0].lpfBypass,
          "Main Init respects Kit Lock including automated bypass");
    check(initialized.master.room == 0.0f && initialized.master.reverb == 0.0f
              && initialized.master.distortion == 0.0f
              && processor->parameters().getRawParameterValue("swing")->load() == 0.0f,
          "Main Init resets effects and synchronizes host parameters");
    processor->projectState().global.kitLocked = false;
    processor->resetPresetToInit();
    check(processor->projectState().ui.kitFile.empty()
              && processor->projectState().kit.pads[0].name != "Locked drum"
              && processor->parameters().getRawParameterValue("pad1LpfBypass")->load() == 0.0f,
          "Unlocked Main Init resets kit identity and parameters");
    {
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        saveVisual(*editor, output, "main-init.png");
    }

    processor->projectState().patterns[0].name = "Keep sequence";
    processor->projectState().patterns[0].lanes[0].beats[0].slices[0].enabled = true;
    processor->projectState().ui.presetFile = "Keep main.bslpreset";
    processor->projectState().ui.kitFile = "Edited kit.bslkit";
    processor->projectState().kit.pads[0].name = "Edited drum";
    bypass->setValueNotifyingHost(1.0f);
    master->setValueNotifyingHost(master->convertTo0to1(0.6f));
    swing->setValueNotifyingHost(swing->convertTo0to1(42.0f));
    processor->resetKitToInit();
    const auto expectedInit = bsl::ProjectState::makeMainInit();
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        check(processor->projectState().kit.pads[pad].factorySampleIds
                  == expectedInit.kit.pads[pad].factorySampleIds,
              "Kit Init without local factory content uses neutral Main assignments");
    const auto after = bsl::statecodec::encode(processor->projectState());
    check(processor->projectState().patterns[0].name == "Keep sequence"
              && processor->projectState().patterns[0].lanes[0].beats[0].slices[0].enabled
              && processor->projectState().ui.presetFile == "Keep main.bslpreset"
              && processor->projectState().ui.kitFile.empty()
              && std::abs(processor->parameters().getRawParameterValue("swing")->load() - 42.0f) < 1e-5f,
          "Kit Init retains sequence, Main identity and global automation");
    check(processor->restoreProjectHistory(false)
              && processor->projectState().kit.pads[0].name == "Edited drum"
              && processor->projectState().ui.kitFile == "Edited kit.bslkit"
              && processor->parameters().getRawParameterValue("pad1LpfBypass")->load() == 1.0f
              && std::abs(processor->parameters().getRawParameterValue("masterGain")->load() - 0.6f) < 1e-5f,
          "Kit Init undo restores prior kit identity and audible automation");
    check(processor->restoreProjectHistory(true)
              && bsl::statecodec::encode(processor->projectState()) == after,
          "Kit Init redo restores complete initialized state");
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    auto recalled = std::make_unique<BeatScholarLinuxProcessor>();
    recalled->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    check(bsl::statecodec::encode(recalled->projectState()) == after,
          "Initialized kit and retained sequence survive host recall");

    // Synthetic owner-local kit: no factory preset contents are shipped by this test.
    const auto factory = bsl::dataRoot().getChildFile("Factory/Kits/Classic/Clear SvN.json");
    check(factory.getParentDirectory().createDirectory().wasOk(), "create Kit Init fixture directory");
    juce::Array<juce::var> fixturePads;
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        fixturePads.add(juce::JSON::parse(R"json({"name":"Synthetic Init pad",
            "Layers":[{"Sample":{"Binary":{"name":"synthetic-body.flac"}}},
                      {"Sample":{"Binary":{"name":"synthetic-hit.flac"}}}],
            "Params":{"Drive":{"Gain":"7dB"},"Length":0.13,"Hipass":"321Hz",
                      "LayerMix":0.23,"Aux":{"Aux1":0.27,"Aux2":0.31},
                      "Pitch":{"Root":36},"Pan":0.61}})json"));
    juce::DynamicObject::Ptr padsObject = new juce::DynamicObject();
    padsObject->setProperty("Pads", juce::var(fixturePads));
    juce::DynamicObject::Ptr fixture = new juce::DynamicObject();
    fixture->setProperty("Pads", juce::var(padsObject.get()));
    fixture->setProperty("Params", juce::JSON::parse(R"json({"Delay":"63%"})json"));
    check(factory.replaceWithText(juce::JSON::toString(juce::var(fixture.get()))),
          "write synthetic Kit Init fixture");
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    {
        auto target = makeProcessorForWrapper(wrapper);
        target->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        target->resetKitToInit();
        const auto& kit = target->projectState().kit;
        check(kit.pads[0].factorySampleIds[0] == expectedInit.kit.pads[0].factorySampleIds[0]
                  && kit.pads[0].factorySampleIds[1] == "synthetic-hit.flac"
                  && kit.pads[0].driveGainDb == 0.0f && kit.pads[0].damp == 0.36f
                  && std::abs(bsl::padHighPassCutoffHz(kit.pads[5].highPass) - 711.0f) < 0.01f,
              "Kit Init applies the four sampler initializer overrides in both wrappers");
        check(kit.pads[1].name == "Synthetic Init pad"
                  && kit.pads[1].factorySampleIds[0] == "synthetic-body.flac"
                  && kit.pads[1].driveGainDb == 7.0f && kit.pads[1].damp == 0.13f
                  && kit.pads[1].layerMix == 0.23f && kit.pads[1].room == 0.27f
                  && kit.pads[1].reverb == 0.31f
                  && std::abs(bsl::padHighPassCutoffHz(kit.pads[1].highPass) - 321.0f) < 0.01f
                  && target->projectState().master.distortionReturn == 0.63f,
              "Kit Init retains local kit voicing and auxiliary return instead of Main defaults");
        check(target->projectState().patterns[0].name == "Keep sequence"
                  && target->projectState().patterns[0].lanes[0].beats[0].slices[0].enabled
                  && target->projectState().ui.presetFile == "Keep main.bslpreset"
                  && target->projectState().ui.kitFile.empty()
                  && std::abs(target->parameters().getRawParameterValue("swing")->load() - 42.0f) < 1e-5f,
              "Voiced Kit Init preserves sequence, main identity and global automation");
        const auto voiced = bsl::statecodec::encode(target->projectState());
        check(target->restoreProjectHistory(false)
                  && bsl::statecodec::encode(target->projectState()) == after,
              "Voiced Kit Init undo restores the preceding kit");
        check(target->restoreProjectHistory(true)
                  && bsl::statecodec::encode(target->projectState()) == voiced,
              "Voiced Kit Init redo restores local voicing and initializer overrides");
        juce::MemoryBlock voicedSaved;
        target->getStateInformation(voicedSaved);
        auto hostRecall = makeProcessorForWrapper(wrapper);
        hostRecall->setStateInformation(voicedSaved.getData(), static_cast<int>(voicedSaved.getSize()));
        check(bsl::statecodec::encode(hostRecall->projectState()) == voiced,
              "Voiced Kit Init survives standalone and VST3 state recall");
    }
    check(factory.replaceWithText("invalid kit"), "write invalid Kit Init fixture");
    processor->resetKitToInit();
    check(bsl::statecodec::encodeKitJson(processor->projectState().kit, processor->projectState().master)
              == bsl::statecodec::encodeKitJson(expectedInit.kit, expectedInit.master),
          "Invalid local Kit Init content falls back without partially applying data");
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);
}

void testKitHistoryRestoresBypassesWithoutResettingGlobalAutomation(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto source = makeBypassTestProject(0);
    const auto bytes = bsl::statecodec::encode(source);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    auto* bypass = processor->parameters().getParameter("pad1LpfBypass");
    auto* master = processor->parameters().getParameter("masterGain");
    auto* swing = processor->parameters().getParameter("swing");
    bypass->setValueNotifyingHost(1.0f);
    master->setValueNotifyingHost(master->convertTo0to1(0.6f));
    swing->setValueNotifyingHost(swing->convertTo0to1(42.0f));
    const auto kit = output.getChildFile("neutral-history.bslkit");
    kit.replaceWithText(bsl::statecodec::encodeKitJson(source.kit, source.master));
    check(processor->loadKitFile(kit), "load kit for audible-history test");
    check(processor->parameters().getRawParameterValue("pad1LpfBypass")->load() == 0.0f,
          "kit load applies kit bypass value");
    check(std::abs(processor->parameters().getRawParameterValue("swing")->load() - 42.0f) < 1e-5f,
          "kit load retains host-automated global swing");
    check(processor->restoreProjectHistory(false), "kit load can be undone");
    check(processor->parameters().getRawParameterValue("pad1LpfBypass")->load() == 1.0f
              && std::abs(processor->parameters().getRawParameterValue("masterGain")->load() - 0.6f) < 1e-5f,
          "kit undo restores audible pre-load bypass and master values");
    check(processor->restoreProjectHistory(true), "kit load can be redone");
    check(processor->parameters().getRawParameterValue("pad1LpfBypass")->load() == 0.0f
              && std::abs(processor->parameters().getRawParameterValue("masterGain")->load() - 1.0f) < 1e-5f,
          "kit redo reapplies saved kit bypass and master values");
    check(std::abs(processor->parameters().getRawParameterValue("swing")->load() - 42.0f) < 1e-5f,
          "kit history leaves unrelated global automation intact");
}

void testSampleUndoRestoresAudibleData(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto source = makeBypassTestProject(0);
    const auto state = bsl::statecodec::encode(source);
    processor->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    processor->setRateAndBufferSizeDetails(48000, 257);
    processor->prepareToPlay(48000, 257);
    settleMainGain(*processor, 257);
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* undo = childWithId<juce::TextButton>(*editor, "toolbar.undo");
    auto* redo = childWithId<juce::TextButton>(*editor, "toolbar.redo");
    check(undo && redo, "sample undo controls exist");
    if (!(undo && redo)) return;
    const auto render = [&] {
        processor->triggerPad(0);
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> audio(2, 257);
        processor->processBlock(audio, midi);
        return std::vector<float>(audio.getReadPointer(0), audio.getReadPointer(0) + 257);
    };
    const auto original = render();
    const auto replacement = output.getChildFile("replacement.wav");
    juce::AudioBuffer<float> waveform(1, 4096);
    for (int frame = 0; frame < 4096; ++frame)
        waveform.setSample(0, frame, 0.7f * std::sin(float(frame) * 0.03f));
    juce::WavAudioFormat format;
    auto stream = replacement.createOutputStream();
    check(stream != nullptr, "create replacement sample stream");
    if (!stream) return;
    stream->setPosition(0); stream->truncate();
    auto writer = std::unique_ptr<juce::AudioFormatWriter>(
        format.createWriterFor(stream.release(), 48000, 1, 24, {}, 0));
    check(writer && writer->writeFromAudioSampleBuffer(waveform, 0, 4096), "write replacement sample");
    writer.reset();
    check(processor->loadCustomSample(0, replacement).wasOk(), "load replacement custom sample");
    const auto replaced = render();
    check(replaced != original, "replacement changes audible sample");
    undo->onClick();
    processor->publishProjectStateIfNeeded();
    check(render() == original, "sample undo restores exact audible data, not only metadata");
    redo->onClick();
    processor->publishProjectStateIfNeeded();
    check(render() == replaced, "sample redo restores exact replacement audio");
    processor->releaseResources();
}



void testSampleDropTargets(const juce::File& output)
{
    const auto source = makeBypassTestProject(0);
    juce::MemoryOutputStream wav;
    check(juce::Base64::convertFromBase64(wav, juce::String(source.kit.pads[0].customSamples[0].base64.value())),
          "decode sample-drop fixture");
    const auto file = output.getChildFile("drop-target.wav");
    check(file.replaceWithData(wav.getData(), wav.getDataSize()), "write sample-drop fixture");
    const juce::StringArray files { file.getFullPathName() };
    const auto mixedFile = output.getChildFile("drop-mixed.wav");
    check(mixedFile.replaceWithData(wav.getData(), wav.getDataSize()), "write mixed sample-drop fixture");
    const juce::StringArray mixedFiles { output.getChildFile("unsupported.txt").getFullPathName(),
                                         mixedFile.getFullPathName() };
    for (const int width : { 960, 1280 })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto& state = processor->projectState();
        state.ui.selectedPad = 3;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 720 / 1280);
        editor->setVisible(true);
        const auto drop = [&](int x, int y) { editor->filesDropped(files, x * width / 1280, y * width / 1280); };
        const auto original = bsl::statecodec::encodeKitJson(state.kit, state.master);
        for (const auto point : { juce::Point<int>{600, 30}, juce::Point<int>{200, 306},
                                  juce::Point<int>{650, 605} })
        {
            drop(point.x, point.y);
            check(bsl::statecodec::encodeKitJson(state.kit, state.master) == original && !processor->projectEditor().canUndo(),
                  "drop outside a pad or sample area leaves the kit and history unchanged");
        }
        auto* random = childWithId<juce::TextButton>(*editor, "brush.dice");
        auto* drum = childWithId<juce::TextButton>(*editor, "brush.drum");
        auto* pad = childWithId<juce::TextButton>(*editor, "pad.8");
        check(random && drum && pad, "sample-drop targets exist");
        if (!(random && drum && pad)) continue;
        random->onClick();
        drop(475, 650);
        check(bsl::statecodec::encodeKitJson(state.kit, state.master) == original, "hidden Sounds sample area does not accept drops in Randomizer");
        const auto target = pad->getBounds().getCentre();
        editor->filesDropped(files, target.x, target.y);
        check(state.kit.pads[8].customSamples[0].name == "drop-target.wav"
                  && state.kit.pads[3].customSamples[0].base64.empty() && state.ui.selectedPad == 8,
              "drop on a drum pad loads that pad while Randomizer is shown");
        check(editor->isInterestedInFileDrag(mixedFiles), "mixed drag containing supported audio is accepted");
        editor->filesDropped(mixedFiles, target.x, target.y);
        check(state.kit.pads[8].customSamples[0].name == "drop-mixed.wav",
              "pad drop loads the first supported audio file in a mixed selection");
        drum->onClick();
        state.ui.selectedPad = 3;
        const auto otherPad = state.kit.pads[8];
        drop(475, 650);
        check(state.kit.pads[3].customSamples[0].name == "drop-target.wav"
                  && state.kit.pads[8].customSamples[0].name == otherPad.customSamples[0].name
                  && state.kit.pads[8].customSamples[0].base64.value() == otherPad.customSamples[0].base64.value(),
              "drop on visible Sounds sample area loads only the selected pad");
        editor->filesDropped(mixedFiles, 475 * width / 1280, 650 * width / 1280);
        check(state.kit.pads[3].customSamples[0].name == "drop-mixed.wav"
                  && state.kit.pads[8].customSamples[0].name == otherPad.customSamples[0].name,
              "Sounds drop loads supported audio following an unsupported file");
        if (width == 1280) saveVisual(*editor, output, "sample-drop-target.png");
    }
}

void captureTutorialFactorySoundSelection(const juce::File& output)
{
    BeatScholarLinuxProcessor processor;
    BeatScholarLinuxEditor editor(processor);
    editor.setSize(1280, 720);
    for (const auto& selection : std::array<std::pair<char, const char*>, 3> {{
             { 'a', "tutorial-factory-kick.png" },
             { 's', "tutorial-factory-snare.png" },
             { 'h', "tutorial-factory-open-hat.png" }
         }})
    {
        editor.keyPressed(juce::KeyPress(selection.first, {}, selection.first));
        saveVisual(editor, output, selection.second);
    }
}

void testDocumentedKeyboardRows()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    BeatScholarLinuxEditor editor(*processor);
    const std::string rows = "asdfghjkqwertyui";
    for (std::size_t pad = 0; pad < rows.size(); ++pad)
    {
        check(editor.keyPressed(juce::KeyPress(rows[pad], {}, rows[pad])), "pad shortcut handled");
        check(processor->projectState().ui.selectedPad == pad,
              "manual keyboard row selects matching visible pad: " + juce::String(rows[pad]));
    }
    // Manual p11: pad keys prime a drum for placement and editing in Sounds.
    // Test both keyboard rows after every other persistent brush.
    for (const auto* previous : { "brush.slicer", "brush.velocity", "brush.dice" })
        for (const char key : { 'a', 'q' })
        {
            auto current = std::make_unique<BeatScholarLinuxProcessor>();
            auto& state = current->projectState();
            state.patterns[0].lanes = { bsl::LaneState::make(4) };
            auto& beat = state.patterns[0].lanes[0].beats[0];
            beat = bsl::BeatState::withSubdivision(3, 7, 0.3f);
            for (auto& slice : beat.slices) slice.enabled = false;
            const auto before = beat;
            BeatScholarLinuxEditor view(*current);
            view.setVisible(true);
            auto* oldBrush = childWithId<juce::TextButton>(view, previous);
            auto* drum = childWithId<juce::TextButton>(view, "brush.drum");
            auto* sample = childWithId<juce::TextButton>(view, "sample.oneshot");
            check(oldBrush && drum && sample, "pad-key test locates brush and module controls");
            if (!(oldBrush && drum && sample)) continue;
            oldBrush->onClick();
            view.keyPressed(juce::KeyPress(key, {}, key));
            auto* random = childWithId<juce::Slider>(view, "random.0");
            check(drum->getToggleState() && (random == nullptr || !random->isVisible()) && sample->isVisible()
                      && !state.ui.randomizerVisible,
                  "pad key selects Drum and opens Sounds after " + juce::String(previous));
            // Slice zero is the lower-left sector in the tutorial orientation.
            const auto click = visualEvent(view, {150.0f, 335.0f});
            view.mouseDown(click); view.mouseUp(click);
            auto expected = before;
            expected.slices[0].enabled = true;
            expected.slices[0].padIndex = key == 'a' ? 0 : 8;
            expected.slices[0].velocity = state.global.defaultVelocity;
            expected.slices[0].velocityAssigned = true;
            check(beat == expected, "pad key primes only the clicked slice without reslicing or randomizing");
            check(current->projectEditor().undo() && state.patterns[0].lanes[0].beats[0] == before
                      && !current->projectEditor().canUndo(),
                  "pad-key selection adds no history before the one placement edit");
        }
    // Manual p15: selecting a sound pad primes Drum just like a pad key.
    for (const auto* previous : { "brush.slicer", "brush.velocity" })
    {
        BeatScholarLinuxProcessor current;
        BeatScholarLinuxEditor view(current);
        auto* oldBrush = childWithId<juce::TextButton>(view, previous);
        auto* pad = childWithId<juce::TextButton>(view, "pad.8");
        auto* drum = childWithId<juce::TextButton>(view, "brush.drum");
        check(oldBrush && pad && drum, "locate sound pad priming controls");
        if (!(oldBrush && pad && drum)) continue;
        oldBrush->onClick();
        pad->onClick();
        check(current.projectState().ui.selectedPad == 8 && drum->getToggleState(),
              "clicking a sound pad primes Drum after " + juce::String(previous));
        pad->onClick();
        view.keyPressed(juce::KeyPress(juce::KeyPress::tabKey));
        check(oldBrush->getToggleState(), "repeated sound pad clicks retain the previous brush for Tab");
        check(!current.projectEditor().canUndo(), "sound pad selection adds no edit history");
    }
    for (const char held : { '3', '/', '\0' })
    {
        auto current = std::make_unique<BeatScholarLinuxProcessor>();
        BeatScholarLinuxEditor view(*current);
        view.setVisible(true);
        auto* oldBrush = childWithId<juce::TextButton>(view, "brush.dice");
        check(oldBrush != nullptr, "pad-key held-shortcut test locates previous brush");
        if (oldBrush == nullptr) continue;
        oldBrush->onClick();
        if (held == 0) view.modifierKeysChanged(juce::ModifierKeys::altModifier);
        else view.keyPressed(juce::KeyPress(held, {}, held));
        view.keyPressed(juce::KeyPress('a', {}, 'a'));
        const auto* active = childWithId<juce::TextButton>(view,
            held == '/' ? "brush.dice" : held == '3' ? "brush.slicer" : "brush.velocity");
        check(active && active->getToggleState() && current->projectState().ui.selectedPad == 0,
              "pad key preserves the currently held momentary editing tool");
        if (held == 0) view.modifierKeysChanged({});
        else view.keyStateChanged(false);
        const auto* drum = childWithId<juce::TextButton>(view, "brush.drum");
        const auto* sample = childWithId<juce::TextButton>(view, "sample.oneshot");
        check(drum && drum->getToggleState() && sample && sample->isVisible()
                  && !current->projectState().ui.randomizerVisible,
              "releasing held shortcut after a pad key restores Drum and Sounds");
        check(!current->projectEditor().canUndo(), "tool and pad selection add no edit history");
    }

}

void testTutorialPatternAddTile(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    check(processor->projectEditor().addBar(0, bsl::BarState::make(4, 4)),
          "create both selected and inactive Bars cards for the reference fixture");
    BeatScholarLinuxEditor editor(*processor);
    editor.setVisible(true);
    auto* toggle = childWithId<juce::TextButton>(editor, "arrangement.toggle");
    auto* add = childWithId<juce::TextButton>(editor, "arrangement.add");
    check(toggle && add, "locate arrangement view and add controls");
    if (!(toggle && add)) return;
    const auto click = [&](juce::TextButton* button) {
        const auto event = visualEvent(editor, button->getBounds().getCentre().toFloat())
                               .getEventRelativeTo(button);
        static_cast<juce::Component*>(button)->mouseDown(event);
        static_cast<juce::Component*>(button)->mouseUp(event);
    };
    for (const int width : { 960, 1280, 1920 })
    {
        editor.setSize(width, width * 720 / 1280);
        const float scale = float(width) / 1280.0f;
        check(!state.ui.patternMode && toggle->getButtonText() == "Bars",
              "bar view names its visible contents as in the Windows reference");
        check(std::abs(toggle->getY() - 72 * scale) <= 1
                  && std::abs(toggle->getHeight() - 18 * scale) <= 1,
              "Bars/Patterns switch matches reference vertical bounds");
        check(editor.getComponentAt(toggle->getBounds().getCentre()) == toggle,
              "moved Bars/Patterns switch owns its click target");
        const auto barsAddY = add->getY();
        const auto barCount = state.patterns[state.activePattern].bars.size();
        check(std::abs(barsAddY - (123 + 83 * barCount) * scale) <= 2,
              "short Bars list places plus immediately after reference-spaced cards");
        check(std::abs(add->getX() - 1164 * scale) <= 1
                  && std::abs(add->getWidth() - 97 * scale) <= 1
                  && std::abs(add->getHeight() - 64 * scale) <= 1,
              "short Bars plus matches reference alignment and height");
        if (width == 960)
        {
            const auto image = editor.createComponentSnapshot(editor.getLocalBounds());
            check(image.getPixelAt(910, 93) == juce::Colour(35, 35, 87),
                  "Bars card edge matches original fill without a selection frame");
            check(image.getPixelAt(910, 155) == juce::Colour(35, 35, 87),
                  "both occupied Bars cards use the measured original fill");
            check(image.getPixelAt(910, 90) == juce::Colour(20, 20, 47),
                  "Bars rail background matches original capture");
            check(image.getPixelAt(953, 194) == juce::Colour(20, 20, 47)
                      && image.getPixelAt(910, 380) == juce::Colour(20, 20, 47),
                  "Bars rail has no candidate-only outer frame");
            const auto selectSecondBar = visualEvent(editor, { 910, 180 });
            editor.mouseDown(selectSecondBar); editor.mouseUp(selectSecondBar);
            const auto selectedSecond = editor.createComponentSnapshot(editor.getLocalBounds());
            check(state.ui.selectedBar == 1
                      && selectedSecond.getPixelAt(910, 93) == juce::Colour(35, 35, 87)
                      && selectedSecond.getPixelAt(910, 155) == juce::Colour(35, 35, 87),
                  "selecting a Bars card preserves the original uniform card fill");
            const auto selectFirstBar = visualEvent(editor, { 910, 118 });
            editor.mouseDown(selectFirstBar); editor.mouseUp(selectFirstBar);
        }
        saveVisual(editor, output, ("bars-add-short-" + std::to_string(width) + ".png").c_str());
        check(editor.getComponentAt(add->getBounds().getCentre()) == add,
              "Bars plus tile owns its moved click target");
        click(toggle);
        check(state.ui.patternMode && toggle->getButtonText() == "Patterns"
                  && add->getY() < 250 * scale,
              "view switch immediately places plus below the single pattern");
        check(std::abs(add->getY() - 205 * scale) <= 1
                  && std::abs(add->getHeight() - 64 * scale) <= 1,
              "single-pattern add tile matches captured original position and height");
        check(editor.getComponentAt(add->getBounds().getCentre()) == add,
              "moved plus tile owns its visible click target");
        saveVisual(editor, output, ("pattern-add-one-" + std::to_string(width) + ".png").c_str());
        click(toggle);
        check(!state.ui.patternMode && add->getY() == barsAddY,
              "returning to Bars restores plus immediately after its cards");
    }
    editor.setSize(1280, 720);
    click(toggle);
    const auto firstY = add->getY();
    click(add);
    check(state.patterns.size() == 2 && add->getY() > firstY
              && add->getY() < 350,
          "visible plus adds a pattern and follows the new final card");
    for (const int width : { 960, 1280, 1920 })
    {
        editor.setSize(width, width * 720 / 1280);
        const float scale = float(width) / 1280.0f;
        check(std::abs(add->getY() - 287 * scale) <= 2
                  && std::abs(add->getHeight() - 64 * scale) <= 1,
              "two-pattern add tile matches captured original position and height");
        const auto clickCard = [&](float y) {
            const auto event = visualEvent(editor, juce::Point<float>(1210, y) * scale);
            editor.mouseDown(event); editor.mouseUp(event);
        };
        clickCard(275);
        check(state.activePattern == 1, "second card lower edge selects second pattern");
        clickCard(200);
        check(state.activePattern == 1, "blank card gap does not select the preceding pattern");
        clickCard(193);
        check(state.activePattern == 0, "first card lower edge selects first pattern");
        clickCard(275);
        saveVisual(editor, output, ("pattern-add-two-" + std::to_string(width) + ".png").c_str());
    }
    // Match the retained Samples & Sounds frame for direct typography inspection.
    const auto beforeTypographyCapture = state;
    state.patterns[0].name = "Beat";
    state.patterns[1].name = "Fill";
    state.patterns[0].triggerNote = 60;
    state.patterns[1].triggerNote = 61;
    state.ui.midiFlats = true;
    state.activePattern = 0;
    for (const int width : { 960, 1280, 1920 })
    {
        editor.setSize(width, width * 720 / 1280);
        saveVisual(editor, output, ("tutorial-pattern-text-" + std::to_string(width) + ".png").c_str());
    }
    state = beforeTypographyCapture;
    editor.setSize(1280, 720);
    childWithId<juce::TextButton>(editor, "toolbar.undo")->onClick();
    check(state.patterns.size() == 1 && add->getY() == firstY,
          "undo restores both the pattern list and plus position");
    for (int i = 1; i < 12; ++i)
    {
        click(add);
        if (state.patterns.size() == 3)
            check(add->getY() == 369 && add->getHeight() == 64,
                  "third pattern and add tile fit before compact overflow layout");
    }
    check(state.patterns.size() == 12 && add->getY() == 456,
          "overflow keeps plus accessible below the clipped cards");
    juce::MouseWheelDetails wheel {}; wheel.deltaY = -100.0f;
    editor.mouseWheelMove(visualEvent(editor, {1205, 300}), wheel);
    click(add);
    check(state.patterns.size() == 13 && add->getY() == 456,
          "scrolled list still adds through the fixed overflow tile");
}

void testArrangementOverflowAndContextActions(const juce::File& output)
{
    for (const bool patterns : { false, true })
        for (const int width : { 960, 1280, 1920 })
        {
            auto processor = std::make_unique<BeatScholarLinuxProcessor>();
            auto& state = processor->projectState();
            state.ui.patternMode = patterns;
            if (patterns)
            {
                while (state.patterns.size() < 12) processor->projectEditor().addPattern();
                state.activePattern = 0;
            }
            else
                while (state.patterns[0].bars.size() < 12)
                    processor->projectEditor().addBar(0, bsl::BarState::make(4, 4));
            BeatScholarLinuxEditor editor(*processor);
            editor.setSize(width, width * 720 / 1280);
            const float scale = float(width) / 1280.0f;
            const auto count = [&] { return patterns ? state.patterns.size() : state.patterns[0].bars.size(); };
            // The reference glyph extends beyond the former 18px square hit target.
            editor.mouseDown(visualEvent(editor, juce::Point<float>(1185, 125) * scale));
            check(count() == 13, "wide arrangement add glyph responds in Bars and Patterns at every size");
            childWithId<juce::TextButton>(editor, "toolbar.undo")->onClick();
            check(count() == 12, "undo restores the list after the arrangement glyph click");
            editor.mouseDown(visualEvent(editor, juce::Point<float>(1252, 120) * scale,
                                        juce::ModifierKeys::rightButtonModifier));
            check(count() == 12, "right click over arrangement delete opens menu without deletion");
            juce::PopupMenu::dismissAllActiveMenus();
            if (count() != 12) continue; // Keep the remaining checks independent of destructive RED behavior.
            juce::MouseWheelDetails wheel {};
            wheel.deltaY = -100.0f;
            editor.mouseWheelMove(visualEvent(editor, juce::Point<float>(1205, 300) * scale), wheel);
            editor.mouseDown(visualEvent(editor, juce::Point<float>(1205, 423) * scale));
            check((patterns ? state.activePattern : state.ui.selectedBar) == 11,
                  "last arrangement item remains reachable at every editor size");
            const auto name = std::string(patterns ? "patterns-" : "bars-") + std::to_string(width) + ".png";
            saveVisual(editor, output, name.c_str());
            editor.mouseDown(visualEvent(editor, juce::Point<float>(1170, 436) * scale));
            check(count() == 13, "scrolled duplicate glyph edits the visible final item");
        }
}

void testOriginalZoomGeometry(const juce::File& output)
{
    // Offline original 1.6.2 captures 15..23 in zoom-vm-original-20261126:
    // 4/8 + 4/4, eight lanes, client 1280x720. Assert rendered dimensions,
    // not private zoom values, so these checks catch paint/input divergence.
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        auto& state = processor->projectState();
        state = bsl::ProjectState::makeMainInit();
        auto& pattern = state.patterns[0];
        pattern.bars = { bsl::BarState::make(4, 8), bsl::BarState::make(4, 4) };
        pattern.lanes.assign(8, bsl::LaneState::make(8));
        for (auto& lane : pattern.lanes)
            for (auto& beat : lane.beats)
                beat = bsl::BeatState::withSubdivision(1, 0, 1.0f);
        BeatScholarLinuxEditor editor(*processor);
        editor.setSize(1280, 720);
        const auto before = bsl::statecodec::encode(state);
        const auto folder = output.getChildFile(wrapper == juce::AudioProcessor::wrapperType_VST3
                                                   ? "vst3" : "standalone");
        folder.createDirectory();
        const auto click = [&](float x, float y) {
            const auto event = visualEvent(editor, { x, y });
            editor.mouseDown(event); editor.mouseUp(event);
        };
        const auto capture = [&](const char* name) {
            saveVisual(editor, folder, name);
            return editor.createComponentSnapshot(editor.getLocalBounds());
        };
        const auto checkThumb = [&](const juce::Image& image, int axis, int expected) {
            int length = 0;
            const auto colour = axis == 1 ? juce::Colour(50, 50, 100) : juce::Colour(146, 146, 189);
            for (int coordinate = axis == 1 ? 12 : 72; coordinate < (axis == 1 ? 970 : 338); ++coordinate)
                if ((axis == 1 ? image.getPixelAt(coordinate, 512)
                               : image.getPixelAt(1148, coordinate)) == colour)
                    ++length;
            check(std::abs(length - expected) <= 2,
                  "original proportional thumb axis=" + juce::String(axis)
                      + " expected=" + juce::String(expected) + " actual=" + juce::String(length));
        };
        const auto checkCircle = [&](const juce::Image& image, int x, float centreY, float radius) {
            int first = image.getHeight(), last = -1;
            const auto fill = juce::Colour(0xffbe3063);
            for (int y = static_cast<int>(centreY - radius - 5);
                 y <= static_cast<int>(centreY + radius + 5); ++y)
                if (similar(image.getPixelAt(x, y), fill)) { first = std::min(first, y); last = y; }
            check(last >= first && std::abs((first + last) * 0.5f - centreY) <= 1.0f
                      && std::abs((last - first + 1) * 0.5f - radius) <= 2.0f,
                  "original circle centre/radius y=" + juce::String(centreY)
                      + " r=" + juce::String(radius) + " observed="
                      + juce::String(first) + ".." + juce::String(last));
        };
        auto image = capture("fit.png");
        checkThumb(image, 1, 958);
        for (const float y : { 138.0f, 185.5f, 233.0f, 280.5f, 328.0f, 375.5f, 423.0f, 470.5f })
            checkCircle(image, 512, y, 18.0f);
        click(1149, 353);
        image = capture("vertical-plus.png");
        checkThumb(image, 2, 205); // 266 / 1.30
        checkCircle(image, 512, 145.5f, 23.4f);
        checkCircle(image, 512, 454.25f, 23.4f);
        click(1149, 353);
        image = capture("vertical-plus2.png");
        checkThumb(image, 2, 166); // 266 / 1.60
        checkCircle(image, 512, 153.0f, 28.8f);
        click(1149, 487);
        checkThumb(editor.createComponentSnapshot(editor.getLocalBounds()), 2, 205);
        for (int i = 0; i < 25; ++i) click(1149, 353);
        image = capture("vertical-max.png");
        checkThumb(image, 2, 38); // 266 / 7
        checkCircle(image, 512, 288.0f, 71.1f); // quarter beat
        checkCircle(image, 111, 288.0f, 35.6f); // half-quarter beat
        check(!similar(image.getPixelAt(80, 125), juce::Colour(0xff14142f))
                  && similar(image.getPixelAt(80, 137), juce::Colour(0xff14142f)),
              "max-zoom top gutter scales to about 17px instead of a fixed 5px");
        for (int i = 0; i < 25; ++i) click(1149, 487);
        click(1149, 512);
        checkThumb(capture("horizontal-plus.png"), 1, 661); // 958 / 1.45
        click(1149, 512);
        checkThumb(capture("horizontal-plus2.png"), 1, 504); // 958 / 1.90
        for (int i = 0; i < 25; ++i) click(1149, 512);
        checkThumb(capture("horizontal-max.png"), 1, 96); // 958 / 10
        for (int i = 0; i < 25; ++i) click(994, 512);
        checkThumb(editor.createComponentSnapshot(editor.getLocalBounds()), 1, 958);
        click(1149, 512);
        editor.mouseDown(visualEvent(editor, { 100, 512 }));
        editor.mouseDrag(visualEvent(editor, { 249, 512 }));
        editor.mouseUp(visualEvent(editor, { 249, 512 }));
        click(1149, 512);
        image = capture("horizontal-middle-zoom.png");
        int thumbStart = 12;
        while (thumbStart < 970 && image.getPixelAt(thumbStart, 512) != juce::Colour(50, 50, 100))
            ++thumbStart;
        check(std::abs(thumbStart - 240) <= 3,
              "zoom retains the scrollbar fraction when the view is partially scrolled");
        check(bsl::statecodec::encode(state) == before && !processor->projectEditor().canUndo(),
              "original zoom range and clamp checks leave project and Undo untouched");
    }
}

void captureFactoryGlyphReference(const juce::File& output)
{
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
        for (const int width : { 960, 1280 })
            for (int pad = 0; pad < 16; ++pad)
            {
                auto processor = makeProcessorForWrapper(wrapper);
                processor->projectState() = bsl::ProjectState::makeMainInit();
                processor->projectState().ui.selectedPad = pad;
                BeatScholarLinuxEditor editor(*processor);
                editor.setSize(width, width * 720 / 1280);
                auto* button = childWithId<juce::TextButton>(editor, "pad." + juce::String(pad));
                check(button != nullptr && button->getToggleState(),
                      "factory glyph capture selects its requested pad");
                auto* attack = childWithId<juce::Slider>(editor, "sound.0");
                check(attack != nullptr, "reference Attack dial exists");
                if (attack != nullptr)
                {
                    const auto angles = attack->getRotaryParameters();
                    check(std::abs(angles.startAngleRadians - juce::MathConstants<float>::pi * 4.0f / 3.0f) < 0.001f
                          && std::abs(angles.endAngleRadians - juce::MathConstants<float>::pi * 8.0f / 3.0f) < 0.001f,
                          "reference dial endpoints use the original 240 degree sweep");
                }
                const auto name = juce::String(wrapper == juce::AudioProcessor::wrapperType_Standalone
                                                   ? "standalone-" : "vst3-")
                                + juce::String(width) + "-pad-"
                                + juce::String(pad).paddedLeft('0', 2) + ".png";
                saveVisual(editor, output, name.toRawUTF8());
                if (pad == 0)
                {
                    auto* mono = childWithId<juce::TextButton>(editor, "sample.mono");
                    check(mono != nullptr, "MONO reference control exists");
                    if (mono != nullptr)
                        for (const bool active : { false, true })
                        {
                            mono->setToggleState(active, juce::dontSendNotification);
                            const auto toggleName = name.dropLastCharacters(4)
                                + (active ? "-mono-on.png" : "-mono-off.png");
                            saveVisual(editor, output, toggleName.toRawUTF8());
                        }
                }
            }
}

void captureDarkThemeReference(const juce::File& output, bool patterns = true)
{
    // Paired original Init captures: three empty lanes and either sidebar;
    // switching only the theme exposes theme-specific action glyphs.
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
        for (const int width : { 960, 1280 })
            for (const bool dark : { true, false })
            {
                auto processor = makeProcessorForWrapper(wrapper);
                processor->projectState() = bsl::ProjectState::makeMainInit();
                processor->projectState().ui.darkMode = dark;
                processor->projectState().ui.patternMode = patterns;
                BeatScholarLinuxEditor editor(*processor);
                editor.setSize(width, width * 720 / 1280);
                const auto name = juce::String(wrapper == juce::AudioProcessor::wrapperType_Standalone
                                                   ? "standalone-" : "vst3-")
                                + juce::String(width) + (patterns ? "" : "-bars")
                                + (dark ? "-dark.png" : "-light.png");
                saveVisual(editor, output, name.toRawUTF8());
            }
}

void testFactoryLayerPanel()
{
    // Original 1.6.2 sample-glyph-all-reference captures: only Kick/Snare
    // show two selectors and a blend fader. Other factory pads put One Shot
    // at y=683 (1280) / 512 (960), below the glyph.
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
        for (const int width : { 960, 1280 })
        {
            auto processor = makeProcessorForWrapper(wrapper);
            processor->projectState() = bsl::ProjectState::makeMainInit();
            BeatScholarLinuxEditor editor(*processor);
            editor.setSize(width, width * 720 / 1280);
            editor.setVisible(true);
            const float scale = float(width) / 1280.0f;
            // Return to Kick after all single-layer pads to catch stale visibility.
            for (int selection = 0; selection <= 16; ++selection)
            {
                const int pad = selection % 16;
                auto* button = childWithId<juce::TextButton>(editor, "pad." + juce::String(pad));
                check(button != nullptr, "factory pad selection exists");
                if (button == nullptr) continue;
                button->onClick();
                check(processor->projectState().ui.selectedPad == std::size_t(pad),
                      "factory panel follows pad selection");
                int visibleLayers = 0;
                for (auto* child : editor.getChildren())
                    visibleLayers += child->isVisible() && child->getComponentID() == "sample.layer";
                check(visibleLayers == (pad <= 1 ? 2 : 1), "factory layer count matches original");
                auto* mix = childWithId<juce::Slider>(editor, "sound.4");
                check(mix != nullptr && mix->isVisible() == (pad <= 1),
                      "only two-layer factory pads show the blend fader");
                auto* oneShot = childWithId<juce::TextButton>(editor, "sample.oneshot");
                check(oneShot != nullptr, "factory panel exposes One Shot");
                if (oneShot == nullptr) continue;
                check(std::abs(oneShot->getBounds().getCentreY() / scale - (pad <= 1 ? 663.0f : 683.0f)) <= 1.5f,
                      "factory One Shot position matches original layer layout");
                check(editor.getComponentAt(oneShot->getBounds().getCentre()) == oneShot,
                      "relocated One Shot remains reachable");
                const bool before = processor->projectState().kit.pads[pad].oneShot;
                const auto event = visualEvent(editor, oneShot->getBounds().getCentre().toFloat())
                                       .getEventRelativeTo(oneShot);
                static_cast<juce::Component*>(oneShot)->mouseDown(event);
                static_cast<juce::Component*>(oneShot)->mouseUp(event);
                check(processor->projectState().kit.pads[pad].oneShot != before,
                      "One Shot click changes the selected pad after switching layer layouts");
            }
        }
}

void testOriginalLowerPanelFrames(const juce::File& output)
{
    // Original 1.6.2 captures 18-horizontal-min and 23-resize-border in
    // zoom-rail-original-20261126. Pixel positions below are in the client area.
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
        for (const int width : { 960, 1280 })
        {
            auto processor = makeProcessorForWrapper(wrapper);
            processor->projectState() = bsl::ProjectState::makeMainInit();
            processor->projectState().master.gain = 1.0f; // Controlled 0.00 dB reference.
            BeatScholarLinuxEditor editor(*processor);
            editor.setSize(width, width * 720 / 1280);
            const float scale = float(width) / 1280.0f;
            auto* masterGain = childWithId<juce::Slider>(editor, "master.4");
            check(masterGain != nullptr && std::abs(masterGain->getValue() - 1.0) < 1.0e-6,
                  "lower-panel reference captures Master at 0.00 dB");
            for (int row = 0; row < 2; ++row)
                for (int column = 0; column < 8; ++column)
                {
                    const int index = row * 8 + column;
                    auto* pad = childWithId<juce::TextButton>(editor, "pad." + juce::String(index));
                    check(pad != nullptr, "original kit pad exists");
                    if (pad == nullptr)
                        continue;
                    check(std::abs(pad->getY() / scale - (row == 0 ? 644.0f : 566.0f)) <= 1.0f
                              && std::abs(pad->getHeight() / scale - 58.0f) <= 1.0f,
                          "kit pad rows match original vertical bounds");
                    if (column < 7)
                    {
                        auto* next = childWithId<juce::TextButton>(editor, "pad." + juce::String(index + 1));
                        check(next != nullptr && pad->getRight() == next->getX(),
                              "original kit pad frames meet without background gaps");
                    }
                }
            // Measured original centres: Dist belongs on the same lower row
            // as Damp/Fine, while Level shares the top label baseline.
            auto* dist = childWithId<juce::Slider>(editor, "effect.8");
            check(dist != nullptr && std::abs(dist->getBounds().getCentreY() / scale - 688.0f) <= 1.0f,
                  "Dist ring aligns with the original lower row at width " + juce::String(width));
            for (const auto& expected : std::array<std::pair<const char*, float>, 3> {{
                     { "HPF", 722.0f }, { "Cutoff", 779.0f }, { "Level", 1023.0f }
                 }})
            {
                bool aligned = false;
                for (auto* child : editor.getChildren())
                    if (auto* label = dynamic_cast<juce::Label*>(child);
                        label != nullptr && label->isVisible() && label->getText() == expected.first
                        && label->getX() / scale < 1056.0f)
                        aligned = std::abs(label->getBounds().getCentreX() / scale - expected.second) <= 1.5f
                                  && std::abs(label->getBounds().getCentreY() / scale - 580.0f) <= 1.0f;
                check(aligned, juce::String(expected.first) + " label aligns with its original axis and row");
            }
            const auto image = editor.createComponentSnapshot(editor.getLocalBounds());
            const auto pixel = [&](int x, int y) {
                return image.getPixelAt(juce::roundToInt(x * scale), juce::roundToInt(y * scale));
            };
            // Original 1.6.2 Master text bounds at 1280 and 960. This header
            // has its own font proportions; other labels are already aligned.
            {
                int left = width, top = image.getHeight(), right = -1, bottom = -1;
                for (int y = juce::roundToInt(530 * scale); y < juce::roundToInt(551 * scale); ++y)
                    for (int x = juce::roundToInt(1130 * scale); x < juce::roundToInt(1210 * scale); ++x)
                    {
                        const auto c = image.getPixelAt(x, y);
                        if (std::min({ c.getRed(), c.getGreen(), c.getBlue() }) > 100)
                        {
                            left = std::min(left, x); right = std::max(right, x);
                            top = std::min(top, y); bottom = std::max(bottom, y);
                        }
                    }
                const std::array<int, 4> expected = width == 1280
                    ? std::array<int, 4> { 1146, 536, 1196, 546 }
                    : std::array<int, 4> { 859, 402, 896, 409 };
                check(std::abs(left - expected[0]) <= 1 && std::abs(top - expected[1]) <= 1
                          && std::abs(right - expected[2]) <= 1 && std::abs(bottom - expected[3]) <= 1,
                      "Master header matches original text bounds at width " + juce::String(width)
                          + " actual=" + juce::String(left) + "," + juce::String(top)
                          + ".." + juce::String(right) + "," + juce::String(bottom));
            }
            // Bright shell pixels in original captures 18/23. The ROIs exclude
            // upper marks and pad frames; one pixel allows raster scaling.
            for (const auto& bounds : std::array<std::array<int, 6>, 2> {{{
                     60, 101, 66, 678, 92, 687 }, { 110, 151, 117, 677, 142, 687 }}})
            {
                int left = width, top = image.getHeight(), right = -1, bottom = -1;
                for (int y = juce::roundToInt(677 * scale); y < juce::roundToInt(693 * scale); ++y)
                    for (int x = juce::roundToInt(bounds[0] * scale); x < juce::roundToInt(bounds[1] * scale); ++x)
                    {
                        const auto colour = image.getPixelAt(x, y);
                        if (std::min({ colour.getRed(), colour.getGreen(), colour.getBlue() }) > 100)
                        {
                            left = std::min(left, x); right = std::max(right, x);
                            top = std::min(top, y); bottom = std::max(bottom, y);
                        }
                    }
                check(std::abs(left - juce::roundToInt(bounds[2] * scale)) <= 1
                          && std::abs(top - juce::roundToInt(bounds[3] * scale)) <= 1
                          && std::abs(right - juce::roundToInt(bounds[4] * scale)) <= 1
                          && std::abs(bottom - juce::roundToInt(bounds[5] * scale)) <= 1,
                      "Snare kit shell matches original bounds at width " + juce::String(width)
                          + " actual=" + juce::String(left) + "," + juce::String(top)
                          + ".." + juce::String(right) + "," + juce::String(bottom));
            }
            // Original 1.6.2 small-kit silhouettes, measured independently at
            // both widths. Two pixels allow thin strokes to cross the cutoff
            // differently when downsampled; the old oversized glyphs fail.
            for (const auto& expected : std::array<std::array<int, 9>, 7> {{{
                     3, 166, 664, 192, 688, 125, 498, 144, 516 },
                     { 9, 65, 588, 96, 610, 49, 441, 72, 457 },
                     { 10, 114, 588, 145, 610, 86, 441, 109, 457 },
                     { 11, 163, 588, 194, 610, 122, 441, 146, 457 },
                     { 12, 216, 585, 241, 611, 162, 439, 180, 458 },
                     { 13, 267, 589, 289, 609, 200, 441, 217, 457 },
                     { 15, 364, 589, 389, 609, 273, 442, 291, 456 }}})
            {
                auto* pad = childWithId<juce::TextButton>(editor, "pad." + juce::String(expected[0]));
                if (pad == nullptr)
                    continue; // Pad existence is checked above.
                const auto region = pad->getBounds()
                    .withTrimmedTop(juce::roundToInt(10 * scale))
                    .withTrimmedBottom(juce::roundToInt(6 * scale))
                    .reduced(juce::roundToInt(4 * scale), 0);
                int left = width, top = image.getHeight(), right = -1, bottom = -1;
                for (int y = region.getY(); y < region.getBottom(); ++y)
                    for (int x = region.getX(); x < region.getRight(); ++x)
                    {
                        const auto c = image.getPixelAt(x, y);
                        if (std::min({ c.getRed(), c.getGreen(), c.getBlue() }) > 45
                            && std::abs(int(c.getRed()) - int(c.getGreen())) <= 8)
                        {
                            left = std::min(left, x); right = std::max(right, x);
                            top = std::min(top, y); bottom = std::max(bottom, y);
                        }
                    }
                const int offset = width == 1280 ? 1 : 5;
                check(std::abs(left - expected[offset]) <= 2
                          && std::abs(top - expected[offset + 1]) <= 2
                          && std::abs(right - expected[offset + 2]) <= 2
                          && std::abs(bottom - expected[offset + 3]) <= 2,
                      "Kit glyph " + juce::String(expected[0]) + " matches original bounds at width "
                          + juce::String(width) + " actual=" + juce::String(left) + "," + juce::String(top)
                          + ".." + juce::String(right) + "," + juce::String(bottom));
            }
            // The top-row cymbal falls to the right in both original captures.
            // Exclude its central bell and stand when measuring the disc slope.
            const auto discMeanY = [&](int x0, int x1) {
                double sum = 0.0;
                int count = 0;
                for (int y = juce::roundToInt(583 * scale); y < juce::roundToInt(601 * scale); ++y)
                    for (int x = juce::roundToInt(x0 * scale); x < juce::roundToInt(x1 * scale); ++x)
                    {
                        const auto c = image.getPixelAt(x, y);
                        if (std::min({ c.getRed(), c.getGreen(), c.getBlue() }) > 100)
                        {
                            sum += y;
                            ++count;
                        }
                    }
                return count == 0 ? -1.0 : sum / count;
            };
            const double leftDiscY = discMeanY(17, 25), rightDiscY = discMeanY(37, 45);
            check(leftDiscY >= 0 && rightDiscY > leftDiscY + scale,
                  "top-row cymbal slopes down to the right like the original");
            // Original stand peaks are 71/109 at 1280/960 (thin-line raster
            // coverage differs). A full-bright stand is a distinct regression.
            int closedHatStandPeak = 0;
            for (int y = juce::roundToInt(679 * scale); y < juce::roundToInt(685 * scale); ++y)
                for (int x = juce::roundToInt(227 * scale); x < juce::roundToInt(231 * scale); ++x)
                    closedHatStandPeak = std::max(closedHatStandPeak, int(image.getPixelAt(x, y).getRed()));
            check(closedHatStandPeak >= 45 && closedHatStandPeak <= 125,
                  "closed-hat stand remains visible and fainter than its disc");
            // Filled cymbal pixels reveal the original glyph tint without
            // thin-stroke antialiasing; both captures use this lavender colour.
            int brightest = 0;
            juce::Colour glyphPeak;
            for (int y = juce::roundToInt(667 * scale); y < juce::roundToInt(685 * scale); ++y)
                for (int x = juce::roundToInt(213 * scale); x < juce::roundToInt(244 * scale); ++x)
                    if (const auto colour = image.getPixelAt(x, y); colour.getRed() > brightest)
                    {
                        brightest = colour.getRed();
                        glyphPeak = colour;
                    }
            check(glyphPeak == juce::Colour(0xffd7dbf6),
                  "kit glyph tint matches original at width " + juce::String(width));
            // Neutral kit pad interiors have their own shading, darker in the
            // centre and lighter at the edges (original captures 18 and 23).
            // Keep probes clear of glyph antialiasing at both window sizes.
            for (const auto& expected : std::array<std::array<int, 4>, 4> {{
                     { 12, 580, 28, 63 }, { 16, 606, 28, 60 },
                     { 25, 579, 27, 59 }, { 50, 610, 29, 63 }
                 }})
            {
                const auto actual = pixel(expected[0], expected[1]);
                check(std::abs(actual.getRed() - expected[2]) <= 2
                          && std::abs(actual.getGreen() - expected[2]) <= 2
                          && std::abs(actual.getBlue() - expected[3]) <= 2,
                      "kit pad shading matches original at " + juce::String(expected[0])
                          + "," + juce::String(expected[1]) + " width=" + juce::String(width)
                          + " actual=" + actual.toDisplayString(false));
            }
            for (const int x : { 12, 16 })
            {
                const auto neutral = pixel(x, 580), selected = pixel(x, 658);
                check(std::abs(neutral.getRed() - selected.getRed()) <= 2
                          && std::abs(neutral.getGreen() - selected.getGreen()) <= 2
                          && std::abs(neutral.getBlue() - selected.getBlue()) <= 2,
                      "selected idle pad retains neutral body shading at width " + juce::String(width));
            }
            // Original silent captures show stereo rails only under Master,
            // with background to the right of Level (no separate pad meter).
            for (const int x : { 1232, 1244 })
                check(pixel(x, 675) == juce::Colour(0xff282856),
                      "Master rails occupy the measured original axes at width " + juce::String(width));
            check(std::abs(pixel(1034, 675).getBlue() - pixel(1039, 675).getBlue()) <= 3,
                  "Level has no additional meter beside its original single rail");
            for (const int x : { 100, 1000, 1100 })
                check(pixel(x, 526) == juce::Colour(35, 35, 87)
                          && pixel(x, 552) == juce::Colour(35, 35, 87),
                      "lower module header position and colour match original at width " + juce::String(width));
            check(pixel(1000, 523) == juce::Colour(20, 20, 40),
                  "scroll gutter extends to the original lower-header boundary");
            for (const int x : { 406, 1060 })
                check(pixel(x, 540) == juce::Colour(20, 20, 47)
                          && pixel(x, 709) == juce::Colour(20, 20, 47),
                      "lower modules have separate canvas-coloured gaps");
            if (width == 1280)
            {
                check(pixel(401, 530) == juce::Colour(35, 35, 87)
                          && pixel(410, 530) == juce::Colour(35, 35, 87)
                          && pixel(1056, 530) == juce::Colour(35, 35, 87)
                          && pixel(1064, 530) == juce::Colour(35, 35, 87),
                      "lower module horizontal edges match the original");
                check(pixel(1000, 554) == juce::Colour(35, 35, 87)
                          && pixel(1000, 555) != juce::Colour(35, 35, 87),
                      "original lower header is 30 pixels tall");
            }
            // Unobstructed body pixels measured in both original captures.
            // Allow three channel levels for the fitted gradient and raster rounding.
            struct BodyPixel { int x, y, red, blue; };
            for (const auto& expected : std::array<BodyPixel, 9> {{
                     { 80, 636, 32, 70 }, { 170, 636, 41, 82 }, { 350, 636, 25, 62 },
                     { 630, 636, 33, 71 }, { 700, 636, 36, 74 }, { 880, 636, 42, 83 },
                     { 1080, 636, 32, 70 }, { 1140, 636, 25, 62 }, { 1200, 636, 21, 55 }
                 }})
            {
                const auto actual = pixel(expected.x, expected.y);
                check(std::abs(actual.getRed() - expected.red) <= 3
                          && std::abs(actual.getGreen() - expected.red) <= 3
                          && std::abs(actual.getBlue() - expected.blue) <= 3,
                      "lower body shading matches original at " + juce::String(expected.x)
                          + "," + juce::String(expected.y) + " width=" + juce::String(width)
                          + " actual=" + actual.toDisplayString(false));
            }
            for (const auto& gap : std::array<std::array<int, 2>, 5> {{{563, 573}, {625, 634},
                     {687, 696}, {861, 870}, {983, 991}}})
            {
                const auto middle = pixel((gap[0] + gap[1]) / 2, 634);
                for (const int edge : gap)
                {
                    int brightest = 0;
                    const int x = juce::roundToInt(edge * scale);
                    const int y = juce::roundToInt(634 * scale);
                    for (int offset = -1; offset <= 1; ++offset)
                        brightest = std::max(brightest, int(image.getPixelAt(x + offset, y).getBlue()));
                    check(brightest >= middle.getBlue() + 10,
                          "paired lower frame edge at " + juce::String(edge)
                              + " leaves its measured gap at width " + juce::String(width));
                }
            }
            const auto folder = output.getChildFile(
                juce::String(wrapper == juce::AudioProcessor::wrapperType_VST3 ? "vst3-" : "standalone-")
                + juce::String(width));
            folder.createDirectory();
            saveVisual(editor, folder, "lower-panel.png");
            if (masterGain != nullptr)
            {
                const auto checkMasterThumb = [&](int expectedTop, int expectedBottom) {
                    const auto frame = editor.createComponentSnapshot(editor.getLocalBounds());
                    int left = width, top = frame.getHeight(), right = -1, bottom = -1;
                    const auto scan = width == 960 ? juce::Rectangle<int>(911, 448, 37, 87)
                                                   : juce::Rectangle<int>(1214, 598, 50, 118);
                    for (int y = scan.getY(); y < scan.getBottom(); ++y)
                        for (int x = scan.getX(); x < scan.getRight(); ++x)
                            if (frame.getPixelAt(x, y) == juce::Colour(0xffd7dbf6U))
                            {
                                left = std::min(left, x); right = std::max(right, x + 1);
                                top = std::min(top, y); bottom = std::max(bottom, y + 1);
                            }
                    check(left == (width == 960 ? 918 : 1224)
                              && right == (width == 960 ? 940 : 1253)
                              && std::abs(top - expectedTop) <= 1
                              && std::abs(bottom - expectedBottom) <= 1
                              && std::abs((top + bottom) * 0.5f
                                          - (expectedTop + expectedBottom) * 0.5f) <= 0.5f,
                          "Master thumb matches controlled original gain bounds within raster tolerance"
                              " actual=" + juce::String(left) + "," + juce::String(top)
                              + ".." + juce::String(right) + "," + juce::String(bottom));
                };
                checkMasterThumb(width == 960 ? 471 : 628, width == 960 ? 477 : 636); // 0.00 dB.
                masterGain->setValue(masterGain->getMinimum(), juce::dontSendNotification);
                checkMasterThumb(width == 960 ? 522 : 696, width == 960 ? 528 : 705); // -100.00 dB.
                const auto minimumFrame = editor.createComponentSnapshot(editor.getLocalBounds());
                const int centreX = width == 960 ? 929 : 1238;
                const int lastSolidY = width == 960 ? 527 : 704;
                const auto solid = juce::Colour(0xffd7dbf6U);
                check(minimumFrame.getPixelAt(centreX, lastSolidY) == solid,
                      "Master minimum retains the original last solid interior row");
                const auto edge = minimumFrame.getPixelAt(centreX, lastSolidY + 1);
                const auto background = minimumFrame.getPixelAt(centreX, lastSolidY + 2);
                check(width == 960 ? edge != solid && edge != background : edge == background,
                      "Master minimum lower edge is partial at 960 and clear at 1280");
                saveVisual(editor, folder, "master-minimum.png");
                masterGain->setValue(masterGain->getMaximum(), juce::dontSendNotification);
                checkMasterThumb(width == 960 ? 457 : 610, width == 960 ? 464 : 618); // +6.00 dB.
                saveVisual(editor, folder, "master-maximum.png");
                masterGain->setValue(1.0, juce::dontSendNotification);
            }
        }
}

void testOriginalZoomRailGestures(const juce::File& output)
{
    // Original 1.6.2: zoom-rail-original-20261126 captures 04/06/08/10 and 23..26.
    // Horizontal movement is relative in physical pixels; vertical position is absolute.
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
        for (const int width : { 960, 1280 })
        {
            auto processor = makeProcessorForWrapper(wrapper);
            auto& state = processor->projectState();
            state = bsl::ProjectState::makeMainInit();
            state.patterns[0].bars.assign(2, bsl::BarState::make(4, 4));
            state.patterns[0].lanes.assign(8, bsl::LaneState::make(8));
            BeatScholarLinuxEditor editor(*processor);
            editor.setSize(width, width * 720 / 1280);
            const float scale = float(width) / 1280.0f;
            const auto before = bsl::statecodec::encode(state);
            const auto folder = output.getChildFile(
                juce::String(wrapper == juce::AudioProcessor::wrapperType_VST3 ? "vst3-" : "standalone-")
                + juce::String(width));
            folder.createDirectory();
            const auto click = [&](juce::Point<float> point) {
                const auto event = visualEvent(editor, point * scale);
                editor.mouseDown(event); editor.mouseUp(event);
            };
            const auto dragHorizontal = [&](float start, float physicalDelta) {
                const auto from = juce::Point<float>(start, 512) * scale;
                const auto to = from.translated(physicalDelta, 0);
                editor.mouseDown(visualEvent(editor, from));
                editor.mouseDrag(visualEvent(editor, to));
                editor.mouseUp(visualEvent(editor, to));
            };
            const auto checkHorizontal = [&](float zoom, const char* name) {
                const auto image = editor.createComponentSnapshot(editor.getLocalBounds());
                int length = 0;
                for (int x = juce::roundToInt(12 * scale); x < juce::roundToInt(970 * scale); ++x)
                    if (image.getPixelAt(x, juce::roundToInt(512 * scale)) == juce::Colour(50, 50, 100))
                        ++length;
                check(std::abs(length - 958 * scale / zoom) <= 2,
                      juce::String(name) + " width=" + juce::String(width)
                          + " expected zoom=" + juce::String(zoom) + " thumb=" + juce::String(length));
                saveVisual(editor, folder, name);
            };
            click({1074, 512});
            checkHorizontal(1, "track-click.png");
            dragHorizontal(1020, 25);
            checkHorizontal(1.9f, "drag25.png");
            dragHorizontal(1030, 50);
            checkHorizontal(3.7f, "drag50.png");
            click({1100, 512});
            checkHorizontal(3.7f, "second-track-click.png");
            dragHorizontal(1080, 25);
            checkHorizontal(4.6f, "off-thumb-drag.png");
            dragHorizontal(1080, -25);
            checkHorizontal(3.7f, "reverse-drag.png");
            dragHorizontal(1080, 300);
            checkHorizontal(10, "max.png");
            if (width == 1280)
            {
                const auto image = editor.createComponentSnapshot(editor.getLocalBounds());
                check(image.getPixelAt(1050, 512) == juce::Colour(0xff343463)
                          && image.getPixelAt(1128, 512) == juce::Colour(0xffd7dbf6),
                      "zoom rail and thumb match the original colours and maximum endpoint");
                check(image.getPixelAt(1050, 503) == juce::Colour(20, 20, 40)
                          && image.getPixelAt(1149, 353) == juce::Colour(196, 196, 196),
                      "zoom control gutter and plus glyph match the original colours");
                check(image.getPixelAt(1147, 400) == juce::Colour(52, 52, 99)
                          && image.getPixelAt(1150, 400) == juce::Colour(52, 52, 99)
                          && image.getPixelAt(1152, 400) == juce::Colour(20, 20, 40),
                      "vertical zoom rail has the original four-pixel solid width");
            }
            dragHorizontal(1080, -300);
            checkHorizontal(1, "min.png");
            click({1149, 419});
            const auto image = editor.createComponentSnapshot(editor.getLocalBounds());
            int length = 0;
            for (int y = juce::roundToInt(72 * scale); y < juce::roundToInt(338 * scale); ++y)
                if (image.getPixelAt(juce::roundToInt(1148 * scale), y) == juce::Colour(146, 146, 189))
                    ++length;
            check(std::abs(length - 67 * scale) <= 2,
                  "vertical track click applies absolute zoom immediately");
            checkHorizontal(1, "vertical-track-click.png");
            check(bsl::statecodec::encode(state) == before && !processor->projectEditor().canUndo(),
                  "zoom rail clicks and drags leave project state and Undo unchanged");
        }
}

void testTutorialContinuousZoomAndProportionalScroll(const juce::File& output)
{
    for (const int width : { 960, 1280, 1600 })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto& state = processor->projectState();
        state.patterns[0].bars.assign(4, bsl::BarState::make(4, 4));
        state.patterns[0].lanes.assign(3, bsl::LaneState::make(16));
        state.ui.selectedPad = 15;
        BeatScholarLinuxEditor editor(*processor);
        editor.setSize(width, width * 720 / 1280);
        const float scale = static_cast<float>(width) / 1280.0f;
        const auto before = bsl::statecodec::encode(state);
        const auto click = [&](float x, float y) {
            const auto event = visualEvent(editor, juce::Point<float>(x, y) * scale);
            editor.mouseDown(event); editor.mouseUp(event);
        };
        const auto drag = [&](juce::Point<float> from, juce::Point<float> to) {
            editor.mouseDown(visualEvent(editor, from * scale));
            editor.mouseDrag(visualEvent(editor, to * scale));
            editor.mouseUp(visualEvent(editor, to * scale));
        };
        const auto laneRailPixel = (juce::Point<float>(1148, 100) * scale).roundToInt();
        check(editor.createComponentSnapshot(editor.getLocalBounds())
                  .getPixelAt(laneRailPixel.x, laneRailPixel.y) == juce::Colour(50, 50, 100),
              "vertical scroll track stays visible when all lanes fit, as in the original");
        if (width == 960)
        {
            const auto image = editor.createComponentSnapshot(editor.getLocalBounds());
            check(image.getPixelAt(858, 100) == juce::Colour(20, 20, 40)
                      && image.getPixelAt(859, 100) == juce::Colour(50, 50, 100)
                      && image.getPixelAt(863, 100) == juce::Colour(50, 50, 100)
                      && image.getPixelAt(864, 100) == juce::Colour(20, 20, 40),
                  "vertical track width and gutter match the original 960px capture");
        }
        // Basic tutorial 5:28-5:55: independent continuous zoom and rectangular scroll thumbs.
        drag({1020.0f, 512.0f}, {1020.0f + 55.56f / scale, 512.0f}); // approximately 3x horizontal
        drag({1149.0f, 464.0f}, {1149.0f, 448.83f}); // approximately 2x vertical
        check(editor.createComponentSnapshot(editor.getLocalBounds())
                  .getPixelAt(laneRailPixel.x, laneRailPixel.y) == juce::Colour(146, 146, 189),
              "vertical scroll thumb becomes visible when zoom creates lane overflow");
        check(bsl::statecodec::encode(state) == before && !processor->projectEditor().canUndo(),
              "continuous zoom changes only the viewport");
        click(450, 300);
        check(state.patterns[0].lanes[0].beats[1].slices[0].padIndex == 15,
              "continuous zoom maps visible beat and lane targets at every editor size");
        check(processor->projectEditor().undo() && bsl::statecodec::encode(state) == before,
              "zoomed beat edit is the only Undo entry");
        click(100, 512); // Inside the proportional horizontal thumb: no initial jump.
        click(450, 300);
        check(state.patterns[0].lanes[0].beats[1].slices[0].padIndex == 15,
              "grabbing a scrollbar thumb preserves the clicked offset");
        processor->projectEditor().undo();
        drag({100.0f, 512.0f}, {339.5f, 512.0f}); // four quarter notes
        drag({1148.0f, 85.0f}, {1148.0f, 129.5f}); // half a lane
        check(bsl::statecodec::encode(state) == before && !processor->projectEditor().canUndo(),
              "scrollbar dragging changes neither project state nor edit history");
        click(450, 300);
        check(state.patterns[0].lanes[1].beats[5].slices[0].padIndex == 15,
              "panned targets follow the proportional scroll thumb on both axes");
        const auto name = "tutorial-continuous-zoom-" + std::to_string(width) + ".png";
        saveVisual(editor, output, name.c_str());
    }
}

void testManualModifierWheelZoom()
{
    // Manual p5: Ctrl + vertical wheel zooms lanes; Ctrl + horizontal
    // trackpad and Alt + vertical wheel zoom beats. Test axis ownership,
    // not an original-matched wheel sensitivity constant.
    for (const int width : { 960, 1280, 1600 })
        for (int gesture = 0; gesture < 3; ++gesture)
        {
            auto processor = std::make_unique<BeatScholarLinuxProcessor>();
            auto& state = processor->projectState();
            state.patterns[0].lanes = { bsl::LaneState::make(4), bsl::LaneState::make(4) };
            state.ui.selectedPad = 15;
            BeatScholarLinuxEditor editor(*processor);
            editor.setSize(width, width * 720 / 1280);
            const float scale = static_cast<float>(width) / 1280.0f;
            const auto before = bsl::statecodec::encode(state);
            juce::MouseWheelDetails wheel {};
            if (gesture == 1) wheel.deltaX = std::log(2.0f) / 1.8f;
            else wheel.deltaY = std::log(2.0f) / 1.8f;
            const auto modifiers = gesture == 2 ? juce::ModifierKeys::altModifier
                                               : juce::ModifierKeys::ctrlModifier;
            editor.mouseWheelMove(visualEvent(editor, juce::Point<float>(100, 300) * scale,
                                               modifiers), wheel);
            check(bsl::statecodec::encode(state) == before && !processor->projectEditor().canUndo(),
                  "manual modifier-wheel zoom preserves project and undo history");
            const auto click = visualEvent(editor, juce::Point<float>(800, 400) * scale);
            editor.mouseDown(click); editor.mouseUp(click);
            const int lane = gesture == 0 ? 0 : 1;
            const int beat = gesture == 0 ? 2 : 1;
            juce::String editedCells;
            for (std::size_t row = 0; row < state.patterns[0].lanes.size(); ++row)
                for (std::size_t column = 0; column < state.patterns[0].lanes[row].beats.size(); ++column)
                    if (state.patterns[0].lanes[row].beats[column].slices[0].padIndex == 15)
                        editedCells += " " + juce::String(static_cast<int>(row)) + ":"
                                       + juce::String(static_cast<int>(column));
            check(state.patterns[0].lanes[lane].beats[beat].slices[0].padIndex == 15,
                  "manual modifier-wheel axis: width=" + juce::String(width)
                      + " gesture=" + juce::String(gesture) + " edited=" + editedCells);
            check(processor->projectEditor().undo() && bsl::statecodec::encode(state) == before,
                  "zoomed click remains the only undoable edit");
        }
}

void testZoomButtonsAndScrollRails(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.patterns[0].lanes = { bsl::LaneState::make(4), bsl::LaneState::make(4) };
    state.ui.selectedPad = 15;
    BeatScholarLinuxEditor editor(*processor);
    editor.setSize(1280, 720);
    const auto beforeScroll = editor.createComponentSnapshot(editor.getLocalBounds());
    const auto click = [&](float x, float y) {
        auto event = visualEvent(editor, { x, y });
        editor.mouseDown(event); editor.mouseUp(event);
    };
    click(1141, 512); // Horizontal + adds 0.45 to the zoom factor.
    click(800, 200);
    check(state.patterns[0].lanes[0].beats[1].slices[0].padIndex == 15,
          "horizontal plus zooms beat hit targets");
    state.ui.selectedPad = 14;
    click(996, 512);
    click(800, 200);
    check(state.patterns[0].lanes[0].beats[2].slices[0].padIndex == 14,
          "horizontal minus restores beat hit targets");
    click(1141, 512);
    click(965, 512); // Right end of the scroll rail, before the zoom buttons.
    state.ui.selectedPad = 13;
    click(550, 200);
    check(state.patterns[0].lanes[0].beats[2].slices[0].padIndex == 13,
          "horizontal rail scrolls to the final visible beats");
    click(1141, 353); // Vertical +.
    state.ui.selectedPad = 12;
    click(550, 240);
    check(state.patterns[0].lanes[0].beats[2].slices[0].padIndex == 12,
          "vertical plus zooms lane hit targets");
    click(1141, 487);
    state.ui.selectedPad = 11;
    click(550, 400);
    check(state.patterns[0].lanes[1].beats[2].slices[0].padIndex == 11,
          "vertical minus restores lane hit targets");
    click(1141, 353);
    click(1148, 330);
    state.ui.selectedPad = 10;
    click(550, 372);
    check(state.patterns[0].lanes[1].beats[2].slices[0].padIndex == 10,
          "vertical rail scrolls to the final lane");
    const auto afterScroll = editor.createComponentSnapshot(editor.getLocalBounds());
    int changedHeaderPixels = 0;
    for (int y = 0; y < 102; ++y)
        for (int x = 8; x < 58; ++x)
            changedHeaderPixels += beforeScroll.getPixelAt(x, y) != afterScroll.getPixelAt(x, y);
    check(changedHeaderPixels == 0, "scrolled lane controls stay below the toolbar and add-lane header");
    saveVisual(editor, output, "zoomed-and-scrolled.png");
}

void testDenseLaneControlsMatchTheirVisibleTargets(const juce::File& output)
{
    // Measured original frame centres at a 960x540 client size. The gaps
    // between the taller S/M/minus frames must not trigger a neighbouring action.
    for (const int laneCount : { 3, 4 })
        for (int action = 0; action < 4; ++action)
        {
            auto processor = std::make_unique<BeatScholarLinuxProcessor>();
            auto& state = processor->projectState();
            state.patterns[0].lanes.assign(laneCount, bsl::LaneState::make(4));
            BeatScholarLinuxEditor editor(*processor);
            editor.setSize(960, 540);
            const float firstY = laneCount == 3 ? 112.0f : 100.0f;
            const auto click = [&](float y) {
                auto event = visualEvent(editor, { 25.0f, y });
                editor.mouseDown(event); editor.mouseUp(event);
            };
            click(firstY + (action == 3 ? 47.0f : action * 16.0f));
            const auto& lanes = state.patterns[0].lanes;
            if (action < 2)
                check(lanes.size() == static_cast<std::size_t>(laneCount)
                      && lanes[0].solo == (action == 0) && lanes[0].muted == (action == 1),
                      "reference-size lane S/M centre toggles only its action");
            else
                check(lanes.size() == static_cast<std::size_t>(laneCount + (action == 2 ? -1 : 1)),
                      "reference-size lane minus/plus centre edits the lane count");
            check(processor->projectEditor().undo(), "reference-size lane action has one Undo");
            for (int gap = 0; gap < 3; ++gap)
                click(firstY + 7.5f + gap * 16.0f);
            const auto& restoredLanes = state.patterns[0].lanes;
            check(!processor->projectEditor().canUndo()
                  && restoredLanes.size() == static_cast<std::size_t>(laneCount)
                  && !restoredLanes[0].solo && !restoredLanes[0].muted,
                  "reference-size lane gaps are inert after Undo");
        }
    // Basic Beat Making & Editing at 1:25 and 5:38 shows three lanes.
    // Retain the matching lane count for visual comparison of the control labels.
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        processor->projectState().patterns[0].lanes.assign(3, bsl::LaneState::make(4));
        BeatScholarLinuxEditor editor(*processor);
        saveVisual(editor, output, "tutorial-three-lane-controls.png");
    }
    // Original 1.6.2 captures at 1280x720, client coordinates (title bar excluded):
    // five/nine lanes use M S / - +, eleven use a tighter two-row layout,
    // and fifteen retain only M S. These targets are independent of the layout helper.
    struct ReferenceTargets
    {
        int lanes;
        float left, right, upper, lower;
    };
    constexpr ReferenceTargets targets[] {
        { 5, 20, 47, 143, 163 },
        { 9, 20, 47, 125, 145 },
        { 11, 20, 47, 125, 139 },
        { 15, 22, 45, 127, 0 }
    };
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                                juce::AudioProcessor::wrapperType_VST3 })
        for (const int width : { 960, 1280, 1600 })
            for (const auto& target : targets)
            {
                auto processor = makeProcessorForWrapper(wrapper);
                auto& state = processor->projectState();
                state.patterns[0].lanes.assign(target.lanes, bsl::LaneState::make(4));
                BeatScholarLinuxEditor editor(*processor);
                editor.setSize(width, width * 720 / 1280);
                const float scale = static_cast<float>(width) / 1280.0f;
                if (width == 1280)
                {
                    const auto name = juce::String(wrapper == juce::AudioProcessor::wrapperType_VST3
                        ? "vst3-" : "standalone-") + juce::String(target.lanes) + "-lane-controls.png";
                    saveVisual(editor, output, name.toRawUTF8());
                }
                const auto click = [&](float x, float y) {
                    auto event = visualEvent(editor, juce::Point<float>(x, y) * scale);
                    editor.mouseDown(event); editor.mouseUp(event);
                };
                for (int action = 0; action < (target.lanes == 15 ? 2 : 4); ++action)
                {
                    click(action == 0 || action == 3 ? target.right : target.left,
                          action < 2 ? target.upper : target.lower);
                    const auto& lanes = state.patterns[0].lanes;
                    if (action < 2)
                        check(lanes.size() == static_cast<std::size_t>(target.lanes)
                              && lanes[0].solo == (action == 0) && lanes[0].muted == (action == 1),
                              "original compact M/S target toggles only its action in both wrappers");
                    else
                        check(lanes.size() == static_cast<std::size_t>(target.lanes + (action == 2 ? -1 : 1)),
                              "original compact minus/plus target edits the lane count in both wrappers");
                    check(processor->projectEditor().undo(), "compact lane control has one Undo");
                    check(state.patterns[0].lanes.size() == static_cast<std::size_t>(target.lanes)
                          && !state.patterns[0].lanes[0].solo && !state.patterns[0].lanes[0].muted,
                          "Undo restores the original compact lane state");
                }
                click(33, target.upper); // Gap between M and S.
                if (target.lanes == 15)
                {
                    click(33, 133.5f); // Old stacked plus target; now an inactive column gap.
                    click(target.left, 136);
                    click(target.right, 136); // Hidden +/- cannot react in the bottom padding.
                }
                else
                {
                    click(33, target.lower); // Gap between - and +.
                    if (target.lanes < 11)
                    {
                        click(target.left, (target.upper + target.lower) * 0.5f);
                        click(target.right, (target.upper + target.lower) * 0.5f);
                    }
                }
                check(!processor->projectEditor().canUndo()
                      && state.patterns[0].lanes.size() == static_cast<std::size_t>(target.lanes)
                      && !state.patterns[0].lanes[0].solo && !state.patterns[0].lanes[0].muted,
                      "compact control gaps and hidden add/remove controls are inert at three scales");
            }
}

void testCommandDragPansBlankGrid(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto& state = processor->projectState();
    state.patterns[0].lanes = { bsl::LaneState::make(4), bsl::LaneState::make(4) };
    state.patterns[0].lanes[0].beats[0].setSubdivision(3);
    state.ui.selectedPad = 15;
    BeatScholarLinuxEditor editor(*processor);
    editor.setSize(1280, 720);
    const auto click = [&](float x, float y) {
        auto event = visualEvent(editor, { x, y });
        editor.mouseDown(event); editor.mouseUp(event);
    };
    click(1141, 512); // 1.45x horizontal zoom.
    click(1141, 353); // 1.30x vertical zoom.
    const auto before = bsl::statecodec::encode(state);
    const juce::ModifierKeys modifiers(juce::ModifierKeys::leftButtonModifier
                                      | juce::ModifierKeys::commandModifier);
    // This corner belongs to beat zero's rectangular cell, but lies outside its pie.
    editor.mouseDown(visualEvent(editor, { 70, 122 }, modifiers));
    editor.mouseDrag(visualEvent(editor, { -1100, -450 }, modifiers));
    editor.mouseUp(visualEvent(editor, { -1100, -450 }, modifiers));
    check(bsl::statecodec::encode(state) == before && !processor->projectEditor().canUndo(),
          "Command drag on blank grid pans without changing slices or adding Undo");
    click(550, 372);
    check(state.patterns[0].lanes[1].beats[2].slices[0].padIndex == 15,
          "blank-grid pan moves both axes and clamps at the final beats and lanes");
    saveVisual(editor, output, "command-grid-pan.png");
}

void testInvalidEmbeddedAudioDoesNotReplaceStateOrSound(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto source = makeBypassTestProject(0);
    source.patterns[0].name = "Keep this project";
    auto encoded = bsl::statecodec::encode(source);
    processor->setStateInformation(encoded.getData(), int(encoded.getSize()));
    const auto sample = juce::File(__FILE__).getParentDirectory().getChildFile("fixtures/synthetic-tone.mp3");
    check(processor->loadCustomSample(0, sample).wasOk(), "valid audio loads before malformed restore");
    const auto render = [&] {
        processor->setRateAndBufferSizeDetails(48000, 257);
        processor->prepareToPlay(48000, 257);
        settleMainGain(*processor, 257);
        processor->triggerPad(0);
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> audio(2, 257);
        processor->processBlock(audio, midi);
        auto result = std::vector<float>(audio.getReadPointer(0), audio.getReadPointer(0) + 257);
        processor->releaseResources();
        return result;
    };
    const auto before = render();
    auto invalid = processor->projectState();
    invalid.patterns[0].name = "Invalid media";
    invalid.kit.pads[0].customSamples[0].name = "invalid.flac";
    invalid.kit.pads[0].customSamples[0].base64 = juce::Base64::toBase64("FLAC", 4).toStdString();
    invalid.kit.pads[0].customSamples[0].sha256 = juce::SHA256("FLAC", 4).toHexString().toStdString();
    encoded = bsl::statecodec::encode(invalid);
    check(!encoded.isEmpty(), "malformed audio fixture passes structural codec checks");
    processor->setStateInformation(encoded.getData(), int(encoded.getSize()));
    check(processor->projectState().patterns[0].name == "Keep this project",
          "host recall rejects undecodable embedded audio atomically");
    check(render() == before, "rejected host recall preserves exact audible sample");
    const auto preset = output.getChildFile("invalid-audio.bslpreset");
    check(preset.replaceWithText(bsl::statecodec::encodePresetJson(invalid)), "write malformed audio preset");
    check(!processor->loadPresetFile(preset), "preset import rejects undecodable embedded audio");
    check(render() == before, "rejected preset preserves exact audible sample");
    const auto kit = output.getChildFile("invalid-audio.bslkit");
    check(kit.replaceWithText(bsl::statecodec::encodeKitJson(invalid.kit, invalid.master)), "write malformed audio kit");
    check(!processor->loadKitFile(kit), "kit import rejects undecodable embedded audio");
    check(render() == before, "rejected kit preserves exact audible sample");
}

void testDecodedSampleLimitsBeforeAllocation()
{
    using Processor = BeatScholarLinuxProcessor;
    const auto stereoFrames = static_cast<std::int64_t>(Processor::maximumDecodedSampleBytes / (2 * sizeof(float)));
    check(Processor::supportsDecodedSample(stereoFrames, 2), "decoded stereo sample may reach its memory boundary");
    check(!Processor::supportsDecodedSample(stereoFrames + 1, 2), "decoded stereo size is bounded before allocation");
    check(Processor::supportsDecodedSample(stereoFrames * 2, 1), "mono uses its single-channel budget");
    check(!Processor::supportsDecodedSample(std::numeric_limits<std::int64_t>::max(), 1),
          "malformed or huge decoder length cannot narrow to int");
    check(!Processor::supportsDecodedSample(100, 0) && !Processor::supportsDecodedSample(0, 2),
          "empty decoder shape rejected");
}

void testDocumentedMp3CustomSampleSupport()
{
    const auto file = juce::File(__FILE__).getParentDirectory().getChildFile("fixtures/synthetic-tone.mp3");
    check(file.existsAsFile(), "synthetic MP3 fixture exists");
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    const bool loaded = processor->loadCustomSample(0, file).wasOk();
    check(loaded, "documented MP3 custom sample decodes successfully");
    if (!loaded) return;
    processor->projectState().global.sequencerEnabled = false;
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    auto restored = std::make_unique<BeatScholarLinuxProcessor>();
    restored->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    restored->setRateAndBufferSizeDetails(48000, 257);
    restored->prepareToPlay(48000, 257);
    restored->triggerPad(0);
    juce::AudioBuffer<float> audio(2, 257);
    float peak = 0.0f;
    for (int block = 0; block < 48; ++block)
    {
        juce::MidiBuffer midi;
        restored->processBlock(audio, midi);
        peak = std::max(peak, audio.getMagnitude(0, audio.getNumSamples()));
    }
    check(peak > 0.01f, "embedded MP3 survives state restore and renders at another sample rate");
    restored->releaseResources();
}

void testDocumentedLosslessSamplePortability(const juce::File& output)
{
    juce::AudioBuffer<float> waveform(2, 4096);
    for (int frame = 0; frame < waveform.getNumSamples(); ++frame)
    {
        waveform.setSample(0, frame, 0.45f * std::sin(float(frame) * 0.07f));
        waveform.setSample(1, frame, 0.25f * std::sin(float(frame) * 0.11f));
    }
    juce::WavAudioFormat wav;
    juce::AiffAudioFormat aiff;
    juce::FlacAudioFormat flac;
    for (auto* format : std::array<juce::AudioFormat*, 3>{ &wav, &aiff, &flac })
    {
        const auto file = output.getChildFile("portable-sample" + format->getFileExtensions()[0]);
        auto stream = file.createOutputStream();
        check(stream != nullptr, "create lossless sample fixture");
        if (!stream) continue;
        stream->setPosition(0);
        stream->truncate();
        auto writer = std::unique_ptr<juce::AudioFormatWriter>(
            format->createWriterFor(stream.release(), 44100, 2, 24, {}, 0));
        const bool written = writer && writer->writeFromAudioSampleBuffer(waveform, 0, waveform.getNumSamples());
        writer.reset();
        check(written, "write documented lossless format fixture");
        if (!written) continue;
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        const bool loaded = processor->loadCustomSample(0, file).wasOk();
        check(loaded, "documented lossless format loads: " + file.getFileExtension());
        if (!loaded) continue;
        processor->projectState().global.sequencerEnabled = false;
        const auto embedded = processor->projectState().kit.pads[0].customSamples[0].base64.value();
        check(!embedded.empty(), "custom sample is embedded before saving");
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        check(file.deleteFile(), "remove source fixture before state restoration");
        auto restored = std::make_unique<BeatScholarLinuxProcessor>();
        restored->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        const auto& sample = restored->projectState().kit.pads[0].customSamples[0];
        check(sample.name == file.getFileName().toStdString() && sample.base64.value() == embedded,
              "restored sample retains name and bytes without source file");
        const auto render = [](BeatScholarLinuxProcessor& instance) {
            instance.setRateAndBufferSizeDetails(48000, 257);
            instance.prepareToPlay(48000, 257);
            instance.triggerPad(0);
            std::vector<float> result;
            juce::AudioBuffer<float> audio(2, 257);
            for (int block = 0; block < 48; ++block)
            {
                juce::MidiBuffer midi;
                instance.processBlock(audio, midi);
                for (int channel = 0; channel < 2; ++channel)
                    result.insert(result.end(), audio.getReadPointer(channel), audio.getReadPointer(channel) + 257);
            }
            instance.releaseResources();
            return result;
        };
        const auto before = render(*processor);
        const auto after = render(*restored);
        check(before == after, "lossless sample playback survives state restoration exactly");
        check(std::all_of(after.begin(), after.end(), [](float value) { return std::isfinite(value); })
                  && std::any_of(after.begin(), after.end(), [](float value) { return std::abs(value) > 0.01f; }),
              "restored lossless sample renders finite non-silent audio at another sample rate");
    }
}

void testDocumentedNumericEntry(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    auto* control = childWithId<juce::Slider>(*editor, "sound.0");
    check(control != nullptr, "numeric-entry control exists");
    if (control == nullptr) return;
    control->setValue(0.25, juce::sendNotificationSync);
    const auto position = control->getBounds().getCentre().toFloat();
    const auto event = visualEvent(*editor, position, juce::ModifierKeys::leftButtonModifier);
    // Component dispatch sends the double click to both slider and its listener.
    control->mouseDoubleClick(event.getEventRelativeTo(control));
    editor->mouseDoubleClick(event);
    check(std::abs(control->getValue() - 0.25) < 1e-6,
          "double click opens entry without resetting the value");
    auto* entry = childWithId<juce::TextEditor>(*editor, "control.value");
    check(entry != nullptr && entry->isVisible(), "double click opens numeric entry");
    if (entry == nullptr || !entry->isVisible()) return;
    const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
    auto stream = output.getChildFile("numeric-entry.png").createOutputStream();
    if (stream) { stream->setPosition(0); stream->truncate(); }
    check(stream && juce::PNGImageFormat().writeImageToStream(snapshot, *stream), "capture numeric entry");
    entry->setText("0.625");
    entry->onReturnKey();
    check(std::abs(processor->projectState().kit.pads[0].attackSeconds - 0.63f) < 1e-6f,
          "numeric entry applies native hundredth rounding");
    editor->mouseDoubleClick(event);
    entry->setText("0.9");
    entry->onEscapeKey();
    check(std::abs(control->getValue() - 0.63) < 1e-6,
          "Escape cancels numeric entry without changing the control");

    auto* swing = childWithId<juce::Slider>(*editor, "toolbar.swing");
    check(swing != nullptr, "Swing numeric-entry control exists");
    if (swing == nullptr) return;
    const auto swingEvent = visualEvent(*editor, swing->getBounds().getCentre().toFloat(),
                                       juce::ModifierKeys::leftButtonModifier);
    editor->mouseDoubleClick(swingEvent);
    entry->clear();
    entry->insertTextAtCaret("32%");
    check(entry->getText() == "32%", "Swing typing preserves the percent suffix");
    entry->onReturnKey();
    check(!entry->isVisible() && std::abs(swing->getValue() - 32.0) < 1e-6,
          "Swing accepts the original percent-suffixed numeric input");
    editor->mouseDoubleClick(swingEvent);
    entry->setText("32%junk");
    entry->onReturnKey();
    check(entry->isVisible() && std::abs(swing->getValue() - 32.0) < 1e-6,
          "Swing rejects trailing junk without changing its value");
    entry->onEscapeKey();

    auto standalone = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_Standalone);
    BeatScholarLinuxEditor standaloneEditor(*standalone);
    standaloneEditor.setVisible(true);
    auto* tempo = childWithId<juce::Slider>(standaloneEditor, "toolbar.bpm");
    auto* tempoEntry = childWithId<juce::TextEditor>(standaloneEditor, "control.value");
    check(tempo && tempoEntry, "standalone tempo entry exists");
    if (!tempo || !tempoEntry) return;
    for (const double bpm : { 1.0, 999.0 })
    {
        standaloneEditor.mouseDoubleClick(visualEvent(standaloneEditor,
            tempo->getBounds().getCentre().toFloat(), juce::ModifierKeys::leftButtonModifier));
        check(tempoEntry->isVisible(), "standalone tempo double click opens entry");
        tempoEntry->setText(juce::String(bpm));
        tempoEntry->onReturnKey();
        check(!tempoEntry->isVisible() && std::abs(tempo->getValue() - bpm) < 0.01
                  && std::abs(standalone->parameters().getRawParameterValue("bpm")->load() - bpm) < 0.01,
              "standalone accepts the original 1 to 999 BPM limits");
        juce::MemoryBlock saved;
        standalone->getStateInformation(saved);
        auto restored = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_Standalone);
        restored->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        check(std::abs(restored->parameters().getRawParameterValue("bpm")->load() - bpm) < 0.01,
              "standalone tempo extremes survive state recall without clamping");
    }
}

void testBarMeterNumericEntry(const juce::File& output)
{
    struct Target { juce::Point<float> position; bool denominator; };
    const std::array<Target, 4> targets {{{{580.0f, 80.0f}, false}, {{700.0f, 80.0f}, true},
                                         {{1190.0f, 146.0f}, false}, {{1220.0f, 146.0f}, true}}};
    for (std::size_t index = 0; index < targets.size(); ++index)
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        editor->setVisible(true);
        const auto target = targets[index];
        const auto event = visualEvent(*editor, target.position);
        const auto open = [&] {
            editor->mouseDown(event);
            editor->mouseDoubleClick(event);
            editor->mouseUp(event);
        };
        open();
        auto* entry = childWithId<juce::TextEditor>(*editor, "control.value");
        check(entry != nullptr && entry->isVisible(), "bar meter double click opens numeric entry");
        if (entry == nullptr || !entry->isVisible()) continue;
        check(entry->getText() == "4", "bar numeric entry starts at its current value");
        check(!processor->projectEditor().canUndo(), "opening bar numeric entry does not edit history");
        if (index == 0) saveVisual(*editor, output, "bar-numerator-entry.png");
        if (index == 3) saveVisual(*editor, output, "arrangement-denominator-entry.png");
        for (const auto* invalid : {"0", "65", "3.5", "1e300", "-2"})
        {
            entry->setText(invalid);
            entry->onReturnKey();
            check(entry->isVisible() && !processor->projectEditor().canUndo(),
                  "invalid bar value keeps entry open and leaves project unchanged");
        }
        if (target.denominator)
        {
            entry->setText("3");
            entry->onReturnKey();
            check(entry->isVisible() && !processor->projectEditor().canUndo(),
                  "unsupported bar denominator is rejected");
        }
        entry->setText(target.denominator ? "8" : "7");
        entry->onReturnKey();
        const auto& edited = processor->projectState().patterns[0];
        check(!entry->isVisible() && edited.bars[0].numerator == (target.denominator ? 4 : 7)
                  && edited.bars[0].denominator == (target.denominator ? 8 : 4)
                  && edited.lanes[0].beats.size() == (target.denominator ? 4U : 7U),
              "typed meter updates the selected half and resizes its lane beats");
        check(processor->projectEditor().undo() && !processor->projectEditor().canUndo()
                  && processor->projectState().patterns[0].bars[0].numerator == 4
                  && processor->projectState().patterns[0].bars[0].denominator == 4
                  && processor->projectState().patterns[0].lanes[0].beats.size() == 4,
              "one undo restores the typed meter and lane length");
        open();
        entry->setText("16");
        entry->onEscapeKey();
        check(!entry->isVisible() && !processor->projectEditor().canUndo(),
              "Escape cancels bar numeric entry without creating history");
        open();
        entry->setText("16");
        entry->onFocusLost();
        check(!entry->isVisible() && !processor->projectEditor().canUndo(),
              "focus loss cancels bar numeric entry without changing state");
        open();
        entry->setText("4");
        entry->onReturnKey();
        check(!entry->isVisible() && !processor->projectEditor().canUndo(),
              "unchanged bar value closes entry without adding undo history");
        open();
        entry->setText("16");
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        processor->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        entry->onReturnKey();
        check(!entry->isVisible() && processor->projectState().patterns[0].bars[0].numerator == 4
                  && processor->projectState().patterns[0].bars[0].denominator == 4,
              "host state restore cancels pending bar numeric entry before it can edit loaded state");
    }
}

void testLaneContextMenuDoesNotEdit()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    processor->projectState().patterns[0].lanes = { bsl::LaneState::make(4) };
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    const auto addLanePopup = visualEvent(*editor, { 30.0f, 80.0f }, juce::ModifierKeys::rightButtonModifier);
    editor->mouseDown(addLanePopup);
    check(processor->projectState().patterns[0].lanes.size() == 1
              && !processor->projectEditor().canUndo(),
          "right-clicking add lane preserves lanes and undo history");
    juce::PopupMenu::dismissAllActiveMenus();
    const auto event = visualEvent(*editor, { 20.0f, 120.0f }, juce::ModifierKeys::rightButtonModifier);
    editor->mouseDown(event);
    check(!processor->projectState().patterns[0].lanes[0].solo,
          "right-clicking lane opens menu without toggling solo");
    check(juce::PopupMenu::dismissAllActiveMenus(), "lane right-click exposes a context menu");
    editor->mouseDown(visualEvent(*editor, { 30.0f, 80.0f }, juce::ModifierKeys::leftButtonModifier));
    check(processor->projectState().patterns[0].lanes.size() == 2
              && processor->projectEditor().undo()
              && processor->projectState().patterns[0].lanes.size() == 1
              && !processor->projectEditor().canUndo(),
          "left-clicking add lane still adds a lane in one undo step");
}

void testMasterUndoPreservesHostAutomation()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* gain = childWithId<juce::Slider>(*editor, "master.4");
    auto* undo = childWithId<juce::TextButton>(*editor, "toolbar.undo");
    auto* redo = childWithId<juce::TextButton>(*editor, "toolbar.redo");
    auto* attack = childWithId<juce::Slider>(*editor, "sound.0");
    check(gain && undo && redo && attack, "master undo controls exist");
    if (!(gain && undo && redo && attack)) return;
    auto* master = processor->parameters().getParameter("masterGain");
    auto* swing = processor->parameters().getParameter("swing");
    master->setValueNotifyingHost(master->convertTo0to1(0.6f));
    attack->setValue(0.3, juce::sendNotificationSync);
    check(std::abs(processor->parameters().getRawParameterValue("masterGain")->load() - 0.6f) < 1e-5f,
          "sound edits preserve host-automated master gain");
    if (gain->onDragStart) gain->onDragStart();
    gain->setValue(1.25, juce::sendNotificationSync);
    if (gain->onDragEnd) gain->onDragEnd();
    swing->setValueNotifyingHost(swing->convertTo0to1(42.0f));
    undo->onClick();
    check(std::abs(processor->parameters().getRawParameterValue("masterGain")->load() - 0.6f) < 1e-5f,
          "master undo restores the audible pre-drag gain");
    check(std::abs(processor->parameters().getRawParameterValue("swing")->load() - 42.0f) < 1e-5f,
          "master undo preserves unrelated host automation");
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    auto restored = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decode(saved.getData(), static_cast<int>(saved.getSize()), restored)
              && std::abs(restored.master.gain - 0.6f) < 1e-5f,
          "master undo persists audible gain in saved state");
    redo->onClick();
    check(std::abs(processor->parameters().getRawParameterValue("masterGain")->load() - 1.25f) < 1e-5f,
          "master redo restores the changed audible gain");
    undo->onClick(); // Master gesture back to the automated pre-gesture value.
    undo->onClick(); // Older sound-only edit must not own the master parameter.
    check(std::abs(processor->parameters().getRawParameterValue("masterGain")->load() - 0.6f) < 1e-5f,
          "multi-step undo does not replay stale master values from sound-only snapshots");
    master->setValueNotifyingHost(master->convertTo0to1(0.9f));
    attack->setValue(0.4, juce::sendNotificationSync);
    undo->onClick();
    check(std::abs(processor->parameters().getRawParameterValue("masterGain")->load() - 0.9f) < 1e-5f,
          "undo of sound-only edit leaves subsequent master automation intact");
}


std::unique_ptr<BeatScholarLinuxProcessor> makeProcessorForWrapper(juce::AudioProcessor::WrapperType wrapper)
{
    juce::AudioProcessor::setTypeOfNextNewPlugin(wrapper);
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    juce::AudioProcessor::setTypeOfNextNewPlugin(juce::AudioProcessor::wrapperType_Undefined);
    return processor;
}


void testFunctionalRepairs(const juce::File& output)
{
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("functional-repairs-xdg");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    const auto factory = bsl::dataRoot().getChildFile("Factory/Kits/Acoustic Power/Acoustic Power.json");
    check(factory.getParentDirectory().createDirectory().wasOk(), "create factory initialization fixture");
    check(factory.replaceWithText(R"json({"id":"synthetic-startup-kit","name":"Factory sentinel",
      "Pads":{"Pads":[{"name":"Factory pad"}]}})json"), "write factory initialization fixture");
    const auto startup = bsl::dataRoot().getChildFile("Factory/Presets/Tutorial/This is Beat Scholar.json");
    check(startup.getParentDirectory().createDirectory().wasOk(), "create startup preset fixture directory");
    check(startup.replaceWithText(R"json({"Params":{"Swing":"13%"},
      "Sampler":{"id":"synthetic-startup-kit","name":"Factory sentinel",
        "Params":{"Master":{"Volume":"-6dB"}},"Pads":{"Pads":[{"name":"Startup pad"}]}},
      "Seq":{"Seq":{"Transport":{"BPM":{"value":137}}},"Patterns":{"Patterns":[{
        "name":"Startup pattern","Events":{"LoopTime":{"Bars":[{"num":1,"denum":4}]},
        "Sequences":[{"name":"Startup lane","Sequences":[{"Steps":[{
          "enabled":true,"Event":{"noteNum":36,"velocity":0.61}}]}]}]}}]}}})json"),
          "write synthetic complete startup preset");
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                                juce::AudioProcessor::wrapperType_VST3 })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        const auto& state = processor->projectState();
        check(state.patterns.size() == 1 && state.patterns[0].name == "Startup pattern"
                  && state.patterns[0].lanes.size() == 1
                  && state.patterns[0].lanes[0].name == "Startup lane"
                  && state.patterns[0].lanes[0].beats.size() == 1
                  && state.patterns[0].lanes[0].beats[0].slices[0].enabled
                  && std::abs(state.patterns[0].lanes[0].beats[0].slices[0].velocity - 0.61f) < 1e-6f,
              "fresh standalone and VST3 load the complete startup sequence");
        check(state.kit.pads[0].name == "Startup pad"
                  && std::abs(state.global.beatsPerMinute - 137.0) < 1e-6
                  && std::abs(state.global.swingPercent - 13.0) < 1e-6
                  && std::abs(state.master.gain - juce::Decibels::decibelsToGain(-6.0f)) < 1e-6f
                  && state.ui.kitFile == factory.getFullPathName().toStdString()
                  && state.ui.presetFile == startup.getFullPathName().toStdString(),
              "startup preset supplies kit, master, tempo and file identities");
        check(std::abs(processor->parameters().getRawParameterValue("swing")->load() - 13.0f) < 1e-6f,
              "startup swing parameter agrees with the preset");
        check(std::abs(processor->parameters().getRawParameterValue("bpm")->load() - 137.0f) < 1e-5f,
              "startup tempo parameter agrees with the preset");
        // The continuous reference range preserves the imported -6 dB gain.
        check(std::abs(processor->parameters().getRawParameterValue("masterGain")->load()
                       - juce::Decibels::decibelsToGain(-6.0f)) < 1e-6f,
              "startup master parameter agrees with the preset at host precision");
        check(!processor->isTransportPlaying() && !processor->projectEditor().canUndo(),
              "startup stays stopped without adding undo history");
        if (wrapper == juce::AudioProcessor::wrapperType_Standalone)
        {
            auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
            editor->setSize(1280, 720);
            saveVisual(*editor, output, "startup-preset.png");
        }
    }
    for (const bool empty : { false, true })
    {
        auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
        auto state = makeBypassTestProject(1);
        state.kit.pads[0] = bsl::ProjectState::makeDefault().kit.pads[0];
        state.kit.pads[0].factorySampleIds = {};
        if (empty)
            for (auto& pad : state.kit.pads)
            {
                pad.factorySampleIds = {};
                pad.customSamples[0].base64.clear();
                pad.customSamples[0].name.clear();
                pad.customSamples[0].sha256.clear();
            }
        state.kit.pads[0].name = "Restored kit";
        state.master.gain = 0.37f;
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        for (int preparation = 0; preparation < 2; ++preparation)
        {
            processor->setRateAndBufferSizeDetails(48000, 64);
            processor->prepareToPlay(48000, 64);
            const auto& restored = processor->projectEditor().state();
            check(restored.kit.pads[0].name == state.kit.pads[0].name
                      && restored.kit.pads[1].customSamples[0].base64.value() == state.kit.pads[1].customSamples[0].base64.value()
                      && std::abs(restored.master.gain - state.master.gain) < 1e-6f,
                  "prepare preserves restored empty-first-pad kit and master, including empty kits");
            processor->releaseResources();
        }
    }
    for (const bool missing : { false, true })
    {
        check(missing ? startup.deleteFile() : startup.replaceWithText("{}"),
              "prepare missing or invalid startup preset fixture");
        for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                                    juce::AudioProcessor::wrapperType_VST3 })
        {
            auto processor = makeProcessorForWrapper(wrapper);
            check(processor->projectState().kit.pads[0].name == "Factory pad"
                      && processor->projectState().ui.presetFile.empty(),
                  "missing or invalid startup preset retains the factory kit fallback");
        }
    }
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);

    for (const int controller : { 120, 123 })
        for (const bool oneShot : { false, true })
        {
            auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
            auto state = makeBypassTestProject(0);
            state.kit.pads[0].oneShot = oneShot;
            state.kit.pads[0].releaseSeconds = 0.0f; // Isolate panic/channel lifetime handling.
            state.kit.pads[0].lpfBypass = true;
            const auto bytes = bsl::statecodec::encode(state);
            processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
            processor->setRateAndBufferSizeDetails(48000, 64);
            processor->prepareToPlay(48000, 64);
            settleMainGain(*processor, 64);
            juce::AudioBuffer<float> audio(processor->getTotalNumOutputChannels(), 64);
            juce::MidiBuffer midi;
            midi.addEvent(juce::MidiMessage::noteOn(2, 36, juce::uint8(100)), 0);
            midi.addEvent(juce::MidiMessage::controllerEvent(1, controller, 0), 16);
            processor->processBlock(audio, midi);
            check(audio.getMagnitude(0, 32, 32) > 0.01f, "panic preserves other MIDI channels");
            midi.clear();
            midi.addEvent(juce::MidiMessage::controllerEvent(2, controller, 0), 32);
            processor->processBlock(audio, midi);
            check(audio.getMagnitude(0, 0, 32) > 0.01f, "panic respects event sample offset");
            const bool shouldStop = controller == 120 || !oneShot;
            check((audio.getMagnitude(0, 32, 32) < 1e-6f) == shouldStop,
                  "CC120 silences one shots; CC123 follows normal note-off behavior");
            if (!oneShot)
            {
                midi.clear();
                midi.addEvent(juce::MidiMessage::noteOn(2, 36, juce::uint8(100)), 0);
                midi.addEvent(juce::MidiMessage::noteOff(2, 36), 32);
                processor->processBlock(audio, midi);
                check(audio.getMagnitude(0, 0, 32) > 0.01f && audio.getMagnitude(0, 32, 32) < 1e-6f,
                      "fresh note releases normally after panic resets channel lifetimes");
            }
            processor->releaseResources();
        }

    struct Clock final : juce::AudioPlayHead
    {
        juce::Optional<PositionInfo> position;
        juce::Optional<PositionInfo> getPosition() const override { return position; }
    } clock;
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    processor->setRateAndBufferSizeDetails(48000, 64);
    processor->prepareToPlay(48000, 64);
    juce::AudioBuffer<float> audio(processor->getTotalNumOutputChannels(), 64);
    juce::MidiBuffer midi;
    processor->processBlock(audio, midi);
    check(!processor->isTransportPlaying(), "VST without a playhead remains stopped");
    processor->setPlayHead(&clock);
    processor->processBlock(audio, midi);
    check(!processor->isTransportPlaying(), "VST without position info remains stopped");
    juce::AudioPlayHead::PositionInfo position;
    position.setIsPlaying(true);
    position.setTimeInSamples(48000);
    clock.position = position;
    processor->processBlock(audio, midi);
    check(BeatScholarLinuxProcessorTestAccess::fallbackSamplePosition(*processor) == 48064,
          "fallback clock synchronizes to host sample position");
    position.setTimeInSamples(juce::Optional<juce::int64>{});
    clock.position = position;
    processor->processBlock(audio, midi);
    check(BeatScholarLinuxProcessorTestAccess::fallbackSamplePosition(*processor) == 48128,
          "missing sample field continues from last host position");
    clock.position = {};
    processor->processBlock(audio, midi);
    check(!processor->isTransportPlaying(), "losing host position stops hosted playback");
    processor->setPlayHead(nullptr);
    processor->releaseResources();
}

void testModifiedArrangementContextMenusDoNotEdit(const juce::File& output)
{
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
        for (const int target : { 0, 1, 2 })
        {
            auto processor = makeProcessorForWrapper(wrapper);
            auto& state = processor->projectState();
            state.ui.patternMode = target == 2;
            state.patterns[0].lanes = { bsl::LaneState::make(4) };
            auto& beat = state.patterns[0].lanes[0].beats[0];
            beat = bsl::BeatState::withSubdivision(3, 5, 0.37f);
            for (auto& slice : beat.slices) slice.enabled = true;
            auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
            editor->setSize(1280, 720);
            editor->setVisible(true);
            const auto point = target == 0 ? juce::Point<float>(580.0f, 80.0f)
                                           : juce::Point<float>(1190.0f, 146.0f);
            const auto popup = visualEvent(*editor, point, juce::ModifierKeys::rightButtonModifier
                                                           | juce::ModifierKeys::shiftModifier);
            juce::PopupMenu::dismissAllActiveMenus();
            check(juce::Component::getCurrentlyModalComponent() == nullptr, "context menu fixture starts without an active menu");
            editor->mouseDown(popup);
            check(beat.slices.size() == 3 && beat.slices[0].enabled
                      && beat.slices[0].padIndex == 5 && beat.slices[0].velocity == 0.37f
                      && !processor->projectEditor().canUndo(),
                  "Shift-right-click on bar header, bar pad or pattern preserves notes and history");
            auto* menu = juce::Component::getCurrentlyModalComponent();
            check(menu != nullptr,
                  "Shift-right-click on bar header, bar pad or pattern opens its context menu");
            if (menu != nullptr && wrapper == juce::AudioProcessor::wrapperType_Standalone && target != 1)
                saveVisual(*menu, output, target == 0 ? "modified-bar-context.png" : "modified-pattern-context.png");
            juce::PopupMenu::dismissAllActiveMenus();
            editor->mouseUp(popup);
            if (target != 2)
            {
                const auto reset = visualEvent(*editor, point, juce::ModifierKeys::leftButtonModifier
                                                              | juce::ModifierKeys::shiftModifier);
                editor->mouseDown(reset);
                editor->mouseUp(reset);
                check(!beat.slices[0].enabled && processor->projectEditor().undo(),
                      "Shift-left-click still clears bar contents with undo");
                const auto& restored = processor->projectState().patterns[0].lanes[0].beats[0];
                check(restored.slices.size() == 3 && restored.slices[0].enabled
                          && restored.slices[0].padIndex == 5 && restored.slices[0].velocity == 0.37f
                          && !processor->projectEditor().canUndo(),
                      "one undo restores bar music after Shift-left-click");
            }
        }
}

void testKitAuditionToggleAcrossTransports(const juce::File& output)
{
    // Manual p15: pad selection always works; Trigger During Playback only
    // controls auditioning while the transport is running.
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    for (const bool playing : { false, true })
    for (const bool allowDuringPlayback : { false, true })
    {
        struct Clock final : juce::AudioPlayHead
        {
            PositionInfo info;
            juce::Optional<PositionInfo> getPosition() const override { return info; }
        } clock;
        clock.info.setIsPlaying(playing);
        clock.info.setBpm(120.0);
        auto processor = makeProcessorForWrapper(wrapper);
        auto state = makeBypassTestProject(1);
        state.ui.selectedPad = 0;
        state.global.auditionDuringPlayback = !allowDuringPlayback;
        const auto encoded = bsl::statecodec::encode(state);
        processor->setStateInformation(encoded.getData(), static_cast<int>(encoded.getSize()));
        processor->disableNonMainBuses();
        processor->setRateAndBufferSizeDetails(48000, 256);
        processor->prepareToPlay(48000, 256);
        processor->setPlayHead(&clock);
        if (playing) processor->playStandalone();
        else processor->stopStandalone();
        settleMainGain(*processor, 256);
        check(processor->isTransportPlaying() == playing, "audition fixture has expected transport state");
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        auto* toggle = childWithId<juce::TextButton>(*editor, "kit.audition");
        auto* pad = childWithId<juce::TextButton>(*editor, "pad.1");
        check(toggle != nullptr && pad != nullptr, "Kit exposes audition toggle and pad");
        if (toggle != nullptr && pad != nullptr)
        {
            toggle->onClick();
            check(processor->projectState().global.auditionDuringPlayback == allowDuringPlayback,
                  "Kit audition control changes playback audition preference");
            // UI state follows the ordinary display timer after the click.
            BeatScholarLinuxEditorTestAccess::tick(*editor);
            if (!playing)
                for (const int width : { 960, 1280 })
                {
                    editor->setSize(width, width * 720 / 1280);
                    check(toggle->getToggleState() == allowDuringPlayback,
                          "Kit audition indicator follows the playback audition preference");
                    const auto name = juce::String(wrapper == juce::AudioProcessor::wrapperType_Standalone
                                                      ? "standalone-" : "vst3-")
                                    + juce::String(width) + (allowDuringPlayback ? "-on.png" : "-off.png");
                    saveVisual(*editor, output, name.toRawUTF8());
                }
            pad->onClick();
            check(processor->projectState().ui.selectedPad == 1,
                  "pad selection works even when playback audition is disabled");
            juce::AudioBuffer<float> audio(processor->getTotalNumOutputChannels(), 256);
            audio.clear();
            juce::MidiBuffer midi;
            processor->processBlock(audio, midi);
            const float peak = audio.getMagnitude(0, audio.getNumSamples());
            check((!playing || allowDuringPlayback) ? peak > 0.001f : peak < 1.0e-7f,
                  "pad click is audible exactly when stopped or playback audition is enabled");
        }
        editor.reset();
        processor->setPlayHead(nullptr);
        processor->releaseResources();
    }
}

void testSelectedPadSoloMutePointerAudio(const juce::File& output)
{
    // Manual p16: Sounds Module S/M applies to the selected drum. Exercise
    // pointer input through the editor and the published processor snapshot.
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    for (const int width : { 960, 1280 })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        auto state = makeBypassTestProject(1);
        state.ui.selectedPad = 1;
        state.global.auxEnabled = false;
        state.global.masterEnabled = false;
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->disableNonMainBuses();
        processor->setRateAndBufferSizeDetails(48000, 256);
        processor->prepareToPlay(48000, 256);
        settleMainGain(*processor, 256);
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 9 / 16);
        editor->setVisible(true);
        juce::TextButton* solo = nullptr;
        juce::TextButton* mute = nullptr;
        for (auto* child : editor->getChildren())
            if (auto* button = dynamic_cast<juce::TextButton*>(child))
            {
                if (button->getButtonText() == "S") solo = button;
                if (button->getButtonText() == "M") mute = button;
            }
        auto* padZero = childWithId<juce::TextButton>(*editor, "pad.0");
        auto* padOne = childWithId<juce::TextButton>(*editor, "pad.1");
        check(solo != nullptr && mute != nullptr && padZero != nullptr && padOne != nullptr,
              "selected drum exposes Solo, Mute and both fixture pad controls");
        if (solo == nullptr || mute == nullptr || padZero == nullptr || padOne == nullptr)
        {
            editor.reset();
            processor->releaseResources();
            continue;
        }
        const auto click = [&](juce::TextButton* button) {
            check(editor->getComponentAt(button->getBounds().getCentre()) == button,
                  "selected drum control is visible and reachable by pointer");
            const auto event = visualEvent(*editor, button->getBounds().getCentre().toFloat())
                .getEventRelativeTo(button);
            static_cast<juce::Component*>(button)->mouseDown(event);
            static_cast<juce::Component*>(button)->mouseUp(event);
            BeatScholarLinuxEditorTestAccess::tick(*editor);
        };
        const auto audible = [&](int note) {
            juce::AudioBuffer<float> audio(processor->getTotalNumOutputChannels(), 256);
            audio.clear();
            juce::MidiBuffer midi;
            // Remove previous fixture voices before each independent note probe.
            midi.addEvent(juce::MidiMessage::allSoundOff(1), 0);
            midi.addEvent(juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(100)), 1);
            processor->processBlock(audio, midi);
            return audio.getMagnitude(0, audio.getNumSamples()) > 0.001f;
        };
        const auto name = juce::String(wrapper == juce::AudioProcessor::wrapperType_Standalone
                                          ? "standalone-" : "vst3-") + juce::String(width);
        check(audible(36) && audible(38), "both synthetic fixture pads sound before S/M edits");
        click(solo);
        check(solo->getToggleState() && processor->projectState().kit.pads[1].solo
                  && !processor->projectState().kit.pads[0].solo,
              "Solo pointer click changes only the selected drum and its indicator");
        check(!audible(36) && audible(38), "Solo pointer edit suppresses only the other pad's audio");
        saveVisual(*editor, output, (name + "-solo.png").toRawUTF8());
        click(solo);
        check(!solo->getToggleState() && !processor->projectState().kit.pads[1].solo
                  && audible(36) && audible(38),
              "second Solo click restores both pads' audio");
        click(mute);
        check(mute->getToggleState() && processor->projectState().kit.pads[1].muted
                  && !processor->projectState().kit.pads[0].muted,
              "Mute pointer click changes only the selected drum and its indicator");
        check(audible(36) && !audible(38), "Mute pointer edit suppresses only the selected pad's audio");
        saveVisual(*editor, output, (name + "-mute.png").toRawUTF8());
        click(padZero);
        check(processor->projectState().ui.selectedPad == 0 && !solo->getToggleState()
                  && !mute->getToggleState() && processor->projectState().kit.pads[1].muted,
              "selecting another drum refreshes S/M without changing the muted drum");
        click(padOne);
        check(processor->projectState().ui.selectedPad == 1 && mute->getToggleState(),
              "returning to the muted drum restores its Mute indicator");
        click(mute);
        check(!mute->getToggleState() && !processor->projectState().kit.pads[1].muted
                  && audible(36) && audible(38),
              "second Mute click restores both pads' audio");
        editor.reset();
        processor->releaseResources();
    }
}

void testStandaloneTransportIgnoresDeviceClock(const juce::File& output)
{
    struct DeviceClock final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    } clock;
    // AudioProcessorPlayer reports device time, but supplies no musical
    // transport or tempo. Its default isPlaying is false, even after Play.
    clock.info.setTimeInSamples(96000);
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_Standalone);
    auto state = makeBypassTestProject(0);
    state.global.sequencerEnabled = true;
    state.global.beatsPerMinute = 120.0;
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    for (auto& beat : state.patterns[0].lanes[0].beats)
        beat.slices[0].enabled = true;
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    processor->disableNonMainBuses();
    processor->setRateAndBufferSizeDetails(48000, 480);
    processor->prepareToPlay(48000, 480);
    processor->setPlayHead(&clock);
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    auto* play = childWithId<juce::TextButton>(*editor, "toolbar.play");
    auto* stop = childWithId<juce::TextButton>(*editor, "toolbar.stop");
    check(play != nullptr && play->isVisible() && !play->getBounds().isEmpty() && stop != nullptr && stop->isVisible() && !stop->getBounds().isEmpty(),
          "standalone exposes the manual's shared Play/Pause control and Stop");
    if (play == nullptr || stop == nullptr) return;
    check(play->isEnabled() && stop->isEnabled(), "standalone Play and Stop remain active");
    auto* tempo = childWithId<juce::Slider>(*editor, "toolbar.bpm");
    check(tempo && tempo->isVisible() && tempo->isEnabled(),
          "standalone retains an editable BPM control");
    const auto refreshTransport = [&](bool playing) {
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + 1000.0;
        do
        {
            juce::Thread::sleep(10);
            juce::Timer::callPendingTimersSynchronously();
            if (play->getToggleState() == playing
                && play->getTitle() == (playing ? "Pause" : "Play")) return;
        }
        while (juce::Time::getMillisecondCounterHiRes() < deadline);
    };
    juce::AudioBuffer<float> audio(2, 480);
    juce::MidiBuffer midi;
    const auto render = [&] {
        midi.clear();
        processor->processBlock(audio, midi);
        int notes = 0;
        for (const auto event : midi) notes += event.getMessage().isNoteOn();
        clock.info.setTimeInSamples(*clock.info.getTimeInSamples() + 480);
        return notes;
    };
    processor->stopStandalone();
    settleMainGain(*processor, 480);
    check(!editor->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey,
              juce::ModifierKeys::ctrlModifier, ' ')) && !processor->isStandalonePlaying(),
          "modified Space is not the standalone transport shortcut");
    check(editor->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)),
          "Presets & Kits tutorial: standalone Space starts playback");
    check(render() == 1 && processor->isTransportPlaying(),
          "standalone Play starts the sequencer despite a stopped device playhead");
    check(audio.getMagnitude(0, audio.getNumSamples()) > 0.01f,
          "standalone sequencer reaches the main audio output");
    refreshTransport(true);
    check(play->getToggleState() && play->getTitle() == "Pause",
          "playing transport identifies its shared button as Pause");
    saveVisual(*editor, output, "standalone-transport-playing.png");
    check(editor->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)),
          "standalone Space pauses playback");
    refreshTransport(false);
    check(!play->getToggleState() && play->getTitle() == "Play",
          "paused transport identifies its shared button as Play");
    saveVisual(*editor, output, "standalone-transport-paused.png");
    for (int block = 0; block < 60; ++block)
        check(render() == 0 && !processor->isTransportPlaying(),
              "standalone Pause stops sequencing while the device clock advances");
    check(editor->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey)),
          "standalone Space resumes playback");
    // Shared playback chases a held slice on resume, then preserves its grid.
    // The hosted original capture below establishes that lifecycle; it does
    // not independently establish the original standalone transport caller.
    check(render() == 1, "standalone Resume retriggers the paused active slice");
    check(!midi.isEmpty() && (*midi.begin()).samplePosition == 0,
          "standalone Resume retrigger occurs at callback start");
    for (int block = 0; block < 48; ++block)
        check(render() == 0, "standalone Resume preserves the paused musical position");
    check(render() == 1, "standalone tempo uses the local 120 BPM quarter-note interval");
    stop->onClick();
    check(render() == 0 && !processor->isTransportPlaying(), "standalone Stop halts transport");
    play->onClick();
    check(render() == 1, "standalone Play after Stop restarts at beat one");
    auto* sound = childWithId<juce::Slider>(*editor, "sound.0");
    check(sound != nullptr, "locate numeric-entry control");
    if (sound != nullptr)
    {
        editor->mouseDoubleClick(visualEvent(*editor, sound->getBounds().getCentre().toFloat()));
        auto* entry = childWithId<juce::TextEditor>(*editor, "control.value");
        check(entry != nullptr && entry->isVisible(), "numeric entry opens during playback");
        check(!editor->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey))
                  && processor->isStandalonePlaying(),
              "Space in numeric entry does not toggle transport");
        if (entry != nullptr) entry->onEscapeKey();
    }
    processor->setPlayHead(nullptr);
    processor->releaseResources();
}

void testStandaloneClockKeepsExactBeatBoundaries()
{
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_Standalone);
    auto state = bsl::ProjectState::makeDefault();
    state.global.samplerEnabled = false;
    state.global.beatsPerMinute = 100.0;
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    for (auto& beat : state.patterns[0].lanes[0].beats)
        beat = bsl::BeatState::withSubdivision(1, 0, 0.8f);
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    processor->setRateAndBufferSizeDetails(48000, 64);
    processor->prepareToPlay(48000, 64);
    processor->playStandalone();
    juce::AudioBuffer<float> audio(2, 64);
    juce::MidiBuffer midi;
    std::vector<int> onsets;
    for (int block = 0; block < 2251; ++block)
    {
        midi.clear();
        processor->processBlock(audio, midi);
        for (const auto event : midi)
            if (event.getMessage().isNoteOn())
                onsets.push_back(block * 64 + event.samplePosition);
    }
    check(onsets == std::vector<int>{ 0, 28800, 57600, 86400, 115200, 144000 },
          "standalone clock keeps exact 100 BPM beat boundaries across pattern wraps");
    processor->releaseResources();
}

void testStandalonePausePreservesPositionAcrossTempoChange()
{
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_Standalone);
    auto state = bsl::ProjectState::makeDefault();
    state.global.samplerEnabled = false;
    state.global.beatsPerMinute = 120.0;
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    for (auto& beat : state.patterns[0].lanes[0].beats)
        beat = bsl::BeatState::withSubdivision(1, 0, 0.8f);
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    processor->setRateAndBufferSizeDetails(48000, 480);
    processor->prepareToPlay(48000, 480);
    processor->playStandalone();
    juce::AudioBuffer<float> audio(2, 480);
    juce::MidiBuffer midi;
    const auto render = [&] {
        midi.clear();
        processor->processBlock(audio, midi);
    };
    for (int block = 0; block < 25; ++block) render();
    processor->pauseStandalone();
    render();
    check(std::abs(BeatScholarLinuxProcessorTestAccess::fallbackQuarterNotePosition(*processor) - 0.5) < 1e-9,
          "standalone Pause freezes musical position at half a quarter note");
    auto* bpm = processor->parameters().getParameter("bpm");
    bpm->setValueNotifyingHost(bpm->convertTo0to1(60.0f));
    render();
    check(std::abs(BeatScholarLinuxProcessorTestAccess::fallbackQuarterNotePosition(*processor) - 0.5) < 1e-9,
          "changing BPM while paused preserves the accumulated musical position");
    processor->playStandalone();
    std::vector<int> positiveOnsets;
    for (int block = 0; block < 60; ++block)
    {
        render();
        for (const auto event : midi)
            if (event.getMessage().isNoteOn() && block * 480 + event.samplePosition > 0)
                positiveOnsets.push_back(block * 480 + event.samplePosition);
    }
    check(positiveOnsets == std::vector<int>{ 24000 },
          "standalone Resume at 60 BPM reaches the next beat after the remaining half quarter note");
    processor->releaseResources();
}

void testHostedPauseResumeMatchesCapturedLifecycle()
{
    struct HostClock final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    } clock;
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    auto state = makeBypassTestProject(0);
    state.global.sequencerEnabled = true;
    state.global.samplerEnabled = false;
    state.global.beatsPerMinute = 20.0;
    state.kit.pads[0].midiNote = 36;
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    state.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(1, 0, 64.0f / 127.0f);
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    processor->disableNonMainBuses();
    processor->setRateAndBufferSizeDetails(48000, 256);
    processor->prepareToPlay(48000, 256);
    processor->setPlayHead(&clock);
    clock.info.setBpm(20.0);
    juce::AudioBuffer<float> audio(2, 256);
    juce::MidiBuffer midi;
    // Original REAPER capture, 2026-11-14: actual callbacks are 256 frames.
    // REAPER rewinds buffered play position when pausing. Preserve that input,
    // repeated stopped callbacks, and MIDI note-off velocity in this replay.
    // Fields: capture phase, playing, callback start, offset, status, packed data.
    using Event = std::array<int, 6>;
    std::vector<Event> events;
    const auto render = [&](int phase, bool playing, int start) {
        clock.info.setIsPlaying(playing);
        clock.info.setTimeInSamples(start);
        clock.info.setPpqPosition(start / 48000.0 * 20.0 / 60.0);
        midi.clear();
        processor->processBlock(audio, midi);
        for (const auto metadata : midi)
        {
            const auto message = metadata.getMessage();
            if (message.isNoteOnOrOff())
            {
                const auto* data = message.getRawData();
                events.push_back({ phase, playing ? 1 : 0, start, metadata.samplePosition,
                                   data[0], data[1] | (data[2] << 8) });
            }
        }
    };
    render(1, false, 0);
    for (int start = 0; start <= 23552; start += 256) render(1, true, start);
    for (int block = 0; block < 1385; ++block) render(2, false, 23040);
    render(3, false, 23040);
    for (int start = 23040; start <= 179712; start += 256) render(3, true, start);
    check(events == std::vector<Event> {
              {1, 1, 0, 0, 144, 16420}, {2, 0, 23040, 0, 128, 16420},
              {3, 1, 23040, 0, 144, 16420}, {3, 1, 141056, 64, 128, 16420}},
          "captured hosted Pause releases once; Resume retriggers once and retains the original gate end");
    processor->setPlayHead(nullptr);
    processor->releaseResources();
}

void testHostedTransportRemainsHostControlled(const juce::File& output)
{
    struct HostClock final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    } clock;
    clock.info.setTimeInSamples(0);
    clock.info.setPpqPosition(0.0);
    clock.info.setBpm(120.0);
    clock.info.setIsPlaying(false);
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    check(processor->getTailLengthSeconds() == 0.0,
          "hosted tail metadata matches the original VST3 zero-second declaration");
    auto state = makeBypassTestProject(0);
    state.global.sequencerEnabled = true;
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    for (auto& beat : state.patterns[0].lanes[0].beats)
        beat.slices[0].enabled = true;
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    processor->disableNonMainBuses();
    processor->setRateAndBufferSizeDetails(48000, 480);
    processor->prepareToPlay(48000, 480);
    processor->setPlayHead(&clock);
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    auto* play = childWithId<juce::TextButton>(*editor, "toolbar.play");
    auto* pause = childWithId<juce::TextButton>(*editor, "toolbar.pause");
    auto* stop = childWithId<juce::TextButton>(*editor, "toolbar.stop");
    check(play != nullptr && stop != nullptr && pause != nullptr,
          "hosted editor retains its transport controls");
    if (play == nullptr || pause == nullptr || stop == nullptr) return;
    check(!play->isEnabled() && !pause->isEnabled() && !stop->isEnabled(),
          "manual p9 transport controls are inactive in a VST host");
    processor->stopStandalone();
    play->onClick();
    check(!processor->isStandalonePlaying(),
          "hosted Play callback cannot create a fictitious standalone playing state");
    check(!editor->keyPressed(juce::KeyPress(juce::KeyPress::spaceKey))
              && !processor->isStandalonePlaying(),
          "hosted Space remains available to the DAW transport");
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 100.0;
    do
    {
        juce::Thread::sleep(10);
        juce::Timer::callPendingTimersSynchronously();
    }
    while (juce::Time::getMillisecondCounterHiRes() < deadline);
    check(!play->getToggleState() && play->getTitle() == "Play",
          "hosted transport does not show a false standalone Pause state");
    juce::AudioBuffer<float> audio(2, 480);
    juce::MidiBuffer midi;
    const auto render = [&] {
        midi.clear();
        processor->processBlock(audio, midi);
        int notes = 0;
        for (const auto event : midi) notes += event.getMessage().isNoteOn();
        return notes;
    };
    check(render() == 0 && !processor->isTransportPlaying(),
          "stopped host keeps hosted sequencing stopped");
    clock.info.setIsPlaying(true);
    check(render() == 1 && processor->isTransportPlaying(),
          "host Play starts sequencing while plugin transport controls are inactive");
    // Even direct callback delivery must not change the processor's local
    // transport state; only the host clock controls VST sequencing.
    processor->playStandalone();
    pause->onClick();
    check(processor->isStandalonePlaying(), "hosted Pause callback cannot alter local transport state");
    stop->onClick();
    check(processor->isStandalonePlaying(), "hosted Stop callback cannot alter local transport state");
    processor->stopStandalone();
    clock.info.setIsPlaying(false);
    check(render() == 0 && !processor->isTransportPlaying(),
          "host Stop halts hosted sequencing");
    auto* tempo = childWithId<juce::Slider>(*editor, "toolbar.bpm");
    check(tempo && tempo->isVisible() && !tempo->isEnabled(),
          "hosted BPM stays visible as a read-only host-tempo display");
    if (tempo)
    {
        const auto storedBpm = processor->parameters().getRawParameterValue("bpm")->load();
        const auto projectBpm = processor->projectState().global.beatsPerMinute;
        for (const double hostBpm : { 120.0, 137.25, 350.0, 15.0 })
        {
            clock.info.setBpm(hostBpm);
            render();
            const auto until = juce::Time::getMillisecondCounterHiRes() + 100.0;
            do {
                juce::Thread::sleep(10);
                juce::Timer::callPendingTimersSynchronously();
            } while (juce::Time::getMillisecondCounterHiRes() < until);
            check(std::abs(tempo->getValue() - hostBpm) < 0.01,
                  "hosted BPM follows fractional and out-of-standalone-range host tempos");
        }
        const auto centre = tempo->getBounds().getCentre().toFloat();
        editor->mouseDown(visualEvent(*editor, centre, juce::ModifierKeys::altModifier));
        editor->mouseUp(visualEvent(*editor, centre));
        editor->mouseDoubleClick(visualEvent(*editor, centre).getEventRelativeTo(tempo));
        auto* input = childWithId<juce::TextEditor>(*editor, "control.value");
        check(!input || !input->isVisible(), "disabled host BPM cannot open numeric editing");
        check(std::abs(tempo->getValue() - 15.0) < 0.01
                  && processor->parameters().getRawParameterValue("bpm")->load() == storedBpm
                  && processor->projectState().global.beatsPerMinute == projectBpm
                  && !processor->projectEditor().canUndo(),
              "host BPM display and attempted edits never write the standalone tempo or history");
    }
    saveVisual(*editor, output, "hosted-transport.png");
    processor->setPlayHead(nullptr);
    processor->releaseResources();
}

void testReferenceMapStripColours()
{
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(960, 540);
    editor->setVisible(true);
    auto* pad = childWithId<juce::TextButton>(*editor, "pad.8");
    auto* map = childWithId<juce::TextButton>(*editor, "kit.map");
    check(pad && map, "reference MAP strip controls exist");
    if (!pad || !map) return;
    const auto sample = [&] {
        return pad->createComponentSnapshot(pad->getLocalBounds()).getPixelAt(pad->getWidth() / 2, 6);
    };
    const auto near = [](juce::Colour actual, juce::Colour expected) {
        return std::abs(int(actual.getRed()) - int(expected.getRed())) <= 2
            && std::abs(int(actual.getGreen()) - int(expected.getGreen())) <= 2
            && std::abs(int(actual.getBlue()) - int(expected.getBlue())) <= 2;
    };
    check(near(sample(), juce::Colour(128, 50, 50)), "normal strip retains original pad colour");
    const auto normalPad = pad->createComponentSnapshot(pad->getLocalBounds());
    check(!near(normalPad.getPixelAt(pad->getWidth() / 2, 2), juce::Colour(128, 50, 50)),
          "reference pad strip leaves a gap below the top frame");
    map->onClick();
    check(near(sample(), juce::Colour(45, 29, 51)), "MAP strip matches original dimmed colour");
    map->onClick();
    check(near(sample(), juce::Colour(128, 50, 50)), "closing MAP restores strip colour");
}

void testReferenceToolbarLayout(const juce::File& output)
{
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    // Check cached geometry, not merely the look-and-feel's calculated layout.
    std::vector<std::string> initialSliderIds;
    for (auto* child : editor->getChildren())
        if (auto* slider = dynamic_cast<juce::Slider*>(child);
            slider != nullptr && slider->isVisible() && !slider->getBounds().isEmpty())
            initialSliderIds.push_back(slider->getComponentID().toStdString());
    check(initialSliderIds.size() >= 5, "initial layout covers visible slider controls");
    for (const auto& sliderId : initialSliderIds)
    {
        const auto* id = sliderId.c_str();
        auto fresh = std::make_unique<BeatScholarLinuxEditor>(*processor);
        auto* slider = childWithId<juce::Slider>(*fresh, id);
        check(slider != nullptr, std::string("initial layout control exists: ") + id);
        if (slider == nullptr)
            continue;
        const auto initial = slider->createComponentSnapshot(slider->getLocalBounds());
        fresh->setSize(1280, 720);
        fresh->setSize(960, 540);
        const auto resized = slider->createComponentSnapshot(slider->getLocalBounds());
        int changedPixels = 0;
        for (int y = 0; y < initial.getHeight(); ++y)
            for (int x = 0; x < initial.getWidth(); ++x)
                changedPixels += initial.getPixelAt(x, y) != resized.getPixelAt(x, y);
        check(changedPixels == 0, std::string("initial layout matches resized: ") + id);
    }
    editor->setSize(960, 540);
    editor->setVisible(true);
    // Measured original 1.6.2 centres in the 960px client, with its x=160 origin removed.
    struct Target { const char* id; float x; };
    const Target targets[] = {
        { "toolbar.stop", 430.0f }, { "toolbar.play", 483.0f },
        { "toolbar.bpm", 543.0f }, { "brush.drum", 612.0f },
        { "brush.dice", 759.0f }
    };
    for (const auto& target : targets)
    {
        auto* control = childWithId<juce::Component>(*editor, target.id);
        check(control != nullptr, "reference toolbar control exists");
        if (control)
            check(std::abs(control->getBounds().getCentreX() - target.x) <= 1.0f,
                  "toolbar centre matches original capture");
    }
    auto* velocityBrush = childWithId<juce::Component>(*editor, "brush.velocity");
    auto* velocityValue = childWithId<juce::Component>(*editor, "toolbar.velocity");
    check(velocityBrush && velocityValue
              && !velocityBrush->getBounds().intersects(velocityValue->getBounds()),
          "velocity brush and numeric value have distinct hit areas");
    if (auto* velocity = childWithId<juce::Slider>(*editor, "toolbar.velocity"))
    {
        const auto layout = velocity->getLookAndFeel().getSliderLayout(*velocity);
        check(layout.sliderBounds.getWidth() >= 20,
              "960px velocity readout has room for three MIDI digits");
    }
    if (auto* swing = childWithId<juce::Slider>(*editor, "toolbar.swing"))
    {
        const auto layout = swing->getLookAndFeel().getSliderLayout(*swing);
        check(layout.sliderBounds.getWidth() == swing->getWidth(),
              "reference Swing rail spans the full control width");
        check(std::abs(swing->getBounds().getCentreY() - 32) <= 1,
              "reference Swing rail sits below its label at 960px");
    }
    saveVisual(*editor, output, "reference-toolbar-layout.png");
    editor->setSize(1280, 720);
    // The subdivision dropdown starts at x=878. Its first pixel must reach
    // the editor's menu handler, rather than selecting the slicer brush.
    check(editor->getComponentAt(878, 31) == editor.get(),
          "subdivision dropdown left edge reaches its menu handler");
    auto* slicer = childWithId<juce::Component>(*editor, "brush.slicer");
    check(slicer && editor->getComponentAt(877, 31) == slicer,
          "slicer brush retains the adjacent hit area");
}

void testReferenceVelocityColours(const juce::File& output)
{
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    auto state = makeBypassTestProject(0);
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    auto& beat = state.patterns[0].lanes[0].beats[0];
    beat = bsl::BeatState::withSubdivision(2, 4, 0.8f);
    beat.slices[0].enabled = beat.slices[1].enabled = true;
    beat.slices[0].velocity = 0.1f;
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    const auto image = editor->createComponentSnapshot(editor->getLocalBounds());
    // Original 1.6.2 stopped yellow sectors at velocity .1 and .8.
    const auto near = [](juce::Colour actual, juce::Colour expected) {
        return std::abs(int(actual.getRed()) - int(expected.getRed())) <= 3
            && std::abs(int(actual.getGreen()) - int(expected.getGreen())) <= 3
            && std::abs(int(actual.getBlue()) - int(expected.getBlue())) <= 3;
    };
    check(near(image.getPixelAt(148, 313), juce::Colour(84, 71, 53)),
          "low-velocity slice matches original dim colour");
    check(near(image.getPixelAt(244, 313), juce::Colour(170, 140, 60)),
          "normal-velocity slice matches original pad hue and brightness");
    saveVisual(*editor, output, "reference-velocity-colours.png");
}

void testHeldSliceActivityDoesNotFillQueue()
{
    struct HostClock final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    } clock;
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    auto state = makeBypassTestProject(0);
    state.global.sequencerEnabled = true;
    state.global.samplerEnabled = false;
    state.global.swingPercent = 0.0;
    state.patterns[0].lanes.assign(bsl::maximumLaneCount, bsl::LaneState::make(4));
    for (auto& lane : state.patterns[0].lanes)
        for (auto& beat : lane.beats)
            beat.slices[0].enabled = true;
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    processor->disableNonMainBuses();
    processor->setRateAndBufferSizeDetails(48000, 64);
    processor->prepareToPlay(48000, 64);
    processor->setPlayHead(&clock);
    clock.info.setBpm(120.0);
    clock.info.setIsPlaying(true);
    juce::AudioBuffer<float> audio(2, 64);
    juce::MidiBuffer midi;
    for (int start = 0; start < 9600; start += 64)
    {
        clock.info.setTimeInSamples(start);
        clock.info.setPpqPosition(static_cast<double>(start) / 24000.0);
        midi.clear();
        processor->processBlock(audio, midi);
    }
    check(processor->playbackActivityCount() == 32,
          "16 held lanes enqueue one pad hit and one sector each during a 200ms UI stall at 64 samples");
    BeatScholarLinuxProcessor::PlaybackActivity activity;
    while (processor->takePlaybackActivity(activity)) {}
    processor->requestPlaybackActivityRefresh();
    clock.info.setTimeInSamples(9600);
    clock.info.setPpqPosition(0.4);
    midi.clear();
    processor->processBlock(audio, midi);
    check(processor->playbackActivityCount() == 16,
          "editor refresh republishes each held sector without replaying pad hits");
    while (processor->takePlaybackActivity(activity))
        check(!activity.flashPad && activity.endFrame == 24000,
              "refreshed sector retains its original boundary");
    clock.info.setBpm(60.0);
    clock.info.setTimeInSamples(9664);
    clock.info.setPpqPosition(9664.0 / 24000.0);
    midi.clear();
    processor->processBlock(audio, midi);
    check(processor->playbackActivityCount() == 16,
          "live tempo change updates all held boundaries despite coalescing");
    while (processor->takePlaybackActivity(activity))
        check(!activity.flashPad && activity.endFrame >= 38335 && activity.endFrame <= 38337,
              "tempo change holds each current sector until its new endpoint");
    processor->setPlayHead(nullptr);
    processor->releaseResources();
}

void testPadGlowFollowsRenderedAudio(const juce::File& output)
{
    using Access = BeatScholarLinuxEditorTestAccess;
    for (const auto wrapper : {juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3})
    {
        const auto directory = output.getChildFile(
            wrapper == juce::AudioProcessor::wrapperType_VST3 ? "vst3" : "standalone");
        check(directory.createDirectory().wasOk(), "create pad glow screenshots directory");
        auto processor = makeProcessorForWrapper(wrapper);
        auto state = makeBypassTestProject(0);
        state.ui.selectedPad = 0;
        state.global.auxEnabled = state.global.masterEnabled = false;
        auto& sound = state.kit.pads[0];
        sound.oneShot = false;
        sound.filterEnabled = false;
        sound.hpfBypass = true;
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->disableNonMainBuses();
        processor->setRateAndBufferSizeDetails(48000, 480);
        processor->prepareToPlay(48000, 480);
        processor->stopStandalone();
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        editor->setVisible(true);
        check(Access::glowInterval(*editor) == 10, "pad glow uses the native 10ms timer independently of slices");
        const auto snapshot = [&] { return editor->createComponentSnapshot(editor->getLocalBounds()); };
        const auto idle = snapshot();
        saveVisual(*editor, directory, "pad-idle.png");
        juce::AudioBuffer<float> audio(2, 480);
        juce::MidiBuffer midi;
        midi.addEvent(juce::MidiMessage::noteOn(1, 36, juce::uint8(127)), 0);
        processor->processBlock(audio, midi);
        check(!processor->isTransportPlaying() && processor->padGlowRms(0) > 0.1f,
              "incoming MIDI publishes audio-derived pad RMS while transport is stopped");
        Access::tickGlow(*editor);
        check(Access::padGlow(*editor, 0) == 0.0f, "native reader publishes the previous ramp before retargeting");
        Access::tickGlow(*editor);
        const float hitAlpha = Access::padGlow(*editor, 0);
        check(hitAlpha > 0.5f && hitAlpha <= 1.0f, "audio-derived pad glow is not capped at half opacity");
        Access::tick(*editor);
        check(Access::padGlow(*editor, 0) == hitAlpha && Access::padGlow(*editor, 1) == 0.0f,
              "stopped sequencer display neither clears the sounding pad nor lights another pad");
        auto* pad = childWithId<juce::TextButton>(*editor, "pad.0");
        check(pad != nullptr, "sounding pad is visible");
        if (pad)
        {
            const auto lit = snapshot();
            const auto padPoint = pad->getBounds().getTopLeft() + juce::Point<int>(6, pad->getHeight() / 2);
            check(lit.getPixelAt(padPoint.x, padPoint.y) != idle.getPixelAt(padPoint.x, padPoint.y),
                  "incoming MIDI visibly lights its instrument pad");
            check(lit.getPixelAt(410, 605) != idle.getPixelAt(410, 605),
                  "incoming MIDI visibly lights the selected sample body");
        }
        saveVisual(*editor, directory, "pad-midi-hit.png");
        for (int block = 0; block < 12; ++block)
        {
            midi.clear();
            processor->processBlock(audio, midi);
        }
        check(processor->padGlowRms(0) == 0.0f, "finished sample replaces RMS with zero");
        Access::tickGlow(*editor);
        check(Access::padGlow(*editor, 0) == hitAlpha, "native release first advances the prior rise");
        Access::tickGlow(*editor);
        const auto releasedAlpha = Access::padGlow(*editor, 0);
        check(std::abs(releasedAlpha / hitAlpha - std::pow(0.5f, 1.0f / 6.57881165f)) < 1e-5f,
              "pad release follows the measured two-step reader and alpha transfer");
        for (int tick = 0; tick < 100; ++tick) Access::tickGlow(*editor);
        check(Access::padGlow(*editor, 0) < 0.0001f, "pad release settles without stale event lighting");
        processor->triggerPad(0, 1.0f);
        midi.clear();
        processor->processBlock(audio, midi);
        Access::tickGlow(*editor);
        Access::tickGlow(*editor);
        check(Access::padGlow(*editor, 0) > 0.5f, "pad audition also lights while transport is stopped");
        saveVisual(*editor, directory, "pad-audition-hit.png");
        // Distinguish full-range paint from the previous 0.5 alpha cap.
        BeatScholarLinuxProcessorTestAccess::setPadGlowRms(*processor, 0, 1.0f);
        Access::tickGlow(*editor);
        Access::tickGlow(*editor);
        if (pad)
        {
            const auto full = pad->createComponentSnapshot(pad->getLocalBounds());
            check(full.getPixelAt(6, pad->getHeight() / 2) == pad->findColour(juce::TextButton::buttonOnColourId),
                  "unity RMS paints the complete pad colour");
        }
        for (const int frameCount : {0, 481})
        {
            for (std::size_t index = 0; index < bsl::padCount; ++index)
                BeatScholarLinuxProcessorTestAccess::setPadGlowRms(*processor, index, 1.0f);
            juce::AudioBuffer<float> rejectedBlock(2, frameCount);
            midi.clear();
            processor->processBlock(rejectedBlock, midi);
            bool sourcesCleared = true;
            for (std::size_t index = 0; index < bsl::padCount; ++index)
                sourcesCleared = sourcesCleared && processor->padGlowRms(index) == 0.0f;
            check(sourcesCleared, "empty and oversized audio callbacks clear all pad glow sources");
        }
        BeatScholarLinuxProcessorTestAccess::setPadGlowRms(*processor, 0, 1.0f);
        editor.reset();
        processor->releaseResources();
        check(processor->padGlowRms(0) == 0.0f, "releasing audio resources clears the published glow source");
    }
}

void testPlaybackLightingFollowsHostTriggers(const juce::File& output, bool factorySample = false)
{
    check(output.createDirectory().wasOk(), "create playback lighting screenshot directory");
    struct HostClock final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    } clock;
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    auto state = makeBypassTestProject(0);
    state.global.sequencerEnabled = true;
    state.global.samplerEnabled = false; // MIDI-only sequencing must still animate.
    state.global.swingPercent = 50.0;
    state.global.swingReference = bsl::SwingReference::quarter;
    state.ui.selectedPad = 0;
    if (factorySample)
        state.kit.pads[0].customSamples = {};
    state.patterns[0].lanes = { bsl::LaneState::make(4) };
    for (auto& beat : state.patterns[0].lanes[0].beats)
        beat.slices[0].enabled = false;
    auto& firstBeat = state.patterns[0].lanes[0].beats[0];
    firstBeat = bsl::BeatState::withSubdivision(2, 0, 1.0f);
    firstBeat.slices[0].enabled = firstBeat.slices[1].enabled = true;
    firstBeat.slices[1].padIndex = 1;
    const auto bytes = bsl::statecodec::encode(state);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    processor->disableNonMainBuses();
    processor->setRateAndBufferSizeDetails(48000, 480);
    processor->prepareToPlay(48000, 480);
    processor->setPlayHead(&clock);
    clock.info.setBpm(120.0);
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    const auto snapshot = [&] { return editor->createComponentSnapshot(editor->getLocalBounds()); };
    const auto left = juce::Point<int>(148, 306), right = juce::Point<int>(244, 306);
    const auto colour = [](const juce::Image& image, juce::Point<int> p) { return image.getPixelAt(p.x, p.y); };
    const auto brighter = [&](const juce::Image& a, const juce::Image& b, juce::Point<int> p) {
        return colour(a, p).getPerceivedBrightness() > colour(b, p).getPerceivedBrightness() + 0.1f;
    };
    juce::AudioBuffer<float> audio(2, 480);
    juce::MidiBuffer midi;
    const auto render = [&](int start, bool playing, bool tick = true) {
        clock.info.setIsPlaying(playing);
        clock.info.setTimeInSamples(start);
        clock.info.setPpqPosition(static_cast<double>(start) / 24000.0);
        midi.clear();
        processor->processBlock(audio, midi);
        if (tick) BeatScholarLinuxEditorTestAccess::tick(*editor);
        int notes = 0;
        for (const auto event : midi) notes += event.getMessage().isNoteOn();
        check(audio.getMagnitude(0, audio.getNumSamples()) == 0.0f,
              "playback lighting does not depend on sampler audio");
        return notes;
    };
    render(0, false);
    const auto idle = snapshot();
    saveVisual(*editor, output, "playback-idle.png");
    check(render(0, true) == 1, "host start emits first slice note");
    const auto first = snapshot();
    const auto sampleBody = juce::Point<int>(factorySample ? 420 : 410, 605);
    check(similar(colour(first, sampleBody), colour(idle, sampleBody)),
          "MIDI-only sequencing leaves the silent sample body unlit");
    check(brighter(first, idle, left) && similar(colour(first, right), colour(idle, right)),
          "first MIDI trigger lights only its visible left slice");
    const auto activeColour = colour(first, left);
    check(std::abs(static_cast<int>(activeColour.getRed()) - activeColour.getGreen()) < 20
              && std::abs(static_cast<int>(activeColour.getBlue()) - activeColour.getGreen()) < 20,
          "active slice flashes neutral near-white like the original, not tinted pink");
    auto* pad = childWithId<juce::TextButton>(*editor, "pad.0");
    auto* secondPad = childWithId<juce::TextButton>(*editor, "pad.1");
    check(pad != nullptr && secondPad != nullptr, "playback pads are visible");
    juce::Point<int> padPoint, secondPadPoint;
    if (pad)
    {
        padPoint = pad->getBounds().getTopLeft() + juce::Point<int>(6, pad->getHeight() / 2);
        check(similar(colour(first, padPoint), colour(idle, padPoint)),
              "MIDI-only sequencing leaves the silent sampler pad unlit");
    }
    if (secondPad)
        secondPadPoint = secondPad->getBounds().getCentre() + juce::Point<int>(0, 12);
    saveVisual(*editor, output, "playback-first.png");
    bool secondTriggered = false;
    int next = 480;
    for (; next < 18000; next += 480)
    {
        const auto notes = render(next, true);
        if (next == 12000)
        {
            const auto held = snapshot();
            check(notes == 0 && similar(colour(held, right), colour(idle, right)),
                  "swing delays the visual trigger beyond the straight eighth note");
            check(colour(held, left) == colour(first, left),
                  "sounding slice holds full brightness past 150ms until its swung boundary");
            saveVisual(*editor, output, "playback-held.png");
        }
        if (notes != 0)
        {
            secondTriggered = true;
            break;
        }
    }
    check(secondTriggered && next > 12000, "swung second slice eventually triggers");
    const auto second = snapshot();
    check(similar(colour(second, sampleBody), colour(idle, sampleBody)),
          "another instrument trigger does not light the selected sample body");
    check(brighter(second, idle, right) && similar(colour(second, left), colour(idle, left)),
          "second slice lights fully as the first turns off without a fading overlap");
    if (secondPad)
        check(similar(colour(second, secondPadPoint), colour(idle, secondPadPoint)),
              "another MIDI-only trigger leaves its silent pad unlit");
    saveVisual(*editor, output, "playback-second.png");
    render(next + 480, false);
    const auto stopped = snapshot();
    check(similar(colour(stopped, sampleBody), colour(idle, sampleBody)),
          "host stop clears selected sample body lighting");
    check(similar(colour(stopped, left), colour(idle, left))
              && similar(colour(stopped, right), colour(idle, right)),
          "host stop clears all slice lighting immediately");
    if (pad)
        check(similar(colour(stopped, padPoint), colour(idle, padPoint)),
              "host stop clears sampler pad lighting");
    saveVisual(*editor, output, "playback-stopped.png");
    // Reproduce an audio restart between the timer's queue snapshot and its
    // state reads. The new hit must survive for the next display tick.
    const int pendingBeforeRestart = processor->playbackActivityCount();
    check(pendingBeforeRestart == 0, "stopped display has drained its activity queue");
    check(render(0, true, false) == 1, "interleaved host restart emits its first hit");
    BeatScholarLinuxEditorTestAccess::tickWithActivityCount(*editor, pendingBeforeRestart);
    check(processor->playbackActivityCount() == 2,
          "a hit arriving after the display snapshot stays queued");
    BeatScholarLinuxEditorTestAccess::tick(*editor);
    check(brighter(snapshot(), idle, left), "the next display tick lights the retained restart hit");
    render(480, false);
    // A stalled message thread keeps a still-current sector lit, but must not
    // replay its old pad hit or retain a sector past its end.
    render(0, true, false);
    for (int start = 480; start <= 9600; start += 480) render(start, true, false);
    BeatScholarLinuxEditorTestAccess::tick(*editor);
    check(colour(snapshot(), left) == colour(first, left)
              && similar(colour(snapshot(), sampleBody), colour(idle, sampleBody)),
          "delayed UI preserves a current slice hold without replaying its old pad hit");
    for (int start = 10080; start <= 20160; start += 480) render(start, true, false);
    BeatScholarLinuxEditorTestAccess::tick(*editor);
    check(similar(colour(snapshot(), left), colour(idle, left)) && brighter(snapshot(), idle, right),
          "delayed UI discards ended sectors and displays only the current sector");

    auto restState = state;
    restState.patterns[0].lanes[0].beats[0].slices[1].enabled = false;
    const auto restBytes = bsl::statecodec::encode(restState);
    processor->setStateInformation(restBytes.getData(), static_cast<int>(restBytes.getSize()));
    render(0, false);
    const auto restIdle = snapshot();
    auto* silentPad = childWithId<juce::TextButton>(*editor, "pad.1");
    check(silentPad != nullptr, "silent slice pad is visible");
    juce::Point<int> silentPadPoint;
    if (silentPad)
        silentPadPoint = silentPad->getBounds().getCentre() + juce::Point<int>(0, 12);
    check(render(0, true) == 1, "rest scenario emits its first sounding slice");
    bool restTriggered = false;
    int restFrame = 480;
    for (; restFrame < 18000; restFrame += 480)
    {
        const auto notes = render(restFrame, true);
        const auto current = snapshot();
        if (restFrame == 12000)
            check(notes == 0 && similar(colour(current, right), colour(restIdle, right)),
                  "swing delays the silent visual trigger beyond the straight eighth note");
        check(notes == 0, "silent slice never emits a MIDI note");
        if (brighter(current, restIdle, right))
        {
            restTriggered = true;
            break;
        }
    }
    check(restTriggered && restFrame > 12000, "swung silent slice eventually illuminates");
    const auto rest = snapshot();
    check(brighter(rest, restIdle, right) && similar(colour(rest, left), colour(restIdle, left)),
          "silent slice lights grey at the sounding slice boundary");
    if (silentPad)
        check(similar(colour(rest, silentPadPoint), colour(restIdle, silentPadPoint)),
              "silent slice does not flash its assigned pad");
    saveVisual(*editor, output, "playback-rest.png");
    for (int start = restFrame + 480; start < 23520; start += 480) render(start, true);
    check(colour(snapshot(), right) == colour(rest, right),
          "silent slice holds its exact grey until the end of its swung interval");
    render(18000, true); // Discontinuous seek directly into the rest.
    check(colour(snapshot(), right) == colour(rest, right)
              && similar(colour(snapshot(), left), colour(restIdle, left)),
          "seek into a silent slice restores the correct held sector immediately");

    // Hosts may destroy the editor while processing continues. Reopening must
    // discard expired activity yet still display the next host-triggered hit.
    editor.reset();
    render(0, true, false);
    for (int start = 480; start <= 9600; start += 480)
        render(start, true, false);
    editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    BeatScholarLinuxEditorTestAccess::tick(*editor);
    check(similar(colour(snapshot(), left), colour(restIdle, left)),
          "reopened hosted editor does not replay expired slice activity");
    check(render(10080, true) == 0, "editor reopen during a held sector does not retrigger a note");
    check(brighter(snapshot(), restIdle, left),
          "reopened editor restores the current sector on the next continuous audio block");
    check(render(0, true) == 1, "host seek after editor reopen emits its first note");
    check(brighter(snapshot(), restIdle, left),
          "reopened hosted editor lights the next host-triggered slice");
    if (auto* reopenedPad = childWithId<juce::TextButton>(*editor, "pad.0"))
    {
        const auto point = reopenedPad->getBounds().getTopLeft()
            + juce::Point<int>(6, reopenedPad->getHeight() / 2);
        check(similar(colour(snapshot(), point), colour(restIdle, point)),
              "reopened hosted editor keeps MIDI-only pads unlit");
    }
    else
        check(false, "reopened hosted editor retains its sampler pad");
    saveVisual(*editor, output, "playback-reopened.png");
    auto longState = state;
    longState.global.swingPercent = 0.0;
    longState.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(1, 0, 1.0f);
    longState.patterns[0].lanes[0].beats[0].slices[0].enabled = true;
    const auto longBytes = bsl::statecodec::encode(longState);
    processor->setStateInformation(longBytes.getData(), static_cast<int>(longBytes.getSize()));
    render(0, false);
    render(0, true);
    const auto longFirst = snapshot();
    processor->projectState().patterns[0].lanes[0].muted = true;
    processor->markProjectDirty();
    BeatScholarLinuxEditorTestAccess::tick(*editor);
    check(!BeatScholarLinuxEditorTestAccess::sliceLit(*editor, 0, 0, 0),
          "muting a lane clears its held sector immediately");
    render(480, true);
    processor->projectState().patterns[0].lanes[0].muted = false;
    processor->markProjectDirty();
    BeatScholarLinuxEditorTestAccess::tick(*editor);
    render(960, true);
    check(BeatScholarLinuxEditorTestAccess::sliceLit(*editor, 0, 0, 0),
          "unmuting a lane restores its current held sector without a seek or new hit");
    for (int start = 1440; start <= 23040; start += 480) render(start, true);
    check(colour(snapshot(), left) == colour(longFirst, left)
              && BeatScholarLinuxEditorTestAccess::sliceLit(*editor, 0, 0, 0),
          "whole-beat sector remains fully lit for nearly half a second");
    saveVisual(*editor, output, "playback-whole-beat-held.png");
    check(BeatScholarLinuxEditorTestAccess::displayInterval(*editor) == 10,
          "playback refresh matches the original 10 ms playhead listener");
    render(23520, false);
    check(BeatScholarLinuxEditorTestAccess::displayInterval(*editor) == 50,
          "idle display returns to 20Hz");

    auto shortState = longState;
    shortState.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(8, 0, 1.0f);
    shortState.patterns[0].lanes.push_back(shortState.patterns[0].lanes[0]);
    const auto shortBytes = bsl::statecodec::encode(shortState);
    processor->setStateInformation(shortBytes.getData(), static_cast<int>(shortBytes.getSize()));
    render(0, false);
    for (int start = 0; start < 23520; start += 480)
    {
        render(start, true);
        // Include exact block/slice boundaries: the final processed sample
        // must stay lit until the following callback supplies its successor.
        const int expected = (start + 479) / 3000;
        for (std::size_t lane = 0; lane < 2; ++lane)
            for (std::size_t slice = 0; slice < 8; ++slice)
                check(BeatScholarLinuxEditorTestAccess::sliceLit(*editor, lane, 0, slice)
                          == (static_cast<int>(slice) == expected),
                      "short sectors advance individually without tails in both simultaneous lanes");
    }
    saveVisual(*editor, output, "playback-short-slices.png");

    // Exercise JUCE's timer scheduling too: manually invoking tick() above
    // cannot detect a stopped timer or a callback routed to the wrong timer ID.
    // Hold the audio clock while the timer becomes due, then drain JUCE timers.
    // This checks registration and routing, not host message-loop latency.
    for (int slice = 0; slice < 8; ++slice)
    {
        render(slice * 3000, true, false);
        for (int poll = 0; poll < 8; ++poll)
        {
            juce::Thread::sleep(10);
            juce::Timer::callPendingTimersSynchronously();
        }
        for (std::size_t lane = 0; lane < 2; ++lane)
            for (std::size_t sector = 0; sector < 8; ++sector)
                check(BeatScholarLinuxEditorTestAccess::sliceLit(*editor, lane, 0, sector)
                          == (static_cast<int>(sector) == slice),
                      "scheduled JUCE timer advances the held sector in both lanes");
    }
    saveVisual(*editor, output, "playback-timer-dispatch.png");
    processor->setPlayHead(nullptr);
    processor->releaseResources();
}

void testMidiExportUsesTheActiveTempo(const juce::File& output)
{
    struct HostClock final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    } clock;
    clock.info.setBpm(140.0);
    clock.info.setIsPlaying(false);
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_VST3,
                                juce::AudioProcessor::wrapperType_Standalone })
    {
        auto processor = makeProcessorForWrapper(wrapper);
        processor->projectState().global.beatsPerMinute = 120.0;
        processor->disableNonMainBuses();
        processor->setRateAndBufferSizeDetails(48000, 480);
        processor->prepareToPlay(48000, 480);
        processor->setPlayHead(&clock);
        juce::AudioBuffer<float> audio(2, 480);
        juce::MidiBuffer messages;
        processor->processBlock(audio, messages);
        BeatScholarLinuxEditor editor(*processor);
        const auto directory = output.getChildFile(wrapper == juce::AudioProcessor::wrapperType_VST3
            ? "host-tempo-export" : "standalone-tempo-export");
        const auto file = editor.writePatternMidi(0, directory);
        juce::FileInputStream input(file);
        juce::MidiFile midi;
        check(input.openedOk() && midi.readFrom(input) && midi.getNumTracks() == 1,
              "tempo export produces a readable MIDI track");
        double exportedBpm = 0.0;
        if (midi.getNumTracks() == 1)
            for (int index = 0; index < midi.getTrack(0)->getNumEvents(); ++index)
            {
                const auto& event = midi.getTrack(0)->getEventPointer(index)->message;
                if (event.isTempoMetaEvent()) exportedBpm = 60.0 / event.getTempoSecondsPerQuarterNote();
            }
        const double expected = wrapper == juce::AudioProcessor::wrapperType_VST3 ? 140.0 : 120.0;
        check(std::abs(exportedBpm - expected) < 0.001,
              "MIDI tempo matches the host in a plugin and the saved tempo in standalone");
        check(processor->projectState().global.beatsPerMinute == 120.0
                  && processor->parameters().getRawParameterValue("bpm")->load() == 120.0f
                  && !processor->projectEditor().canUndo(),
              "exporting at host tempo leaves the saved tempo and edit history untouched");
        processor->setPlayHead(nullptr);
        processor->releaseResources();
    }
}

void testStandaloneRestoresMultiOutputAsStereo()
{
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                                juce::AudioProcessor::wrapperType_VST3 })
    {
        const bool standalone = wrapper == juce::AudioProcessor::wrapperType_Standalone;
        auto processor = makeProcessorForWrapper(wrapper);
        auto state = makeBypassTestProject(3);
        state.global.multiOutput = true;
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        check(processor->projectState().global.multiOutput == !standalone
                  && (processor->parameters().getRawParameterValue("routing")->load() >= 0.5f) == !standalone,
              "standalone restores stereo routing; VST3 retains saved multi-output routing");
        processor->disableNonMainBuses();
        processor->setRateAndBufferSizeDetails(48000, 480);
        processor->prepareToPlay(48000, 480);
        settleMainGain(*processor, 480);
        juce::AudioBuffer<float> audio(2, 480);
        juce::MidiBuffer midi;
        processor->triggerPad(3, 1.0f);
        processor->processBlock(audio, midi);
        check((audio.getMagnitude(0, audio.getNumSamples()) > 0.01f) == standalone,
              "restored standalone preset remains audible on stereo; VST3 keeps its separate pad outputs");
        // The standalone has no routing selector. Even an external parameter
        // write must not strand audio on output buses that its wrapper disables.
        processor->parameters().getParameter("routing")->setValueNotifyingHost(1.0f);
        processor->triggerPad(3, 1.0f);
        midi.clear();
        processor->processBlock(audio, midi);
        check((audio.getMagnitude(0, audio.getNumSamples()) > 0.01f) == standalone,
              "effective standalone routing stays stereo after a multi-output parameter write");
        juce::MemoryBlock saved;
        processor->getStateInformation(saved);
        auto restored = bsl::ProjectState::makeDefault();
        check(bsl::statecodec::decode(saved.getData(), saved.getSize(), restored)
                  && restored.global.multiOutput == !standalone,
              "saved routing reflects standalone stereo or VST3 multi-output");
        processor->releaseResources();
    }
}


void testQueuedPatternsSurviveStructuralEdits()
{
    struct PlayHead final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    };
    // Each pattern plays a distinct pad every quarter note. The incoming C
    // trigger arrives in callback 1, then edits happen while it is pending.
    // Native quantization switches at the callback containing sample 24000.
    for (int edit = 0; edit < 5; ++edit)
    {
        PlayHead clock;
        clock.info.setIsPlaying(true);
        clock.info.setBpm(120.0);
        auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
        auto state = bsl::ProjectState::makeDefault();
        state.global.samplerEnabled = false;
        state.patterns.resize(3, state.patterns.front());
        for (std::size_t i = 0; i < state.patterns.size(); ++i)
        {
            auto& pattern = state.patterns[i];
            pattern.name = std::string(1, static_cast<char>('A' + i));
            pattern.triggerNote = static_cast<std::uint8_t>(12 + i);
            state.global.quantization = bsl::PatternQuantization::quarter;
            pattern.lanes = { bsl::LaneState::make(4) };
            for (auto& beat : pattern.lanes[0].beats)
                beat = bsl::BeatState::withSubdivision(1, static_cast<std::uint8_t>(i), 0.8f);
        }
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->setRateAndBufferSizeDetails(48000, 1024);
        processor->prepareToPlay(48000, 1024);
        processor->setPlayHead(&clock);
        std::vector<std::pair<int, int>> notes;
        for (int block = 0; block < 25; ++block)
        {
            if (block == 2)
            {
                auto& editor = processor->projectEditor();
                if (edit == 0)
                    check(editor.removePattern(1), "remove B before queued C");
                else if (edit == 1)
                {
                    check(editor.duplicatePattern(1), "insert a copy before queued C");
                    // Keep A selected: this tests a structural shift rather
                    // than an intentional immediate UI pattern change.
                    editor.state().activePattern = 0;
                }
                else
                {
                    check(editor.removePattern(2), "remove queued C");
                    if (edit == 3)
                    {
                        check(editor.addPattern(), "reuse removed pattern's index");
                        editor.state().patterns.back().name = "Replacement";
                        for (auto& lane : editor.state().patterns.back().lanes)
                            for (auto& beat : lane.beats)
                                beat = bsl::BeatState::withSubdivision(1, 3, 0.8f);
                        editor.state().activePattern = 0;
                    }
                    else if (edit == 4)
                        check(editor.undo(), "undo target removal before next audio callback");
                }
                processor->markProjectDirty();
                processor->publishProjectStateIfNeeded();
            }
            clock.info.setTimeInSamples(block * 1024);
            clock.info.setPpqPosition(block * 1024.0 / 24000.0);
            juce::AudioBuffer<float> audio(2, 1024);
            juce::MidiBuffer midi;
            if (block == 1)
                midi.addEvent(juce::MidiMessage::noteOn(1, 14, 0.8f), 100);
            processor->processBlock(audio, midi);
            for (const auto event : midi)
                if (event.getMessage().isNoteOn())
                    notes.emplace_back(block * 1024 + event.samplePosition,
                                       event.getMessage().getNoteNumber());
        }
        const bool targetExists = edit < 2 || edit == 4;
        const std::vector<std::pair<int, int>> expected { { 0, 36 },
                                                        { targetExists ? 23552 : 24000, targetExists ? 38 : 36 } };
        check(notes == expected, "queued pattern retains identity or cancels after edit "
                                 + juce::String(edit));
        const int requested = processor->takeRequestedPatternForUi();
        if (targetExists)
            check(requested >= 0 && requested < static_cast<int>(processor->projectState().patterns.size())
                      && processor->projectState().patterns[static_cast<std::size_t>(requested)].name == "C",
                  "queued pattern UI feedback resolves its current index after edit " + juce::String(edit));
        else
            check(requested == -1, "cancelled target does not select a substitute pattern");
        processor->setPlayHead(nullptr);
        processor->releaseResources();
    }
}


void testMidiExportGatesFollowPlayback(const juce::File& output)
{
    // Read the serialized events without JUCE inventing missing note-offs.
    // Dense slices, swing, shared notes and mixed meters must each retain one
    // release per hit, at the same gate boundary used by the live sequencer.
    for (int mode = 0; mode < 12; ++mode)
    {
        BeatScholarLinuxProcessor processor;
        auto& state = processor.projectState();
        state.global.midiChannel = mode == 6 ? 0 : mode == 7 ? 16 : 1;
        auto& pattern = state.patterns.front();
        pattern.name = "MIDI gate case " + std::to_string(mode);
        pattern.bars = mode == 3 ? std::vector<bsl::BarState> { bsl::BarState::make(3, 8), bsl::BarState::make(1, 16) }
                                : std::vector<bsl::BarState> { bsl::BarState::make(1, 4) };
        pattern.lanes = { bsl::LaneState::make(mode == 3 ? 4 : 1) };
        for (auto& beat : pattern.lanes.front().beats)
            beat = bsl::BeatState::withSubdivision(mode == 0 ? 45 : 7, 0, 0.8f);
        state.global.swingPercent = mode == 1 ? 200.0 : mode == 3 ? -200.0 : 0.0;
        if (mode == 2)
        {
            pattern.lanes.push_back(bsl::LaneState::make(1));
            pattern.lanes.back().beats.front() = bsl::BeatState::withSubdivision(3, 0, 0.5f);
        }
        if (mode >= 4)
        {
            // Equal-velocity hits sharing a remapped MIDI note must retain
            // playback's pad order, even when the final pad has a shorter gate.
            state.kit.pads[0].midiNote = state.kit.pads[1].midiNote = 60;
            pattern.lanes = { bsl::LaneState::make(1), bsl::LaneState::make(1) };
            for (std::size_t pad = 0; pad < 2; ++pad)
            {
                auto& beat = pattern.lanes[pad].beats.front();
                beat = bsl::BeatState::withSubdivision(pad == (mode == 4 ? 1u : 0u) ? 4 : 1,
                    static_cast<std::uint8_t>(pad), 0.8f);
                for (std::size_t slice = 1; slice < beat.slices.size(); ++slice)
                    beat.slices[slice].enabled = false;
            }
        }
        if (mode >= 8)
        {
            state.kit.pads[0].midiNote = 60;
            state.kit.pads[1].midiNote = 61;
            pattern.lanes[0].muted = mode == 8 || mode == 10;
            pattern.lanes[0].solo = mode >= 9;
            pattern.lanes[1].solo = mode == 11;
        }
        bsl::TransportFrame frame;
        frame.sampleRate = 1920.0; // 120 BPM: one sample per MIDI tick.
        frame.bpm = 120.0;
        frame.playing = true;
        frame.blockSize = static_cast<int>(std::llround(pattern.durationInQuarterNotes() * 960));
        const auto played = bsl::Sequencer::render(state, frame);
        BeatScholarLinuxEditor editor(processor);
        const auto file = editor.writePatternMidi(0, output.getChildFile("midi-export"));
        juce::FileInputStream input(file);
        juce::MidiFile midi;
        check(input.openedOk() && midi.readFrom(input, false) && midi.getNumTracks() == 1,
              "gate regression reads the raw exported MIDI track");
        if (midi.getNumTracks() != 1) continue;
        std::vector<std::tuple<int, int, int>> exportedOns, exportedOffs, expectedOffs;
        for (int i = 0; i < midi.getTrack(0)->getNumEvents(); ++i)
        {
            const auto& m = midi.getTrack(0)->getEventPointer(i)->message;
            if (m.isNoteOn()) exportedOns.emplace_back(static_cast<int>(m.getTimeStamp()), m.getChannel(), m.getNoteNumber());
            if (m.isNoteOff()) exportedOffs.emplace_back(static_cast<int>(m.getTimeStamp()), m.getChannel(), m.getNoteNumber());
        }
        if (mode >= 8)
        {
            // Independent expectations also catch a shared export/playback error.
            const std::size_t expectedCount = mode == 10 ? 0 : mode == 11 ? 2 : 1;
            check(exportedOns.size() == expectedCount,
                  "MIDI export honors lane mute/solo in case " + juce::String(mode));
            if ((mode == 8 || mode == 9) && exportedOns.size() == 1)
                check(std::get<2>(exportedOns.front()) == (mode == 8 ? 61 : 60),
                      "MIDI export retains only the audible lane note");
        }
        std::vector<std::tuple<int, int, int>> expectedOns;
        for (std::size_t i = 0; i < played.size(); ++i)
        {
            const auto& hit = played[i];
            expectedOns.emplace_back(hit.sampleOffset, hit.channel, hit.note);
            int end = std::min(frame.blockSize, hit.sampleOffset + static_cast<int>(hit.gateFrames));
            for (std::size_t next = i + 1; next < played.size(); ++next)
                if (played[next].note == hit.note && played[next].channel == hit.channel)
                {
                    end = std::min(end, played[next].sampleOffset);
                    break;
                }
            expectedOffs.emplace_back(end, hit.channel, hit.note);
        }
        std::sort(expectedOffs.begin(), expectedOffs.end());
        std::sort(exportedOffs.begin(), exportedOffs.end());
        std::sort(expectedOns.begin(), expectedOns.end());
        std::sort(exportedOns.begin(), exportedOns.end());
        check(exportedOns == expectedOns, "MIDI export keeps every live onset in case " + juce::String(mode));
        check(exportedOffs == expectedOffs,
              "MIDI export releases each hit once at its playback gate or retrigger in case " + juce::String(mode));
    }
}

void testShiftExportPreservesPlayingAndQueuedPatterns()
{
    struct PlayHead final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    };
    for (const bool queued : { false, true })
    {
        PlayHead clock;
        clock.info.setIsPlaying(true);
        clock.info.setBpm(120.0);
        auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
        auto state = bsl::ProjectState::makeDefault();
        state.ui.patternMode = true;
        state.global.samplerEnabled = false;
        state.patterns.resize(3, state.patterns.front());
        for (std::size_t i = 0; i < state.patterns.size(); ++i)
        {
            auto& pattern = state.patterns[i];
            pattern.triggerNote = static_cast<std::uint8_t>(12 + i);
            state.global.quantization = bsl::PatternQuantization::quarter;
            pattern.lanes = { bsl::LaneState::make(4) };
            for (auto& beat : pattern.lanes.front().beats)
                beat = bsl::BeatState::withSubdivision(1, static_cast<std::uint8_t>(i), 0.8f);
        }
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->setRateAndBufferSizeDetails(48000, 1024);
        processor->prepareToPlay(48000, 1024);
        processor->setPlayHead(&clock);
        BeatScholarLinuxEditor editor(*processor);
        editor.setSize(1280, 720);
        std::vector<std::pair<int, int>> afterExport;
        for (int block = 0; block < 25; ++block)
        {
            if (block == 1)
            {
                const auto event = visualEvent(editor, {1205.0f, 218.0f},
                    juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::shiftModifier);
                editor.mouseDown(event);
                check(processor->projectState().activePattern == 0,
                      "Shift export does not select the dragged inactive pattern");
                editor.mouseUp(event);
            }
            clock.info.setTimeInSamples(block * 1024);
            clock.info.setPpqPosition(block * 1024.0 / 24000.0);
            juce::AudioBuffer<float> audio(2, 1024);
            juce::MidiBuffer midi;
            if (queued && block == 0) midi.addEvent(juce::MidiMessage::noteOn(1, 14, 0.8f), 100);
            processor->processBlock(audio, midi);
            if (block > 0)
                for (const auto event : midi)
                    if (event.getMessage().isNoteOn())
                        afterExport.emplace_back(block * 1024 + event.samplePosition,
                                                 event.getMessage().getNoteNumber());
        }
        check(afterExport == std::vector<std::pair<int, int>> {{24000, queued ? 38 : 36}},
              queued ? "Shift export preserves the MIDI-queued pattern switch"
                     : "Shift export preserves the playing pattern and its phase");
        processor->setPlayHead(nullptr);
        processor->releaseResources();
    }
}

void testStateSaveUsesExecutedMidiPatternWithoutEditor()
{
    struct PlayHead final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    };
    for (const bool queued : { false, true })
    {
        PlayHead clock;
        clock.info.setIsPlaying(true);
        clock.info.setBpm(120.0);
        auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
        auto state = bsl::ProjectState::makeDefault();
        state.global.samplerEnabled = false;
        state.global.quantization = queued ? std::optional { bsl::PatternQuantization::quarter } : std::nullopt;
        state.patterns.resize(2, state.patterns.front());
        for (std::size_t i = 0; i < state.patterns.size(); ++i)
        {
            state.patterns[i].triggerNote = static_cast<std::uint8_t>(12 + i);
            state.patterns[i].quantization = bsl::PatternQuantization::off;
            state.patterns[i].lanes = { bsl::LaneState::make(4) };
        }
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->setRateAndBufferSizeDetails(48000, 1024);
        processor->prepareToPlay(48000, 1024);
        processor->setPlayHead(&clock);
        juce::AudioBuffer<float> audio(2, 1024);
        juce::MidiBuffer midi;
        for (int block = 0; block < 25; ++block)
        {
            clock.info.setTimeInSamples(block * 1024);
            clock.info.setPpqPosition(block * 1024 / 24000.0);
            midi.clear();
            if (block == (queued ? 1 : 0))
                midi.addEvent(juce::MidiMessage::noteOn(1, 13, 1.0f), 100);
            processor->processBlock(audio, midi);
            juce::MemoryBlock saved;
            processor->getStateInformation(saved);
            bsl::ProjectState restored;
            check(bsl::statecodec::decode(saved.getData(), saved.getSize(), restored),
                  "state saved without an editor decodes");
            const std::size_t expected = queued && block < 23 ? 0 : 1;
            check(restored.activePattern == expected,
                  "host state saves the executed MIDI pattern, excluding unexecuted queued triggers");
        }
        processor->selectPatternFromUi(0);
        juce::MemoryBlock uiSaved;
        processor->getStateInformation(uiSaved);
        bsl::ProjectState uiRestored;
        check(bsl::statecodec::decode(uiSaved.getData(), uiSaved.getSize(), uiRestored)
                  && uiRestored.activePattern == 0,
              "save preserves a published UI selection before audio consumes it");
        processor->setPlayHead(nullptr);
        processor->releaseResources();
    }
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    processor->publishProjectStateIfNeeded();
    check(processor->projectEditor().duplicatePattern(0), "duplicate selects a new UI pattern");
    juce::MemoryBlock saved;
    processor->getStateInformation(saved); // No timer publication between edit and host save.
    bsl::ProjectState restored;
    check(bsl::statecodec::decode(saved.getData(), saved.getSize(), restored)
              && restored.activePattern == processor->projectState().activePattern,
          "save preserves a newer unpublished UI pattern selection");
}

void testHostedTempoRampDoesNotResetPlaybackActivity()
{
    struct PlayHead final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    } clock;
    auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
    processor->projectState().patterns[0].lanes = { bsl::LaneState::make(4) };
    processor->projectState().patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(1, 0, 0.8f);
    processor->markProjectDirty();
    processor->publishProjectStateIfNeeded();
    processor->setRateAndBufferSizeDetails(48000, 1024);
    processor->prepareToPlay(48000, 1024);
    processor->setPlayHead(&clock);
    clock.info.setIsPlaying(true);
    clock.info.setBpm(120.0);
    clock.info.setTimeInSamples(0);
    clock.info.setPpqPosition(0.0);
    juce::AudioBuffer<float> audio(2, 1024);
    juce::MidiBuffer midi;
    processor->processBlock(audio, midi);
    const auto epoch = processor->playbackActivityEpoch();
    clock.info.setBpm(144.0);
    clock.info.setTimeInSamples(1024);
    clock.info.setPpqPosition(0.05); // Integrated ramp, not previous block's fixed BPM.
    midi.clear();
    processor->processBlock(audio, midi);
    check(processor->playbackActivityEpoch() == epoch,
          "contiguous host tempo ramp does not reset held playback lighting or MIDI gates");
    clock.info.setTimeInSamples(2048);
    clock.info.setPpqPosition(0.0);
    midi.clear();
    processor->processBlock(audio, midi);
    check(processor->playbackActivityEpoch() > epoch, "backward PPQ still identifies a transport discontinuity");
    // Hosts may provide PPQ without any sample position. A large forward
    // seek still has to expire lighting and emit held-note termination.
    const auto beforeSeek = processor->playbackActivityEpoch();
    clock.info.setTimeInSamples(juce::nullopt);
    clock.info.setPpqPosition(8.0);
    midi.clear();
    processor->processBlock(audio, midi);
    check(processor->playbackActivityEpoch() > beforeSeek,
          "forward PPQ-only seek resets the playback epoch");
    bool released = false;
    for (const auto event : midi)
        released |= event.getMessage().isNoteOff() && event.samplePosition == 0;
    check(released, "forward PPQ-only seek releases held sequencer notes at block start");
    processor->setPlayHead(nullptr);
    processor->releaseResources();
}

void testDirectPatternClickOverridesMidiSwitch()
{
    struct PlayHead final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    };
    for (const bool queued : { false, true })
    {
        PlayHead clock;
        clock.info.setIsPlaying(true);
        clock.info.setBpm(120.0);
        auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_VST3);
        auto state = bsl::ProjectState::makeDefault();
        state.ui.patternMode = true;
        state.global.samplerEnabled = false;
        state.patterns.resize(2, state.patterns.front());
        for (std::size_t i = 0; i < state.patterns.size(); ++i)
        {
            state.patterns[i].triggerNote = static_cast<std::uint8_t>(12 + i);
            state.global.quantization = queued ? std::optional {bsl::PatternQuantization::quarter} : std::nullopt;
            state.patterns[i].quantization = bsl::PatternQuantization::off;
            state.patterns[i].lanes = { bsl::LaneState::make(4) };
            for (auto& beat : state.patterns[i].lanes[0].beats)
                beat = bsl::BeatState::withSubdivision(1, static_cast<std::uint8_t>(i), 0.8f);
        }
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->setRateAndBufferSizeDetails(48000, 1024);
        processor->prepareToPlay(48000, 1024);
        processor->setPlayHead(&clock);
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        std::vector<std::pair<int, int>> notesAfterClick;
        for (int block = 0; block < 25; ++block)
        {
            if (block == (queued ? 2 : 1))
            {
                const auto event = visualEvent(*editor, { 1205.0f, 146.0f });
                editor->mouseDown(event);
                editor->mouseUp(event);
                check(processor->takeRequestedPatternForUi() == -1,
                      "explicit click discards MIDI feedback not yet seen by the UI timer");
            }
            clock.info.setTimeInSamples(block * 1024);
            clock.info.setPpqPosition(block * 1024.0 / 24000.0);
            juce::AudioBuffer<float> audio(2, 1024);
            juce::MidiBuffer midi;
            if (block == (queued ? 1 : 0)) midi.addEvent(juce::MidiMessage::noteOn(1, 13, 0.8f), 100);
            processor->processBlock(audio, midi);
            if (block >= (queued ? 2 : 1))
                for (const auto event : midi)
                    if (event.getMessage().isNoteOn())
                        notesAfterClick.emplace_back(block * 1024 + event.samplePosition,
                                                     event.getMessage().getNoteNumber());
        }
        // Off exists only in older reconstruction states, not the native menu.
        // Pin its shared held-slice chase as compatibility behavior; the exact
        // native direct-selection caller has not been captured for this case.
        const std::vector<std::pair<int, int>> expected = queued
            ? std::vector<std::pair<int, int>> {{24000, 36}}
            : std::vector<std::pair<int, int>> {{1024, 36}, {24000, 36}};
        check(notesAfterClick == expected,
              queued ? "clicking active pattern cancels a queued MIDI switch"
                     : "legacy Off click restores the displayed pattern, chases its held slice and preserves host phase");
        check(processor->takeRequestedPatternForUi() == -1 && processor->projectState().activePattern == 0,
              "late MIDI feedback cannot restore the overridden selection");
        processor->selectPatternFromUi(1);
        check(processor->projectEditor().removePattern(1)
                  && processor->projectEditor().addPattern(),
              "replace clicked pattern before audio consumes selection");
        processor->projectState().activePattern = 0;
        processor->projectState().patterns[1].triggerNote = 13;
        processor->projectState().global.quantization.reset();
        processor->projectState().patterns[1].quantization = bsl::PatternQuantization::off;
        processor->markProjectDirty();
        processor->publishProjectStateIfNeeded();
        clock.info.setTimeInSamples(25600);
        clock.info.setPpqPosition(25600.0 / 24000.0);
        juce::AudioBuffer<float> audio(2, 1024);
        juce::MidiBuffer midi;
        midi.addEvent(juce::MidiMessage::noteOn(1, 13, 0.8f), 100);
        processor->processBlock(audio, midi);
        check(processor->takeRequestedPatternForUi() == 1,
              "removing an unconsumed UI selection does not suppress future MIDI feedback");
        processor->setPlayHead(nullptr);
        processor->releaseResources();
    }
}

void testOutgoingMidiReleasesOnTransportChanges()
{
    struct PlayHead final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    };
    for (int mode = 0; mode < 3; ++mode)
    {
        PlayHead playHead;
        playHead.info.setIsPlaying(true);
        playHead.info.setTimeInSamples(0);
        playHead.info.setPpqPosition(0.0);
        playHead.info.setBpm(120.0);
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto state = makeBypassTestProject(0);
        state.global.sequencerEnabled = true;
        state.global.samplerEnabled = false;
        state.patterns[0].lanes = { bsl::LaneState::make(4) };
        for (auto& beat : state.patterns[0].lanes[0].beats)
            beat.slices[0].enabled = false;
        state.patterns[0].lanes[0].beats[0].slices[0].enabled = true;
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->setRateAndBufferSizeDetails(48000, 64);
        processor->prepareToPlay(48000, 64);
        processor->setPlayHead(&playHead);
        juce::AudioBuffer<float> audio(2, 64);
        juce::MidiBuffer midi;
        processor->processBlock(audio, midi);
        int ons = 0;
        for (const auto event : midi) ons += event.getMessage().isNoteOn();
        check(ons == 1, "transport-change test starts one held outgoing note");
        playHead.info.setTimeInSamples(64);
        playHead.info.setPpqPosition(64.0 / 24000.0);
        if (mode == 0)
            playHead.info.setIsPlaying(false);
        else if (mode == 1)
        {
            processor->projectState().global.sequencerEnabled = false;
            processor->markProjectDirty();
            processor->publishProjectStateIfNeeded();
        }
        else
        {
            playHead.info.setTimeInSamples(50000);
            playHead.info.setPpqPosition(50000.0 / 24000.0);
        }
        midi.clear();
        processor->processBlock(audio, midi);
        int offs = 0;
        for (const auto event : midi)
            if (event.getMessage().isNoteOff())
            {
                ++offs;
                check(event.samplePosition == 0, "transport change releases outgoing note at block start");
            }
        check(offs == 1, "stop, sequencer disable, and host seek each release held outgoing MIDI");
        processor->setPlayHead(nullptr);
        processor->releaseResources();
    }
}

void testMidiMap(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    auto* map = dynamic_cast<juce::TextButton*>(editor->findChildWithID("kit.map"));
    auto* label = dynamic_cast<juce::Label*>(editor->findChildWithID("pad.map.0"));
    check(map && label, "MAP has inline note controls");
    if (!map || !label) return;
    check(!label->isVisible(), "MAP starts in instrument view");
    map->onClick();
    check(label->isVisible() && map->getToggleState(), "MAP shows inline notes");
    const int original = processor->projectState().kit.pads[0].midiNote;
    // Original MAP capture: dragging C2 upward 30 px commits A2 (+9 semitones).
    BeatScholarLinuxEditorTestAccess::dragMapNote(*editor, 30);
    check(processor->projectState().kit.pads[0].midiNote == original + 9,
          "MAP drag matches the original 30-pixel nine-semitone reference");
    check(processor->projectEditor().undo()
          && processor->projectState().kit.pads[0].midiNote == original,
          "one undo restores MIDI drag");
    BeatScholarLinuxEditorTestAccess::dragMapNote(*editor, -1000);
    check(processor->projectState().kit.pads[0].midiNote == 0, "MAP clamps lower MIDI limit");
    BeatScholarLinuxEditorTestAccess::dragMapNote(*editor, 1000);
    check(processor->projectState().kit.pads[0].midiNote == 127, "MAP clamps upper MIDI limit");
    label->onEditorShow();
    label->setText("61", juce::sendNotificationSync);
    check(processor->projectState().kit.pads[0].midiNote == 61, "MAP accepts direct note entry");
    label->setText("invalid", juce::sendNotificationSync);
    check(processor->projectState().kit.pads[0].midiNote == 61, "invalid mapping preserves assignment");
    const auto encoded = bsl::statecodec::encode(processor->projectState());
    auto restored = std::make_unique<BeatScholarLinuxProcessor>();
    restored->setStateInformation(encoded.getData(), static_cast<int>(encoded.getSize()));
    check(restored->projectState().kit.pads[0].midiNote == 61, "MAP assignment survives host recall");
    saveVisual(*editor, output, "midi-map-inline.png");
    map->onClick();
    check(!label->isVisible(), "MAP returns to instrument view");
}

void testBufferedControlRefresh(const juce::File& output)
{
    for (const int width : {960, 1280})
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 9 / 16);
        const auto snapshot = [&] { return editor->createComponentSnapshot(editor->getLocalBounds()); };
        auto previous = snapshot(); // Populate the child caches before changing their state.
        const auto checkRefresh = [&](const juce::String& name) {
            const auto current = snapshot();
            for (auto* child : editor->getChildren()) child->repaint();
            const auto fresh = snapshot();
            int changed = 0, stale = 0;
            for (int y = 0; y < current.getHeight(); ++y)
                for (int x = 0; x < current.getWidth(); ++x)
                {
                    changed += current.getPixelAt(x, y) != previous.getPixelAt(x, y);
                    stale += current.getPixelAt(x, y) != fresh.getPixelAt(x, y);
                }
            check(changed > 30, name + " visibly changes the warmed editor");
            check(stale == 0, name + " refreshes all controls without an extra repaint");
            const auto filename = "buffered-" + name + "-" + juce::String(width) + ".png";
            saveVisual(*editor, output, filename.toRawUTF8());
            previous = fresh;
        };
        for (const bool dark : {true, false})
        {
            auto state = processor->projectState();
            state.ui.darkMode = dark;
            const auto bytes = bsl::statecodec::encode(state);
            processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
            BeatScholarLinuxEditorTestAccess::tick(*editor);
            checkRefresh(dark ? "dark" : "light");
        }
        auto* map = dynamic_cast<juce::TextButton*>(editor->findChildWithID("kit.map"));
        check(map != nullptr, "buffered editor exposes the MIDI map control");
        if (map != nullptr)
        {
            map->onClick();
            checkRefresh("map-on");
            map->onClick();
            checkRefresh("map-off");
        }
    }
}

void testPublishedDisplayOptions(const juce::File& output)
{
    auto base = makeBypassTestProject(0);
    base.kit.pads[0].midiNote = 61;
    auto json = juce::JSON::parse(bsl::statecodec::encodePresetJson(base));
    auto* ui = json.getProperty("ui", {}).getDynamicObject();
    check(ui != nullptr, "display fixture contains UI settings");
    if (ui == nullptr) return;
    ui->setProperty("darkMode", true);
    ui->setProperty("middleCOctave", 4);
    ui->setProperty("midiFlats", true);
    ui->setProperty("midiNoteNames", true);
    auto restored = base;
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(json), restored), "display preferences load");
    const auto saved = juce::JSON::parse(bsl::statecodec::encodePresetJson(restored)).getProperty("ui", {});
    check(bool(saved.getProperty("darkMode", false)) && int(saved.getProperty("middleCOctave", 3)) == 4
          && bool(saved.getProperty("midiFlats", false)), "host state retains published display preferences");
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    const auto bytes = bsl::statecodec::encode(restored);
    processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    const auto image = editor->createComponentSnapshot(editor->getLocalBounds());
    int neutral = 0;
    for (int y = 110; y < 500; y += 10)
        for (int x = 70; x < 1120; x += 10)
        {
            const auto pixel = image.getPixelAt(x, y);
            neutral += pixel.getRed() == pixel.getGreen() && pixel.getGreen() == pixel.getBlue()
                       && pixel.getRed() < 50;
        }
    check(neutral > 2500, "dark theme uses reference neutral black/gray sequencer surfaces");
    saveVisual(*editor, output, "reference-dark.png");
    auto* pad = dynamic_cast<juce::TextButton*>(editor->findChildWithID("pad.0"));
    check(pad && pad->getTooltip().contains("Db4"), "MIDI display applies flats and middle-C convention");

    ui->setProperty("midiNoteNames", false);
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(json), restored), "numeric MIDI display loads");
    const auto numeric = bsl::statecodec::encode(restored);
    processor->setStateInformation(numeric.getData(), static_cast<int>(numeric.getSize()));
    for (int n = 0; n < 100 && pad && !pad->getTooltip().contains("MIDI 61"); ++n)
    {
        juce::Timer::callPendingTimersSynchronously();
        juce::Thread::sleep(10);
    }
    check(pad && pad->getTooltip().contains("MIDI 61"), "numeric MIDI display refreshes after host recall");
}

void testHostMidiMapReportsCurrentPadNames()
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    const auto state = processor->projectState();
    for (const auto& pad : state.kit.pads)
    {
        const auto name = processor->getNameForMidiNoteNumber(pad.midiNote, 1);
        check(name && *name == juce::String(pad.name), "host receives mapped drum pad name");
    }
    check(!processor->getNameForMidiNoteNumber(-1, 1) && !processor->getNameForMidiNoteNumber(128, 1),
          "host map queries reject out of range notes");
    processor->projectState().kit.pads[0].midiNote = 10;
    processor->projectState().kit.pads[0].name = "Mapped kick";
    processor->markProjectDirty();
    processor->publishProjectStateIfNeeded();
    const auto remapped = processor->getNameForMidiNoteNumber(10, 16);
    check(remapped && *remapped == "Mapped kick" && !processor->getNameForMidiNoteNumber(36, 1),
          "host map follows remapping and pad name changes on any MIDI input channel");
}

void testDenseOfflineBlockKeepsEveryHit()
{
    constexpr int frames = 16384;
    constexpr std::array<int, 16> inputNotes {36,38,37,39,42,46,49,51,57,55,43,41,54,40,53,56};
    struct PlayHead final : juce::AudioPlayHead
    {
        PositionInfo info;
        juce::Optional<PositionInfo> getPosition() const override { return info; }
    };
    auto state = makeBypassTestProject(0);
    state.global.sequencerEnabled = true;
    state.global.beatsPerMinute = 300.0;
    for (std::size_t index = 0; index < state.kit.pads.size(); ++index)
    {
        auto& pad = state.kit.pads[index];
        // This unremapped fixture uses the same sampler and MIDI output map.
        pad.midiNote = static_cast<std::uint8_t>(inputNotes[index]);
        pad.samplerNote = pad.midiNote;
        pad.customSamples[0] = state.kit.pads[0].customSamples[0];
        pad.oneShot = true;
    }
    auto& pattern = state.patterns[0];
    pattern.bars = { bsl::BarState::make(1, 16) };
    pattern.lanes.assign(16, bsl::LaneState::make(1));
    for (std::size_t lane = 0; lane < pattern.lanes.size(); ++lane)
        pattern.lanes[lane].beats[0] = bsl::BeatState::withSubdivision(45, static_cast<std::uint8_t>(lane), 0.5f);
    for (const int blockSize : {128, frames})
    {
        const auto& timing = blockSize == 128 ? nativeDense128 : nativeDense16384;
        auto render = [&](bool sequence) {
            auto project = state;
            project.global.sequencerEnabled = sequence;
            const auto bytes = bsl::statecodec::encode(project);
            auto processor = std::make_unique<BeatScholarLinuxProcessor>();
            processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
            processor->setRateAndBufferSizeDetails(48000, blockSize);
            processor->prepareToPlay(48000, blockSize);
            PlayHead clock;
            clock.info.setIsPlaying(true);
            clock.info.setBpm(300.0);
            processor->setPlayHead(&clock);
            std::vector<std::pair<int, int>> notes;
            std::vector<float> audio;
            for (int offset = 0; offset < frames; offset += blockSize)
            {
                clock.info.setTimeInSamples(offset);
                clock.info.setPpqPosition(double(offset) / 48000.0 * 300.0 / 60.0);
                juce::AudioBuffer<float> buffer(2, std::min(blockSize, frames - offset));
                juce::MidiBuffer midi;
                if (!sequence)
                    for (std::size_t i = 0; i < timing.size(); ++i)
                        if (timing[i] >= offset && timing[i] < offset + buffer.getNumSamples())
                            for (const auto note : inputNotes)
                                midi.addEvent(i % 2 == 0
                                    ? juce::MidiMessage::noteOn(1, note, juce::uint8(64))
                                    : juce::MidiMessage::noteOff(1, note), timing[i] - offset);
                processor->processBlock(buffer, midi);
                for (const auto event : midi)
                    if (event.getMessage().isNoteOn())
                        notes.emplace_back(offset + event.samplePosition, event.getMessage().getNoteNumber());
                audio.insert(audio.end(), buffer.getReadPointer(0), buffer.getReadPointer(0) + buffer.getNumSamples());
            }
            processor->setPlayHead(nullptr);
            std::sort(notes.begin(), notes.end());
            return std::pair { notes, audio };
        };
        const auto actual = render(true), reference = render(false);
        std::vector<std::pair<int, int>> expected;
        for (std::size_t i = 0; i < timing.size(); i += 2)
            for (const auto& pad : state.kit.pads)
                expected.emplace_back(timing[i], pad.midiNote);
        std::sort(expected.begin(), expected.end());
        check(actual.first.size() == 4928, "dense playback preserves all 308 times and 16 lanes");
        check(actual.first == expected, "dense playback matches original timing for its host block size");
        float error = 0.0f, peak = 0.0f;
        for (std::size_t n = 0; n < actual.second.size(); ++n)
        {
            error = std::max(error, std::abs(actual.second[n] - reference.second[n]));
            peak = std::max(peak, std::abs(reference.second[n]));
        }
        check(peak > 0.01f && error < 1.0e-5f,
              "dense sequencer audio matches original-timed MIDI driving the same sampler");
    }
}

void testIncomingMidiBeyondFormerCapacity()
{
    const auto state = makeBypassTestProject(0);
    const auto bytes = bsl::statecodec::encode(state);
    auto render = [&](bool dense) {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->setRateAndBufferSizeDetails(48000, 512);
        processor->prepareToPlay(48000, 512);
        juce::AudioBuffer<float> buffer(2, 512);
        juce::MidiBuffer midi;
        midi.ensureSize(128 * 1024);
        if (dense)
            for (int i = 0; i < 8192; ++i)
                midi.addEvent(juce::MidiMessage::noteOff(1, 36), 0);
        const std::array<juce::uint8, 5> sysex { 0x7d, 1, 2, 3, 4 };
        if (!dense)
            midi.addEvent(juce::MidiMessage::createSysExMessage(sysex.data(), sysex.size()), 0);
        midi.addEvent(juce::MidiMessage::noteOn(1, 36, 0.7f), 64);
        const auto* outputStorage = midi.data.getRawDataPointer();
        const auto* inputStorage = BeatScholarLinuxProcessorTestAccess::stagedMidi(*processor).data.getRawDataPointer();
        processor->processBlock(buffer, midi);
        const auto& staged = BeatScholarLinuxProcessorTestAccess::stagedMidi(*processor);
        check(midi.data.getRawDataPointer() == outputStorage,
              "MIDI processing retains the host's reserved output storage");
        check(staged.data.getRawDataPointer() == inputStorage,
              "dense short MIDI input fits the preallocated staging buffer");
        if (!dense)
        {
            const auto message = (*staged.begin()).getMessage();
            check(message.isSysEx() && message.getSysExDataSize() == static_cast<int>(sysex.size())
                      && std::equal(sysex.begin(), sysex.end(), message.getSysExData()),
                  "input staging preserves complete variable-length MIDI payloads");
        }
        return std::vector<float>(buffer.getReadPointer(0), buffer.getReadPointer(0) + 512);
    };
    check(render(true) == render(false), "incoming MIDI after 8192 events still reaches sampler");
}

void testFactorySamplesRespectXdgDataHome(const juce::File& output)
{
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("xdg-root");
    const auto samples = xdg.getChildFile("BeatScholarLinux/Factory/Samples");
    check(samples.createDirectory().wasOk(), "create isolated XDG sample directory");
    // Remove only files created by this test's later reference-order phase.
    samples.getChildFile("test_INST-BD_TYPE-Body_NAME-GR8 Body.wav").deleteFile();
    samples.getChildFile("test_INST-BD_TYPE-Body_NAME-Akustick.wav").deleteFile();
    const auto fixture = makeBypassTestProject(0);
    juce::MemoryOutputStream wav;
    check(juce::Base64::convertFromBase64(wav, juce::String(fixture.kit.pads[0].customSamples[0].base64.value())), "decode synthetic XDG sample");
    const auto file = samples.getChildFile("xdg-synthetic.wav");
    check(file.replaceWithData(wav.getData(), wav.getDataSize()), "write synthetic XDG sample");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    check(bsl::dataRoot() == xdg.getChildFile("BeatScholarLinux"), "editor and loader share configured data root");
    const auto manual = bsl::dataRoot().getChildFile("Manual.pdf");
    manual.deleteFile();
    check(bsl::manualUrl().toString(false).startsWith("https://downloads.modalics.com/"), "missing local manual falls back to official manual");
    manual.replaceWithText("synthetic local manual placeholder");
    check(bsl::manualUrl().isLocalFile() && bsl::manualUrl().getLocalFile() == manual, "F1 prefers local manual in configured data root");
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    processor->setRateAndBufferSizeDetails(48000, 64);
    processor->prepareToPlay(48000, 64);
    const juce::String firstName("test_INST-BD_TYPE-Body_NAME-A.wav");
    const juce::String secondName("test_INST-BD_TYPE-Body_NAME-B.wav");
    check(samples.getChildFile(firstName).replaceWithData(wav.getData(), wav.getDataSize()), "write first arrow sample");
    check(samples.getChildFile(secondName).replaceWithData(wav.getData(), wav.getDataSize()), "write second arrow sample");
    check(samples.getChildFile("SRC-Syn_Inst-BD_TYPE-Body_KIT-5_NAME-Chad Thud.flac")
              .replaceWithData(wav.getData(), wav.getDataSize()),
          "write extracted resource absent from original Kick Body picker");
    check(processor->setFactorySample(0, 0, firstName), "select initial arrow sample");
    processor->projectState().ui.selectedPad = 0;
    {
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        const auto otherLayer = processor->projectState().kit.pads[0].factorySampleIds[1];
        for (const auto direction : { -1, 1 })
        {
            check(BeatScholarLinuxEditorTestAccess::dragSampleArrowRemainsUnpressed(*editor, direction),
                  "arrow focus and drag never latch the sample selector pressed");
            check(processor->projectState().kit.pads[0].factorySampleIds[0] == firstName.toStdString(),
                  "arrow drag released over label cancels sample navigation");
        }
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, 1);
        check(processor->projectState().kit.pads[0].factorySampleIds[0] == secondName.toStdString(),
              "right sample arrow advances without opening menu");
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, -1);
        check(processor->projectState().kit.pads[0].factorySampleIds[0] == firstName.toStdString(),
              "left sample arrow returns to previous sample");
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, -1);
        check(processor->projectState().kit.pads[0].factorySampleIds[0].empty(),
              "left from first sample selects None");
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, -1);
        check(processor->projectState().kit.pads[0].factorySampleIds[0] == secondName.toStdString(),
              "left from None wraps to last sample like original");
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, 1);
        check(processor->projectState().kit.pads[0].factorySampleIds[0].empty(),
              "right from last sample wraps to None like original");
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, 1);
        check(processor->projectState().kit.pads[0].factorySampleIds[0] == firstName.toStdString(),
              "right from None selects first sample");
        check(processor->projectState().kit.pads[0].factorySampleIds[1] == otherLayer,
              "sample arrows preserve other layer");
    }
    // Reference order is curated, not alphabetical: GR8 Body precedes Akustick.
    const juce::String referenceFirst("test_INST-BD_TYPE-Body_NAME-GR8 Body.wav");
    const juce::String referenceNext("test_INST-BD_TYPE-Body_NAME-Akustick.wav");
    check(samples.getChildFile(referenceFirst).replaceWithData(wav.getData(), wav.getDataSize()), "write reference first sample");
    check(samples.getChildFile(referenceNext).replaceWithData(wav.getData(), wav.getDataSize()), "write reference next sample");
    check(processor->setFactorySample(0, 0, {}), "start reference navigation at None");
    {
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, 1);
        check(processor->projectState().kit.pads[0].factorySampleIds[0] == referenceFirst.toStdString(),
              "reference first sample takes precedence over alphabetical extras");
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, 1);
        check(processor->projectState().kit.pads[0].factorySampleIds[0] == referenceNext.toStdString(),
              "reference navigation skips unavailable entries in captured order");
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, 1);
        check(processor->projectState().kit.pads[0].factorySampleIds[0] == firstName.toStdString(),
              "unlisted samples remain accessible after reference samples");
    }
    check(processor->setFactorySample(0, 0, "xdg-synthetic.wav"), "factory sample chooser loads from XDG_DATA_HOME");
    check(processor->setFactorySample(0, 1, "xdg-synthetic.wav"), "load second layer before selecting None");
    check(processor->setFactorySample(0, 0, {}), "None clears first factory layer");
    check(processor->projectState().kit.pads[0].factorySampleIds[0].empty()
              && processor->projectState().kit.pads[0].factorySampleIds[1] == "xdg-synthetic.wav",
          "None leaves the other factory layer selected");
    check(processor->setFactorySample(0, 1, {}), "None clears second factory layer");
    juce::AudioBuffer<float> silent(2, 64);
    juce::MidiBuffer midi;
    processor->triggerPad(0, 1.0f);
    processor->processBlock(silent, midi);
    check(silent.getMagnitude(0, 64) == 0.0f, "two None layers produce silence rather than fallback sound");
    juce::MemoryBlock saved;
    processor->getStateInformation(saved);
    auto restored = std::make_unique<BeatScholarLinuxProcessor>();
    restored->setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
    restored->setRateAndBufferSizeDetails(48000, 64);
    restored->prepareToPlay(48000, 64);
    check(restored->projectState().kit.pads[0].factorySampleIds[0].empty()
              && restored->projectState().kit.pads[0].factorySampleIds[1].empty(),
          "None selections survive host state save and recreation");
    restored->triggerPad(0, 1.0f);
    midi.clear();
    restored->processBlock(silent, midi);
    check(silent.getMagnitude(0, 64) == 0.0f,
          "recreated processor does not replace None with default samples");
    check(restored->setFactorySample(0, 0, "xdg-synthetic.wav")
              && restored->setFactorySample(0, 1, "xdg-synthetic.wav"),
          "recreated processor can populate both layers after None");
    restored->triggerPad(0, 1.0f);
    midi.clear();
    restored->processBlock(silent, midi);
    check(silent.getMagnitude(0, 64) > 0.0f,
          "selecting a sample after None restores audible output");
    check(!processor->setFactorySample(0, 0, "missing.wav"), "missing sample is not treated as None");
    // Sample arrows audition pads; run these after the isolated silence checks.
    // Extracted resources absent from the original picker must not extend its
    // arrow cycle. Unlisted user files still participate in that cycle.
    for (const auto* hidden : {
             "SRC-808_INST-Clap_TYPE-Hit_NAME-GR8 Clap.flac",
             "SRC-808_INST-HH_TYPE-Closed_NAME-GR8 Hat 2.flac",
             "SRC-ND_INST-FX_TYPE-Zap_NAME-Zip.flac",
             "SRC-ND_INST-FX3_TYPE-Foley_NAME-AlienCricket.flac",
             "SRC-ND_INST-FX3_TYPE-Foley_NAME-Samurai.flac" })
        check(samples.getChildFile(hidden).replaceWithData(wav.getData(), wav.getDataSize()),
              "write extracted resource absent from original picker");
    for (const auto pad : { 3, 4, 14, 15 })
    {
        const juce::String allowed = pad == 3 ? "test_INST-Clap_TYPE-Hit_NAME-User Fixture.wav"
            : pad == 4 ? "test_INST-HH_TYPE-Closed_NAME-User Fixture.wav"
                       : "test_INST-FX_TYPE-Zap_NAME-User Fixture.wav";
        check(samples.getChildFile(allowed).replaceWithData(wav.getData(), wav.getDataSize()),
              "write user sample for filtered arrow cycle");
        check(processor->setFactorySample(pad, 0, {}), "start filtered arrow cycle at None");
        processor->projectState().ui.selectedPad = pad;
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, 1);
        check(processor->projectState().kit.pads[pad].factorySampleIds[0] == allowed.toStdString(),
              "filtered arrow cycle retains unlisted user sample for pad " + juce::String(pad));
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, 1);
        check(processor->projectState().kit.pads[pad].factorySampleIds[0].empty(),
              "filtered arrow cycle excludes unused extracted resources for pad " + juce::String(pad));
        BeatScholarLinuxEditorTestAccess::clickSampleArrow(*editor, -1);
        check(processor->projectState().kit.pads[pad].factorySampleIds[0] == allowed.toStdString(),
              "filtered reverse arrow cycle returns to user sample for pad " + juce::String(pad));
    }
    processor->projectState().ui.selectedPad = 0;
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);
}

void testSampleReplacementPreservesOtherPads(const juce::File& output)
{
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("sample-isolation-xdg");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    const auto samples = bsl::dataRoot().getChildFile("Factory/Samples");
    check(samples.createDirectory().wasOk(), "create sample isolation fixtures");
    auto state = makeBypassTestProject(1);
    state.kit.pads[1].oneShot = true;
    juce::MemoryOutputStream wav;
    check(juce::Base64::convertFromBase64(wav, juce::String(state.kit.pads[0].customSamples[0].base64.value())),
          "decode sample isolation fixture");
    const auto file = samples.getChildFile("replacement.wav");
    check(file.replaceWithData(wav.getData(), wav.getDataSize()), "write sample isolation fixture");
    const auto bytes = bsl::statecodec::encode(state);
    const auto render = [&](int operation) {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->setRateAndBufferSizeDetails(48000, 64);
        processor->prepareToPlay(48000, 64);
        settleMainGain(*processor, 64);
        juce::AudioBuffer<float> buffer(2, 64);
        juce::MidiBuffer midi;
        processor->triggerPad(1, 0.7f);
        processor->processBlock(buffer, midi);
        check(buffer.getMagnitude(0, 64) > 0.01f, "unrelated pad is sounding before sample replacement");
        if (operation == 0)
            processor->clearCustomSample(0);
        else if (operation > 0)
            check(processor->setFactorySample(0, static_cast<std::size_t>(operation - 1), "replacement.wav"),
                  "replace the selected factory sample layer");
        if (operation >= 0)
            check(processor->projectState().kit.pads[0].customSamples[0].base64.empty(),
                  "sample replacement clears the selected pad's custom payload");
        midi.clear();
        processor->processBlock(buffer, midi);
        return std::vector<float>(buffer.getReadPointer(0), buffer.getReadPointer(0) + 64);
    };
    const auto reference = render(-1);
    check(std::any_of(reference.begin(), reference.end(), [](float value) { return std::abs(value) > 0.01f; }),
          "unrelated sample continues beyond the replacement point");
    for (const int operation : { 0, 1, 2 })
        check(render(operation) == reference,
              juce::String(operation == 0 ? "custom sample reset" : "factory sample replacement")
                  + " preserves an unrelated pad's uninterrupted audio");
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);
}

void testSequencerMidiNotesHaveFiniteLifetimes()
{
    for (const int blockSize : { 64, 257 })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto state = makeBypassTestProject(0);
        state.global.sequencerEnabled = true;
        state.global.samplerEnabled = false;
        state.patterns[0].lanes = { bsl::LaneState::make(4) };
        for (auto& beat : state.patterns[0].lanes[0].beats)
            for (auto& slice : beat.slices) slice.enabled = false;
        auto& beat = state.patterns[0].lanes[0].beats[0];
        beat = bsl::BeatState::withSubdivision(3, 0, 0.8f);
        const auto bytes = bsl::statecodec::encode(state);
        processor->setStateInformation(bytes.getData(), static_cast<int>(bytes.getSize()));
        processor->setRateAndBufferSizeDetails(48000, blockSize);
        processor->prepareToPlay(48000, blockSize);
        juce::AudioBuffer<float> audio(2, blockSize);
        int held = 0, ons = 0, offs = 0;
        for (int frame = 0; frame < 30000; frame += blockSize)
        {
            juce::MidiBuffer midi;
            // Native drum input replaces the sounding sequencer gate and is
            // forwarded; the replaced gate must not emit a second release.
            if (frame == 0) midi.addEvent(juce::MidiMessage::noteOn(1, 36, 0.9f), 1);
            if (frame == blockSize) midi.addEvent(juce::MidiMessage::noteOff(1, 36), 3);
            processor->processBlock(audio, midi);
            for (const auto metadata : midi)
            {
                const auto message = metadata.getMessage();
                if (message.isNoteOn()) { ++held; ++ons; }
                if (message.isNoteOff()) { --held; ++offs; }
                check(held >= 0 && held <= 1, "sequencer balances same-note retriggers");
            }
        }
        check(ons == 4 && offs == 4 && held == 0,
              "outgoing sequencer MIDI releases every note across callback boundaries");
        processor->releaseResources();
    }
}

void testRenderedLevelMetersAndLayout(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    processor->projectState().global.sequencerEnabled = false;
    // Meter assertions need an explicit signal, independent of empty-pad behavior.
    const auto wav = constantPcm16Wav(48000, 4096);
    const juce::MemoryBlock bytes(wav.data(), wav.size());
    auto& pad = processor->projectState().kit.pads[0];
    pad.factorySampleIds = {};
    pad.customSamples = {};
    pad.customSamples[0].name = "meter-signal.wav";
    pad.customSamples[0].sha256 = juce::SHA256(bytes).toHexString().toStdString();
    pad.customSamples[0].base64 = juce::Base64::toBase64(bytes.getData(), bytes.getSize()).toStdString();
    pad.gain = 1.5452543497085571f;
    const auto presetGain = pad.gain;
    processor->markProjectDirty();
    processor->publishProjectStateIfNeeded();
    processor->setRateAndBufferSizeDetails(48000, 64);
    processor->prepareToPlay(48000, 64);
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    auto* volume = childWithId<juce::Slider>(*editor, "sound.5");
    auto* pan = childWithId<juce::Slider>(*editor, "sound.6");
    check(volume != nullptr && volume->getSliderStyle() == juce::Slider::LinearVertical
          && pan != nullptr && pan->getSliderStyle() == juce::Slider::LinearHorizontal,
          "manual Level section has a vertical fader and horizontal pan slider");
    if (volume != nullptr)
    {
        check(std::abs(volume->getMaximum() - 1.9952623844146729) < 1e-12,
              "pad Level upper endpoint matches original +6 dB gain");
        check(std::abs(volume->valueToProportionOfLength(1.0)
                       - std::pow(1.0 / 1.9952623844146729, 0.3344777524471283)) < 1e-12,
              "pad Level unity position follows original nonlinear gain scale");
        check(std::abs(volume->proportionOfLengthToValue(0.9180639982223511)
                       - 1.5452543497085571) < 1e-6,
              "pad Level travel reproduces captured original gain sample");
        check(pad.gain == presetGain && volume->getValue() == static_cast<double>(presetGain),
              "opening editor preserves preset linear gain");
        volume->setValue(volume->proportionOfLengthToValue(0.9180639982223511),
                         juce::sendNotificationSync);
        check(std::abs(pad.gain - 1.5452543497085571f) < 1e-6f,
              "pad Level travel writes captured original gain to the project");
        volume->setValue(volume->getMaximum(), juce::sendNotificationSync);
        check(std::abs(pad.gain - 1.9952623844146729f) < 1e-6f,
              "pad Level reaches original +6 dB endpoint through editor callback");
        volume->setValue(presetGain, juce::sendNotificationSync);
    }
    juce::AudioBuffer<float> audio(2, 64);
    juce::MidiBuffer midi;
    processor->processBlock(audio, midi);
    check(processor->takeOutputPeak(0) == 0.0f && processor->takePadPeak(0) == 0.0f,
          "meters remain silent with raised faders but no audio");
    processor->triggerPad(0, 1.0f);
    float expectedLeft = 0.0f, expectedRight = 0.0f;
    for (int block = 0; block < 20; ++block)
    {
        midi.clear();
        processor->processBlock(audio, midi);
        expectedLeft = std::max(expectedLeft, audio.getMagnitude(0, 0, 64));
        expectedRight = std::max(expectedRight, audio.getMagnitude(1, 0, 64));
    }
    const auto left = processor->takeOutputPeak(0);
    const auto right = processor->takeOutputPeak(1);
    check(left > 0.0f && std::abs(left - expectedLeft) < 1e-6f
          && std::abs(right - expectedRight) < 1e-6f,
          "master meters accumulate actual output peaks until the UI reads them");
    check(processor->takeOutputPeak(0) == 0.0f && processor->takePadPeak(0) > 0.0f
          && processor->takePadPeak(1) == 0.0f,
          "reading meter clears its peak without cross-pad contamination");
    processor->triggerPad(0, 1.0f);
    midi.clear();
    processor->processBlock(audio, midi);
    int illuminatedPixels = 0;
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 1000.0;
    do
    {
        juce::Timer::callPendingTimersSynchronously();
        const auto image = editor->createComponentSnapshot(editor->getLocalBounds());
        illuminatedPixels = 0;
        for (int y = 612; y < 704; ++y)
            for (int x = 1233; x < 1249; ++x)
            {
                const auto colour = image.getPixelAt(x, y);
                illuminatedPixels += colour.getGreen() > 180 && colour.getRed() > 80 && colour.getBlue() < 100;
            }
        if (illuminatedPixels > 20) break;
        juce::Thread::sleep(10);
    } while (juce::Time::getMillisecondCounterHiRes() < deadline);
    check(illuminatedPixels > 20, "rendered audio illuminates the real master meter in the editor");
    saveVisual(*editor, output, "live-level-meters.png");
    processor->releaseResources();
}

void testTutorialEffectDragValue(const juce::File& output)
{
    for (const int width : { 960, 1280 })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(width, width * 9 / 16);
        editor->setVisible(true);
        auto* readout = childWithId<juce::Label>(*editor, "effect.drag-value");
        check(readout != nullptr, "tutorial effect drag readout exists");
        if (readout == nullptr) continue;
        check(!readout->isVisible(), "drag readout is hidden at rest");
        bool interceptsSelf = true, interceptsChildren = true;
        readout->getInterceptsMouseClicks(interceptsSelf, interceptsChildren);
        check(!interceptsSelf && !interceptsChildren, "drag readout cannot steal mouse input");
        for (const int index : { 8, 9 })
        {
            auto* control = childWithId<juce::Slider>(*editor, ("effect." + juce::String(index)).toRawUTF8());
            check(control != nullptr, "tutorial Dist/Gain control exists");
            if (control == nullptr) continue;
            const double initial = index == 8 ? 0.72 : 0.47;
            control->setValue(initial, juce::sendNotificationSync);
            // Wheel/keyboard gestures do not reuse a previous mouse anchor.
            control->onDragStart();
            check(!readout->isVisible(), "non-mouse gesture leaves the drag readout hidden");
            control->onDragEnd();
            const float scale = static_cast<float>(width) / 1280.0f;
            const auto local = juce::Point<float>(static_cast<float>(control->getWidth()) * 0.8f,
                index == 9 ? control->getPositionOfValue(initial)
                           : static_cast<float>(control->getHeight()) * 0.5f);
            const auto down = visualEvent(*editor, control->getPosition().toFloat() + local)
                .getEventRelativeTo(control);
            control->mouseDown(down);
            check(readout->isVisible(), "mouse down shows tutorial numeric readout");
            const auto bounds = readout->getBounds();
            check(bounds.getWidth() == juce::roundToInt(80.0f * scale)
                      && bounds.getHeight() == juce::roundToInt(50.0f * scale),
                  "readout uses the tutorial box dimensions at both editor scales");
            check(std::abs(bounds.getCentreX() - (control->getX() + local.x)) <= 1.0f
                      && bounds.getBottom() == control->getY() - juce::roundToInt(12.0f * scale),
                  "readout anchors above the initial mouse x and the control label");
            if (index == 8)
                check(readout->getText() == "72%", "Dist readout displays a whole percentage");
            else
                check(readout->getText() == juce::String(control->getValue(), 2),
                      "Gain readout displays two decimals");
            const auto screenshot = juce::String(index == 8 ? "dist" : "gain")
                + "-drag-value-" + juce::String(width) + ".png";
            saveVisual(*editor, output, screenshot.toRawUTF8());
            const auto startValue = control->getValue();
            for (const float delta : { -8.0f, -16.0f })
            {
                control->mouseDrag(down.withNewPosition(local + juce::Point<float>(0.0f, delta * scale)));
                check(readout->getBounds() == bounds, "readout remains fixed while mouse moves");
                check(readout->getText() == (index == 8
                    ? juce::String(juce::roundToInt(control->getValue() * 100.0)) + "%"
                    : juce::String(control->getValue(), 2)), "readout follows live drag value");
            }
            check(std::abs(control->getValue() - startValue) > 0.01,
                  "real mouse drag changes the effect value");
            const auto& pads = processor->projectState().kit.pads;
            check(index == 8 ? std::abs(pads[0].distortionMix - control->getValue()) < 1e-6
                             : std::all_of(pads.begin(), pads.end(), [control](const auto& pad) {
                                   return std::abs(pad.distortionDrive - control->getValue()) < 1e-6;
                               }), "drag publishes the selected send or shared Gain to the model");
            control->mouseUp(down.withNewPosition(local + juce::Point<float>(0.0f, -16.0f * scale)));
            check(!readout->isVisible(), "mouse release removes the tutorial readout");
            childWithId<juce::TextButton>(*editor, "toolbar.undo")->onClick();
            check(std::abs(control->getValue() - initial) < 1e-6,
                  "one undo restores the entire Dist/Gain drag");
            control->mouseDown(down);
            childWithId<juce::TextButton>(*editor, "brush.dice")->onClick();
            check(!readout->isVisible(), "changing panel cancels the drag readout");
            control->mouseUp(down);
            childWithId<juce::TextButton>(*editor, "brush.drum")->onClick();
        }
        saveVisual(*editor, output, width == 1280 ? "effect-drag-released.png" : "effect-drag-released-small.png");
    }
}

void testCloseEditorDuringEffectDrag()
{
    for (const int index : { 8, 9 })
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        editor->setVisible(true);
        auto* control = childWithId<juce::Slider>(*editor,
            ("effect." + juce::String(index)).toRawUTF8());
        check(control != nullptr, "close-during-drag control exists");
        if (control == nullptr) continue;
        const auto point = control->getBounds().getCentre().toFloat();
        control->mouseDown(visualEvent(*editor, point).getEventRelativeTo(control));
        check(childWithId<juce::Label>(*editor, "effect.drag-value")->isVisible(),
              "close-during-drag begins with a live readout");
        editor.reset();
        editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
        editor->setSize(1280, 720);
        check(!childWithId<juce::Label>(*editor, "effect.drag-value")->isVisible(),
              "reopened editor has no stale drag readout");
    }
}

void testSeparateDriveAndDistControls(const juce::File& output)
{
    auto processor = std::make_unique<BeatScholarLinuxProcessor>();
    // Control isolation needs neutral settings, independent of the installed factory kit.
    processor->projectState().kit = bsl::KitState {};
    auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
    editor->setSize(1280, 720);
    editor->setVisible(true);
    auto& pad = processor->projectState().kit.pads[0];
    auto* drive = childWithId<juce::Slider>(*editor, "effect.3");
    auto* dist = childWithId<juce::Slider>(*editor, "effect.8");
    check(drive != nullptr && dist != nullptr, "documented Drive and Dist controls exist");
    if (drive == nullptr || dist == nullptr) return;
    check(editor->getComponentAt(drive->getBounds().getCentre()) == drive
              && editor->getComponentAt(dist->getBounds().getCentre()) == dist,
          "Drive and Dist controls receive input at their visible centres");
    check(drive->getMinimum() == 0.0 && drive->getMaximum() == 24.0,
          "Drive exposes the native 0..24 dB control range");
    const std::array<std::pair<double, double>, 5> nativeDrivePositions {{{0.0, 0.0},
        {6.0, 0.311383776}, {12.0, 0.5}, {18.0, 0.720252418}, {24.0, 1.0}}};
    for (const auto& [decibels, position] : nativeDrivePositions)
    {
        check(std::abs(drive->valueToProportionOfLength(decibels) - position) < 1e-8,
              "Drive marker follows the native gain-domain range");
        check(std::abs(drive->proportionOfLengthToValue(position) - decibels) < 1e-6,
              "Drive mouse travel converts back to the native dB value");
    }
    // Original VST3 TrackFX_FormatParamValueNormalized capture, 2026-11-23.
    // The reference formats dB to two decimal places.
    const std::array<std::pair<double, double>, 8> capturedDriveValues {{{0.0, 0.0},
        {0.01, 0.0}, {0.1, 0.60}, {0.25, 4.07}, {0.5, 12.0},
        {0.75, 18.72}, {0.9, 22.03}, {1.0, 24.0}}};
    for (const auto& [position, decibels] : capturedDriveValues)
        check(std::abs(drive->proportionOfLengthToValue(position) - decibels) < 0.0051,
              "Drive travel matches captured original parameter formatting");
    drive->setValue(6.0, juce::dontSendNotification);
    saveVisual(*editor, output, "drive-native-6db.png");
    drive->setValue(18.0, juce::dontSendNotification);
    saveVisual(*editor, output, "drive-native-18db.png");
    drive->setValue(0.0, juce::dontSendNotification);
    pad.nativeDriveInsert = false;
    drive->setValue(12.0, juce::sendNotificationSync);
    check(pad.nativeDriveInsert && pad.driveEnabled && pad.driveGainDb == 12.0f && pad.distortionMix == 0.0f,
          "Drive sets insert gain without changing Dist send");
    auto* gain = childWithId<juce::Slider>(*editor, "effect.9");
    check(gain != nullptr && gain->getSliderStyle() == juce::Slider::LinearVertical,
          "manual parallel distortion Gain fader is available");
    if (gain != nullptr)
    {
        check(gain->getMinimum() == 0.0 && gain->getMaximum() == 1.0,
              "parallel Gain matches original normalized range");
        for (double position : {0.0, 0.01, 0.1, 0.25, 0.5, 0.75, 0.9, 1.0})
        {
            check(std::abs(gain->proportionOfLengthToValue(position) - position) < 1e-9,
                  "parallel Gain travel matches captured original linear values");
            check(std::abs(gain->valueToProportionOfLength(position) - position) < 1e-9,
                  "parallel Gain marker matches captured original linear values");
        }
        gain->setValue(0.82, juce::sendNotificationSync);
        check(std::all_of(processor->projectState().kit.pads.begin(), processor->projectState().kit.pads.end(),
                  [](const auto& sound) { return std::abs(sound.distortionDrive - 0.82f) < 1e-6f; }),
              "parallel Gain affects all drum sends");
        check(pad.driveGainDb == 12.0f && pad.distortionMix == 0.0f && pad.gain == 1.0f,
              "parallel Gain preserves insert Drive, send level, and sample volume");
        check(processor->restoreProjectHistory(false), "shared parallel Gain can be undone");
        check(std::all_of(processor->projectState().kit.pads.begin(), processor->projectState().kit.pads.end(),
                  [](const auto& sound) { return sound.distortionDrive == 0.5f; }),
              "one undo restores every pad's parallel Gain");
    }
    dist->setValue(0.6, juce::sendNotificationSync);
    check(std::abs(pad.distortionMix - 0.6f) < 1e-6f && pad.driveGainDb == 12.0f && pad.delay == 0.0f,
          "Dist changes parallel distortion independently of Drive and delay");
    auto* reverb = childWithId<juce::Slider>(*editor, "effect.6");
    auto* room = childWithId<juce::Slider>(*editor, "effect.7");
    if (reverb != nullptr && room != nullptr && gain != nullptr)
    {
        reverb->setValue(0.26, juce::sendNotificationSync);
        room->setValue(0.45, juce::sendNotificationSync);
        dist->setValue(0.29, juce::sendNotificationSync);
        saveVisual(*editor, output, "sampler-sends-manual.png");
        for (const int width : {1280, 960})
        {
            editor->setSize(width, width * 720 / 1280);
            const auto snapshot = gain->createComponentSnapshot(gain->getLocalBounds());
            int left = snapshot.getWidth(), right = -1;
            for (int y = 0; y < snapshot.getHeight(); ++y)
                for (int x = 0; x < snapshot.getWidth(); ++x)
                {
                    const auto pixel = snapshot.getPixelAt(x, y);
                    if (pixel.getRed() > 160 && pixel.getGreen() > 160 && pixel.getBlue() > 160)
                    {
                        left = std::min(left, x);
                        right = std::max(right, x);
                    }
                }
            const double designWidth = (right - left + 1) * 1280.0 / width;
            check(right >= left && designWidth >= 8.0 && designWidth <= 11.0,
                  "Gain thumb matches scaled official tutorial width at both editor sizes");
            saveVisual(*editor, output, width == 1280 ? "gain-reference-1280.png" : "gain-reference-960.png");
        }
        editor->setSize(1280, 720);
        reverb->setValue(0.0, juce::sendNotificationSync);
        room->setValue(0.5, juce::sendNotificationSync);
        dist->setValue(1.0, juce::sendNotificationSync);
        saveVisual(*editor, output, "sampler-sends-range.png");
    }
}
}

void testOneShotAutomation()
{
    for (const bool hostClock : { false, true })
    for (const bool enabled : { false, true })
    {
        const auto savedMode = renderSequencedGateCase(48000, 511, enabled, hostClock);
        const auto automatedMode = renderSequencedGateCase(48000, 511, enabled, hostClock, nullptr, true);
        check(savedMode == automatedMode,
              "One Shot automation overrides opposite saved mode in hosted and standalone audio");
    }
    BeatScholarLinuxProcessor processor;
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
    {
        auto* parameter = processor.parameters().getParameter(
            "pad" + juce::String(static_cast<int>(pad + 1)) + "OneShot");
        check(parameter != nullptr, "every pad exposes One Shot automation");
        if (parameter == nullptr) continue;
        check(parameter->getNumSteps() == 2, "One Shot is boolean");
        check(processor.getParameters().indexOf(parameter) == 397 + static_cast<int>(pad),
              "One Shot appends after existing parameters");
        for (const bool enabled : { false, true })
        {
            parameter->setValueNotifyingHost(enabled ? 1.0f : 0.0f);
            juce::MemoryBlock saved;
            processor.getStateInformation(saved);
            bsl::ProjectState decoded;
            check(bsl::statecodec::decode(saved.getData(), saved.getSize(), decoded)
                      && decoded.kit.pads[pad].oneShot == enabled,
                  "automated One Shot is included in saved project");
            parameter->setValueNotifyingHost(enabled ? 0.0f : 1.0f);
            processor.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
            check((parameter->getValue() >= 0.5f) == enabled, "One Shot restores from project");
        }
        processor.syncAutomatedValuesToProject();
        processor.projectEditor().checkpoint(bsl::HistoryParameters::padOneShot, pad);
        parameter->setValueNotifyingHost(0.0f);
        check(processor.restoreProjectHistory(false) && parameter->getValue() == 1.0f,
              "One Shot undo restores the selected pad parameter");
        check(processor.restoreProjectHistory(true) && parameter->getValue() == 0.0f,
              "One Shot redo restores the selected pad parameter");
        processor.projectEditor().checkpoint();
        parameter->setValueNotifyingHost(1.0f);
        check(processor.restoreProjectHistory(false) && parameter->getValue() == 1.0f,
              "unrelated undo preserves One Shot automation");
    }
}

void testSwingReferenceAutomation()
{
    BeatScholarLinuxProcessor processor;
    auto* parameter = processor.parameters().getParameter("swingReference");
    check(parameter != nullptr, "SwingRef is exposed to the host");
    if (parameter == nullptr) return;
    check(parameter->getNumSteps() == 3 && parameter->isDiscrete(), "SwingRef exposes three discrete choices");
    check(processor.getParameters().indexOf(parameter) == 396, "SwingRef appends without shifting existing parameters");
    const std::array values { 0.0f, 0.25f, 0.2501f, 0.5f, 0.7499f, 0.75f, 1.0f };
    const std::array indices { 0, 0, 1, 1, 1, 2, 2 };
    const std::array labels { "1/8", "1/4", "1/2" };
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        check(parameter->getText(values[i], 32) == labels[indices[i]], "SwingRef text matches captured original thresholds");
        parameter->setValueNotifyingHost(values[i]);
        juce::MemoryBlock saved;
        processor.getStateInformation(saved);
        bsl::ProjectState decoded;
        check(bsl::statecodec::decode(saved.getData(), saved.getSize(), decoded)
                  && static_cast<int>(decoded.global.swingReference) == indices[i],
              "host SwingRef automation is included in saved state");
        processor.syncAutomatedValuesToProject();
        check(static_cast<int>(processor.projectState().global.swingReference) == indices[i],
              "SwingRef automation reaches the editor project state");
        parameter->setValueNotifyingHost(0.5f);
        processor.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
        check(parameter->getValue() == static_cast<float>(indices[i]) * 0.5f,
              "saved SwingRef restores the host parameter");
    }
    parameter->setValueNotifyingHost(0.5f);
    processor.syncAutomatedValuesToProject();
    processor.projectEditor().checkpoint(bsl::HistoryParameters::swingReference);
    parameter->setValueNotifyingHost(1.0f);
    processor.syncAutomatedValuesToProject();
    check(processor.restoreProjectHistory(false) && parameter->getValue() == 0.5f,
          "SwingRef undo restores the host parameter");
    check(processor.restoreProjectHistory(true) && parameter->getValue() == 1.0f,
          "SwingRef redo restores the host parameter");
    processor.projectEditor().checkpoint();
    parameter->setValueNotifyingHost(0.0f);
    check(processor.restoreProjectHistory(false) && parameter->getValue() == 0.0f,
          "unrelated project undo preserves current SwingRef automation");
}

// Previous/next arrow regression coverage for the preset, kit and Randomizer
// header arrows. Every case drives the real arrow handler (the button onClick),
// so it exercises contentFiles(), loadAdjacentContent() and the processor load
// path, against temporary fixture trees under an isolated XDG_DATA_HOME. No
// installed factory file is read or written.
//
// Expectation provenance, labelled per phase:
//   CAPTURED  - reproduces transitions seen in the original 1.6.2 captures
//               (randomizer-menu-original-20261126 captures 07-10): Init -> next
//               is the first factory item, first -> previous wraps to the last
//               factory item, last -> next wraps to the first, first -> next is
//               the second. The fixture names/folders mirror the real Step
//               Randomizer tree so the order is the captured order. The original
//               preset and kit arrows were not captured separately; the same
//               contract is asserted for them as CANDIDATE behaviour.
//   CANDIDATE - current candidate semantics with no original capture: menu-
//               selected anchor, unreadable-entry skip, deleted anchor, and the
//               Factory-then-User concatenation with full-path ordering. These
//               pin the present behaviour against regressions; they are NOT
//               evidence of original parity.
void testNavigationArrows(const juce::File& output)
{
    enum Kind { presetKind = 0, kitKind = 1, randomizerKind = 2 };
    struct KindInfo { const char* name; const char* factory; const char* user; const char* extension; };
    static constexpr KindInfo kinds[] {
        { "preset", "Factory/Presets", "User/Presets", "bslpreset" },
        { "kit", "Factory/Kits", "User/Kits", "bslkit" },
        { "randomizer", "Factory/Step Randomizer", "User/Randomizers", "bslrandom" },
    };

    const auto previousXdg = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("navigation-arrows-xdg");
    xdg.deleteRecursively();
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);

    for (int k = 0; k < 3; ++k)
    {
        const auto& info = kinds[k];
        const juce::String label = juce::String(info.name) + " arrows: ";
        const auto factory = bsl::dataRoot().getChildFile(info.factory);
        const auto user = bsl::dataRoot().getChildFile(info.user);
        const auto file = [&](const juce::File& base, const char* relative) {
            return base.getChildFile(juce::String(relative) + "." + info.extension);
        };
        // A distinguishing payload per file so the load, not only the anchor, is observed.
        int serial = 0;
        std::map<juce::String, int> serialOf;
        const auto write = [&](const juce::File& target) {
            const int id = ++serial;
            serialOf[target.getFullPathName()] = id;
            juce::String json;
            if (k == presetKind)
            {
                auto state = bsl::ProjectState::makeMainInit();
                state.patterns[0].name = "nav-" + std::to_string(id);
                json = bsl::statecodec::encodePresetJson(state);
            }
            else if (k == kitKind)
            {
                json = bsl::statecodec::encodeKitJson(bsl::ProjectState::makeMainInit().kit,
                                                      bsl::ProjectState::makeMainInit().master);
            }
            else
            {
                auto settings = bsl::RandomizerSettings::makeInitPreset();
                settings.triggerChance = 0.05f + 0.01f * static_cast<float>(id);
                json = bsl::statecodec::encodeRandomizerJson(settings);
            }
            check(json.isNotEmpty() && target.getParentDirectory().createDirectory().wasOk()
                      && target.replaceWithText(json), label + "write fixture " + target.getFileName());
        };

        // Mirrors the captured Step Randomizer order: first Basic Claps, second
        // Basic Drum Fill, last Snare Replacer, spanning three category folders.
        const auto claps = file(factory, "Basic Randomizers/Basic Claps");
        const auto drumFill = file(factory, "Basic Randomizers/Basic Drum Fill");
        const auto broken = file(factory, "Basic Randomizers/Basic Fill Broken");
        const auto hatShuffle = file(factory, "Hi Hats/Hat Shuffle");
        const auto snare = file(factory, "Utilities/Snare Replacer");
        for (const auto& f : { claps, drumFill, hatShuffle, snare }) write(f);

        auto processor = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_Standalone);
        BeatScholarLinuxEditor editor(*processor);
        editor.setSize(960, 540);

        const auto anchor = [&]() -> juce::File {
            const auto& ui = processor->projectState().ui;
            return juce::File(juce::String(k == presetKind ? ui.presetFile
                                         : k == kitKind ? ui.kitFile : ui.randomizerFile));
        };
        const auto reset = [&] {
            if (k == presetKind) processor->resetPresetToInit();
            else if (k == kitKind) processor->resetKitToInit();
            else processor->resetRandomizerToInit();
        };
        const auto loadAsMenuDoes = [&](const juce::File& target) {
            // The menu callbacks call exactly these processor loads for a clicked entry.
            const bool loaded = k == presetKind ? processor->loadPresetFile(target)
                              : k == kitKind ? processor->loadKitFile(target)
                                             : processor->loadRandomizerFile(target);
            check(loaded, label + "menu-style load of " + target.getFileName());
        };
        const auto payloadMatches = [&](const juce::File& target) {
            const int id = serialOf[target.getFullPathName()];
            if (k == presetKind)
                return processor->projectState().patterns[0].name == "nav-" + std::to_string(id);
            if (k == randomizerKind)
                return std::abs(processor->projectState().randomizer.triggerChance
                                - (0.05f + 0.01f * static_cast<float>(id))) < 1.0e-4f;
            return true; // Kit payloads are identical; the anchor is the observable.
        };
        const auto step = [&](int direction, const juce::File& expected, const char* what) {
            BeatScholarLinuxEditorTestAccess::clickNavigationArrow(editor, k, direction);
            check(anchor() == expected, label + what + " (anchor "
                  + anchor().getRelativePathFrom(bsl::dataRoot()) + ", expected "
                  + expected.getRelativePathFrom(bsl::dataRoot()) + ")");
            if (anchor() == expected)
                check(payloadMatches(expected), label + what + " loads the file's own content");
        };

        // CAPTURED (randomizer) / CANDIDATE (preset, kit): the factory-only cycle.
        reset();
        check(anchor() == juce::File(), label + "Init leaves no anchor");
        step(1, claps, "Init -> next is the first factory item");
        step(-1, snare, "first -> previous wraps to the last factory item");
        step(1, claps, "last -> next wraps to the first factory item");
        step(1, drumFill, "first -> next is the second item");
        step(1, hatShuffle, "next crosses into the following category folder");
        step(-1, drumFill, "previous crosses back to the preceding category folder");
        // CANDIDATE only: Init -> previous has no capture (original lands on an unknown item).
        reset();
        step(-1, snare, "[candidate, uncaptured] Init -> previous is the last item");

        // CANDIDATE: a menu-selected item becomes the anchor for the next arrow.
        loadAsMenuDoes(hatShuffle);
        step(1, snare, "[candidate] after a menu selection next continues from the selected item");
        loadAsMenuDoes(claps);
        step(-1, snare, "[candidate] after a menu selection previous continues from the selected item");

        // CANDIDATE: an unreadable entry (undecodable text) is skipped in both directions.
        check(broken.replaceWithText("this is not valid state"), label + "write unreadable fixture");
        loadAsMenuDoes(drumFill);
        step(1, hatShuffle, "[candidate] next skips an unreadable entry");
        step(-1, drumFill, "[candidate] previous skips an unreadable entry");
        check(anchor() != broken, label + "the unreadable entry never becomes the anchor");

        // CANDIDATE: a deleted anchor is not in the list, so next restarts at the
        // first item and previous restarts at the last item.
        loadAsMenuDoes(hatShuffle);
        check(hatShuffle.deleteFile(), label + "delete the current anchor file");
        step(1, claps, "[candidate] deleted anchor -> next is the first item");
        write(hatShuffle);
        loadAsMenuDoes(hatShuffle);
        check(hatShuffle.deleteFile(), label + "delete the current anchor file again");
        step(-1, snare, "[candidate] deleted anchor -> previous is the last item");

        // CANDIDATE: User items follow all Factory items, ordered by full path
        // (case-insensitive) with subfolders interleaved, not directories first.
        // The popup menu lists directories first, so the arrow order differs from the
        // menu order when a User folder holds loose files beside subfolders. The
        // original User-tree order was never captured; do not read this as parity.
        const auto userAlpha = file(user, "Alpha");
        const auto userLower = file(user, "b");
        const auto userNested = file(user, "Zed Folder/a");
        for (const auto& f : { userAlpha, userLower, userNested }) write(f);
        loadAsMenuDoes(snare);
        step(1, userAlpha, "[candidate] last Factory item -> next is the first User item");
        step(1, userLower, "[candidate] User order is case-insensitive full-path (Alpha, b)");
        step(1, userNested, "[candidate] User subfolder file sorts by full path (Zed Folder after b)");
        step(1, claps, "[candidate] last User item -> next wraps to the first Factory item");
        step(-1, userNested, "[candidate] first Factory item -> previous wraps to the last User item");
    }

    if (previousXdg.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previousXdg.toRawUTF8(), 1);
    xdg.deleteRecursively();
}

// Original 1.6.2 keeps the last selected Randomizer across an application restart:
// randomizer-menu-original-20261126/04-randomizer.png (first boot) reads "Init";
// the session ended on Basic Drum Fill; randomizer-default-original-20261126/
// 04-randomizer.png (a later boot) reads "Basic Drum Fill" with its Drum Selection,
// Chance, Spacing, Min and Max restored. The Linux standalone persists through
// JUCE's StandalonePluginHolder: closeButtonPressed() -> savePluginState() stores
// getStateInformation() as base64 under "filterState"; the holder constructor ->
// reloadPluginState() feeds it to setStateInformation(). This test reproduces that
// exact sequence (state -> base64 -> PropertySet -> base64 -> new processor) for a
// loaded, non-Init Randomizer. The existing Init-only host-recall check
// (testRandomizerInit) and the state codec round trip do not cover this case.
// It does not exercise the real settings file or the window close; those remain
// manual/VM steps.
void testRandomizerSurvivesStandaloneRestart(const juce::File& output)
{
    const auto previousXdg = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("randomizer-restart-xdg");
    xdg.deleteRecursively();
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);

    auto settings = bsl::RandomizerSettings::makeInitPreset();
    settings.selectedPads = { 1, 2, 3 };
    settings.selectedSubdivisions = { 3, 5 };
    settings.fillEmptyOnly = true;
    settings.triggerChance = 0.89f;
    settings.spacing = 0.44f;
    settings.minimumVelocity = 0.59f;
    settings.maximumVelocity = 0.87f;
    const auto file = bsl::dataRoot().getChildFile(
        "Factory/Step Randomizer/Basic Randomizers/Basic Drum Fill.bslrandom");
    check(file.getParentDirectory().createDirectory().wasOk()
              && file.replaceWithText(bsl::statecodec::encodeRandomizerJson(settings)),
          "write restart Randomizer fixture");

    auto first = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_Standalone);
    check(first->loadRandomizerFile(file), "load a non-Init Randomizer before the simulated close");
    const auto expected = bsl::statecodec::encodeRandomizerJson(first->projectState().randomizer);

    // JUCE closeButtonPressed(): savePluginState() into the settings PropertySet.
    juce::MemoryBlock saved;
    first->getStateInformation(saved);
    juce::PropertySet properties;
    properties.setValue("filterState", saved.toBase64Encoding());
    first.reset();

    // JUCE holder construction: reloadPluginState() into a brand-new processor.
    auto second = makeProcessorForWrapper(juce::AudioProcessor::wrapperType_Standalone);
    juce::MemoryBlock restored;
    check(restored.fromBase64Encoding(properties.getValue("filterState")) && restored.getSize() > 0,
          "settings value decodes back to the saved state bytes");
    second->setStateInformation(restored.getData(), static_cast<int>(restored.getSize()));
    BeatScholarLinuxEditor editor(*second);
    editor.setSize(960, 540);

    check(bsl::statecodec::encodeRandomizerJson(second->projectState().randomizer) == expected,
          "restart restores every Randomizer setting, not only the name");
    check(juce::File(juce::String(second->projectState().ui.randomizerFile)) == file,
          "restart restores the selected Randomizer identity (arrow anchor)");
    // The preset header is populated when its panel is opened.
    childWithId<juce::TextButton>(editor, "brush.dice")->onClick();
    auto* header = childWithId<juce::TextButton>(editor, "random.preset");
    check(header != nullptr && header->getButtonText() == "Basic Drum Fill",
          "restart shows the restored Randomizer name in the header, not Init");

    // The arrows continue from the restored anchor after a restart.
    const auto next = bsl::dataRoot().getChildFile(
        "Factory/Step Randomizer/Hi Hats/Hat Shuffle.bslrandom");
    check(next.getParentDirectory().createDirectory().wasOk()
              && next.replaceWithText(bsl::statecodec::encodeRandomizerJson(
                  bsl::RandomizerSettings::makeInitPreset())),
          "write restart successor fixture");
    BeatScholarLinuxEditorTestAccess::clickNavigationArrow(editor, 2, 1);
    check(juce::File(juce::String(second->projectState().ui.randomizerFile)) == next,
          "next arrow after a restart continues from the restored Randomizer");

    if (previousXdg.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previousXdg.toRawUTF8(), 1);
    xdg.deleteRecursively();
}

void testManualShortcutLaunch()
{
    const auto logPath = juce::SystemStats::getEnvironmentVariable("BSL_TEST_OPEN_LOG", "");
    if (logPath.isEmpty()) return; // Never launch a browser outside the isolated runner.
    const juce::File log(logPath);
    const auto manual = bsl::dataRoot().getChildFile("Manual.pdf");
    check(!manual.exists(), "manual launch fixture starts without an installed manual");
    BeatScholarLinuxProcessor processor;
    BeatScholarLinuxEditor editor(processor);
    for (const bool local : { false, true })
    {
        if (local)
        {
            check(manual.getParentDirectory().createDirectory().wasOk(), "create manual fixture directory");
            check(manual.replaceWithText("%PDF-1.4\n"), "create local manual fixture");
        }
        log.deleteFile();
        const auto expected = bsl::manualUrl().toString(false);
        check(editor.keyPressed(juce::KeyPress(juce::KeyPress::F1Key)), "F1 is handled");
        for (int attempt = 0; attempt < 100 && !log.existsAsFile(); ++attempt)
            juce::Thread::sleep(10);
        check(log.loadFileAsString().trim() == expected,
              local ? "F1 launches the local manual" : "F1 launches the official fallback URL");
    }
    manual.deleteFile();
}

void testDefaultEditorSizeAndF2(const juce::File& output)
{
    BeatScholarLinuxProcessor processor;
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor.createEditor());
    check(editor->getWidth() == 960 && editor->getHeight() == 540,
          "fresh editor uses the reference 960x540 default");
    for (const auto size : { juce::Point<int>(1280, 720), juce::Point<int>(480, 270) })
    {
        editor->setSize(size.x, size.y);
        check(editor->keyPressed(juce::KeyPress(juce::KeyPress::F2Key)),
              "editor handles the F2 reset shortcut");
        check(editor->getWidth() == 960 && editor->getHeight() == 540,
              "F2 restores reference size from larger and smaller layouts");
    }
    saveVisual(*editor, output, "default-size-f2.png");
}

void testPrivateWordmark(const juce::File& output)
{
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("wordmark-xdg");
    const auto asset = xdg.getChildFile("BeatScholarLinux/Private/BeatScholarWordmark.svg");
    check(asset.getParentDirectory().createDirectory().wasOk(), "create isolated wordmark directory");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    {
        for (int fixture = 0; fixture < 5; ++fixture)
        {
            asset.deleteFile();
            if (fixture == 1)
                check(asset.replaceWithText("not SVG"), "write invalid local wordmark");
            if (fixture == 2)
                check(asset.replaceWithText(
                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"215\" height=\"67\">"
                    "<rect width=\"215\" height=\"67\" fill=\"#ff0000\"/></svg>"),
                    "write synthetic local wordmark");
            if (fixture == 3)
                check(asset.replaceWithText(juce::String::repeatedString("x", 256 * 1024 + 1)),
                      "write oversized local wordmark");
            if (fixture == 4)
                check(asset.replaceWithText(
                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"215\" height=\"67\">"
                    "<rect x=\"40\" y=\"20\" width=\"135\" height=\"27\" fill=\"#ff0000\"/></svg>"),
                    "write synthetic wordmark with canvas margins");
            auto processor = makeProcessorForWrapper(wrapper);
            auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
            const bool valid = fixture == 2 || fixture == 4;
            check(BeatScholarLinuxEditorTestAccess::hasPrivateWordmark(*editor) == valid,
                  "only valid bounded SVG replaces the wordmark");
            check(BeatScholarLinuxEditorTestAccess::hasFallbackWordmark(*editor) != valid,
                  "absent or invalid SVG keeps the fallback title visible");
            asset.deleteFile(); // The editor caches artwork rather than re-reading while painting.
            const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
            check((snapshot.getPixelAt(50, 24) == juce::Colours::red) == valid,
                  "both wrappers render cached local artwork at the toolbar location");
            if (fixture == 4)
                check(snapshot.getPixelAt(13, 24) != juce::Colours::red,
                      "wordmark preserves SVG canvas margins instead of stretching visible paths");
        }
    }
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);
}

void testPrivateAboutArtwork(const juce::File& output)
{
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("about-xdg");
    const auto asset = xdg.getChildFile("BeatScholarLinux/Private/ModalicsWordmark.svg");
    check(asset.getParentDirectory().createDirectory().wasOk(), "create isolated About artwork directory");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    {
        for (int fixture = 0; fixture < 5; ++fixture)
        {
            asset.deleteFile();
            if (fixture == 1)
                check(asset.replaceWithText("not SVG"), "write invalid About artwork");
            if (fixture == 2 || fixture == 4)
                check(asset.replaceWithText(
                    juce::String("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"161\" height=\"35\">")
                    + (fixture == 2 ? "<rect width=\"161\" height=\"35\" fill=\"#ff0000\"/>"
                                    : "<rect x=\"30\" y=\"5\" width=\"100\" height=\"25\" fill=\"#ff0000\"/>")
                    + "</svg>"), "write synthetic About artwork");
            if (fixture == 3)
                check(asset.replaceWithText(juce::String::repeatedString("x", 256 * 1024 + 1)),
                      "write oversized About artwork");
            auto processor = makeProcessorForWrapper(wrapper);
            auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
            asset.deleteFile(); // Cached once; painting does not depend on the file remaining present.
            const auto snapshot = editor->createComponentSnapshot(editor->getLocalBounds());
            check((snapshot.getPixelAt(900, 25) == juce::Colours::red) == (fixture == 2 || fixture == 4),
                  "both wrappers render only valid bounded cached About artwork");
            if (fixture == 4)
                check(snapshot.getPixelAt(869, 25) != juce::Colours::red,
                      "About artwork preserves nominal canvas margins");
        }
    }
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);
}

void testPrivateDrumArtwork(const juce::File& output)
{
    using Access = BeatScholarLinuxEditorTestAccess;
    const auto previous = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    const auto xdg = output.getChildFile("drum-artwork-xdg");
    const auto directory = xdg.getChildFile("BeatScholarLinux/Private/Drums");
    check(directory.createDirectory().wasOk(), "create isolated drum artwork directory");
    const auto kickAsset = directory.getChildFile("pad-00.svg");
    const auto rimAsset = directory.getChildFile("pad-02.svg");
    const auto tomAsset = directory.getChildFile("pad-11.svg");
    const auto rideAsset = directory.getChildFile("pad-07.svg");
    setenv("XDG_DATA_HOME", xdg.getFullPathName().toRawUTF8(), 1);
    for (const auto wrapper : { juce::AudioProcessor::wrapperType_Standalone,
                               juce::AudioProcessor::wrapperType_VST3 })
    {
        for (int fixture = 0; fixture < 5; ++fixture)
        {
            kickAsset.deleteFile();
            rimAsset.deleteFile();
            tomAsset.deleteFile();
            rideAsset.deleteFile();
            const bool valid = fixture == 2 || fixture == 4;
            if (fixture == 1)
                check(kickAsset.replaceWithText("not SVG"), "write invalid drum artwork");
            if (valid)
            {
                check(kickAsset.replaceWithText(
                    juce::String("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"73\" height=\"82\">")
                    + (fixture == 2 ? "<rect width=\"73\" height=\"82\" fill=\"#ff0000\"/>"
                                    : "<rect x=\"20\" y=\"25\" width=\"33\" height=\"32\" fill=\"#ff0000\"/>")
                    + "</svg>"), "write synthetic drum artwork");
                check(rimAsset.replaceWithText(
                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"73\" height=\"82\">"
                    "<rect width=\"73\" height=\"82\" fill=\"#00ff00\"/></svg>"),
                    "write second pad artwork");
                check(tomAsset.replaceWithText(
                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"73\" height=\"83\">"
                    "<rect x=\"20\" y=\"25\" width=\"33\" height=\"32\" fill=\"#0000ff\"/></svg>"),
                    "write transparent tom artwork shared by panel and tile");
                check(rideAsset.replaceWithText(
                    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"73\" height=\"82\">"
                    "<rect x=\"20\" y=\"25\" width=\"33\" height=\"32\" fill=\"#ff00ff\"/></svg>"),
                    "write transparent Ride artwork shared by panel and tile");
            }
            if (fixture == 3)
                check(kickAsset.replaceWithText(juce::String::repeatedString("x", 256 * 1024 + 1)),
                      "write oversized drum artwork");
            auto processor = makeProcessorForWrapper(wrapper);
            processor->projectState() = bsl::ProjectState::makeMainInit();
            auto editor = std::make_unique<BeatScholarLinuxEditor>(*processor);
            check(Access::hasPrivateDrumArtwork(*editor, 0) == valid,
                  "only valid bounded drum SVG replaces the fallback");
            check(!Access::hasPrivateDrumArtwork(*editor, 10), "missing pad retains its independent fallback");
            kickAsset.deleteFile();
            rimAsset.deleteFile();
            tomAsset.deleteFile();
            rideAsset.deleteFile(); // All assets must remain cached after removal.
            for (const int width : { 960, 1280 })
            {
                editor->setSize(width, width * 720 / 1280);
                const float scale = float(width) / 960.0f;
                const auto pixel = [&](const juce::Image& image, int x, int y) {
                    return image.getPixelAt(juce::roundToInt(x * scale), juce::roundToInt(y * scale));
                };
                const auto snapshot = [&] { return editor->createComponentSnapshot(editor->getLocalBounds()); };
                const auto idle = snapshot();
                check((pixel(idle, 365, 470) == juce::Colours::red) == valid,
                      "both wrapper sizes render the cached selected-pad artwork");
                for (const auto [padIndex, foreground] : std::array {
                         std::pair { 7, juce::Colours::magenta }, std::pair { 11, juce::Colours::blue } })
                {
                    auto* tile = childWithId<juce::TextButton>(*editor, "pad." + juce::String(padIndex));
                    check(tile != nullptr, "shared artwork has its kit tile");
                    if (tile != nullptr)
                    {
                        const auto centre = tile->getBounds().getCentre();
                        check((idle.getPixelAt(centre.x, centre.y) == foreground) == valid,
                              "shared tile uses bounded cached artwork in both wrappers and sizes");
                        if (valid)
                        {
                            const auto margin = centre.withX(tile->getX() + juce::roundToInt(4 * scale));
                            BeatScholarLinuxProcessorTestAccess::setPadGlowRms(*processor, padIndex, 1.0f);
                            Access::tickGlow(*editor);
                            Access::tickGlow(*editor);
                            const auto litTile = snapshot();
                            check(litTile.getPixelAt(margin.x, margin.y) != idle.getPixelAt(margin.x, margin.y),
                                  "transparent shared tile retains playback lighting");
                            check(litTile.getPixelAt(centre.x, centre.y) == foreground,
                                  "shared tile playback preserves artwork foreground");
                            BeatScholarLinuxProcessorTestAccess::setPadGlowRms(*processor, padIndex, 0.0f);
                            for (int tick = 0; tick < 100; ++tick) Access::tickGlow(*editor);
                            tile->getProperties().set("midiMapVisible", true);
                            check(snapshot().getPixelAt(centre.x, centre.y).getBlue() < 150,
                                  "MAP display dims the shared tile artwork");
                            tile->getProperties().set("midiMapVisible", false);
                        }
                    }
                }
                if (fixture != 4) continue;
                check(pixel(idle, 350, 470) != juce::Colours::red,
                      "drum artwork preserves transparent canvas margins");
                BeatScholarLinuxProcessorTestAccess::setPadGlowRms(*processor, 0, 1.0f);
                Access::tickGlow(*editor);
                Access::tickGlow(*editor);
                const auto lit = snapshot();
                check(pixel(lit, 350, 470) != pixel(idle, 350, 470),
                      "transparent drum artwork preserves selected-body playback lighting");
                check(pixel(lit, 365, 470) == juce::Colours::red,
                      "playback lighting leaves the artwork foreground intact");
                const auto captureName = juce::String(wrapper == juce::AudioProcessor::wrapperType_VST3
                    ? "vst3" : "standalone") + "-" + juce::String(width) + "-drum-glow.png";
                saveVisual(*editor, output, captureName.toRawUTF8());
                BeatScholarLinuxProcessorTestAccess::setPadGlowRms(*processor, 0, 0.0f);
                for (int tick = 0; tick < 100; ++tick) Access::tickGlow(*editor);
                for (const int selected : { 2, 0 })
                {
                    auto* pad = childWithId<juce::TextButton>(*editor, "pad." + juce::String(selected));
                    check(pad != nullptr, "artwork pad has its selection control");
                    if (pad == nullptr) continue;
                    pad->onClick();
                    check(pixel(snapshot(), 365, 470) == (selected == 2 ? juce::Colours::lime : juce::Colours::red),
                          "real pad selection switches to the corresponding cached artwork");
                    int visibleLayers = 0;
                    for (auto* child : editor->getChildren())
                        visibleLayers += child->isVisible() && child->getComponentID() == "sample.layer";
                    check(visibleLayers == (selected == 0 ? 2 : 1),
                          "artwork preserves single and dual sample-layer controls");
                }
                auto& kick = processor->projectState().kit.pads[0];
                kick.customSampleLayered = false;
                kick.customSamples[0].name = "synthetic.wav";
                Access::tick(*editor);
                check(pixel(snapshot(), 365, 470) != juce::Colours::red,
                      "custom sample waveform replaces the factory artwork");
                kick.customSamples[0].name.clear();
                Access::tick(*editor);
            }
        }
    }
    if (previous.isEmpty()) unsetenv("XDG_DATA_HOME");
    else setenv("XDG_DATA_HOME", previous.toRawUTF8(), 1);
}

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI initialiser;
    const juce::File output(argc > 1 ? argv[1] : "/tmp/beat-scholar-editor-tests");
    check(output.createDirectory().wasOk(), "create screenshot directory");
    if (argc <= 2 || juce::String(argv[2]) == "--private-drum-artwork")
    {
        testPrivateDrumArtwork(output);
        if (argc > 2)
        {
            std::cout << "Private drum artwork failures: " << failures << '\n';
            return failures == 0 ? 0 : 1;
        }
    }
    if (argc <= 2 || juce::String(argv[2]) == "--private-wordmark")
    {
        testPrivateWordmark(output);
        testPrivateAboutArtwork(output);
        if (argc > 2)
        {
            std::cout << "Private wordmark failures: " << failures << '\n';
            return failures == 0 ? 0 : 1;
        }
    }
    if (argc <= 2 || juce::String(argv[2]) == "--drive-roundtrip-diagnostic")
    {
        auto processor = std::make_unique<BeatScholarLinuxProcessor>();
        auto state = bsl::ProjectState::makeDefault();
        const auto* raw = processor->parameters().getRawParameterValue("pad4Drive");
        const auto* parameter = processor->parameters().getParameter("pad4Drive");
        check(raw != nullptr && parameter != nullptr, "Drive diagnostic parameter exists");
        if (raw != nullptr && parameter != nullptr)
        {
            std::cout.precision(17);
            for (const auto [db, normalized] : std::array {
                     std::pair { 16.24f, 0.6506242752075195f },
                     std::pair { 8.81f, 0.3980114758014679f },
                     std::pair { 4.08f, 0.2501942813396454f },
                     std::pair { 19.74f, 0.7941103577613831f },
                     std::pair { 21.96f, 0.8965911269187927f } })
            {
                state.kit.pads[3].driveGainDb = db;
                const auto encoded = bsl::statecodec::encode(state);
                processor->setStateInformation(encoded.getData(), static_cast<int>(encoded.getSize()));
                check(parameter->getValue() == normalized,
                      "Captured Clap Drive normalized value survives processor recall");
                std::cout << "Drive restored raw dB: " << raw->load()
                          << " normalized: " << parameter->getValue() << '\n';
            }
        }
        if (argc > 2) return failures == 0 ? 0 : 1;
    }
    if (argc <= 2 || juce::String(argv[2]) == "--manual-launch")
    {
        testManualShortcutLaunch();
        if (argc > 2) return failures == 0 ? 0 : 1;
    }
    if (argc <= 2 || juce::String(argv[2]) == "--default-size")
    {
        testDefaultEditorSizeAndF2(output);
        if (argc > 2)
        {
            std::cout << "Default editor size failures: " << failures << '\n';
            return failures == 0 ? 0 : 1;
        }
    }
    if (argc > 2 && juce::String(argv[2]) == "--audio-reprepare")
    {
        testAudioReprepareRetainsLoadedSample();
        std::cout << "Audio reprepare failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--buffered-controls")
    {
        testBufferedControlRefresh(output);
        std::cout << "Buffered control refresh failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--preset-hierarchy")
    {
        NestedPresetMenuTests nestedPresets(output);
        nestedPresets.start([] { juce::MessageManager::getInstance()->stopDispatchLoop(); });
        juce::MessageManager::getInstance()->runDispatchLoop();
        std::cout << "Nested preset menu failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && (juce::String(argv[2]) == "--master-numeric-reference"
                     || juce::String(argv[2]) == "--gain-numeric-reference"))
    {
        testGainNumericDecibels(output);
        std::cout << "Gain numeric entry failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--brush-velocity-reference")
    {
        testTutorialRandomizerNumericUnits(output);
        std::cout << "Brush velocity reference failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--bar-header-reference")
    {
        testSingleBarHeaderReference(output);
        testBarHeaderActions(output);
        std::cout << "Bar header reference failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--keyboard-focus")
    {
        testKeyboardFocus(output);
        std::cout << "Keyboard focus failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--audition-reference")
    {
        testKitAuditionToggleAcrossTransports(output);
        std::cout << "Kit audition reference failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--dark-theme-reference")
    {
        captureDarkThemeReference(output);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--bars-theme-reference")
    {
        captureDarkThemeReference(output, false);
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--factory-glyph-reference")
    {
        captureFactoryGlyphReference(output);
        std::cout << "Factory glyph reference failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--velocity-drag")
    {
        testDefaultVelocityDragUndo();
        std::cout << "Velocity pointer drag failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--pad-solo-mute")
    {
        testSelectedPadSoloMutePointerAudio(output);
        std::cout << "Selected pad Solo/Mute failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--lower-panel-reference")
    {
        testFactoryLayerPanel();
        testOriginalLowerPanelFrames(output.getChildFile("lower-panel"));
        testCustomSampleAndMasterVisualStates(output);
        testRenderedLevelMetersAndLayout(output);
        std::cout << "Lower panel reference failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--zoom-reference")
    {
        testOriginalZoomGeometry(output.getChildFile("original-zoom"));
        testOriginalZoomRailGestures(output.getChildFile("zoom-rail"));
        testSectors(output);
        testPartialSliceOutlines(output);
        testReferenceLaneSpacing(output);
        testMixedMeterGeometry(output);
        testTutorialContinuousZoomAndProportionalScroll(output);
        testManualModifierWheelZoom();
        testZoomButtonsAndScrollRails(output);
        testDenseLaneControlsMatchTheirVisibleTargets(output);
        testCommandDragPansBlankGrid(output);
        testSubdivisionDragReference(output.getChildFile("subdivision-drag"));
        std::cout << "Zoom reference failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--randomizer-restart")
    {
        testRandomizerSurvivesStandaloneRestart(output);
        std::cout << "Randomizer restart failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--navigation-arrows")
    {
        testNavigationArrows(output);
        std::cout << "Navigation arrow failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--randomizer-files")
    {
        RandomizerFileMenuTests randomizerFiles(output);
        randomizerFiles.start([] { juce::MessageManager::getInstance()->stopDispatchLoop(); });
        juce::MessageManager::getInstance()->runDispatchLoop();
        std::cout << "Randomizer file menu failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--playback-lighting")
    {
        testPadGlowFollowsRenderedAudio(output.getChildFile("pad-glow"));
        testHeldSliceActivityDoesNotFillQueue();
        testPlaybackLightingFollowsHostTriggers(output.getChildFile("custom"));
        testPlaybackLightingFollowsHostTriggers(output.getChildFile("factory"), true);
        std::cout << "Playback lighting failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--one-shot-automation")
    {
        testOneShotAutomation();
        testSwingReferenceAutomation();
        std::cout << "One Shot automation failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--swing-reference-automation")
    {
        testSwingReferenceAutomation();
        std::cout << "Swing reference automation failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--pad-mix-automation")
    {
        testPadMixAutomationExposure();
    testPadFilterAutomation();
    testPadDynamicsAutomation();
    testPadDriveAutomation();
    testMasterRoomReturnAutomation();
    testMasterReverbReturnAutomation();
    testPadAuxGainAutomation();
    testSharedDistortionAutomation();
    testPadLengthAutomation();
    testPadAttackAutomation();
    testPadRemainingEnvelopeAutomation();
    testPadEnableAutomation();
    testMasterFilterEnableAutomation();
    testMasterFilterAutomationExposure();
    testMasterDynamicsAutomationExposure();
    testPadAux3AutomationExposure();
    testPadAmbienceAutomationExposure();
        std::cout << "Pad mix automation failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--slice-outlines")
    {
        testPartialSliceOutlines(output);
        std::cout << "Slice outline failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--gain-reference")
    {
        testSeparateDriveAndDistControls(output);
        std::cout << "Gain reference failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--embedded-layers")
    {
        testEmbeddedLayerVisualStateAndHistory(output);
        std::cout << "Embedded layer failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--host-gate-reference")
    {
        testSequencedOneShotGateMatchesCapturedHostTiming();
        std::cout << "Captured host gate failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--randomizer-stroke")
    {
        testRandomizerPaintStroke(output);
        std::cout << "Randomizer stroke failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--randomizer-init")
    {
        testRandomizerInitUndoAndHostRecall(output);
        std::cout << "Randomizer Init failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--randomizer-modules")
    {
        testDisabledRandomizerModules(output);
        std::cout << "Randomizer module failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc > 2 && juce::String(argv[2]) == "--standalone-clock")
    {
        testStandaloneClockKeepsExactBeatBoundaries();
        testStandalonePausePreservesPositionAcrossTempoChange();
        std::cout << "Standalone clock failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    testFunctionalRepairs(output);
    if (argc > 2 && juce::String(argv[2]) == "--functional-repairs")
    {
        std::cout << "Functional repair failures: " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    testMidiMap(output);
    testPublishedDisplayOptions(output);
    testBufferedControlRefresh(output);
    testHostMidiMapReportsCurrentPadNames();
    testDenseOfflineBlockKeepsEveryHit();
    testIncomingMidiBeyondFormerCapacity();
    testFactorySamplesRespectXdgDataHome(output);
    testSampleReplacementPreservesOtherPads(output);
    testAutonomousManualRegressions();
    testDefaultVelocityDragUndo();
    testSelectedPadSoloMutePointerAudio(output);
    testHostRecallCancelsStalePatternInteractions();
    testBeatDragPublishesEachChangeAndOwnsOneUndo();
    testSubdivisionDragReference(output.getChildFile("subdivision-drag"));
    testRandomizerPaintStroke(output);
    testRandomizerPanelRecall();
    testRandomizerInitUndoAndHostRecall(output);
    testLegacyAttackFallbackRemainsAudibleAfterEditing();
    testMasterGainReportsHostGestures();
    testGainNumericDecibels(output);
    testMonoButtonEditsOnlySelectedPadAndSupportsUndo(output);
    testRoutingLabelTogglesAndTracksHost(output);
    testRandomizerVelocityEndpointsStayVisibleAndOrdered();
    testTutorialRandomizerNumericUnits(output);
    testPresetNamesSurviveEditorAndHostRecall(output);
    testOpenSourceLicenses(output);
    testLegacyPresetKitIdentity(output);
    testContentNavigationSkipsMalformedFiles(output);
    testMasterUndoPreservesHostAutomation();
    testMainInitRetainsLiveControls(output);
    testMainAndKitInitContract(output);
    testKitHistoryRestoresBypassesWithoutResettingGlobalAutomation(output);
    testSampleUndoRestoresAudibleData(output);
    testSampleDropTargets(output);
    testDocumentedKeyboardRows();
    captureTutorialFactorySoundSelection(output);
    testTutorialPatternAddTile(output);
    testArrangementOverflowAndContextActions(output);
    testFactoryLayerPanel();
    testOriginalLowerPanelFrames(output.getChildFile("lower-panel"));
    testOriginalZoomGeometry(output.getChildFile("original-zoom"));
    testOriginalZoomRailGestures(output.getChildFile("zoom-rail"));
    testTutorialContinuousZoomAndProportionalScroll(output);
    testManualModifierWheelZoom();
    testZoomButtonsAndScrollRails(output);
    testDenseLaneControlsMatchTheirVisibleTargets(output);
    testCommandDragPansBlankGrid(output);
    testInvalidEmbeddedAudioDoesNotReplaceStateOrSound(output);
    testDecodedSampleLimitsBeforeAllocation();
    testDocumentedMp3CustomSampleSupport();
    testDocumentedLosslessSamplePortability(output);
    testDocumentedNumericEntry(output);
    testBarMeterNumericEntry(output);
    testLaneContextMenuDoesNotEdit();
    testModifiedArrangementContextMenusDoNotEdit(output);
    testSequencerMidiNotesHaveFiniteLifetimes();
    testStandaloneTransportIgnoresDeviceClock(output);
    testStandaloneClockKeepsExactBeatBoundaries();
    testStandalonePausePreservesPositionAcrossTempoChange();
    testHostedTempoRampDoesNotResetPlaybackActivity();
    testHostedPauseResumeMatchesCapturedLifecycle();
    testHostedTransportRemainsHostControlled(output);
    testReferenceMapStripColours();
    testReferenceToolbarLayout(output);
    testReferenceVelocityColours(output);
    testHeldSliceActivityDoesNotFillQueue();
    testPadGlowFollowsRenderedAudio(output.getChildFile("pad-glow"));
    testPlaybackLightingFollowsHostTriggers(output);
    testPlaybackLightingFollowsHostTriggers(output.getChildFile("factory-lighting"), true);
    testMidiExportUsesTheActiveTempo(output);
    testStandaloneRestoresMultiOutputAsStereo();
    testQueuedPatternsSurviveStructuralEdits();
    testDirectPatternClickOverridesMidiSwitch();
    testStateSaveUsesExecutedMidiPatternWithoutEditor();
    testOutgoingMidiReleasesOnTransportChanges();
    testPadResonanceAltReset();
    testMasterResonanceAltReset();
    testOneShotAutomation();
    testSwingReferenceAutomation();
    testPadMixAutomationExposure();
    testPadFilterAutomation();
    testPadDynamicsAutomation();
    testPadDriveAutomation();
    testMasterRoomReturnAutomation();
    testMasterReverbReturnAutomation();
    testPadAuxGainAutomation();
    testSharedDistortionAutomation();
    testPadLengthAutomation();
    testPadAttackAutomation();
    testPadRemainingEnvelopeAutomation();
    testPadEnableAutomation();
    testMasterFilterEnableAutomation();
    testMasterFilterAutomationExposure();
    testMasterDynamicsAutomationExposure();
    testPadAux3AutomationExposure();
    testPadAmbienceAutomationExposure();
    testDocumentedPadBypassAutomation(output);
    testModuleSwitchesReachEditorAndProcessor(output);
    testSamplerDisableClearsVoicesAndTails();
    testSequencerMappedSamplerRouting();
    testSparseMultiOutputBusMapping();
    testSectors(output);
    testPartialSliceOutlines(output);
    testSeparateDriveAndDistControls(output);
    testTutorialEffectDragValue(output);
    testCloseEditorDuringEffectDrag();
    testRenderedLevelMetersAndLayout(output);
    testStateRefreshPreservesSoundControls(output);
    testSoundControlEditsPreserveOtherValues();
    testAudioReprepareRetainsLoadedSample();
    testSequencedOneShotGateUsesBeatDurationAcrossRatesAndBlocks();
    testSequencedOneShotGateMatchesCapturedHostTiming();
    testPadAuditionsPreserveRepeatedHits();
    testKitAuditionToggleAcrossTransports(output);
    testEmptyPadRestoreIsSilent();
    testHostNoteOffKeepsMidiChannelsIndependent();
    testReferenceLaneSpacing(output);
    testMixedMeterGeometry(output);
    testSingleBarHeaderReference(output);
    testBarHeaderActions(output);
    testCustomSampleAndMasterVisualStates(output);
    testEmbeddedLayerVisualStateAndHistory(output);
    testRandomizerTabRestoresSoundPanel();
    testRandomizerTriggerModuleToggleIsIndependent(output);
    testDisabledRandomizerModules(output);
    testRandomizerFillEmptyIsClickToggle(output);
    testRandomizerPadSelectionIsUndoable();
    testRandomizerAllSelectsOnlyCurrentSlicePage();
    testPatternMidiExportPreservesNameAndMeterDuration(output);
    testMidiExportGatesFollowPlayback(output);
    testShiftExportPreservesPlayingAndQueuedPatterns();
    testDrumBrushDoesNotInheritSubdivision();
    testTogglingNoteRemembersVelocity();
    testFreshNoteUsesDefaultAndKeepsItAfterRecall();
    testShiftBeatFillOverridesBrushAndRemembersVelocities();
    testShiftLaneResetOverridesActiveBrush();
    testShiftLaneResetOverridesRandomizer();
    testBarMeterDragIsOneUndoStep(output);
    testArrowTransformRequiresClick();
    testNavigationArrows(output);
    testRandomizerSurvivesStandaloneRestart(output);
    // CTest runs the real dispatch loop in its own process. Keep the default
    // combined invocation available for diagnosing cross-fixture effects.
    if (argc <= 2 || juce::String(argv[2]) != "--editor-fixtures")
        testKeyboardFocus(output);
    std::cout << "Editor regression failures: " << failures << '\n';
    return failures == 0 ? 0 : 1;
}
