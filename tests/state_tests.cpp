#include "plugin/StateCodec.h"
#include "plugin/UserData.h"
#include "audio/AudioEngine.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>

namespace {

int failures = 0;

void check(bool condition, std::string_view message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}




void testDirectUserDataImport()
{
    const auto scratch = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("bsl-user-data-import", "", false);
    const auto source = scratch.getChildFile("source");
    const auto destination = scratch.getChildFile("destination");
    for (const auto* category : { "Presets", "Kits", "Step Randomizer" })
    {
        const auto input = source.getChildFile(category);
        check(input.getChildFile("User").createDirectory().wasOk(), "create import fixture");
        check(input.getChildFile("probe.JSON").replaceWithText("exact fixture bytes"), "write direct fixture");
        check(input.getChildFile("User/nested.json").replaceWithText("nested"), "write nested fixture");
        check(destination.getChildFile(category).getChildFile("User").createDirectory().wasOk(),
              "create existing user fixture");
        check(destination.getChildFile(category).getChildFile("User/retained.json").replaceWithText("retained"),
              "write retained fixture");
    }
    const auto result = bsl::importUserData(source, destination);
    check(result.copied == 3 && result.failed == 0 && result.skippedDirectories == 3,
          "import copies direct files and reports nonrecursive folders");
    for (const auto* category : { "Presets", "Kits", "Step Randomizer" })
    {
        const auto output = destination.getChildFile(category);
        check(output.getChildFile("probe.JSON").loadFileAsString() == "exact fixture bytes",
              "import preserves bytes and basename in category root");
        check(output.getChildFile("User/retained.json").loadFileAsString() == "retained",
              "import preserves unrelated existing files");
        check(!output.getChildFile("User/probe.JSON").exists()
                  && !output.getChildFile("User/nested.json").exists(),
              "import neither relocates direct files to User nor recursively imports");
    }
    check(bsl::importUserData(destination, destination).copied == 0
              && destination.getChildFile("Presets/probe.JSON").loadFileAsString() == "exact fixture bytes",
          "selecting the destination itself preserves source files");
    check(bsl::importUserData(scratch.getChildFile("missing"), destination).copied == 0,
          "missing categories import no files");
    const auto alias = scratch.getChildFile("alias");
    std::error_code error;
    std::filesystem::create_directory_symlink(destination.getFullPathName().toStdString(),
                                               alias.getFullPathName().toStdString(), error);
    check(!error, "create aliased import fixture");
    const auto aliased = bsl::importUserData(alias, destination);
    check(aliased.copied == 0 && aliased.failed == 0
              && destination.getChildFile("Presets/probe.JSON").loadFileAsString() == "exact fixture bytes",
          "aliased source preserves the same underlying file");
    check(source.getChildFile("Presets/probe.JSON").replaceWithText("replacement"), "write replacement");
    check(bsl::importUserData(source, destination).copied == 3
              && destination.getChildFile("Presets/probe.JSON").loadFileAsString() == "replacement",
          "ordinary collisions silently replace destination bytes");
    const auto unreadable = source.getChildFile("Presets/probe.JSON");
    std::filesystem::permissions(unreadable.getFullPathName().toStdString(), std::filesystem::perms::none, error);
    check(!error, "make unreadable copy fixture");
    const auto failed = bsl::importUserData(source, destination);
    std::filesystem::permissions(unreadable.getFullPathName().toStdString(),
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, error);
    check(failed.failed == 1 && destination.getChildFile("Presets/probe.JSON").loadFileAsString() == "replacement",
          "failed source copy preserves the existing destination");
    scratch.deleteRecursively();
}

void testNativeUserDataExportRoundTrip()
{
    const auto scratch = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("bsl-user-export", "", false);
    const auto source = scratch.getChildFile("source");
    const auto backup = scratch.getChildFile("backup");
    const auto restored = scratch.getChildFile("restored");
    for (const auto* category : { "Presets", "Kits", "Randomizers" })
    {
        const auto file = source.getChildFile("User").getChildFile(category).getChildFile("Nested/example.json");
        check(file.getParentDirectory().createDirectory().wasOk()
                  && file.replaceWithText(juce::String(category)), "create nested user export fixture");
    }
    const auto factory = source.getChildFile("Factory/Presets/excluded.json");
    check(factory.getParentDirectory().createDirectory().wasOk()
              && factory.replaceWithText("factory"), "create excluded factory fixture");
    const auto exported = bsl::exportUserData(source, backup);
    check(exported.copied == 3 && exported.failed == 0 && !backup.getChildFile("Factory").exists(),
          "export copies all user categories without factory content");
    const auto imported = bsl::importUserData(backup, restored);
    check(imported.copied == 3 && imported.failed == 0, "native backup imports into user menus");
    for (const auto* category : { "Presets", "Kits", "Randomizers" })
        check(restored.getChildFile("User").getChildFile(category).getChildFile("Nested/example.json")
                  .loadFileAsString() == category, "native export round trip preserves nested names and bytes");
    check(bsl::exportUserData(source, source).failed == 1,
          "export rejects source as destination without altering files");
    check(bsl::exportUserData(source, source.getChildFile("User/Presets/Backup")).failed == 1,
          "export rejects recursive destination before copying");
    std::error_code error;
    std::filesystem::create_directory_symlink(factory.getParentDirectory().getFullPathName().toStdString(),
        source.getChildFile("User/Presets/linked").getFullPathName().toStdString(), error);
    check(!error && bsl::exportUserData(source, backup).failed == 1
              && !backup.getChildFile("User/Presets/linked").exists(),
          "export refuses symlinks to content outside user categories");
    scratch.deleteRecursively();
}

void testImportedSliceTimingRoundTrip()
{
    auto source = bsl::ProjectState::makeDefault();
    auto& beat = source.patterns[0].lanes[0].beats[0];
    beat = bsl::BeatState::withSubdivision(24, 0, 0.8f);
    const double captured = std::nextafter(0.625, 0.0);
    beat.slices[15].importedStartFraction = captured;
    auto restored = bsl::ProjectState::makeDefault();
    const auto blob = bsl::statecodec::encode(source);
    check(bsl::statecodec::decode(blob.getData(), blob.getSize(), restored)
              && restored.patterns[0].lanes[0].beats[0].startFraction(15) == captured,
          "host recall preserves imported timing below a simultaneous boundary exactly");
    check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored)
              && restored.patterns[0].lanes[0].beats[0].startFraction(15) == captured,
          "preset JSON preserves imported timing exactly");
    for (const int subdivision : { 45, 17, 29 })
    {
        auto small = bsl::ProjectState::makeDefault();
        auto& smallBeat = small.patterns[0].lanes[0].beats[0];
        smallBeat = bsl::BeatState::withSubdivision(subdivision, 0, 0.8f);
        const double fraction = 1.0 / subdivision;
        smallBeat.slices[1].importedStartFraction = fraction;
        const auto host = bsl::statecodec::encode(small);
        check(bsl::statecodec::decode(host.getData(), host.getSize(), restored)
                  && restored.patterns[0].lanes[0].beats[0].slices[1].importedStartFraction == fraction,
              "host recall preserves small imported fractions exactly");
        check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(small), restored)
                  && restored.patterns[0].lanes[0].beats[0].slices[1].importedStartFraction == fraction,
              "preset JSON preserves small imported fractions exactly");
    }
    beat.rotate(0);
    beat.setSubdivision(24);
    check(beat.startFraction(15) == captured, "no-op edits retain imported timing");
    beat.rotate(1);
    check(!beat.slices[16].importedStartFraction, "rotation discards stale timing");
}

void testMidiDisplayDefaultsAndLegacyRecall()
{
    auto source = bsl::ProjectState::makeDefault();
    check(source.ui.middleCOctave == 4 && source.ui.midiFlats && source.ui.midiNoteNames,
          "fresh projects use reference C4, flats and note names");
    for (const int octave : { 3, 4 })
        for (const bool flats : { false, true })
        {
            source.ui.middleCOctave = octave;
            source.ui.midiFlats = flats;
            auto restored = bsl::ProjectState::makeDefault();
            const auto matches = [&] {
                return restored.ui.middleCOctave == octave && restored.ui.midiFlats == flats;
            };
            const auto host = bsl::statecodec::encode(source);
            check(bsl::statecodec::decode(host.getData(), host.getSize(), restored) && matches(),
                  "host recall preserves both MIDI display preferences");
            check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored)
                      && matches(), "preset recall preserves both MIDI display preferences");
        }
    auto old = juce::JSON::parse(bsl::statecodec::encodePresetJson(source));
    auto* ui = old.getProperty("ui", {}).getDynamicObject();
    ui->removeProperty("middleCOctave");
    ui->removeProperty("midiFlats");
    auto restored = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(old), restored)
              && restored.ui.middleCOctave == 3 && !restored.ui.midiFlats,
          "older native saves with omitted preferences keep C3 and sharps");
}

// The four (midiFlats, middleCOctave) pairs. Fresh projects now default to
// (true, 4); the writer before the default change omitted midiFlats when false
// and middleCOctave when 3, so omission means the OLD defaults (false / 3).
struct DisplayChoice { bool flats; int octave; };
constexpr DisplayChoice displayChoices[] = { { true, 4 }, { false, 4 }, { true, 3 }, { false, 3 } };

juce::var uiOf(const juce::String& json)
{
    return juce::JSON::parse(json).getProperty("ui", {});
}

// Reads the JSON a host-state envelope carries, as the envelope boundary sees it.
juce::String hostJson(const juce::MemoryBlock& blob)
{
    juce::MemoryInputStream input(blob.getData(), blob.getSize(), false);
    input.skipNextBytes(8);
    juce::GZIPDecompressorInputStream gzip(&input, false);
    return gzip.readEntireStreamAsString();
}

juce::MemoryBlock hostEnvelope(const juce::String& json, int version)
{
    juce::MemoryOutputStream blob;
    blob.write("BSLX", 4);
    blob.writeInt(version);
    {
        juce::GZIPCompressorOutputStream gzip(blob, 9);
        gzip.write(json.toRawUTF8(), json.getNumBytesAsUTF8());
    }
    return blob.getMemoryBlock();
}

// Reproduces the old writer (git show d8398fe:src/plugin/StateCodec.cpp):
// the display keys appeared only when they differed from sharps / C3.
juce::String oldWriterJson(const bsl::ProjectState& state)
{
    auto json = juce::JSON::parse(bsl::statecodec::encodePresetJson(state));
    auto* ui = json.getProperty("ui", {}).getDynamicObject();
    check(ui != nullptr, "old-writer fixture has a ui object");
    if (ui == nullptr) return {};
    ui->removeProperty("midiFlats");
    ui->removeProperty("middleCOctave");
    if (state.ui.midiFlats) ui->setProperty("midiFlats", true);
    if (state.ui.middleCOctave != 3) ui->setProperty("middleCOctave", state.ui.middleCOctave);
    return juce::JSON::toString(json);
}

void testMidiDisplayWriterStoresBothPreferencesExplicitly()
{
    for (const auto choice : displayChoices)
    {
        auto source = bsl::ProjectState::makeDefault();
        source.ui.midiFlats = choice.flats;
        source.ui.middleCOctave = choice.octave;
        const auto describe = std::string(choice.flats ? "flats" : "sharps") + "/C" + std::to_string(choice.octave);
        const auto explicitIn = [&](const juce::var& ui, const std::string& path) {
            check(ui.hasProperty("midiFlats") && ui.getProperty("midiFlats", {}).isBool()
                      && bool(ui.getProperty("midiFlats", !choice.flats)) == choice.flats,
                  path + " stores midiFlats explicitly for " + describe);
            check(ui.hasProperty("middleCOctave") && int(ui.getProperty("middleCOctave", -1)) == choice.octave,
                  path + " stores middleCOctave explicitly for " + describe);
        };
        explicitIn(uiOf(bsl::statecodec::encodePresetJson(source)), "preset JSON");
        explicitIn(uiOf(hostJson(bsl::statecodec::encode(source))), "host envelope");
    }
}

void testMidiDisplayOldWriterBlobsKeepTheirChoice()
{
    for (const auto choice : displayChoices)
    {
        auto source = bsl::ProjectState::makeDefault();
        source.ui.midiFlats = choice.flats;
        source.ui.middleCOctave = choice.octave;
        const auto describe = std::string(choice.flats ? "flats" : "sharps") + "/C" + std::to_string(choice.octave);
        const auto legacy = oldWriterJson(source);
        check(legacy.isNotEmpty(), "build old-writer JSON for " + describe);
        const auto ui = uiOf(legacy);
        check(ui.hasProperty("midiFlats") == choice.flats && ui.hasProperty("middleCOctave") == (choice.octave != 3),
              "old-writer fixture omits exactly what the old writer omitted for " + describe);

        // Destination holds the opposite choice, so keeping it cannot pass.
        const auto opposite = [&] {
            auto state = bsl::ProjectState::makeDefault();
            state.ui.midiFlats = !choice.flats;
            state.ui.middleCOctave = choice.octave == 4 ? 3 : 4;
            return state;
        };
        auto fromPreset = opposite();
        check(bsl::statecodec::decodePresetJson(legacy, fromPreset)
                  && fromPreset.ui.midiFlats == choice.flats && fromPreset.ui.middleCOctave == choice.octave,
              "old-writer preset keeps " + describe + " per key, not the new defaults");
        auto fromHost = opposite();
        const auto blob = hostEnvelope(legacy, source.schemaVersion);
        check(bsl::statecodec::decode(blob.getData(), blob.getSize(), fromHost)
                  && fromHost.ui.midiFlats == choice.flats && fromHost.ui.middleCOctave == choice.octave,
              "old-writer host blob keeps " + describe + " per key, not the new defaults");

        // Re-saving a migrated project must not lose the choice again.
        auto resaved = bsl::ProjectState::makeDefault();
        const auto upgraded = bsl::statecodec::encode(fromHost);
        check(bsl::statecodec::decode(upgraded.getData(), upgraded.getSize(), resaved)
                  && resaved.ui.midiFlats == choice.flats && resaved.ui.middleCOctave == choice.octave,
              "a migrated old-writer project round-trips through the new writer as " + describe);
    }
}

void testModuleEnablesRoundTripIndependentlyOfRouting()
{
    for (const bool aux : { false, true })
        for (const bool master : { false, true })
            for (const bool multi : { false, true })
            {
                auto source = bsl::ProjectState::makeDefault();
                source.global.auxEnabled = aux;
                source.global.masterEnabled = master;
                source.global.multiOutput = multi;
                auto restored = bsl::ProjectState::makeDefault();
                const auto matches = [&] {
                    return restored.global.auxEnabled == aux
                        && restored.global.masterEnabled == master
                        && restored.global.multiOutput == multi;
                };
                const auto host = bsl::statecodec::encode(source);
                check(bsl::statecodec::decode(host.getData(), host.getSize(), restored) && matches(),
                      "host recall preserves independent AUX, Master and output routing");
                check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored)
                          && matches(), "preset recall preserves independent AUX, Master and routing");
            }
    auto old = juce::JSON::parse(bsl::statecodec::encodePresetJson(bsl::ProjectState::makeDefault()));
    auto* global = old.getProperty("global", {}).getDynamicObject();
    global->removeProperty("auxEnabled");
    global->removeProperty("masterEnabled");
    auto restored = bsl::ProjectState::makeDefault();
    restored.global.auxEnabled = restored.global.masterEnabled = false;
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(old), restored)
              && restored.global.auxEnabled && restored.global.masterEnabled,
          "older states without module flags retain enabled processing");
}

void testSwingReferenceDefaultsAndExplicitRecall()
{
    auto source = bsl::ProjectState::makeDefault();
    auto restored = source;
    for (const auto reference : { bsl::SwingReference::eighth, bsl::SwingReference::quarter,
                                  bsl::SwingReference::half })
    {
        source.global.swingReference = reference;
        const auto host = bsl::statecodec::encode(source);
        check(bsl::statecodec::decode(host.getData(), host.getSize(), restored)
                  && restored.global.swingReference == reference,
              "host recall preserves every explicitly saved swing reference");
        check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored)
                  && restored.global.swingReference == reference,
              "native presets preserve every explicitly saved swing reference");
    }
    auto missing = juce::JSON::parse(bsl::statecodec::encodePresetJson(source));
    missing.getProperty("global", {}).getDynamicObject()->removeProperty("swingReference");
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(missing), restored)
              && restored.global.swingReference == bsl::SwingReference::quarter,
          "a missing swing reference uses the tutorial's quarter-note default");
}

void testBrushVelocityDefaultAndExplicitRecall()
{
    auto source = bsl::ProjectState::makeDefault();
    auto restored = source;
    for (const float velocity : { 0.0f, 0.8f, 1.0f })
    {
        source.global.defaultVelocity = velocity;
        const auto host = bsl::statecodec::encode(source);
        check(bsl::statecodec::decode(host.getData(), host.getSize(), restored)
                  && restored.global.defaultVelocity == velocity,
              "host recall preserves explicit brush velocities including the former default");
        check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored)
                  && restored.global.defaultVelocity == velocity,
              "preset recall preserves explicit brush velocities without range migration");
    }
    auto missing = juce::JSON::parse(bsl::statecodec::encodePresetJson(source));
    missing.getProperty("global", {}).getDynamicObject()->removeProperty("defaultVelocity");
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(missing), restored)
              && std::abs(restored.global.defaultVelocity - 100.0f / 127.0f) < 1e-7f,
          "a missing brush velocity uses the original's MIDI velocity 100");
}

void testMonoStateRoundTripsAndOldStateDefaults()
{
    auto source = bsl::ProjectState::makeDefault();
    source.kit.pads[3].mono = true;
    auto restored = bsl::ProjectState::makeDefault();
    const auto host = bsl::statecodec::encode(source);
    check(bsl::statecodec::decode(host.getData(), host.getSize(), restored)
              && restored.kit.pads[3].mono && !restored.kit.pads[2].mono,
          "host recall preserves Mono independently for each pad");
    const auto preset = bsl::statecodec::encodePresetJson(source);
    check(bsl::statecodec::decodePresetJson(preset, restored) && restored.kit.pads[3].mono,
          "native presets preserve Mono");
    bsl::KitState kit;
    bsl::MasterState master;
    const auto kitJson = bsl::statecodec::encodeKitJson(source.kit, source.master);
    check(bsl::statecodec::decodeKitJson(kitJson, kit, master)
              && kit.pads[3].mono && !kit.pads[2].mono,
          "native kits preserve Mono independently for each pad");
    auto oldKit = juce::JSON::parse(kitJson);
    auto* pads = oldKit.getProperty("pads", {}).getArray();
    check(pads != nullptr, "native kit exposes pad objects for old-state migration");
    if (pads != nullptr)
    {
        for (auto& pad : *pads) pad.getDynamicObject()->removeProperty("mono");
        for (auto& pad : kit.pads) pad.mono = true;
        check(bsl::statecodec::decodeKitJson(juce::JSON::toString(oldKit), kit, master)
                  && std::none_of(kit.pads.begin(), kit.pads.end(), [](const auto& pad) { return pad.mono; }),
              "older kits without Mono retain the previous polyphonic behavior");
    }
}


void testAuxiliaryReturnRecallAndCompatibility()
{
    auto source = bsl::ProjectState::makeDefault();
    source.kit.pads[0].auxGain = 0.5f;
    source.kit.pads[0].delay = 0.3f; // Preserve older own-format echo controls.
    source.master.distortionReturn = 0.25f;
    source.master.roomReturn = 0.4f;
    source.master.reverbReturn = 0.3f;
    source.master.delay = 0.4f;
    bsl::KitState kit;
    bsl::MasterState master;
    const auto kitJson = bsl::statecodec::encodeKitJson(source.kit, source.master);
    check(bsl::statecodec::decodeKitJson(kitJson, kit, master)
              && kit.pads[0].auxGain == 0.5f && master.distortionReturn == 0.25f
              && master.roomReturn == 0.4f && master.reverbReturn == 0.3f
              && kit.pads[0].delay == 0.3f && master.delay == 0.4f,
          "kit recall preserves native auxiliary controls independently of older own-format echo");
    for (const bool isKit : { false, true })
    {
        auto old = juce::JSON::parse(isKit ? kitJson : bsl::statecodec::encodePresetJson(source));
        auto* pads = old.getProperty("pads", {}).getArray();
        check(pads != nullptr, "own-format migration fixture exposes pad objects");
        if (pads == nullptr) continue;
        for (auto& pad : *pads) pad.getDynamicObject()->removeProperty("auxGain");
        old.getProperty("master", {}).getDynamicObject()->removeProperty("distortionReturn");
        old.getProperty("master", {}).getDynamicObject()->removeProperty("roomReturn");
        old.getProperty("master", {}).getDynamicObject()->removeProperty("reverbReturn");
        auto restored = source;
        const auto json = juce::JSON::toString(old);
        const bool decoded = isKit
            ? bsl::statecodec::decodeKitJson(json, restored.kit, restored.master)
            : bsl::statecodec::decodePresetJson(json, restored);
        check(decoded && restored.kit.pads[0].auxGain == 0.0f
                  && restored.master.distortionReturn == 1.0f
                  && restored.master.roomReturn == 1.0f && restored.master.reverbReturn == 1.0f
                  && restored.kit.pads[0].delay == 0.3f && restored.master.delay == 0.4f,
              "missing new controls preserve older own-format playback defaults");
    }
    for (const float value : { -0.1f, 1.1f, std::numeric_limits<float>::quiet_NaN() })
    {
        auto invalid = source;
        invalid.kit.pads[0].auxGain = value;
        check(!invalid.isValid() && bsl::statecodec::encodePresetJson(invalid).isEmpty(),
              "invalid Aux4 levels are rejected before publication");
        invalid = source;
        invalid.master.roomReturn = value;
        check(!invalid.isValid() && bsl::statecodec::encodePresetJson(invalid).isEmpty(),
              "invalid Room return levels are rejected before publication");
        invalid = source;
        invalid.master.reverbReturn = value;
        check(!invalid.isValid() && bsl::statecodec::encodePresetJson(invalid).isEmpty(),
              "invalid Reverb return levels are rejected before publication");
        invalid = source;
        invalid.master.distortionReturn = value;
        check(!invalid.isValid() && bsl::statecodec::encodePresetJson(invalid).isEmpty(),
              "invalid Aux3 return levels are rejected before publication");
    }
}

void testEmbeddedSampleBudgetMatchesLoaderReplacementSemantics()
{
    using namespace bsl::statecodec;
    check(fitsEmbeddedSampleBudget(0, maximumEmbeddedSampleBytes), "one sample may fill the storage budget");
    check(!fitsEmbeddedSampleBudget(1, maximumEmbeddedSampleBytes), "aggregate budget rejects an extra byte");
    check(!fitsEmbeddedSampleBudget(maximumEmbeddedSampleBytes + 1, 0), "retained overflow is rejected");
    check(!fitsEmbeddedSampleBudget(1, std::numeric_limits<std::size_t>::max()), "incoming size cannot overflow budget arithmetic");
    auto kit = bsl::KitState {};
    kit.pads[0].customSamples[0].base64 = "TQ=="; // One decoded byte.
    kit.pads[1].customSamples[0].base64 = "TWE="; // Two decoded bytes.
    check(canReplaceEmbeddedSample(kit, 0, maximumEmbeddedSampleBytes - 2),
          "replacing a pad excludes its old payload and counts other-pad padding");
    check(!canReplaceEmbeddedSample(kit, 0, maximumEmbeddedSampleBytes - 1),
          "replacement rejects aggregate overflow");
    check(canReplaceEmbeddedSample(kit, 1, maximumEmbeddedSampleBytes - 1),
          "replacement retains only the other pad's one decoded byte");
    check(!canReplaceEmbeddedSample(kit, 16, 1), "invalid replacement pad rejected");
}

void testNativeStateRoundTripIncludesProjectAndEmbeddedSample()
{
    auto source = bsl::ProjectState::makeDefault();
    source.global.swingPercent = -37.5;
    source.global.defaultVelocity = 0.63f;
    source.global.auditionDuringPlayback = false;
    source.global.kitLocked = true;
    source.patterns.front().name = "Odd Meter";
    source.patterns.front().quantization = bsl::PatternQuantization::half;
    source.patterns.front().bars = { bsl::BarState::make(7, 8) };
    for (auto& lane : source.patterns.front().lanes)
        lane.beats.assign(7, bsl::BeatState::withSubdivision(5, 2, 0.42f));
    source.kit.pads[2].customSamples[0].name = "private-rim.flac";
    source.kit.pads[2].customSamples[0].sha256 =
        "95f9e7a66bfb10d3c609f2c88ef3566ae3239ab4e025d0e661f7779f62c02ada";
    source.kit.pads[2].customSamples[0].base64 = "RkxBQw==";
    source.kit.pads[2].pitchSemitones = -4.0f;
    source.kit.pads[2].filterEnabled = false;
    source.kit.pads[2].attackNormalized = 0.35f;
    source.kit.pads[2].releaseSeconds = 0.125f;
    source.kit.pads[2].decaySeconds = 0.85f;
    source.kit.pads[2].sustainLevel = 0.15f;
    source.kit.pads[2].rootNote = 61;
    source.kit.pads[2].driveEnabled = true;
    source.kit.pads[2].driveGainDb = 8.0f;
    source.kit.pads[2].distortionMix = 0.27f;
    source.kit.pads[2].independentDistortion = true;
    source.kit.pads[2].distortionDrive = 0.73f;
    source.kit.pads[2].delay = 0.42f;
    source.kit.pads[2].auxGain = 0.33f;
    source.master.distortionReturn = 0.6f;
    source.master.compression = 0.63f;
    source.master.delay = 0.2f;
    source.master.distortion = 0.3f;
    source.master.reverb = 0.4f;
    source.master.room = 0.5f;
    source.randomizer.selectedPads = { 0, 3, 7 };
    source.randomizer.selectedSubdivisions = { 3, 11, 17 };
    source.ui.selectedPad = 2;
    source.ui.presetFile = "/synthetic/Named Preset.bslpreset";
    source.ui.kitFile = "/synthetic/Named Kit.bslkit";
    source.ui.randomizerFile = "/synthetic/Named Randomizer.bslrandom";

    check(source.isValid(), "source state validates before encoding");
    check(bsl::statecodec::encodePresetJson(source).isNotEmpty(),
          "source embedded sample passes codec validation");
    const auto encoded = bsl::statecodec::encode(source);
    check(encoded.getSize() > 16, "encoded state has a versioned compressed payload");
    check(std::memcmp(encoded.getData(), "BSLX", 4) == 0, "encoded state uses BSLX magic");
    juce::MemoryInputStream encodedInput(encoded.getData(), encoded.getSize(), false);
    encodedInput.skipNextBytes(8);
    juce::GZIPDecompressorInputStream compressedJson(&encodedInput, false);
    const auto nativeJson = compressedJson.readEntireStreamAsString();
    check(nativeJson.isNotEmpty(), "compressed native JSON can be read at the envelope boundary");
    check(juce::JSON::parse(nativeJson).isObject(), "native JSON parses before model conversion");

    auto restored = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decode(encoded.getData(), encoded.getSize(), restored),
          "native state decodes successfully");
    check(restored.isValid(), "decoded project validates before publication");
    auto oversizedEnvelope = source;
    oversizedEnvelope.kit.pads[2].attackSeconds = 2.0f;
    oversizedEnvelope.kit.pads[2].decaySeconds = 2.0f;
    oversizedEnvelope.kit.pads[2].releaseSeconds = 2.0f;
    const auto oversizedEncoded = bsl::statecodec::encode(oversizedEnvelope);
    auto normalizedEnvelope = restored;
    check(bsl::statecodec::decode(oversizedEncoded.getData(), oversizedEncoded.getSize(), normalizedEnvelope)
              && normalizedEnvelope.kit.pads[2].attackSeconds == 1.0f
              && normalizedEnvelope.kit.pads[2].decaySeconds == 1.0f
              && normalizedEnvelope.kit.pads[2].releaseSeconds == 1.0f,
          "native envelope recall normalizes durations to the original control range");

    check(restored.ui.presetFile == source.ui.presetFile
          && restored.ui.kitFile == source.ui.kitFile
          && restored.ui.randomizerFile == source.ui.randomizerFile,
          "content identity survives the host-state envelope");
    check(restored.kit.pads[2].decaySeconds == 0.85f && restored.kit.pads[2].sustainLevel == 0.15f,
          "Decay and Sustain survive host state recall");
    check(restored.kit.pads[2].releaseSeconds == 0.125f, "release duration survives host state recall");
    check(restored.global.swingPercent == -37.5, "global settings round trip");
    check(std::abs(restored.global.defaultVelocity - 0.63f) < 1.0e-6f
              && !restored.global.auditionDuringPlayback && restored.global.kitLocked,
          "manual kit and velocity workflow settings round trip");
    check(restored.patterns.front().bars.front().numerator == 7
              && restored.patterns.front().bars.front().denominator == 8,
          "variable meter arrangement round trips");
    check(restored.patterns.front().quantization == bsl::PatternQuantization::half,
          "pattern quantization round trips");
    check(restored.patterns.front().lanes.front().beats.front().slices.size() == 5,
          "subdivision state round trips");
    check(restored.kit.pads[2].customSamples[0].base64.value() == "RkxBQw==",
          "embedded custom sample bytes round trip");
    check(std::abs(restored.master.compression - 0.63f) < 1.0e-6f,
          "master processing state round trips");
    check(!restored.kit.pads[2].filterEnabled && restored.kit.pads[2].driveEnabled
              && restored.kit.pads[2].independentDistortion
              && std::abs(restored.kit.pads[2].distortionDrive - 0.73f) < 1.0e-6f
              && std::abs(restored.kit.pads[2].driveGainDb - 8.0f) < 1.0e-6f
              && std::abs(restored.kit.pads[2].distortionMix - 0.27f) < 1.0e-6f
              && std::abs(restored.kit.pads[2].delay - 0.42f) < 1.0e-6f
              && std::abs(restored.kit.pads[2].auxGain - 0.33f) < 1.0e-6f,
          "expanded pad processing state round trips");
    check(std::abs(restored.master.delay - 0.2f) < 1.0e-6f
              && std::abs(restored.master.distortionReturn - 0.6f) < 1.0e-6f
              && std::abs(restored.master.room - 0.5f) < 1.0e-6f,
          "expanded master processing state round trips");
    check(restored.randomizer.selectedSubdivisions == std::vector<std::size_t>({ 3, 11, 17 }),
          "randomizer state round trips");
}

void testExtendedPatternQuantizationCodecRoundTrips()
{
    struct Case
    {
        bsl::PatternQuantization value;
        const char* text;
    };
    // Values are deliberately numeric until production adds named enum members.
    constexpr std::array cases {
        Case { static_cast<bsl::PatternQuantization>(5), "sixteenth" },
        Case { static_cast<bsl::PatternQuantization>(6), "thirtySecond" },
    };
    for (const auto test : cases)
    {
        auto source = bsl::ProjectState::makeDefault();
        source.patterns.front().quantization = test.value;
        const auto json = bsl::statecodec::encodePresetJson(source);
        check(json.contains(juce::String(test.text)),
              "extended pattern quantization writes its stable text name");
        auto restored = bsl::ProjectState::makeDefault();
        check(bsl::statecodec::decodePresetJson(json, restored)
                  && restored.patterns.front().quantization == test.value,
              "extended pattern quantization reads its stable text name");
    }
}
void testSharedQuantizationRecallAndLegacyCompatibility()
{
    using Q = bsl::PatternQuantization;
    auto source = bsl::ProjectState::makeDefault();
    check(source.global.quantization == Q::whole, "new projects quantize all pattern triggers to 4/4");
    source.patterns[0].quantization = Q::off;
    auto second = source.patterns[0];
    second.triggerNote = 13;
    second.quantization = Q::thirtySecond;
    source.patterns.push_back(second);
    for (const auto value : {Q::whole, Q::half, Q::quarter, Q::eighth, Q::sixteenth, Q::thirtySecond})
    {
        source.global.quantization = value;
        auto restored = bsl::ProjectState::makeDefault();
        const auto matches = [&] {
            return restored.global.quantization == value
                && restored.patterns.size() == 2
                && restored.patterns[0].quantization == Q::off
                && restored.patterns[1].quantization == Q::thirtySecond;
        };
        check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored)
                  && matches(), "preset recall retains the shared setting and legacy pattern fields");
        const auto host = bsl::statecodec::encode(source);
        check(bsl::statecodec::decode(host.getData(), host.getSize(), restored) && matches(),
              "host recall retains every shared quantization choice");
    }

    auto old = juce::JSON::parse(bsl::statecodec::encodePresetJson(source));
    old.getProperty("global", {}).getDynamicObject()->removeProperty("quantization");
    auto restored = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(old), restored)
              && !restored.global.quantization && restored.patterns[0].quantization == Q::off
              && restored.patterns[1].quantization == Q::thirtySecond,
          "older projects retain distinct per-pattern timing including Off");
    const auto oldSaved = bsl::statecodec::encodePresetJson(restored);
    check(!juce::JSON::parse(oldSaved).getProperty("global", {}).hasProperty("quantization"),
          "saving an older project does not invent a shared setting");
    const auto oldHost = bsl::statecodec::encode(restored);
    restored = source;
    check(bsl::statecodec::decode(oldHost.getData(), oldHost.getSize(), restored)
              && !restored.global.quantization && restored.patterns[0].quantization == Q::off
              && restored.patterns[1].quantization == Q::thirtySecond,
          "older per-pattern timing survives host save and reload");

    const auto before = bsl::statecodec::encodePresetJson(restored);
    for (const auto& invalid : {juce::var("off"), juce::var("unknown"), juce::var(4), juce::var()})
    {
        old.getProperty("global", {}).getDynamicObject()->setProperty("quantization", invalid);
        check(!bsl::statecodec::decodePresetJson(juce::JSON::toString(old), restored)
                  && bsl::statecodec::encodePresetJson(restored) == before,
              "invalid supplied shared quantization is rejected without changing state");
    }
    for (const auto invalid : {Q::off, static_cast<Q>(-1), static_cast<Q>(7)})
    {
        source.global.quantization = invalid;
        check(!source.isValid() && bsl::statecodec::encodePresetJson(source).isEmpty(),
              "invalid shared quantization cannot be published");
    }
}

void testDuplicateNativePatternTriggersAreNormalizedOnLoad()
{
    auto source = bsl::ProjectState::makeDefault();
    auto second = source.patterns.front();
    second.name = "Pattern 2";
    second.triggerNote = 13;
    source.patterns.push_back(second);
    auto third = second;
    third.name = "Pattern 3";
    third.triggerNote = 14;
    source.patterns.push_back(third);
    auto root = juce::JSON::parse(bsl::statecodec::encodePresetJson(source));
    auto* patterns = root.getProperty("patterns", {}).getArray();
    patterns->getReference(1).getDynamicObject()->setProperty("triggerNote", 12);

    patterns->getReference(2).getDynamicObject()->setProperty("triggerNote", 13);
    auto restored = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(root), restored),
          "legacy native state with duplicate pattern trigger notes still loads");
    check(restored.patterns.size() == 3 && restored.patterns[0].triggerNote == 12
              && restored.patterns[1].triggerNote == 14
              && restored.patterns[2].triggerNote == 13,
          "load keeps the first trigger note and deterministically repairs the collision");
}
void testCorruptStateIsRejectedAtomically()
{
    auto destination = bsl::ProjectState::makeDefault();
    destination.patterns.front().name = "Keep Me";
    const char corrupt[] = "BSLX\x02\x00\x00\x00garbage";
    check(!bsl::statecodec::decode(corrupt, sizeof(corrupt), destination),
          "unsupported or corrupt state is rejected");
    check(destination.patterns.front().name == "Keep Me",
          "failed decode leaves published state untouched");
}

juce::String makeVersionOnePreset()
{
    auto source = bsl::ProjectState::makeDefault();
    source.kit.pads[0].midiNote = 60;
    source.kit.pads[1].midiNote = 60;
    source.kit.pads[2].midiNote = 99;
    source.patterns.front().lanes.front().beats.front() =
        bsl::BeatState::withSubdivision(2, 0, 0.75f);
    auto root = juce::JSON::parse(bsl::statecodec::encodePresetJson(source));
    root.getDynamicObject()->setProperty("schemaVersion", 1);
    root.getProperty("global", {}).getDynamicObject()->removeProperty("quantization");
    if (auto* pads = root.getProperty("pads", {}).getArray())
        for (auto& encodedPad : *pads)
        {
            auto* object = encodedPad.getDynamicObject();
            object->setProperty("note", object->getProperty("midiNote"));
            object->removeProperty("midiNote");
        }
    if (auto* patterns = root.getProperty("patterns", {}).getArray())
        for (auto& encodedPattern : *patterns)
        {
            encodedPattern.getDynamicObject()->removeProperty("quantization");
            if (auto* lanes = encodedPattern.getProperty("lanes", {}).getArray())
                for (auto& lane : *lanes)
                    if (auto* beats = lane.getProperty("beats", {}).getArray())
                        for (auto& beat : *beats)
                            if (auto* slices = beat.getArray())
                                for (auto& slice : *slices)
                                {
                                    auto* object = slice.getDynamicObject();
                                    const int padIndex = static_cast<int>(object->getProperty("padIndex"));
                                    object->setProperty("note", 36 + padIndex);
                                    object->removeProperty("padIndex");
                                }
        }
    auto* firstBeat = root.getProperty("patterns", {}).getArray()->getReference(0)
                          .getProperty("lanes", {}).getArray()->getReference(0)
                          .getProperty("beats", {}).getArray()->getReference(0).getArray();
    firstBeat->getReference(0).getDynamicObject()->setProperty("note", 60);
    firstBeat->getReference(1).getDynamicObject()->setProperty("note", 38);
    return juce::JSON::toString(root, true);
}

void testVersionOneMigrationDecouplesPadIdentityFromMidi()
{
    auto versionOne = juce::JSON::parse(makeVersionOnePreset());
    auto* embeddedPad = versionOne.getProperty("pads", {}).getArray()->getReference(0)
                            .getDynamicObject();
    const juce::MemoryBlock embeddedBytes("FLAC", 4);
    embeddedPad->setProperty("customSampleName", "legacy.flac");
    embeddedPad->setProperty("customSampleSha256",
                             "95f9e7a66bfb10d3c609f2c88ef3566ae3239ab4e025d0e661f7779f62c02ada");
    embeddedPad->setProperty("customSampleBase64", embeddedBytes.toBase64Encoding());

    auto restored = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(versionOne), restored),
          "schema v1 preset migrates to schema v2");
    check(restored.schemaVersion == 2, "migration publishes schema v2");
    const auto& slices = restored.patterns.front().lanes.front().beats.front().slices;
    check(slices[0].padIndex == 0,
          "v1 MIDI note resolves to the first matching configured pad");
    check(slices[1].padIndex == 2,
          "unmatched v1 MIDI note falls back to the legacy 36-based pad index");
    check(restored.patterns.front().quantization == bsl::PatternQuantization::whole,
          "v1 patterns migrate to whole-note quantization");
    check(restored.kit.pads[0].customSamples[0].base64.value() == "RkxBQw==",
          "bounded v1 JUCE base64 migrates to canonical standard base64");
}

void testMalformedEmbeddedDataAndSampleNamesAreRejectedAtomically()
{
    auto source = bsl::ProjectState::makeDefault();
    source.kit.pads[0].customSamples[0].name = "kick.flac";
    source.kit.pads[0].customSamples[0].base64 = "RkxBQw==";
    source.kit.pads[0].customSamples[0].sha256 =
        "95f9e7a66bfb10d3c609f2c88ef3566ae3239ab4e025d0e661f7779f62c02ada";
    const auto validJson = bsl::statecodec::encodePresetJson(source);
    check(validJson.isNotEmpty(), "valid canonical embedded sample encodes");

    const auto rejectMutation = [&validJson](const char* property, const juce::var& value,
                                              std::string_view message) {
        auto root = juce::JSON::parse(validJson);
        auto* pad = root.getProperty("pads", {}).getArray()->getReference(0).getDynamicObject();
        pad->setProperty(property, value);
        auto destination = bsl::ProjectState::makeDefault();
        destination.patterns.front().name = "Keep Me";
        check(!bsl::statecodec::decodePresetJson(juce::JSON::toString(root), destination), message);
        check(destination.patterns.front().name == "Keep Me",
              "malformed embedded data rejection is atomic");
    };
    rejectMutation("customSampleName", "../kick.flac", "path-bearing sample name is rejected");
    rejectMutation("customSampleBase64", "RkxBQw", "non-canonical base64 is rejected");
    rejectMutation("customSampleSha256",
                   "05f9e7a66bfb10d3c609f2c88ef3566ae3239ab4e025d0e661f7779f62c02ada",
                   "embedded sample SHA-256 mismatch is rejected");
    rejectMutation("gain", 99.0, "out-of-range pad value is rejected");
    rejectMutation("delay", 1.01, "out-of-range pad delay is rejected");

    auto priorVersionTwo = juce::JSON::parse(validJson);
    priorVersionTwo.getProperty("pads", {}).getArray()->getReference(0).getDynamicObject()
        ->removeProperty("delay");
    auto priorDestination = bsl::ProjectState::makeDefault();
    priorDestination.kit.pads[0].delay = 0.75f;
    check(bsl::statecodec::decodePresetJson(
              juce::JSON::toString(priorVersionTwo), priorDestination),
          "prior schema-v2 preset without pad delay remains compatible");
    check(priorDestination.kit.pads[0].delay == 0.0f,
          "missing schema-v2 pad delay defaults to disabled");

    auto badFactory = juce::JSON::parse(validJson);
    juce::Array<juce::var> identifiers;
    identifiers.add("../factory.flac");
    identifiers.add("");
    badFactory.getProperty("pads", {}).getArray()->getReference(0).getDynamicObject()
        ->setProperty("factorySampleIds", identifiers);
    auto destination = bsl::ProjectState::makeDefault();
    check(!bsl::statecodec::decodePresetJson(juce::JSON::toString(badFactory), destination),
          "path-bearing factory sample identifier is rejected");

    auto badMaster = juce::JSON::parse(validJson);
    badMaster.getProperty("master", {}).getDynamicObject()->setProperty("delay", -0.1);
    check(!bsl::statecodec::decodePresetJson(juce::JSON::toString(badMaster), destination),
          "out-of-range master value is rejected");

    auto oversizedLegacy = juce::JSON::parse(makeVersionOnePreset());
    auto* legacyPad = oversizedLegacy.getProperty("pads", {}).getArray()->getReference(0)
                          .getDynamicObject();
    legacyPad->setProperty("customSampleName", "oversized.flac");
    legacyPad->setProperty("customSampleSha256", juce::String::repeatedString("0", 64));
    legacyPad->setProperty("customSampleBase64", "134217729.");
    destination.patterns.front().name = "Keep Me";
    check(!bsl::statecodec::decodePresetJson(juce::JSON::toString(oversizedLegacy), destination),
          "oversized v1 JUCE base64 declaration is rejected before decoding");
    check(destination.patterns.front().name == "Keep Me",
          "oversized v1 JUCE base64 rejection is atomic");
}

void testOutOfRangeMidiNotesAreRejectedBeforeEncoding()
{
    auto state = bsl::ProjectState::makeDefault();
    state.kit.pads[0].midiNote = static_cast<std::uint8_t>(128);
    check(!state.isValid(), "MIDI note above 127 invalidates the project");
    check(bsl::statecodec::encodePresetJson(state).isEmpty() && bsl::statecodec::encode(state).isEmpty(),
          "MIDI note above 127 is rejected by both encoders");

    state = bsl::ProjectState::makeDefault();
    state.kit.pads[0].rootNote = static_cast<std::uint8_t>(255);
    check(!state.isValid(), "root note above 127 invalidates the project");
    check(bsl::statecodec::encodePresetJson(state).isEmpty() && bsl::statecodec::encode(state).isEmpty(),
          "root note above 127 is rejected by both encoders");
}

void testNativePresetIsUtf8JsonAndRejectsInvalidInputAtomically()
{
    auto source = bsl::ProjectState::makeDefault();
    source.patterns.front().name = "Native JSON Preset";
    source.kit.pads[0].layerMix = 0.37f;
    const auto json = bsl::statecodec::encodePresetJson(source);
    check(json.trimStart().startsWithChar('{'), "native preset is plain UTF-8 JSON");

    auto restored = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decodePresetJson(json, restored), "native JSON preset decodes");
    check(restored.patterns.front().name == "Native JSON Preset",
          "native JSON preset restores project state");
    check(std::abs(restored.kit.pads[0].layerMix - 0.37f) < 1.0e-6f,
          "native JSON preset restores layer mix");

    restored.patterns.front().name = "Keep Me";
    check(!bsl::statecodec::decodePresetJson("{\"schemaVersion\":1}", restored),
          "incomplete native preset is rejected");
    check(restored.patterns.front().name == "Keep Me",
          "failed native preset load leaves state untouched");
}

void testLegacyRandomizerAdapterUsesInstalledSchema()
{
    const juce::String json = R"json({
      "Randomize": {
        "noteNumbers": true, "noteOnOff": true, "onlyFillEmpty": true,
        "possibleNotes": [{"value":1},{"value":4}],
        "possibleSlices": [{"value":3},{"value":7}],
        "slice": true, "spacing": 0.44, "triggerChance": 0.38,
        "velocity": true, "velocityRange": {"start":0.2,"end":0.7}
      }
    })json";
    bsl::RandomizerSettings settings;
    check(juce::JSON::parse(json).isObject(), "legacy JSON parses before schema conversion");
    check(bsl::statecodec::importLegacyRandomizerJson(json, settings),
          "legacy randomizer JSON imports");
    check(settings.selectedPads == std::vector<std::uint8_t>({ 1, 4 }),
          "legacy pad selection imports");
    check(settings.selectedSubdivisions == std::vector<std::size_t>({ 3, 7 }),
          "legacy slice selection imports");
    check(settings.fillEmptyOnly && settings.isValid(), "legacy randomizer is validated");
}

void testLegacyDeclaredLoopAndStandaloneTempo()
{
    const auto makePreset = [](int beats) {
        juce::String sequence;
        for (int index = 0; index < beats; ++index)
        {
            if (index != 0) sequence += ",";
            sequence += "{\"Steps\":[{\"enabled\":true,\"Event\":{\"noteNum\":"
                     + juce::String(36 + index) + ",\"velocity\":0.6}}]}";
        }
        return juce::String(R"json({"Seq":{"Seq":{"Transport":{"BPM":{"value":"137"}}},
            "Patterns":{"Patterns":[{"Events":{"LoopTime":{"Bars":[{"num":4,"denum":4}]},
            "Sequences":[{"Sequences":[)json") + sequence + "]}]}}]}}}";
    };
    auto state = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::importLegacyPresetJson(makePreset(4), state), "synthetic legacy loop imports");
    check(std::abs(state.global.beatsPerMinute - 137.0) < 1e-6,
          "legacy standalone tempo is imported from the saved transport");
    const bool imported = bsl::statecodec::importLegacyPresetJson(makePreset(9), state);
    check(imported, "legacy preset accepts retained beats beyond its declared loop");
    if (imported)
    {
        const auto& pattern = state.patterns[0];
        check(pattern.bars.size() == 1 && pattern.lanes[0].beats.size() == 4,
              "legacy surplus does not extend the declared musical loop");
        for (std::size_t beat = 0; beat < 4; ++beat)
            check(pattern.lanes[0].beats[beat].slices[0].enabled
                  && pattern.lanes[0].beats[beat].slices[0].padIndex == beat,
                  "legacy import preserves every in-loop note while excluding enabled tail notes");
    }
    const auto before = bsl::statecodec::encodePresetJson(state);
    check(!bsl::statecodec::importLegacyPresetJson(makePreset(3), state)
          && bsl::statecodec::encodePresetJson(state) == before,
          "a short legacy lane still fails without altering the destination");
}

void testLegacySliceStartsAreBeatFractions()
{
    // Seven-way positions captured from Step 4 include rounding below i / 7.
    // Time.start stays normalized when the beat duration changes with its meter.
    const std::array<const char*, 7> starts {
        "0", "0.14285714285714285", "0.2857142857142857", "0.42857142857142855",
        "0.5714285714285714", "0.7142857142857142", "0.857142857142857"
    };
    for (const int denominator : { 2, 4, 8 })
    {
        juce::String steps;
        for (const auto* start : starts)
        {
            if (steps.isNotEmpty()) steps += ",";
            steps += "{\"Time\":{\"start\":" + juce::String(start)
                + "},\"enabled\":true,\"Event\":{\"noteNum\":36,\"velocity\":0.8}}";
        }
        const auto json = juce::String(R"({"Seq":{"Patterns":{"Patterns":[{"Events":{
            "LoopTime":{"Bars":[{"num":1,"denum":)") + juce::String(denominator)
            + R"(}]},"Sequences":[{"Sequences":[{"duration":)"
            + juce::String(4.0 / denominator) + ",\"Steps\":[" + steps + "]}]}]}}]}}}";
        auto state = bsl::ProjectState::makeDefault();
        const bool imported = bsl::statecodec::importLegacyPresetJson(json, state);
        check(imported, "legacy non-unit beat timing fixture imports");
        if (!imported) continue;
        const auto& beat = state.patterns[0].lanes[0].beats[0];
        for (std::size_t index = 0; index < starts.size(); ++index)
        {
            const double expected = juce::String(starts[index]).getDoubleValue();
            check(beat.slices[index].importedStartFraction == expected
                      && beat.startFraction(index) == expected,
                  "legacy Time.start retains its exact fraction independently of beat duration");
        }
    }
}

void testLegacyPresetAdapterPublishesOnlyValidatedProject()
{
    const juce::String json = R"json({
      "Params":{"Swing":-21.5},
      "Randomize": {
        "noteNumbers": false, "noteOnOff": false, "onlyFillEmpty": true,
        "possibleNotes": [{"value":1},{"value":4}],
        "possibleSlices": [{"value":3},{"value":7}],
        "slice": false, "spacing": 0.44, "triggerChance": 0.38,
        "velocity": false, "velocityRange": {"start":0.2,"end":0.7}
      },
      "Sampler":{"LiveEnable":{"sampler":false,"aux":false,"master":false},"Pads":{"Pads":[
        {"name":"Kick","Layers":[{"Sample":{"Binary":{"name":"kick.flac"}}}],
         "Params":{"LayerMix":0.25,"OneShot":"On","Mono":"On","Pan":0.5,"Length":0.8,
                   "Volume":"0.00 dB","Hipass":"120 Hz",
                   "ADSR":{"Attack":"35%","Decay":0.85,"Sustain":0.15,"Release":0.12},"Note":"C4",
                   "Pitch":{"Root":"E3","Tune":"-2","Fine":"7"},
                   "Compressor":0.3,"BitCrush":0.1,
                   "Filter":{"Enable":"Off","Cutoff":"6.0 kHz","Reso":"1.5"},
                   "Drive":{"Enable":"On","Gain":"9.5 dB"},
                   "Aux":{"Aux1":"40%","Aux2":"20%","Aux3":"55%","Aux4":"50%"}}},
        {"name":"Quiet","Params":{"Volume":"-6.0206 dB",
                                     "Drive":{"Enable":"On","Gain":"6 dB"}}}
      ]},"Params":{"Master":{"Gain":"-6.0206 dB"},
                    "MasterComp":0.4,"MasterCrush":0.2,"Delay":"10%",
                    "DistDrive":"20%","Reverb":"30%","Room":"40%",
                    "Filter":{"Enable":"Off","Cutoff":"10 kHz","Reso":"1.5"}}},
      "Seq":{"Patterns":{"Patterns":[{
        "name":"Imported 3/8","Events":{
          "LoopTime":{"Bars":[{"num":3,"denum":8}]},
          "Sequences":[{"name":"Lane 1","mute":false,"solo":false,"Sequences":[
            {"Steps":[{"enabled":true,"Event":{"noteNum":36,"velocity":0.9}}]},
            {"Steps":[{"enabled":false,"Event":{"noteNum":37,"velocity":0.4}},
                       {"enabled":true,"Event":{"noteNum":48,"velocity":0.6}}]},
            {"Steps":[{"enabled":true,"Event":{"noteNum":39,"velocity":0.7}}]}
          ]}]
        }}]}}
      }
    })json";
    auto state = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::importLegacyPresetJson(json, state), "legacy preset JSON imports");
    for (const auto& [text, steps] : std::array<std::pair<const char*, int>, 3> {
             std::pair { "0.91", 91 }, { "0.9137", 91 }, { "0.916", 92 } })
    {
        auto panState = bsl::ProjectState::makeDefault();
        const auto panJson = json.replace("\"Pan\":0.5", "\"Pan\":\"" + juce::String(text) + "\"");
        check(bsl::statecodec::importLegacyPresetJson(panJson, panState)
                  && (panState.kit.pads[0].pan + 1.0f) * 0.5f == steps * 0.01f,
              "legacy pan restore matches original hundredth-step float rounding");
    }

    auto timedState = bsl::ProjectState::makeDefault();
    const auto timedJson = json.replace(
        "{\"enabled\":true,\"Event\":{\"noteNum\":48",
        "{\"Time\":{\"start\":0.49999999999999994},\"enabled\":true,\"Event\":{\"noteNum\":48");
    check(bsl::statecodec::importLegacyPresetJson(timedJson, timedState)
              && timedState.patterns[0].lanes[0].beats[1].startFraction(1)
                   == std::nextafter(0.5, 0.0),
          "legacy import retains sub-ULP slice ordering from Time.start");
    auto mappedPreset = juce::JSON::parse(json);
    auto& firstPad = mappedPreset.getProperty("Sampler", {}).getProperty("Pads", {})
        .getProperty("Pads", {}).getArray()->getReference(0);
    firstPad.getDynamicObject()->setProperty("Note", "E3");
    auto namedNoteState = state;
    check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(mappedPreset), namedNoteState)
              && namedNoteState.kit.pads[0].midiNote == 52,
          "legacy top-level pad Note restores output identity separately from Params.Note");
    for (const juce::var badNote : { juce::var(1.0e100), juce::var(-1.0e100),
                                   juce::var("999999999999999999999999"),
                                   juce::var("C999999999999999999999999") })
    {
        firstPad.getDynamicObject()->setProperty("Note", badNote);
        auto restored = state;
        check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(mappedPreset), restored)
                  && restored.kit.pads[0].midiNote == state.kit.pads[0].midiNote,
              "out-of-range legacy pad notes safely use the default identity");
    }
    for (const auto* badNumber : { "1e100", "-1e100" })
    {
        auto restored = state;
        check(!bsl::statecodec::importLegacyPresetJson(
                  json.replace("\"noteNum\":36", juce::String("\"noteNum\":") + badNumber), restored),
              "out-of-range legacy event numbers reject the corrupt preset");
    }
    auto lowNoteState = state;
    auto highNoteState = state;
    check(bsl::statecodec::importLegacyPresetJson(
              json.replace("\"Note\":\"C4\"", "\"Note\":\"C2\""), lowNoteState)
              && bsl::statecodec::importLegacyPresetJson(
                  json.replace("\"Note\":\"C4\"", "\"Note\":\"B6\""), highNoteState)
              && bsl::statecodec::encodePresetJson(lowNoteState)
                  == bsl::statecodec::encodePresetJson(highNoteState),
          "native pad Note control does not change sampler, output or slice identity on reload");
    auto lowNoteKit = lowNoteState.kit;
    auto highNoteKit = highNoteState.kit;
    auto lowNoteMaster = lowNoteState.master;
    auto highNoteMaster = highNoteState.master;
    check(bsl::statecodec::importLegacyKitJson(juce::JSON::toString(juce::JSON::parse(
              json.replace("\"Note\":\"C4\"", "\"Note\":\"C2\"")).getProperty("Sampler", {})),
              lowNoteKit, lowNoteMaster)
              && bsl::statecodec::importLegacyKitJson(juce::JSON::toString(juce::JSON::parse(
                  json.replace("\"Note\":\"C4\"", "\"Note\":\"B6\"")).getProperty("Sampler", {})),
                  highNoteKit, highNoteMaster)
              && lowNoteKit.pads[0].samplerNote == highNoteKit.pads[0].samplerNote
              && lowNoteKit.pads[0].midiNote == highNoteKit.pads[0].midiNote,
          "native kit import also keeps the Note control separate from MIDI routing");
    auto percentageState = state;
    check(bsl::statecodec::importLegacyPresetJson(
              json.replace("\"Sustain\":0.15", "\"Sustain\":\"15%\""), percentageState)
              && percentageState.kit.pads.front().sustainLevel == 1.0f,
          "legacy percentage sustain restores as a bounded number");

    auto percentageEnvelope = state;
    check(bsl::statecodec::importLegacyPresetJson(
              json.replace("\"Decay\":0.85", "\"Decay\":\"15%\"")
                  .replace("\"Release\":0.12", "\"Release\":\"15%\""), percentageEnvelope)
              && percentageEnvelope.kit.pads.front().decaySeconds == 1.0f
              && percentageEnvelope.kit.pads.front().releaseSeconds == 1.0f,
          "legacy percentage durations restore as bounded numbers, not unit percentages");

    auto oversizedEnvelope = state;
    check(bsl::statecodec::importLegacyPresetJson(
              json.replace("\"Decay\":0.85", "\"Decay\":2.0")
                  .replace("\"Release\":0.12", "\"Release\":2.0"), oversizedEnvelope)
              && oversizedEnvelope.kit.pads.front().decaySeconds == 1.0f
              && oversizedEnvelope.kit.pads.front().releaseSeconds == 1.0f,
          "legacy envelope recall normalizes durations to the original control range");
    check(state.isValid(), "legacy preset is validated before publication");
    for (const auto& entry : { std::pair { "1/8", bsl::SwingReference::eighth },
                               std::pair { "1/4", bsl::SwingReference::quarter },
                               std::pair { "1/2", bsl::SwingReference::half } })
    {
        auto referencePreset = juce::JSON::parse(json);
        auto transport = juce::JSON::parse("{\"SwingRef\":{\"Value\":\"" + juce::String(entry.first) + "\"}}");
        auto sequencer = juce::var(new juce::DynamicObject());
        sequencer.getDynamicObject()->setProperty("Transport", transport);
        referencePreset.getProperty("Seq", {}).getDynamicObject()->setProperty("Seq", sequencer);
        auto restored = state;
        check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(referencePreset), restored)
                  && restored.global.swingReference == entry.second,
              "original preset import preserves each captured swing reference");
        transport.getProperty("SwingRef", {}).getDynamicObject()->setProperty("Value", "1/16");
        check(!bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(referencePreset), restored)
                  && restored.global.swingReference == entry.second,
              "unsupported original swing reference fails without changing destination");
    }
    for (const auto amount : { -100, 0, 100 })
    {
        auto savedPreset = juce::JSON::parse(json);
        savedPreset.getDynamicObject()->setProperty("Params", juce::var());
        auto swing = juce::var(new juce::DynamicObject());
        swing.getDynamicObject()->setProperty("Value", juce::String(amount) + "%");
        auto transport = juce::var(new juce::DynamicObject());
        transport.getDynamicObject()->setProperty("Swing", swing);
        auto sequencer = juce::var(new juce::DynamicObject());
        sequencer.getDynamicObject()->setProperty("Transport", transport);
        savedPreset.getProperty("Seq", {}).getDynamicObject()->setProperty("Seq", sequencer);
        auto restored = state;
        check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(savedPreset), restored)
                  && restored.global.swingPercent == static_cast<float>(amount),
              "fresh original states preserve transport swing when Params is null");
    }
    {
        auto savedPreset = juce::JSON::parse(json);
        auto randomizer = juce::JSON::parse(R"({"Randomize":{"triggerChance":0.25,
            "possibleSlices":[{"value":3},{"value":5}],"onlyFillEmpty":true}})");
        savedPreset.getProperty("Seq", {}).getDynamicObject()->setProperty("Randomize", randomizer);
        auto restored = state;
        check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(savedPreset), restored)
                  && restored.randomizer.triggerChance == 0.38f,
              "root legacy randomizer takes precedence over nested settings");
        savedPreset.getDynamicObject()->removeProperty("Randomize");
        check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(savedPreset), restored)
                  && restored.randomizer.triggerChance == 0.25f
                  && restored.randomizer.fillEmptyOnly
                  && restored.randomizer.selectedSubdivisions == std::vector<std::size_t> { 3, 5 },
              "original preset imports nested sequencer randomizer settings");
        const auto before = bsl::statecodec::encodePresetJson(restored);
        randomizer.getProperty("Randomize", {}).getDynamicObject()->setProperty("triggerChance", 2.0);
        check(!bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(savedPreset), restored)
                  && bsl::statecodec::encodePresetJson(restored) == before,
              "invalid nested randomizer rejects without replacing the project");
    }
    check(state.global.midiChannel == 1, "original presets without Channel default to channel one");
    auto channelPreset = juce::JSON::parse(json);
    auto channelState = state;
    for (int channel = 0; channel <= 16; ++channel)
    {
        channelPreset.getDynamicObject()->setProperty("Channel", channel);
        check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(channelPreset), channelState)
                  && channelState.global.midiChannel == channel,
              "original presets import Any and every fixed MIDI channel");
    }
    const auto beforeChannel = bsl::statecodec::encodePresetJson(channelState);
    for (const auto& invalid : { juce::var(-1), juce::var(17), juce::var(1.5),
                                juce::var("7"), juce::var(false), juce::var() })
    {
        channelPreset.getDynamicObject()->setProperty("Channel", invalid);
        check(!bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(channelPreset), channelState)
                  && bsl::statecodec::encodePresetJson(channelState) == beforeChannel,
              "invalid original MIDI channels reject atomically");
    }
    check(state.global.quantization == bsl::PatternQuantization::whole,
          "original presets without a quantize field default to shared 4/4");
    auto quantized = juce::JSON::parse(json);
    auto sequence = juce::JSON::parse(R"({"Slots":{"Live":{"quantize":4.0}}})");
    quantized.getProperty("Seq", {}).getDynamicObject()->setProperty("Seq", sequence);
    auto* live = sequence.getProperty("Slots", {}).getProperty("Live", {}).getDynamicObject();
    using Q = bsl::PatternQuantization;
    const std::array<std::pair<double, Q>, 6> quantizationCases {{
        {4.0, Q::whole}, {2.0, Q::half}, {1.0, Q::quarter},
        {0.5, Q::eighth}, {0.25, Q::sixteenth}, {0.125, Q::thirtySecond}
    }};
    auto quantizedState = state;
    for (const auto [nativeValue, expected] : quantizationCases)
    {
        live->setProperty("quantize", nativeValue);
        check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(quantized), quantizedState)
                  && quantizedState.global.quantization == expected,
              "original preset imports each shared quantize value in quarter-note units");
    }
    const auto beforeInvalidQuantize = bsl::statecodec::encodePresetJson(quantizedState);
    for (const auto& invalid : {juce::var(0.0), juce::var(3.0), juce::var("1"), juce::var(false)})
    {
        live->setProperty("quantize", invalid);
        check(!bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(quantized), quantizedState)
                  && bsl::statecodec::encodePresetJson(quantizedState) == beforeInvalidQuantize,
              "unsupported original quantize values reject atomically instead of inventing Off");
    }

    check(state.kit.pads[1].midiNote == 38 && state.kit.pads[4].midiNote == 42,
          "legacy absent output map uses native default drum mapping");
    auto mapped = juce::JSON::parse(json);
    juce::Array<juce::var> mappings;
    for (int note = 0; note < 128; ++note)
    {
        auto* entry = new juce::DynamicObject();
        entry->setProperty("number", note == 36 || note == 37 ? 72 : note);
        entry->setProperty("type", 0);
        mappings.add(juce::var(entry));
    }
    auto* map = new juce::DynamicObject();
    map->setProperty("Mappings", mappings);
    mapped.getProperty("Sampler", {}).getDynamicObject()->setProperty("Mapping", juce::var(map));
    auto mappedState = state;
    check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(mapped), mappedState)
              && mappedState.kit.pads[0].midiNote == 72 && mappedState.kit.pads[1].midiNote == 72,
          "legacy explicit output map preserves duplicate output pitches");
    check(mappedState.kit.pads[0].samplerNote == 36
              && mappedState.kit.pads[1].samplerNote == 38,
          "native output mapping preserves independent sampler note identities");
    check(mappedState.patterns[0].lanes[0].beats[0].slices[0].padIndex == 0
              && mappedState.patterns[0].lanes[0].beats[1].slices[0].padIndex == 1,
          "legacy output remapping preserves sequencer pad ownership");
    auto mappedKit = state.kit;
    auto mappedMaster = state.master;
    check(bsl::statecodec::importLegacyKitJson(
              juce::JSON::toString(mapped.getProperty("Sampler", {})), mappedKit, mappedMaster)
              && mappedKit.pads[0].midiNote == 72 && mappedKit.pads[1].midiNote == 72,
          "legacy kit import retains the explicit output map");

    auto twoPatterns = juce::JSON::parse(json);
    auto* importedPatterns = twoPatterns.getProperty("Seq", {}).getProperty("Patterns", {})
                                 .getProperty("Patterns", {}).getArray();
    importedPatterns->add(importedPatterns->getReference(0).clone());
    auto triggeredState = state;
    check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(twoPatterns), triggeredState)
              && triggeredState.patterns.size() == 2
              && triggeredState.patterns[0].triggerNote == 60
              && triggeredState.patterns[1].triggerNote == 61,
          "legacy patterns retain native default MIDI triggers C3 and C#3");
    check(!state.global.samplerEnabled && !state.global.auxEnabled && !state.global.masterEnabled,
          "legacy LiveEnable restores the sampler, AUX and Master independently");
    auto old = juce::JSON::parse(json);
    old.getProperty("Sampler", {}).getDynamicObject()->removeProperty("LiveEnable");
    auto oldState = state;
    check(bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(old), oldState)
              && oldState.global.samplerEnabled && oldState.global.auxEnabled && oldState.global.masterEnabled,
          "legacy presets without LiveEnable enable all sampler modules");

    check(state.kit.pads[0].mono && !state.kit.pads[1].mono,
          "legacy preset imports Mono and defaults missing Mono to Poly");
    check(state.randomizer.selectedPads == std::vector<std::uint8_t>({ 1, 4 })
              && state.randomizer.selectedSubdivisions == std::vector<std::size_t>({ 3, 7 }),
          "legacy full preset restores randomizer pad and slice selections");
    check(!state.randomizer.noteSelectionEnabled && !state.randomizer.triggeringEnabled
              && !state.randomizer.slicingEnabled && !state.randomizer.velocityEnabled
              && state.randomizer.fillEmptyOnly,
          "legacy full preset restores randomizer module switches and Fill Empty");
    check(std::abs(state.randomizer.spacing - 0.44f) < 1e-6f
              && std::abs(state.randomizer.triggerChance - 0.38f) < 1e-6f
              && std::abs(state.randomizer.minimumVelocity - 0.2f) < 1e-6f
              && std::abs(state.randomizer.maximumVelocity - 0.7f) < 1e-6f,
          "legacy full preset restores randomizer triggering and velocity ranges");
    const auto beforeInvalidRandomizer = bsl::statecodec::encodePresetJson(state);
    auto invalidRandomizer = juce::JSON::parse(json);
    invalidRandomizer.getProperty("Randomize", {}).getDynamicObject()->setProperty("spacing", 2.0);
    check(!bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(invalidRandomizer), state)
              && bsl::statecodec::encodePresetJson(state) == beforeInvalidRandomizer,
          "legacy full preset rejects invalid randomizer settings without changing the destination");
    invalidRandomizer.getDynamicObject()->setProperty("Randomize", "not an object");
    check(!bsl::statecodec::importLegacyPresetJson(juce::JSON::toString(invalidRandomizer), state)
              && bsl::statecodec::encodePresetJson(state) == beforeInvalidRandomizer,
          "legacy full preset rejects malformed supplied randomizer state atomically");
    check(state.patterns.front().name == "Imported 3/8", "legacy pattern name imports");
    check(state.patterns.front().bars.front().numerator == 3
              && state.patterns.front().bars.front().denominator == 8,
          "legacy variable meter imports");
    check(state.patterns.front().lanes.front().beats[1].slices.size() == 2,
          "legacy beat slicing imports");
    check(state.patterns.front().lanes.front().beats[1].slices[1].padIndex == 12,
          "legacy MIDI note 48 resolves to pad index 12");
    check(state.kit.pads.front().factorySampleIds.front() == "kick.flac",
          "legacy factory sample identity imports");
    check(std::abs(state.kit.pads.front().pitchSemitones + 2.0f) < 1.0e-6f,
          "legacy sound processing imports");
    check(!state.kit.pads.front().filterEnabled && state.kit.pads.front().driveEnabled
              && state.kit.pads.front().midiNote == 36
              && state.kit.pads.front().rootNote == 52
              && state.kit.pads.front().attackNormalized == 1.0f
              && state.kit.pads.front().attackSeconds == 1.0f
              && std::abs(state.kit.pads.front().decaySeconds - 0.85f) < 1.0e-6f
              && std::abs(state.kit.pads.front().sustainLevel - 0.15f) < 1.0e-6f
              && std::abs(state.kit.pads.front().releaseSeconds - 0.12f) < 1.0e-6f
              && std::abs(state.kit.pads.front().driveGainDb - 9.5f) < 1.0e-6f
              && std::abs(state.kit.pads.front().distortionMix - 0.55f) < 1.0e-6f
              && state.kit.pads.front().delay == 0.0f
              && std::abs(state.kit.pads.front().auxGain - 0.5f) < 1.0e-6f
              && std::abs(state.kit.pads.front().gain - 1.0f) < 1.0e-6f
              && std::abs(state.kit.pads.front().highPass - 0.3299229744f) < 1.0e-6f
              && std::abs(state.kit.pads.front().cutoff - 0.696230881f) < 1.0e-6f
              && std::abs(state.kit.pads.front().resonance - 7.0f / 12.0f) < 1.0e-6f,
          "legacy pad Params retain nested controls, note names, and frequency units");
    check(!state.master.filterEnabled && state.master.delay == 0.0f
              && std::abs(state.master.distortionReturn - 0.1f) < 1.0e-6f
              && state.master.distortion == 0.0f && state.master.reverb == 0.0f
              && state.master.room == 0.0f
              && std::abs(state.master.gain - std::pow(10.0f, -6.0206f / 20.0f)) < 1.0e-6f
              && std::abs(state.master.cutoff - 0.8118819632f) < 1.0e-6f
              && std::abs(state.master.resonance - 7.0f / 12.0f) < 1.0e-6f,
          "legacy Delay sets the Aux3 return while native Aux4 creates no echo");
    check(std::abs(state.kit.pads[0].reverb - 0.2f) < 1e-6f
              && std::abs(state.kit.pads[0].room - 0.4f) < 1e-6f
              && std::abs(state.master.roomReturn - 0.4f) < 1e-6f
              && std::abs(state.master.reverbReturn - 0.3f) < 1e-6f
              && std::abs(state.kit.pads[0].distortionDrive - 0.2f) < 1e-6f,
          "legacy Aux1 is Room and Aux2 is Reverb, with their respective return levels");
    auto nativeRecall = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(state), nativeRecall)
              && nativeRecall.kit.pads[0].room == state.kit.pads[0].room
              && nativeRecall.kit.pads[0].reverb == state.kit.pads[0].reverb
              && nativeRecall.kit.pads[0].auxGain == state.kit.pads[0].auxGain
              && nativeRecall.master.distortionReturn == state.master.distortionReturn
              && nativeRecall.master.roomReturn == state.master.roomReturn
              && nativeRecall.master.reverbReturn == state.master.reverbReturn,
          "native preset roundtrip preserves all four auxiliary mappings");
    check(std::abs(state.kit.pads[1].resonance - 7.0f / 24.0f) < 1.0e-6f,
          "missing legacy filter preserves native default resonance Q 0.8");
    check(std::abs(state.kit.pads[1].gain - 0.5f) < 1.0e-5f,
          "legacy negative-dB pad volume converts to linear gain");
    check(state.kit.pads[1].driveEnabled
              && state.kit.pads[1].independentDistortion && state.kit.pads[1].distortionMix == 0.0f,
          "legacy Drive remains enabled independently of a missing Aux3 send");

    auto gainRecall = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::importLegacyPresetJson(
              json.replace("\"Volume\":\"-6.0206 dB\"", "\"Volume\":\"-3.86 dB\""), gainRecall)
              && gainRecall.kit.pads[1].gain == 0.6412094831466675f,
          "legacy kick dB conversion preserves the original quantizer-boundary gain");
    check(bsl::statecodec::importLegacyPresetJson(
              json.replace("\"Volume\":\"-6.0206 dB\"", "\"Volume\":\"3.78 dB\""), gainRecall)
              && gainRecall.kit.pads[1].gain == 1.5452543497085571f,
          "legacy pad volume matches captured original normalized restoration exactly");
    check(bsl::statecodec::importLegacyPresetJson(
              json.replace("\"Volume\":\"-6.0206 dB\"", "\"Volume\":0"), gainRecall)
              && gainRecall.kit.pads[1].gain == 0.0f,
          "legacy silent pad avoids logarithm of zero");
    check(bsl::statecodec::importLegacyPresetJson(
              json.replace("\"Volume\":\"-6.0206 dB\"", "\"Volume\":\"12 dB\""), gainRecall)
              && gainRecall.kit.pads[1].gain == 1.9952623844146729f,
          "legacy pad volume clamps to the original six dB range");

    const auto renderImportedPad = [&state](bool driveEnabled) {
        bsl::AudioEngine engine;
        engine.prepare(48000.0);
        engine.setDistortionResponse({ std::vector<float>{1.0f}, std::vector<float>{1.0f} });
        auto master = bsl::makeMasterPlaybackSettings(state.master, 1.0f);
        master.distortionDrive = state.kit.pads.front().distortionDrive;
        engine.setMasterSettings(master);
        auto settings = bsl::makePadPlaybackSettings(state.kit.pads.front());
        settings.driveEnabled = driveEnabled;
        settings.gain = 1.0f; // Isolate imported Drive from the native pad trim.
        settings.pan = -1.0f;
        settings.compression = 0.0f; // Isolate imported Drive/Aux routing.
        settings.crush = 0.0f;
        settings.highPassEnabled = false;
        settings.attackSeconds = 0.0f;
        settings.attackNormalized = 0.0f;
        engine.setPadSettings(0, settings);
        engine.setPadSample(0, { 48000.0, { { 0.2f } } });
        bsl::AudioBlock silence(34, std::vector<float>(4800));
        engine.process(silence, 4800);
        engine.noteOn(36, 1.0f);
        bsl::AudioBlock output(34, std::vector<float>(1));
        engine.process(output, 1);
        return output[0][0];
    };
    check(std::abs(renderImportedPad(true) - renderImportedPad(false)) > 0.02f,
          "sanitized legacy Drive gain and Aux3 mix produce audible rendered distortion");
}


void testDriveStateCompatibilityAndOriginalEnable()
{
    auto source = bsl::ProjectState::makeDefault();
    auto& pad = source.kit.pads[0];
    pad.driveEnabled = true;
    pad.driveGainDb = 12.0f;
    pad.filterEnabled = false;
    pad.hpfBypass = true;
    pad.pan = -1.0f;
    auto encoded = juce::JSON::parse(bsl::statecodec::encodeKitJson(source.kit, source.master));
    auto* pads = encoded.getProperty("pads", {}).getArray();
    check(pads != nullptr, "Drive compatibility fixture exposes kit pads");
    if (pads == nullptr) return;
    check(static_cast<bool>(pads->getReference(0).getProperty("nativeDriveInsert", false)),
          "new kits explicitly persist the corrected native Drive route");
    for (auto& item : *pads) item.getDynamicObject()->removeProperty("nativeDriveInsert");
    bsl::KitState restored;
    bsl::MasterState master;
    check(bsl::statecodec::decodeKitJson(juce::JSON::toString(encoded), restored, master),
          "older own-format kits without a Drive marker remain readable");
    bsl::AudioEngine engine;
    engine.prepare(48000.0);
    auto settings = bsl::makePadPlaybackSettings(restored.pads[0]);
    settings.lengthEnvelopeEnabled = false; // Isolate routing on a one-frame source.
    settings.gain = 1.0f;
    settings.outputTrim = 1.0f; // Isolate routing from native output trim.
    settings.layerInputGain = 1.0f; // Isolate routing from native +6 dB input boost.
    engine.setPadSettings(0, settings);
    // Silent endpoint and compensated rate feed one exact impulse into routing.
    engine.setPadSample(0, { 96000.0, { { 0.1f, 0.0f } } });
    bsl::AudioBlock silence(34, std::vector<float>(4800));
    engine.process(silence, 4800);
    engine.noteOn(36, 1.0f);
    bsl::AudioBlock output(34, std::vector<float>(1));
    engine.process(output, 1);
    check(std::abs(output[0][0] - 0.1f) < 1e-7f,
          "old saved zero-send Drive preserves dry routing at unity test gain");

    struct Fixture { const char* params; bool enabled; float db; };
    const std::array<Fixture, 6> fixtures {{
        { R"json({"Drive":{"Enable":"Off","Gain":"12 dB"},"Enable":{"DriveEnable":"On"}})json", true, 12.0f },
        { R"json({"Drive":{"Enable":"On","Gain":"12 dB"},"Enable":{"DriveEnable":"Off"}})json", false, 12.0f },
        { R"json({"Drive":{"Gain":"6 dB"}})json", true, 6.0f },
        { R"json({"Drive":{"Enable":"Off","Gain":"12 dB"}})json", true, 12.0f },
        { R"json({"Drive":{"Gain":"-12 dB"}})json", true, 0.0f },
        { R"json({"Drive":{"Gain":"60 dB"}})json", true, 24.0f }
    }};
    for (const auto& fixture : fixtures)
    {
        const auto original = juce::String("{\"Pads\":{\"Pads\":[{\"Params\":")
            + fixture.params + "}]}}";
        check(bsl::statecodec::importLegacyKitJson(original, restored, master), "original Drive fixture imports");
        check(restored.pads[0].driveEnabled == fixture.enabled
                  && restored.pads[0].driveGainDb == fixture.db,
              "original Drive uses modern enable with default On, ignores obsolete enable, and clamps 0..24 dB");
        const auto roundTrip = juce::JSON::parse(bsl::statecodec::encodeKitJson(restored, master));
        const auto* importedPads = roundTrip.getProperty("pads", {}).getArray();
        check(importedPads != nullptr
                  && static_cast<bool>(importedPads->getReference(0).getProperty("nativeDriveInsert", false)),
              "original kits select corrected Drive independently of own-state migration");
    }
}

void testLegacyHighPassFrequencyAndEnable()
{
    struct Fixture { const char* value; float normalized; };
    const std::array<Fixture,7> fixtures {{
        { "1 Hz", 0.0000000000f },
        { "120 Hz", 0.3299229744f },
        { "400 Hz", 0.5000000000f },
        { "1.50 kHz", 0.7879601172f },
        { "3.00 kHz", 1.0000000000f },
        { "50%", 0.5000000000f },
        { "0.25", 0.2500000000f }
    }};
    for (const auto& fixture : fixtures)
    {
        const auto json=juce::String(R"json({"Pads":{"Pads":[{"Params":{"Hipass":")json")
            + fixture.value + R"json(","Enable":{"HipassEnable":"Off"},"Filter":{"Enable":"On"}}}]}})json";
        auto state=bsl::ProjectState::makeDefault();
        check(bsl::statecodec::importLegacyKitJson(json,state.kit,state.master), "HPF fixture imports");
        check(std::abs(state.kit.pads[0].highPass-fixture.normalized)<1e-6f,
              "legacy Hipass frequency uses its own 1..3000 Hz scale with centre400");
        check(state.kit.pads[0].hpfBypass && state.kit.pads[0].filterEnabled,
              "legacy HPF enable imports independently of LPF enable");
    }
    auto state=bsl::ProjectState::makeDefault();
    state.kit.pads[0].hpfBypass=true;
    check(bsl::statecodec::importLegacyKitJson(
        R"json({"Pads":{"Pads":[{"Params":{"Hipass":"1 Hz","Filter":{"Enable":"Off"}}}]}})json",
        state.kit,state.master) && !state.kit.pads[0].hpfBypass && !state.kit.pads[0].filterEnabled,
        "missing legacy HPF enable uses native enabled default independently of LPF");
}

void testLegacyAuxSettingsDoNotProcessUnsentMasterAudio()
{
    const juce::String json = R"json({"Pads":{"Pads":[{"Params":{
      "Volume":"0 dB","Drive":{"Enable":"Off"},"Enable":{"DriveEnable":"Off"},
      "Aux":{"Aux1":"0%","Aux2":"0%","Aux3":"0%","Aux4":"0%"}}}]},
      "Params":{"Master":"0 dB","DistDrive":"78%","Delay":"100%","Reverb":"100%","Room":"100%"}})json";
    auto state = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::importLegacyKitJson(json, state.kit, state.master), "aux regression kit imports");
    bsl::AudioEngine engine;
    engine.prepare(48000.0);
    engine.setDistortionResponse({ std::vector<float>{1.0f}, std::vector<float>{1.0f} });
    // Silent endpoint and compensated rate feed one exact impulse into routing.
    engine.setPadSample(0, { 96000.0, { { 0.1f, 0.0f } } });
    auto settings = bsl::makePadPlaybackSettings(state.kit.pads[0]);
    settings.filterEnabled = false; // This fixture isolates Aux/Drive routing.
    settings.highPassEnabled = false;
    settings.lengthEnvelopeEnabled = false; // Isolate routing on a one-frame source.
    settings.gain = 1.0f;
    settings.outputTrim = 1.0f; // Native output trim has a dedicated audio regression.
    settings.layerInputGain = 1.0f; // Native input boost has a dedicated audio regression.
    engine.setPadSettings(0, settings);
    auto master = bsl::makeMasterPlaybackSettings(state.master, state.master.gain);
    master.distortionDrive = state.kit.pads[0].distortionDrive;
    engine.setMasterSettings(master);
    bsl::AudioBlock silence(34, std::vector<float>(4800));
    engine.process(silence, 4800);
    engine.noteOn(36, 1.0f);
    bsl::AudioBlock output(34, std::vector<float>(24000));
    engine.process(output, 24000);
    check(std::abs(output[0][0] - 0.1f * std::sqrt(0.5f)) < 1e-7f,
          "unsent drum is not distorted by global auxiliary drive configuration");
    float tailPeak = 0.0f;
    for (std::size_t i = 1; i < output[0].size(); ++i) tailPeak = std::max(tailPeak, std::abs(output[0][i]));
    check(tailPeak == 0.0f, "zero auxiliary sends cannot create a master ambience tail");

    settings.distortionMix = 0.5f;
    engine.reset();
    engine.setPadSettings(0, settings);
    engine.process(silence, 4800); // Reset starts the shared send and return ramps.
    engine.noteOn(36, 1.0f);
    engine.process(output, 1);
    check(output[0][0] > 0.1f, "Aux3 distortion works even with the separate Drive insert off");

    settings.distortionMix = 0.0f;
    settings.driveEnabled = true;
    settings.driveGainDb = 12.0f;
    engine.reset();
    engine.setPadSettings(0, settings);
    engine.process(silence, 4800); // Reset starts the shared send and return ramps.
    engine.noteOn(36, 1.0f);
    engine.process(output, 1);
    check(output[0][0] > 0.1f, "Drive insert works independently of a zero Aux3 send");
}

void testLegacyEmbeddedSampleImport()
{
    constexpr auto wavBase64 = "UklGRi4AAABXQVZFZm10IBAAAAABAAEAgLsAAAB3AQACABAAZGF0YQoAAAAAAAAgAPAAQAAQ";
    const juce::String json = R"json({"Pads":{"Pads":[{"name":"Embedded",
      "Layers":[{"Sample":{"FileBuffer":{"name":"endpoint.wav",
      "sampleRate":96000,"data":"UklGRi4AAABXQVZFZm10IBAAAAABAAEAgLsAAAB3AQACABAAZGF0YQoAAAAAAAAgAPAAQAAQ"}}}]}]}})json";
    bsl::KitState kit;
    bsl::MasterState master;
    check(bsl::statecodec::importLegacyKitJson(json, kit, master), "native FileBuffer imports");
    check(kit.pads[0].customSamples[0].base64.value() == wavBase64
              && kit.pads[0].customSamples[0].sha256.size() == 64,
          "native embedded audio is retained with its integrity hash");
    check(kit.pads[0].customSamples[0].sampleRate == 96000.0,
          "native playback rate overrides the embedded WAV header");
    check(!kit.pads[0].customSampleLayered && kit.pads[0].customSamples[1].empty(),
          "single embedded samples retain ordinary full-pad override semantics");

    const juce::String binaryThenEmbedded = R"json({"Pads":{"Pads":[{"name":"Mixed A",
      "Layers":[{"Sample":{"Binary":{"name":"factory-a.flac"}}},
                {"Sample":{"FileBuffer":{"name":"layer-two.wav","sampleRate":48000,
                 "data":"UklGRi4AAABXQVZFZm10IBAAAAABAAEAgLsAAAB3AQACABAAZGF0YQoAAAAAAAAgAPAAQAAQ"}}}]}]}})json";
    check(bsl::statecodec::importLegacyKitJson(binaryThenEmbedded, kit, master)
              && kit.pads[0].customSampleLayered
              && kit.pads[0].factorySampleIds[0] == "factory-a.flac"
              && kit.pads[0].customSamples[1].name == "layer-two.wav"
              && kit.pads[0].customSamples[1].sampleRate == 48000.0,
          "factory then embedded layer order imports without collapsing either layer");

    const juce::String embeddedThenBinary = R"json({"Pads":{"Pads":[{"name":"Mixed B",
      "Layers":[{"Sample":{"FileBuffer":{"name":"layer-one.wav","sampleRate":44100,
                 "data":"UklGRi4AAABXQVZFZm10IBAAAAABAAEAgLsAAAB3AQACABAAZGF0YQoAAAAAAAAgAPAAQAAQ"}}},
                {"Sample":{"Binary":{"name":"factory-b.flac"}}}]}]}})json";
    check(bsl::statecodec::importLegacyKitJson(embeddedThenBinary, kit, master)
              && kit.pads[0].customSampleLayered
              && kit.pads[0].customSamples[0].name == "layer-one.wav"
              && kit.pads[0].customSamples[0].sampleRate == 44100.0
              && kit.pads[0].factorySampleIds[1] == "factory-b.flac",
          "embedded then factory layer order imports without collapsing either layer");

    const juce::String twoEmbedded = R"json({"Pads":{"Pads":[{"name":"Embedded Pair",
      "Layers":[{"Sample":{"FileBuffer":{"name":"low.wav","sampleRate":48000,
                 "data":"UklGRi4AAABXQVZFZm10IBAAAAABAAEAgLsAAAB3AQACABAAZGF0YQoAAAAAAAAgAPAAQAAQ"}}},
                {"Sample":{"FileBuffer":{"name":"high.wav","sampleRate":96000,
                 "data":"UklGRi4AAABXQVZFZm10IBAAAAABAAEAgLsAAAB3AQACABAAZGF0YQoAAAAAAAAgAPAAQAAQ"}}}]}]}})json";
    check(bsl::statecodec::importLegacyKitJson(twoEmbedded, kit, master)
              && kit.pads[0].customSampleLayered
              && kit.pads[0].customSamples[0].name == "low.wav"
              && kit.pads[0].customSamples[1].name == "high.wav"
              && kit.pads[0].customSamples[0].sampleRate == 48000.0
              && kit.pads[0].customSamples[1].sampleRate == 96000.0,
          "two embedded layers retain their names, order, and playback rates");
    auto project = bsl::ProjectState::makeDefault();
    project.kit = kit;
    auto restored = bsl::ProjectState::makeDefault();
    const auto encoded = bsl::statecodec::encodePresetJson(project);
    check(encoded.contains("customSampleLayer2")
              && bsl::statecodec::decodePresetJson(encoded, restored)
              && restored.kit.pads[0].customSampleLayered
              && restored.kit.pads[0].customSamples[0].sampleRate == 48000.0
              && restored.kit.pads[0].customSamples[1].sampleRate == 96000.0
              && restored.kit.pads[0].customSamples[1].base64.value()
                     == kit.pads[0].customSamples[1].base64.value(),
          "both embedded playback rates and audio survive native state roundtrip");
    const auto previousFirst = kit.pads[0].customSamples[0];
    const auto previousSecond = kit.pads[0].customSamples[1];
    check(!bsl::statecodec::importLegacyKitJson(twoEmbedded.replace("96000", "-1"), kit, master)
              && kit.pads[0].customSamples[0].sha256 == previousFirst.sha256
              && kit.pads[0].customSamples[1].sha256 == previousSecond.sha256
              && kit.pads[0].customSamples[1].sampleRate == previousSecond.sampleRate,
          "invalid second embedded layer is rejected atomically");
    check(!bsl::statecodec::importLegacyKitJson(twoEmbedded.replace(wavBase64, "broken"), kit, master)
              && kit.pads[0].customSamples[0].sha256 == previousFirst.sha256
              && kit.pads[0].customSamples[1].sha256 == previousSecond.sha256,
          "malformed layered audio is rejected atomically");
}

void testLegacyAmbienceReturnTapers()
{
    // Independent original-plugin captures: half return is -18 dB Room,
    // -24 dB Reverb. Send controls use 12 dB per halving in AudioEngine.
    const auto sendGain = [](float amount) {
        return amount <= 0.0f ? 0.0 : std::pow(10.0, 12.0 * std::log2(amount) / 20.0);
    };
    for (const float returnLevel : { 0.0f, 0.5f, 1.0f })
    {
        auto json = juce::JSON::parse(R"({
          "Pads":{"Pads":[{"Params":{"Aux":{"Aux1":0.5,"Aux2":0.5}}}]},
          "Params":{"Room":1.0,"Reverb":1.0}})");
        auto* params = json.getProperty("Params", {}).getDynamicObject();
        params->setProperty("Room", returnLevel);
        params->setProperty("Reverb", returnLevel);
        bsl::KitState kit;
        bsl::MasterState master;
        check(bsl::statecodec::importLegacyKitJson(juce::JSON::toString(json), kit, master),
              "native ambience return fixture imports");
        const double expectedRoom = returnLevel == 0.5f ? 0.1258925468 : returnLevel;
        const double expectedReverb = returnLevel == 0.5f ? 0.0630957307 : returnLevel;
        check(kit.pads[0].room == 0.5f && master.roomReturn == returnLevel
                  && std::abs(sendGain(std::pow(master.roomReturn, 1.5f)) - expectedRoom) < 1e-6
                  && kit.pads[0].reverb == 0.5f && master.reverbReturn == returnLevel
                  && std::abs(sendGain(master.reverbReturn * master.reverbReturn) - expectedReverb) < 1e-6,
              "imported zero, half and full returns match captured original wet gains");
    }
}

void testLegacyLengthUsesNativeStep()
{
    for (const auto text : { "0.86", "0.864", "86%" })
    {
        bsl::KitState kit;
        bsl::MasterState master;
        const auto json = juce::String(R"({"Pads":{"Pads":[{"Params":{"Length":")")
            + text + R"("}}]}})";
        check(bsl::statecodec::importLegacyKitJson(json, kit, master),
              "legacy Length step fixture imports");
        check(kit.pads[0].damp == 0.859999954700469970703125f,
              "legacy Length matches native captured float step, including rounding down");
    }
    bsl::KitState kit;
    bsl::MasterState master;
    check(bsl::statecodec::importLegacyKitJson(
              R"({"Pads":{"Pads":[{"Params":{"Length":0.866}}]}})", kit, master)
              && kit.pads[0].damp == 87.0f * 0.01f,
          "legacy Length rounds upward across its next step boundary");
}

void testLegacyKitAdapterImportsLayersAndProcessing()
{
    const juce::String json = R"json({
      "Pads":{"Pads":[
        {"name":"Layered Kick","Layers":[
           {"Sample":{"Binary":{"name":"kick-a.flac"}}},
           {"Sample":{"Binary":{"name":"kick-b.flac"}}}],
         "Params":{"LayerMix":0.75,"OneShot":"Off","Mono":"On","Pan":0.25,"Length":0.6,
                   "Pitch":{"Tune":"3","Fine":"-12"},"Compressor":0.4,"BitCrush":0.2,
                   "Aux":{"Aux1":"30%","Aux2":"10%"}}}
      ]},
      "Params":{"Master":"-3.41 dB","MasterComp":0.55,"MasterCrush":0.15,
                "Filter":{"Reso":"2.0"}}
    })json";
    bsl::KitState kit;
    bsl::MasterState master;
    check(bsl::statecodec::importLegacyKitJson(json, kit, master), "legacy kit JSON imports");
    check(kit.pads[0].factorySampleIds[0] == "kick-a.flac"
              && kit.pads[0].factorySampleIds[1] == "kick-b.flac",
          "legacy kit imports both sample layers");
    check(std::abs(kit.pads[0].layerMix - 0.75f) < 1.0e-6f,
          "legacy kit imports layer mix");
    check(kit.pads[0].mono, "legacy kit imports Mono");
    check(std::abs(kit.pads[0].room - 0.3f) < 1e-6f
              && std::abs(kit.pads[0].reverb - 0.1f) < 1e-6f,
          "legacy kit shares the tutorial Room/Reverb send order");
    check(!kit.pads[0].oneShot && std::abs(kit.pads[0].damp - 0.6f) < 1.0e-6f,
          "legacy kit imports gated length behavior");
    check(std::abs(master.compression - 0.55f) < 1.0e-6f,
          "legacy kit imports master processing");
    check(std::abs(master.resonance - 19.0f / 24.0f) < 1.0e-6f,
          "legacy master Q 2.0 imports on the native 0.1..2.5 scale");
    bsl::MasterState percentMaster;
    check(bsl::statecodec::importLegacyKitJson(json.replace("\"2.0\"", "\"50%\""), kit, percentMaster)
              && percentMaster.resonance == 0.5f,
          "percentage master resonance remains a normalized knob position");
    bsl::MasterState missingMaster;
    check(bsl::statecodec::importLegacyKitJson(json.replace("\"Reso\":\"2.0\"", ""), kit, missingMaster)
              && std::abs(missingMaster.resonance - 7.0f / 24.0f) < 1.0e-6f,
          "missing legacy master resonance retains native Q 0.8");
    const float expectedMasterGain = std::pow(10.0f, -3.41f / 20.0f);
    check(std::abs(master.gain - expectedMasterGain) < 1.0e-6f,
          "scalar legacy Params.Master dB value converts exactly to linear gain");
    bsl::MasterState roundedMaster;
    check(bsl::statecodec::importLegacyKitJson(json.replace("-3.41 dB", "-6.14 dB"), kit, roundedMaster)
              && roundedMaster.gain == 0.49317377805709839f,
          "legacy master dB parser preserves the captured float multiplication rounding");
}

void testNativeKitAndRandomizerJsonRoundTrip()
{
    auto state = bsl::ProjectState::makeDefault();
    state.kit.pads[1].factorySampleIds = { "snare-a.flac", "snare-b.flac" };
    state.kit.pads[1].layerMix = 0.42f;
    state.master.crush = 0.33f;
    const auto kitJson = bsl::statecodec::encodeKitJson(state.kit, state.master);
    bsl::KitState restoredKit;
    bsl::MasterState restoredMaster;
    check(bsl::statecodec::decodeKitJson(kitJson, restoredKit, restoredMaster),
          "native kit JSON decodes");
    check(restoredKit.pads[1].factorySampleIds[1] == "snare-b.flac"
              && std::abs(restoredKit.pads[1].layerMix - 0.42f) < 1.0e-6f,
          "native kit preserves both layers and mix");
    check(std::abs(restoredMaster.crush - 0.33f) < 1.0e-6f,
          "native kit preserves master settings");

    state.randomizer.selectedPads = { 2, 8, 15 };
    state.randomizer.selectedSubdivisions = { 5, 13, 45 };
    const auto randomJson = bsl::statecodec::encodeRandomizerJson(state.randomizer);
    bsl::RandomizerSettings restoredRandom;
    check(bsl::statecodec::decodeRandomizerJson(randomJson, restoredRandom),
          "native randomizer JSON decodes");
    check(restoredRandom.selectedPads == std::vector<std::uint8_t>({ 2, 8, 15 })
              && restoredRandom.selectedSubdivisions == std::vector<std::size_t>({ 5, 13, 45 }),
          "native randomizer preserves pad and subdivision selections");
}


void testRandomizerIndicesRejectNarrowingAndNonIntegers()
{
    for (const juce::var value : { juce::var(-1), juce::var(256), juce::var(juce::int64(1) << 40),
                                  juce::var(1.5), juce::var("2") })
    {
        bsl::RandomizerSettings original;
        original.selectedPads = { 7 };
        auto candidate = original;
        auto native = juce::JSON::parse(bsl::statecodec::encodeRandomizerJson(original));
        native.getDynamicObject()->getProperty("randomizer").getDynamicObject()
            ->setProperty("selectedPads", juce::Array<juce::var> { value });
        check(!bsl::statecodec::decodeRandomizerJson(juce::JSON::toString(native), candidate),
              "native randomizer rejects invalid pad index before narrowing");
        check(candidate.selectedPads == original.selectedPads, "native index rejection preserves destination");
        auto legacy = juce::JSON::parse(R"({"Randomize":{"possibleNotes":[{"value":1}]}})");
        legacy.getDynamicObject()->getProperty("Randomize").getDynamicObject()
            ->getProperty("possibleNotes").getArray()->getReference(0).getDynamicObject()->setProperty("value", value);
        check(!bsl::statecodec::importLegacyRandomizerJson(juce::JSON::toString(legacy), candidate),
              "legacy randomizer rejects invalid pad index before narrowing");
        check(candidate.selectedPads == original.selectedPads, "legacy index rejection preserves destination");
    }
}


void testRandomizerSelectionsRejectDuplicatesAtomically()
{
    for (const bool pads : { true, false })
    {
        bsl::RandomizerSettings original;
        original.selectedPads = { 7 };
        original.selectedSubdivisions = { 13 };
        const auto before = bsl::statecodec::encodeRandomizerJson(original);
        auto candidate = original;
        auto native = juce::JSON::parse(before);
        native.getDynamicObject()->getProperty("randomizer").getDynamicObject()
            ->setProperty(pads ? "selectedPads" : "selectedSubdivisions",
                          juce::Array<juce::var> { 1, 1, 2 });
        check(!bsl::statecodec::decodeRandomizerJson(juce::JSON::toString(native), candidate),
              "native randomizer rejects duplicate selected values");
        check(bsl::statecodec::encodeRandomizerJson(candidate) == before,
              "native duplicate rejection preserves all destination settings");

        candidate = original;
        const auto legacy = pads
            ? R"({"Randomize":{"possibleNotes":[{"value":1},{"value":1},{"value":2}]}})"
            : R"({"Randomize":{"possibleSlices":[{"value":1},{"value":1},{"value":2}]}})";
        check(!bsl::statecodec::importLegacyRandomizerJson(legacy, candidate),
              "legacy randomizer rejects duplicate selected values");
        check(bsl::statecodec::encodeRandomizerJson(candidate) == before,
              "legacy duplicate rejection preserves all destination settings");
    }
}

void testNativeBarMetersRejectInvalidRawValuesAtomically()
{
    struct Case { const char* field; juce::var value; int beatCount; };
    const std::array cases {
        Case { "numerator", 0, 1 }, Case { "numerator", 65, 64 },
        Case { "denominator", 3, 4 }, Case { "denominator", 0, 4 },
        Case { "numerator", juce::var((juce::int64(1) << 32) + 4), 4 },
        Case { "denominator", juce::var((juce::int64(1) << 32) + 4), 4 },
        Case { "numerator", 4.5, 4 }, Case { "denominator", "4", 4 }
    };
    auto destination = bsl::ProjectState::makeDefault();
    destination.patterns[0].name = "Preserve on invalid meter";
    const auto before = bsl::statecodec::encodePresetJson(destination);
    for (const auto& item : cases)
    {
        auto source = bsl::ProjectState::makeDefault();
        source.patterns[0].bars = {{item.beatCount, 4}};
        source.patterns[0].lanes = {bsl::LaneState::make(static_cast<std::size_t>(item.beatCount))};
        auto json = juce::JSON::parse(bsl::statecodec::encodePresetJson(source));
        auto& bar = json.getDynamicObject()->getProperty("patterns").getArray()->getReference(0)
            .getDynamicObject()->getProperty("bars").getArray()->getReference(0);
        bar.getDynamicObject()->setProperty(item.field, item.value);
        check(!bsl::statecodec::decodePresetJson(juce::JSON::toString(json), destination),
              "native preset rejects raw invalid meter before coercion or normalization");
        check(bsl::statecodec::encodePresetJson(destination) == before,
              "invalid bar meter rejection preserves the complete destination");
        destination = bsl::ProjectState::makeDefault();
        destination.patterns[0].name = "Preserve on invalid meter";
    }
}

void testSliceVelocityAssignmentRoundTripAndMigration()
{
    auto source = bsl::ProjectState::makeDefault();
    source.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(1, 0, 0.3f);
    source.patterns[0].lanes[0].beats[0].slices[0].enabled = false;
    auto restored = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored),
          "note velocity assignment state decodes");
    check(restored.patterns[0].lanes[0].beats == source.patterns[0].lanes[0].beats,
          "round trip distinguishes a disabled remembered note from untouched cells");
    auto json = juce::JSON::parse(bsl::statecodec::encodePresetJson(source));
    auto& oldSlice = json.getDynamicObject()->getProperty("patterns").getArray()->getReference(0)
        .getDynamicObject()->getProperty("lanes").getArray()->getReference(0)
        .getDynamicObject()->getProperty("beats").getArray()->getReference(0)
        .getArray()->getReference(0);
    oldSlice.getDynamicObject()->removeProperty("velocityAssigned");
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(json), restored),
          "older native projects without velocity assignment metadata still decode");
    const auto& note = restored.patterns[0].lanes[0].beats[0].slices[0];
    check(note.velocityAssigned && !note.enabled && note.velocity == 0.3f,
          "older disabled notes retain their stored velocity");
}

void testCompressedStateExpansionIsBounded()
{
    auto state = bsl::ProjectState::makeDefault();
    state.patterns[0].name = "Preserve on oversized import";
    const auto small = bsl::statecodec::encode(state);
    const auto json = bsl::statecodec::encodePresetJson(state);
    juce::MemoryOutputStream envelope;
    envelope.write(small.getData(), 8);
    {
        juce::GZIPCompressorOutputStream gzip(envelope, 1);
        gzip.write(json.toRawUTF8(), json.getNumBytesAsUTF8());
        const std::string padding(64 * 1024, ' ');
        for (int block = 0; block < 192 * 16; ++block) gzip.write(padding.data(), padding.size());
    }
    auto destination = state;
    check(!bsl::statecodec::decode(envelope.getData(), envelope.getDataSize(), destination),
          "compressed JSON exceeding 192 MiB is rejected before unlimited expansion");
    check(destination.patterns[0].name == state.patterns[0].name, "oversized state rejection is atomic");
}

void testMidiChannelRecallAndCompatibility()
{
    auto source = bsl::ProjectState::makeDefault();
    auto restored = source;
    for (int channel = 0; channel <= 16; ++channel)
    {
        source.global.midiChannel = channel;
        check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored)
                  && restored.global.midiChannel == channel,
              "preset recall retains Any and every fixed MIDI channel");
        const auto host = bsl::statecodec::encode(source);
        restored.global.midiChannel = -1;
        check(bsl::statecodec::decode(host.getData(), host.getSize(), restored)
                  && restored.global.midiChannel == channel,
              "host recall retains Any and every fixed MIDI channel");
    }
    auto old = juce::JSON::parse(bsl::statecodec::encodePresetJson(source));
    auto* global = old.getProperty("global", {}).getDynamicObject();
    global->removeProperty("midiChannel");
    restored.global.midiChannel = 7;
    check(bsl::statecodec::decodePresetJson(juce::JSON::toString(old), restored)
              && restored.global.midiChannel == 1,
          "older states default to channel one independently of the previous selection");
    const auto before = bsl::statecodec::encodePresetJson(restored);
    for (const auto& invalid : { juce::var(-1), juce::var(17), juce::var(1.5),
                                juce::var("7"), juce::var(false), juce::var() })
    {
        global->setProperty("midiChannel", invalid);
        check(!bsl::statecodec::decodePresetJson(juce::JSON::toString(old), restored)
                  && bsl::statecodec::encodePresetJson(restored) == before,
              "invalid MIDI channels reject atomically without narrowing or coercion");
    }
    for (const int invalid : { -1, 17, 256 })
    {
        source.global.midiChannel = invalid;
        check(!source.isValid() && bsl::statecodec::encodePresetJson(source).isEmpty(),
              "out-of-range MIDI channels cannot be published");
    }
}

void testImportedPanPrecisionRoundTrip()
{
    auto source = bsl::ProjectState::makeDefault();
    source.kit.pads[0].pan = 0.24f * 2.0f - 1.0f;
    source.kit.pads[0].importedPanNormalized = 0.24f;
    auto restored = bsl::ProjectState::makeDefault();
    check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored)
              && restored.kit.pads[0].pan == source.kit.pads[0].pan
              && restored.kit.pads[0].importedPanNormalized == 0.24f,
          "native save and reload retains imported normalized pan precision");
    source.kit.pads[0].importedPanNormalized = -1.0f;
    check(bsl::statecodec::decodePresetJson(bsl::statecodec::encodePresetJson(source), restored)
              && restored.kit.pads[0].importedPanNormalized == -1.0f,
          "states without imported pan precision clear a previous hint");
    source.kit.pads[0].importedPanNormalized = 1.01f;
    check(!source.isValid() && bsl::statecodec::encodePresetJson(source).isEmpty(),
          "out-of-range imported normalized pan cannot be saved");
}

} // namespace

int main()
{
    testImportedPanPrecisionRoundTrip();
    testDirectUserDataImport();
    testNativeUserDataExportRoundTrip();
    testImportedSliceTimingRoundTrip();
    testMidiDisplayDefaultsAndLegacyRecall();
    testMidiDisplayWriterStoresBothPreferencesExplicitly();
    testMidiDisplayOldWriterBlobsKeepTheirChoice();
    testMidiChannelRecallAndCompatibility();
    testModuleEnablesRoundTripIndependentlyOfRouting();
    testSwingReferenceDefaultsAndExplicitRecall();
    testBrushVelocityDefaultAndExplicitRecall();
    testMonoStateRoundTripsAndOldStateDefaults();
    testAuxiliaryReturnRecallAndCompatibility();
    testEmbeddedSampleBudgetMatchesLoaderReplacementSemantics();
    testNativeStateRoundTripIncludesProjectAndEmbeddedSample();
    testDuplicateNativePatternTriggersAreNormalizedOnLoad();
    testCorruptStateIsRejectedAtomically();
    testExtendedPatternQuantizationCodecRoundTrips();
    testSharedQuantizationRecallAndLegacyCompatibility();
    testVersionOneMigrationDecouplesPadIdentityFromMidi();
    testMalformedEmbeddedDataAndSampleNamesAreRejectedAtomically();
    testOutOfRangeMidiNotesAreRejectedBeforeEncoding();
    testNativePresetIsUtf8JsonAndRejectsInvalidInputAtomically();
    testLegacyRandomizerAdapterUsesInstalledSchema();
    testLegacyDeclaredLoopAndStandaloneTempo();
    testLegacySliceStartsAreBeatFractions();
    testLegacyPresetAdapterPublishesOnlyValidatedProject();
    testDriveStateCompatibilityAndOriginalEnable();
    testLegacyHighPassFrequencyAndEnable();
    testLegacyAuxSettingsDoNotProcessUnsentMasterAudio();
    testLegacyEmbeddedSampleImport();
    testLegacyAmbienceReturnTapers();
    testLegacyLengthUsesNativeStep();
    testLegacyKitAdapterImportsLayersAndProcessing();
    testRandomizerIndicesRejectNarrowingAndNonIntegers();
    testRandomizerSelectionsRejectDuplicatesAtomically();
    testNativeBarMetersRejectInvalidRawValuesAtomically();
    testSliceVelocityAssignmentRoundTripAndMigration();
    testCompressedStateExpansionIsBounded();
    testNativeKitAndRandomizerJsonRoundTrip();
    if (failures != 0)
        return EXIT_FAILURE;
    std::cout << "All state tests passed\n";
    return EXIT_SUCCESS;
}
