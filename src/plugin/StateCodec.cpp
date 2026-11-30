#include "plugin/StateCodec.h"
#include "core/PadGain.h"

#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <string_view>

namespace bsl::statecodec {
namespace {

constexpr int stateVersion = 2;
constexpr int oldestSupportedStateVersion = 1;

float normalizeEnvelopeDuration(float seconds)
{
    // Older native states allowed ten seconds; the original controls restore
    // values above one second as one. Leave invalid values for validation.
    return seconds > 1.0f && seconds <= 10.0f ? 1.0f : seconds;
}


juce::var object()
{
    return juce::var(new juce::DynamicObject());
}

void set(juce::var& value, const char* name, juce::var property)
{
    value.getDynamicObject()->setProperty(name, std::move(property));
}

juce::var get(const juce::var& value, const char* name)
{
    if (const auto* source = value.getDynamicObject())
        return source->getProperty(name);
    return {};
}

juce::var arrayFromStrings(const std::array<std::string, 2>& values)
{
    juce::Array<juce::var> result;
    for (const auto& value : values)
        result.add(juce::String(value));
    return result;
}

const char* quantizationName(PatternQuantization value)
{
    switch (value)
    {
        case PatternQuantization::off: return "off";
        case PatternQuantization::eighth: return "eighth";
        case PatternQuantization::quarter: return "quarter";
        case PatternQuantization::half: return "half";
        case PatternQuantization::whole: return "whole";
        case PatternQuantization::sixteenth: return "sixteenth";
        case PatternQuantization::thirtySecond: return "thirtySecond";
    }
    return "whole";
}

juce::var sliceToVar(const SliceState& slice)
{
    auto result = object();
    set(result, "padIndex", static_cast<int>(slice.padIndex));
    set(result, "velocity", slice.velocity);
    set(result, "enabled", slice.enabled);
    set(result, "velocityAssigned", slice.velocityAssigned);
    if (slice.importedStartFraction)
    {
        // Preserve ordering-significant low bits with significant digits,
        // not decimal places. to_chars also avoids locale-dependent formatting.
        char text[32];
        const auto formatted = std::to_chars(std::begin(text), std::end(text),
                                             *slice.importedStartFraction,
                                             std::chars_format::general,
                                             std::numeric_limits<double>::max_digits10);
        set(result, "importedStartFraction",
            juce::String::fromUTF8(text, static_cast<int>(formatted.ptr - text)));
    }
    return result;
}

juce::var beatToVar(const BeatState& beat)
{
    juce::Array<juce::var> slices;
    for (const auto& slice : beat.slices)
        slices.add(sliceToVar(slice));
    return slices;
}

juce::var laneToVar(const LaneState& lane)
{
    auto result = object();
    set(result, "name", juce::String(lane.name));
    set(result, "muted", lane.muted);
    set(result, "solo", lane.solo);
    juce::Array<juce::var> beats;
    for (const auto& beat : lane.beats)
        beats.add(beatToVar(beat));
    set(result, "beats", beats);
    return result;
}

juce::var patternToVar(const PatternState& pattern)
{
    auto result = object();
    set(result, "name", juce::String(pattern.name));
    set(result, "triggerNote", static_cast<int>(pattern.triggerNote));
    set(result, "quantization", quantizationName(pattern.quantization));
    juce::Array<juce::var> bars;
    for (const auto& bar : pattern.bars)
    {
        auto encoded = object();
        set(encoded, "numerator", bar.numerator);
        set(encoded, "denominator", bar.denominator);
        bars.add(encoded);
    }
    set(result, "bars", bars);
    juce::Array<juce::var> lanes;
    for (const auto& lane : pattern.lanes)
        lanes.add(laneToVar(lane));
    set(result, "lanes", lanes);
    return result;
}

juce::var padToVar(const PadState& pad)
{
    auto result = object();
    set(result, "name", juce::String(pad.name));
    set(result, "factorySampleIds", arrayFromStrings(pad.factorySampleIds));
    const auto& primary = pad.customSamples[0];
    set(result, "customSampleRate", primary.sampleRate);
    set(result, "customSampleName", juce::String(primary.name));
    set(result, "customSampleSha256", juce::String(primary.sha256));
    set(result, "customSampleBase64", juce::String(primary.base64.value()));
    if (pad.customSampleLayered || !pad.customSamples[1].empty())
    {
        const auto& secondary = pad.customSamples[1];
        auto encoded = object();
        set(encoded, "name", juce::String(secondary.name));
        set(encoded, "sha256", juce::String(secondary.sha256));
        set(encoded, "base64", juce::String(secondary.base64.value()));
        set(encoded, "sampleRate", secondary.sampleRate);
        set(result, "customSampleLayered", true);
        set(result, "customSampleLayer2", encoded);
    }
    set(result, "midiNote", static_cast<int>(pad.midiNote));
    set(result, "samplerNote", static_cast<int>(pad.samplerNote));
    set(result, "rootNote", static_cast<int>(pad.rootNote));
    set(result, "layerMix", pad.layerMix);
    set(result, "gain", pad.gain);
    set(result, "pan", pad.pan);
    if (pad.importedPanNormalized >= 0.0f)
        set(result, "importedPanNormalized", pad.importedPanNormalized);
    set(result, "attackSeconds", pad.attackSeconds);
    set(result, "decaySeconds", pad.decaySeconds);
    set(result, "sustainLevel", pad.sustainLevel);
    set(result, "releaseSeconds", pad.releaseSeconds);
    set(result, "attackNormalized", pad.attackNormalized);
    set(result, "damp", pad.damp);
    set(result, "pitchSemitones", pad.pitchSemitones);
    set(result, "fineCents", pad.fineCents);
    set(result, "highPass", pad.highPass);
    set(result, "filterEnabled", pad.filterEnabled);
    set(result, "cutoff", pad.cutoff);
    set(result, "resonance", pad.resonance);
    set(result, "driveEnabled", pad.driveEnabled);
    set(result, "driveGainDb", pad.driveGainDb);
    set(result, "nativeDriveInsert", pad.nativeDriveInsert);
    set(result, "distortionMix", pad.distortionMix);
    set(result, "independentDistortion", pad.independentDistortion);
    set(result, "distortionDrive", pad.distortionDrive);
    set(result, "compression", pad.compression);
    set(result, "crush", pad.crush);
    set(result, "reverb", pad.reverb);
    set(result, "room", pad.room);
    set(result, "delay", pad.delay);
    set(result, "auxGain", pad.auxGain);
    set(result, "oneShot", pad.oneShot);
    set(result, "mono", pad.mono);
    set(result, "muted", pad.muted);
    set(result, "solo", pad.solo);
    set(result, "lpfBypass", pad.lpfBypass);
    set(result, "hpfBypass", pad.hpfBypass);
    set(result, "driveBypass", pad.driveBypass);
    set(result, "crushBypass", pad.crushBypass);
    return result;
}

juce::var randomizerToVar(const RandomizerSettings& settings)
{
    auto result = object();
    juce::Array<juce::var> pads;
    for (const auto value : settings.selectedPads)
        pads.add(static_cast<int>(value));
    set(result, "selectedPads", pads);
    juce::Array<juce::var> subdivisions;
    for (const auto value : settings.selectedSubdivisions)
        subdivisions.add(static_cast<juce::int64>(value));
    set(result, "selectedSubdivisions", subdivisions);
    set(result, "noteSelectionEnabled", settings.noteSelectionEnabled);
    set(result, "slicingEnabled", settings.slicingEnabled);
    set(result, "triggeringEnabled", settings.triggeringEnabled);
    set(result, "velocityEnabled", settings.velocityEnabled);
    set(result, "fillEmptyOnly", settings.fillEmptyOnly);
    set(result, "triggerChance", settings.triggerChance);
    set(result, "spacing", settings.spacing);
    set(result, "minimumVelocity", settings.minimumVelocity);
    set(result, "maximumVelocity", settings.maximumVelocity);
    return result;
}

juce::var projectToVar(const ProjectState& state)
{
    auto root = object();
    set(root, "schemaVersion", state.schemaVersion);
    set(root, "activePattern", static_cast<juce::int64>(state.activePattern));

    auto global = object();
    set(global, "midiChannel", state.global.midiChannel);
    set(global, "swingPercent", state.global.swingPercent);
    set(global, "swingReference", static_cast<int>(state.global.swingReference));
    set(global, "beatsPerMinute", state.global.beatsPerMinute);
    set(global, "defaultVelocity", state.global.defaultVelocity);
    set(global, "sequencerEnabled", state.global.sequencerEnabled);
    set(global, "samplerEnabled", state.global.samplerEnabled);
    set(global, "auxEnabled", state.global.auxEnabled);
    set(global, "masterEnabled", state.global.masterEnabled);
    set(global, "auditionDuringPlayback", state.global.auditionDuringPlayback);
    set(global, "kitLocked", state.global.kitLocked);
    set(global, "multiOutput", state.global.multiOutput);
    if (state.global.quantization)
        set(global, "quantization", quantizationName(*state.global.quantization));
    set(root, "global", global);

    auto master = object();
    set(master, "filterEnabled", state.master.filterEnabled);
    set(master, "cutoff", state.master.cutoff);
    set(master, "resonance", state.master.resonance);
    set(master, "delay", state.master.delay);
    set(master, "distortionReturn", state.master.distortionReturn);
    set(master, "roomReturn", state.master.roomReturn);
    set(master, "reverbReturn", state.master.reverbReturn);
    set(master, "distortion", state.master.distortion);
    set(master, "reverb", state.master.reverb);
    set(master, "room", state.master.room);
    set(master, "crush", state.master.crush);
    set(master, "compression", state.master.compression);
    set(master, "gain", state.master.gain);
    set(root, "master", master);
    set(root, "randomizer", randomizerToVar(state.randomizer));

    auto ui = object();
    set(ui, "selectedPad", static_cast<juce::int64>(state.ui.selectedPad));
    set(ui, "selectedLane", static_cast<juce::int64>(state.ui.selectedLane));
    set(ui, "selectedBar", static_cast<juce::int64>(state.ui.selectedBar));
    set(ui, "patternMode", state.ui.patternMode);
    set(ui, "randomizerVisible", state.ui.randomizerVisible);
    // Retain omission for unchanged defaults; explicitly store migrated display preferences.
    if (state.ui.darkMode) set(ui, "darkMode", true);
    if (!state.ui.midiNoteNames) set(ui, "midiNoteNames", false);
    set(ui, "midiFlats", state.ui.midiFlats);
    set(ui, "middleCOctave", state.ui.middleCOctave);
    if (!state.ui.presetFile.empty()) set(ui, "presetFile", juce::String(state.ui.presetFile));
    if (!state.ui.kitFile.empty()) set(ui, "kitFile", juce::String(state.ui.kitFile));
    if (!state.ui.randomizerFile.empty()) set(ui, "randomizerFile", juce::String(state.ui.randomizerFile));
    set(root, "ui", ui);

    juce::Array<juce::var> pads;
    for (const auto& pad : state.kit.pads)
        pads.add(padToVar(pad));
    set(root, "pads", pads);

    juce::Array<juce::var> patterns;
    for (const auto& pattern : state.patterns)
        patterns.add(patternToVar(pattern));
    set(root, "patterns", patterns);
    return root;
}

bool readBool(const juce::var& parent, const char* name, bool fallback)
{
    const auto value = get(parent, name);
    return value.isVoid() ? fallback : static_cast<bool>(value);
}

int checkedInt(const juce::var& value, int fallback)
{
    if (value.isVoid()) return fallback;
    const double number = static_cast<double>(value);
    if (!std::isfinite(number) || number < std::numeric_limits<int>::min()
        || number > std::numeric_limits<int>::max())
        return fallback;
    return static_cast<int>(number);
}

int readInt(const juce::var& parent, const char* name, int fallback)
{
    const auto value = get(parent, name);
    return value.isVoid() ? fallback : checkedInt(value, std::numeric_limits<int>::min());
}

float readFloat(const juce::var& parent, const char* name, float fallback)
{
    const auto value = get(parent, name);
    return value.isVoid() ? fallback : static_cast<float>(value);
}

double readDouble(const juce::var& parent, const char* name, double fallback)
{
    const auto value = get(parent, name);
    return value.isVoid() ? fallback : static_cast<double>(value);
}

std::string readString(const juce::var& parent, const char* name, const std::string& fallback = {})
{
    const auto value = get(parent, name);
    return value.isVoid() ? fallback : value.toString().toStdString();
}

// Apply after resolving sequencer note identities: multiple pads may share
// an output pitch without becoming the same drum.
void readLegacyOutputMapping(const juce::var& sampler, KitState& kit)
{
    constexpr std::array<std::uint8_t, padCount> defaultNotes {
        36, 38, 37, 39, 42, 46, 49, 51, 57, 55, 43, 41, 54, 40, 53, 56
    };
    for (auto& pad : kit.pads)
        pad.samplerNote = pad.midiNote >= 36 && pad.midiNote < 36 + padCount
            ? defaultNotes[pad.midiNote - 36] : pad.midiNote;
    const auto mapping = get(sampler, "Mapping");
    // Native presets without a mapping table receive this default output map.
    // Apply it to note identities, not pad positions, just like an explicit map.
    if (mapping.isVoid())
    {
        for (auto& pad : kit.pads)
            pad.midiNote = pad.samplerNote;
        return;
    }
    if (const auto* entries = get(mapping, "Mappings").getArray())
        for (auto& pad : kit.pads)
        {
            const int index = static_cast<int>(pad.midiNote);
            if (index >= entries->size()) continue;
            const auto& entry = entries->getReference(index);
            // Captured native note mappings use type 0. Other mapping types
            // are not represented by PadState's note-only output contract.
            if (readInt(entry, "type", 0) != 0) continue;
            const int note = readInt(entry, "number", index);
            if (note >= 0 && note <= 127)
                pad.midiNote = static_cast<std::uint8_t>(note);
        }
}

std::uint8_t legacyNoteToPadIndex(int note, const KitState& kit)
{
    const auto matching = std::find_if(kit.pads.begin(), kit.pads.end(), [note](const PadState& pad) {
        return static_cast<int>(pad.midiNote) == note;
    });
    if (matching != kit.pads.end())
        return static_cast<std::uint8_t>(std::distance(kit.pads.begin(), matching));
    return note >= 36 && note < 36 + static_cast<int>(padCount)
               ? static_cast<std::uint8_t>(note - 36) : std::uint8_t { 0 };
}

bool readSlice(const juce::var& encoded, SliceState& slice, int version,
               const KitState& kit)
{
    if (!encoded.isObject())
        return false;
    const int identity = readInt(encoded, version == 1 ? "note" : "padIndex",
                                 version == 1 ? 36 : 0);
    if ((version == 1 && (identity < 0 || identity > 127))
        || (version == 2 && (identity < 0 || identity >= static_cast<int>(padCount))))
        return false;
    slice.padIndex = version == 1 ? legacyNoteToPadIndex(identity, kit)
                                  : static_cast<std::uint8_t>(identity);
    slice.velocity = readFloat(encoded, "velocity", 0.8f);
    slice.enabled = readBool(encoded, "enabled", false);
    // Older projects already stored a velocity for every note, including disabled ones.
    slice.velocityAssigned = readBool(encoded, "velocityAssigned", true);
    if (!get(encoded, "importedStartFraction").isVoid())
        slice.importedStartFraction = readDouble(encoded, "importedStartFraction", 0.0);
    return true;
}

bool readBeat(const juce::var& encoded, BeatState& beat, int version,
              const KitState& kit)
{
    const auto* slices = encoded.getArray();
    if (slices == nullptr || slices->isEmpty()
        || slices->size() > static_cast<int>(maximumSubdivision))
        return false;
    beat.slices.clear();
    for (const auto& value : *slices)
    {
        SliceState slice;
        if (!readSlice(value, slice, version, kit))
            return false;
        beat.slices.push_back(slice);
    }
    return true;
}

bool readIndex(const juce::var& value, juce::int64 minimum, juce::int64 maximum,
               juce::int64& result)
{
    if (!value.isInt() && !value.isInt64()) return false;
    result = static_cast<juce::int64>(value);
    return result >= minimum && result <= maximum;
}

bool readPattern(const juce::var& encoded, PatternState& pattern, int version,
                 const KitState& kit)
{
    if (!encoded.isObject())
        return false;
    pattern.name = readString(encoded, "name", "Pattern");
    const int trigger = readInt(encoded, "triggerNote", 12);
    if (trigger < 0 || trigger > 127)
        return false;
    pattern.triggerNote = static_cast<std::uint8_t>(trigger);
    int quantization = static_cast<int>(PatternQuantization::whole);
    if (version != 1)
    {
        const auto value = get(encoded, "quantization");
        if (value.isInt() || value.isInt64())
            quantization = static_cast<int>(value);
        else
        {
            const auto text = value.toString();
            if (text == "off") quantization = static_cast<int>(PatternQuantization::off);
            else if (text == "eighth") quantization = static_cast<int>(PatternQuantization::eighth);
            else if (text == "quarter") quantization = static_cast<int>(PatternQuantization::quarter);
            else if (text == "half") quantization = static_cast<int>(PatternQuantization::half);
            else if (text == "whole") quantization = static_cast<int>(PatternQuantization::whole);
            else if (text == "sixteenth") quantization = static_cast<int>(PatternQuantization::sixteenth);
            else if (text == "thirtySecond") quantization = static_cast<int>(PatternQuantization::thirtySecond);
            else return false;
        }
    }
    if (quantization < static_cast<int>(PatternQuantization::off)
        || quantization > static_cast<int>(PatternQuantization::thirtySecond))
        return false;
    pattern.quantization = static_cast<PatternQuantization>(quantization);
    const auto* bars = get(encoded, "bars").getArray();
    const auto* lanes = get(encoded, "lanes").getArray();
    if (bars == nullptr || bars->isEmpty() || lanes == nullptr || lanes->isEmpty()
        || lanes->size() > static_cast<int>(maximumLaneCount))
        return false;
    pattern.bars.clear();
    for (const auto& value : *bars)
    {
        if (!value.isObject()) return false;
        const auto numerator = get(value, "numerator");
        const auto denominator = get(value, "denominator");
        juce::int64 n = 4, d = 4;
        if ((!numerator.isVoid() && !readIndex(numerator, 1, 64, n))
            || (!denominator.isVoid() && !readIndex(denominator, 2, 16, d)))
            return false;
        const BarState bar { static_cast<int>(n), static_cast<int>(d) };
        if (!bar.isValid()) return false;
        pattern.bars.push_back(bar);
    }
    pattern.lanes.clear();
    for (const auto& value : *lanes)
    {
        if (!value.isObject())
            return false;
        LaneState lane;
        lane.name = readString(value, "name", "Lane");
        lane.muted = readBool(value, "muted", false);
        lane.solo = readBool(value, "solo", false);
        const auto* beats = get(value, "beats").getArray();
        if (beats == nullptr)
            return false;
        for (const auto& encodedBeat : *beats)
        {
            BeatState beat;
            if (!readBeat(encodedBeat, beat, version, kit))
                return false;
            lane.beats.push_back(std::move(beat));
        }
        pattern.lanes.push_back(std::move(lane));
    }
    return true;
}

bool readPad(const juce::var& encoded, PadState& pad, int version)
{
    if (!encoded.isObject())
        return false;
    pad.name = readString(encoded, "name", pad.name);
    if (const auto* ids = get(encoded, "factorySampleIds").getArray())
        for (int index = 0; index < std::min(2, ids->size()); ++index)
            pad.factorySampleIds[static_cast<std::size_t>(index)] = ids->getReference(index).toString().toStdString();
    auto& primary = pad.customSamples[0];
    primary.sampleRate = readDouble(encoded, "customSampleRate", 0.0);
    primary.name = readString(encoded, "customSampleName");
    primary.sha256 = readString(encoded, "customSampleSha256");
    primary.base64 = readString(encoded, "customSampleBase64");
    pad.customSampleLayered = readBool(encoded, "customSampleLayered", false);
    const auto secondary = get(encoded, "customSampleLayer2");
    if (!secondary.isVoid())
    {
        if (!secondary.isObject()) return false;
        auto& sample = pad.customSamples[1];
        sample.name = readString(secondary, "name");
        sample.sha256 = readString(secondary, "sha256");
        sample.base64 = readString(secondary, "base64");
        sample.sampleRate = readDouble(secondary, "sampleRate", 0.0);
    }
    const int midiNote = readInt(encoded, version == 1 ? "note" : "midiNote", pad.midiNote);
    const int samplerNote = readInt(encoded, "samplerNote", midiNote);
    const int rootNote = readInt(encoded, "rootNote", pad.rootNote);
    if (midiNote < 0 || midiNote > 127 || samplerNote < 0 || samplerNote > 127
        || rootNote < 0 || rootNote > 127)
        return false;
    pad.midiNote = static_cast<std::uint8_t>(midiNote);
    pad.samplerNote = static_cast<std::uint8_t>(samplerNote);
    pad.rootNote = static_cast<std::uint8_t>(rootNote);
    pad.layerMix = readFloat(encoded, "layerMix", pad.layerMix);
    pad.gain = readFloat(encoded, "gain", pad.gain);
    pad.pan = readFloat(encoded, "pan", pad.pan);
    pad.importedPanNormalized = readFloat(encoded, "importedPanNormalized", -1.0f);
    pad.attackSeconds = normalizeEnvelopeDuration(readFloat(encoded, "attackSeconds", pad.attackSeconds));
    pad.decaySeconds = normalizeEnvelopeDuration(readFloat(encoded, "decaySeconds", pad.decaySeconds));
    pad.sustainLevel = readFloat(encoded, "sustainLevel", pad.sustainLevel);
    pad.releaseSeconds = normalizeEnvelopeDuration(readFloat(encoded, "releaseSeconds", pad.releaseSeconds));
    pad.attackNormalized = readFloat(encoded, "attackNormalized", pad.attackNormalized);
    pad.damp = readFloat(encoded, "damp", pad.damp);
    pad.pitchSemitones = readFloat(encoded, "pitchSemitones", pad.pitchSemitones);
    pad.fineCents = readFloat(encoded, "fineCents", pad.fineCents);
    pad.highPass = readFloat(encoded, "highPass", pad.highPass);
    pad.filterEnabled = readBool(encoded, "filterEnabled", pad.filterEnabled);
    pad.cutoff = readFloat(encoded, "cutoff", pad.cutoff);
    pad.resonance = readFloat(encoded, "resonance", pad.resonance);
    if (version == 1)
    {
        const float legacyDrive = readFloat(encoded, "drive", 0.0f);
        pad.driveEnabled = legacyDrive > 0.0f;
        pad.distortionMix = legacyDrive;
    }
    else
    {
        pad.driveEnabled = readBool(encoded, "driveEnabled", pad.driveEnabled);
        pad.driveGainDb = readFloat(encoded, "driveGainDb", pad.driveGainDb);
        pad.distortionMix = readFloat(encoded, "distortionMix", pad.distortionMix);
        pad.independentDistortion = readBool(encoded, "independentDistortion", false);
        pad.distortionDrive = readFloat(encoded, "distortionDrive", 0.5f);
    }
    // Missing in older own-format states: preserve their previous Drive route.
    pad.nativeDriveInsert = readBool(encoded, "nativeDriveInsert", false);
    pad.compression = readFloat(encoded, "compression", pad.compression);
    pad.crush = readFloat(encoded, "crush", pad.crush);
    pad.reverb = readFloat(encoded, "reverb", pad.reverb);
    pad.room = readFloat(encoded, "room", pad.room);
    pad.delay = readFloat(encoded, "delay", pad.delay);
    pad.auxGain = readFloat(encoded, "auxGain", 0.0f);
    pad.oneShot = readBool(encoded, "oneShot", pad.oneShot);
    pad.mono = readBool(encoded, "mono", false);
    pad.muted = readBool(encoded, "muted", pad.muted);
    pad.solo = readBool(encoded, "solo", pad.solo);
    pad.lpfBypass = readBool(encoded, "lpfBypass", false);
    pad.hpfBypass = readBool(encoded, "hpfBypass", false);
    pad.driveBypass = readBool(encoded, "driveBypass", false);
    pad.crushBypass = readBool(encoded, "crushBypass", false);
    return true;
}

bool readRandomizer(const juce::var& encoded, RandomizerSettings& settings)
{
    if (!encoded.isObject())
        return false;
    settings.selectedPads.clear();
    if (const auto* pads = get(encoded, "selectedPads").getArray())
        for (const auto& value : *pads)
        {
            juce::int64 index;
            if (!readIndex(value, 0, padCount - 1, index)) return false;
            settings.selectedPads.push_back(static_cast<std::uint8_t>(index));
        }
    settings.selectedSubdivisions.clear();
    if (const auto* values = get(encoded, "selectedSubdivisions").getArray())
        for (const auto& value : *values)
        {
            juce::int64 index;
            if (!readIndex(value, 1, maximumSubdivision, index)) return false;
            settings.selectedSubdivisions.push_back(static_cast<std::size_t>(index));
        }
    settings.noteSelectionEnabled = readBool(encoded, "noteSelectionEnabled", settings.noteSelectionEnabled);
    settings.slicingEnabled = readBool(encoded, "slicingEnabled", settings.slicingEnabled);
    settings.triggeringEnabled = readBool(encoded, "triggeringEnabled", settings.triggeringEnabled);
    settings.velocityEnabled = readBool(encoded, "velocityEnabled", settings.velocityEnabled);
    settings.fillEmptyOnly = readBool(encoded, "fillEmptyOnly", settings.fillEmptyOnly);
    settings.triggerChance = readFloat(encoded, "triggerChance", settings.triggerChance);
    settings.spacing = readFloat(encoded, "spacing", settings.spacing);
    settings.minimumVelocity = readFloat(encoded, "minimumVelocity", settings.minimumVelocity);
    settings.maximumVelocity = readFloat(encoded, "maximumVelocity", settings.maximumVelocity);
    return settings.isValid();
}

bool validateAndNormalizeEmbedded(KitState& kit, int version);
void readMaster(const juce::var& encoded, MasterState& master, int version);

bool projectFromVar(const juce::var& root, ProjectState& state)
{
    const int version = readInt(root, "schemaVersion", 0);
    if (!root.isObject() || version < oldestSupportedStateVersion || version > stateVersion)
        return false;
    ProjectState candidate = ProjectState::makeDefault();
    candidate.schemaVersion = stateVersion;
    candidate.activePattern = static_cast<std::size_t>(static_cast<juce::int64>(get(root, "activePattern")));
    const auto global = get(root, "global");
    if (global.hasProperty("midiChannel"))
    {
        juce::int64 channel;
        if (!readIndex(get(global, "midiChannel"), 0, 16, channel)) return false;
        candidate.global.midiChannel = static_cast<int>(channel);
    }
    candidate.global.swingPercent = readDouble(global, "swingPercent", 0.0);
    const int swingReference = readInt(global, "swingReference",
        static_cast<int>(candidate.global.swingReference));
    if (swingReference < 0 || swingReference > 2)
        return false;
    candidate.global.swingReference = static_cast<SwingReference>(swingReference);
    candidate.global.beatsPerMinute = readDouble(global, "beatsPerMinute", 120.0);
    candidate.global.defaultVelocity = readFloat(global, "defaultVelocity", candidate.global.defaultVelocity);
    candidate.global.sequencerEnabled = readBool(global, "sequencerEnabled", true);
    candidate.global.samplerEnabled = readBool(global, "samplerEnabled", true);
    candidate.global.auxEnabled = readBool(global, "auxEnabled", true);
    candidate.global.masterEnabled = readBool(global, "masterEnabled", true);
    candidate.global.auditionDuringPlayback = readBool(global, "auditionDuringPlayback", true);
    candidate.global.kitLocked = readBool(global, "kitLocked", false);
    candidate.global.multiOutput = readBool(global, "multiOutput", false);
    candidate.global.quantization.reset();
    if (global.hasProperty("quantization"))
    {
        const auto value = get(global, "quantization");
        if (!value.isString()) return false;
        for (const auto choice : { PatternQuantization::whole, PatternQuantization::half,
                                  PatternQuantization::quarter, PatternQuantization::eighth,
                                  PatternQuantization::sixteenth, PatternQuantization::thirtySecond })
            if (value.toString() == quantizationName(choice))
                candidate.global.quantization = choice;
        if (!candidate.global.quantization) return false;
    }

    readMaster(get(root, "master"), candidate.master, version);
    if (!readRandomizer(get(root, "randomizer"), candidate.randomizer))
        return false;

    const auto ui = get(root, "ui");
    candidate.ui.selectedPad = static_cast<std::size_t>(static_cast<juce::int64>(get(ui, "selectedPad")));
    candidate.ui.selectedLane = static_cast<std::size_t>(static_cast<juce::int64>(get(ui, "selectedLane")));
    candidate.ui.selectedBar = static_cast<std::size_t>(static_cast<juce::int64>(get(ui, "selectedBar")));
    candidate.ui.patternMode = readBool(ui, "patternMode", false);
    candidate.ui.randomizerVisible = readBool(ui, "randomizerVisible", false);
    candidate.ui.darkMode = readBool(ui, "darkMode", false);
    candidate.ui.midiNoteNames = readBool(ui, "midiNoteNames", true);
    // Missing keys belong to older native saves, whose defaults were sharps/C3.
    candidate.ui.midiFlats = readBool(ui, "midiFlats", false);
    candidate.ui.middleCOctave = static_cast<int>(ui.getProperty("middleCOctave", 3));
    candidate.ui.presetFile = readString(ui, "presetFile");
    candidate.ui.kitFile = readString(ui, "kitFile");
    candidate.ui.randomizerFile = readString(ui, "randomizerFile");

    const auto* pads = get(root, "pads").getArray();
    if (pads == nullptr || pads->size() != static_cast<int>(padCount))
        return false;
    for (std::size_t index = 0; index < padCount; ++index)
        if (!readPad(pads->getReference(static_cast<int>(index)), candidate.kit.pads[index], version))
            return false;
    if (!validateAndNormalizeEmbedded(candidate.kit, version))
        return false;

    const auto* patterns = get(root, "patterns").getArray();
    if (patterns == nullptr || patterns->isEmpty())
        return false;
    candidate.patterns.clear();
    for (const auto& encoded : *patterns)
    {
        PatternState pattern;
        if (!readPattern(encoded, pattern, version, candidate.kit))
            return false;
        candidate.patterns.push_back(std::move(pattern));
    }
    if (!candidate.normalizePatternTriggerNotes() || !candidate.isValid())
        return false;
    state = std::move(candidate);
    return true;
}

float legacyNumber(const juce::var& value, float fallback)
{
    if (value.isDouble() || value.isInt() || value.isInt64())
        return static_cast<float>(value);
    const auto text = value.toString().trim();
    return text.isEmpty() ? fallback : text.getFloatValue();
}

float legacyEnvelopeValue(const juce::var& value, float fallback)
{
    // Original ADSR fields parse numeric text before bounding to 0..1:
    // "15%" restores as 1.00 rather than a unit percentage.
    const float number = legacyNumber(value, fallback);
    return std::isfinite(number) ? std::clamp(number, 0.0f, 1.0f) : number;
}

float percentOrUnit(const juce::var& value, float fallback)
{
    const auto text = value.toString();
    const float number = legacyNumber(value, fallback);
    return std::clamp(text.containsChar('%') ? number / 100.0f : number, 0.0f, 1.0f);
}

float legacyLinearGain(const juce::var& value, float fallback)
{
    if (value.isVoid())
        return fallback;
    const auto text = value.toString().trim();
    const float number = legacyNumber(value, fallback);
    // Preserve float multiplication rounding used by the reference dB parser.
    const float gain = text.containsIgnoreCase("dB") ? std::pow(10.0f, number * 0.05f)
                                                     : number;
    return std::clamp(gain, 0.0f, 4.0f);
}

float legacyPadGain(const juce::var& value, float fallback)
{
    if (value.isVoid())
        return fallback;

    // Original pad Volume restores through its skewed parameter range, even
    // when the preset supplies dB. Preserve that float roundtrip: its rounding
    // is audible downstream of high-gain auxiliary distortion.
    const auto text = value.toString().trim();
    // The pad dB parser multiplies in float precision. Division by 20 can
    // choose the adjacent normalized value, amplified by master quantization.
    const float gain = text.containsIgnoreCase("dB")
        ? std::clamp(std::pow(10.0f, legacyNumber(value, fallback) * 0.05f), 0.0f, 4.0f)
        : legacyLinearGain(value, fallback);
    return bsl::padGainFromNormalized(bsl::padGainToNormalized(gain));
}

float legacyCutoff(const juce::var& value, float fallback)
{
    if (value.isVoid())
        return fallback;

    const auto text = value.toString().trim();
    const float number = legacyNumber(value, fallback);
    if (text.containsChar('%'))
        return std::clamp(number / 100.0f, 0.0f, 1.0f);

    const bool hasFrequencyUnit = text.containsIgnoreCase("Hz");
    if (!hasFrequencyUnit && number >= 0.0f && number <= 1.0f)
        return number;

    float frequency = number;
    if (text.containsIgnoreCase("kHz"))
        frequency *= 1000.0f;
    return bsl::normalizedFilterCutoff(frequency);
}

float legacyResonance(const juce::var& value, float fallback)
{
    if (value.isVoid())
        return fallback;
    if (value.toString().containsChar('%'))
        return percentOrUnit(value, fallback);
    return std::clamp((legacyNumber(value, 0.1f + 2.4f * fallback) - 0.1f) / 2.4f,
                      0.0f, 1.0f);
}

int legacyMidiNote(const juce::var& value, int fallback)
{
    if (value.isInt() || value.isInt64() || value.isDouble())
        return std::clamp(checkedInt(value, fallback), 0, 127);

    auto text = value.toString().trim();
    if (text.isEmpty())
        return fallback;
    if (text.containsOnly("+-0123456789"))
        return std::clamp(checkedInt(text, fallback), 0, 127);

    const auto letter = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
    int semitone = 0;
    switch (letter)
    {
        case 'C': semitone = 0; break;
        case 'D': semitone = 2; break;
        case 'E': semitone = 4; break;
        case 'F': semitone = 5; break;
        case 'G': semitone = 7; break;
        case 'A': semitone = 9; break;
        case 'B': semitone = 11; break;
        default: return fallback;
    }

    int octaveStart = 1;
    if (text.length() > 1 && (text[1] == '#' || text[1] == 'b' || text[1] == 'B'))
    {
        semitone += text[1] == '#' ? 1 : -1;
        octaveStart = 2;
    }
    const auto octaveText = text.substring(octaveStart).trim();
    if (octaveText.isEmpty() || !octaveText.containsOnly("+-0123456789"))
        return fallback;
    const int octave = checkedInt(octaveText, -1000);
    if (octave < -1 || octave > 9) return fallback;
    const int note = (octave + 1) * 12 + semitone;
    return note >= 0 && note <= 127 ? note : fallback;
}

bool legacyEnabled(const juce::var& value, bool fallback)
{
    if (value.isBool())
        return static_cast<bool>(value);
    if (value.isInt() || value.isInt64() || value.isDouble())
        return std::abs(static_cast<double>(value)) > std::numeric_limits<double>::epsilon();
    const auto text = value.toString().trim();
    if (text.equalsIgnoreCase("On") || text.equalsIgnoreCase("true") || text == "1")
        return true;
    if (text.equalsIgnoreCase("Off") || text.equalsIgnoreCase("false") || text == "0")
        return false;
    return fallback;
}

float legacyControlAmount(const juce::var& parent, const char* name, float fallback)
{
    const auto value = get(parent, name);
    if (!value.isObject())
        return percentOrUnit(value, fallback);
    for (const auto* property : { "Amount", "Mix", "Gain", "Value" })
    {
        const auto nested = get(value, property);
        if (!nested.isVoid())
            return percentOrUnit(nested, fallback);
    }
    return fallback;
}

float legacyHighPass(const juce::var& params, float fallback)
{
    auto value = get(params, "Hipass");
    if (value.isObject())
    {
        for (const auto* property : { "Cutoff", "Amount", "Value" })
        {
            const auto nested = get(value, property);
            if (!nested.isVoid())
            {
                value = nested;
                break;
            }
        }
    }
    if (value.isVoid())
        return fallback;
    const auto text = value.toString().trim();
    const float number = legacyNumber(value, fallback);
    if (text.containsChar('%'))
        return std::clamp(number / 100.0f, 0.0f, 1.0f);
    if (!text.containsIgnoreCase("Hz") && number >= 0.0f && number <= 1.0f)
        return number;
    const float frequency = text.containsIgnoreCase("kHz") ? number * 1000.0f : number;
    return bsl::normalizedPadHighPassCutoff(frequency);
}

bool decodeCanonicalBase64(const std::string&, juce::MemoryBlock&);

bool readLegacyPad(const juce::var& sourcePad, PadState& pad)
{
    pad.name = readString(sourcePad, "name", pad.name);
    const auto* layers = get(sourcePad, "Layers").getArray();
    if (layers != nullptr && layers->size() > 2)
        return false;
    if (layers != nullptr)
        for (int layer = 0; layer < std::min(2, layers->size()); ++layer)
            pad.factorySampleIds[static_cast<std::size_t>(layer)] =
                readString(get(get(layers->getReference(layer), "Sample"), "Binary"), "name");

    bool hasEmbedded = false;
    if (layers != nullptr)
        for (int layer = 0; layer < layers->size(); ++layer)
        {
            const auto embedded = get(get(layers->getReference(layer), "Sample"), "FileBuffer");
            if (embedded.isVoid()) continue;
            auto& sample = pad.customSamples[static_cast<std::size_t>(layer)];
            sample.name = readString(embedded, "name");
            sample.base64 = readString(embedded, "data");
            sample.sampleRate = readDouble(embedded, "sampleRate", 0.0);
            if (!std::isfinite(sample.sampleRate) || sample.sampleRate <= 0.0)
                return false;
            juce::MemoryBlock bytes;
            if (!decodeCanonicalBase64(sample.base64.value(), bytes)) return false;
            sample.sha256 = juce::SHA256(bytes).toHexString().toStdString();
            hasEmbedded = true;
        }
    pad.customSampleLayered = hasEmbedded && layers != nullptr && layers->size() > 1;

    const auto params = get(sourcePad, "Params");
    pad.layerMix = percentOrUnit(get(params, "LayerMix"), pad.layerMix);
    pad.oneShot = legacyEnabled(get(params, "OneShot"), pad.oneShot);
    pad.mono = legacyEnabled(get(params, "Mono"), false);
    // Original preset restore snaps normalized pan to a float 0.01 interval.
    // Keep the multiplication: 91 * 0.01f differs from the parsed float 0.91f.
    const float pan = readFloat(params, "Pan", 0.5f);
    const float snappedPan = std::clamp(std::floor(pan / 0.01f + 0.5f) * 0.01f, 0.0f, 1.0f);
    pad.pan = snappedPan * 2.0f - 1.0f;
    pad.importedPanNormalized = snappedPan;
    // The original Length parameter snaps to its float 0.01 interval on restore.
    // Preserve the multiply after rounding: 86 * 0.01f differs from 0.86f.
    const float length = percentOrUnit(get(params, "Length"), 0.0f);
    pad.damp = std::clamp(std::floor(length / 0.01f + 0.5f) * 0.01f, 0.0f, 1.0f);
    pad.attackNormalized = legacyEnvelopeValue(get(get(params, "ADSR"), "Attack"), 0.0f);
    pad.attackSeconds = pad.attackNormalized;
    pad.decaySeconds = legacyEnvelopeValue(get(get(params, "ADSR"), "Decay"), 1.0f);
    pad.sustainLevel = legacyEnvelopeValue(get(get(params, "ADSR"), "Sustain"), 1.0f);
    pad.releaseSeconds = legacyEnvelopeValue(get(get(params, "ADSR"), "Release"), 0.03f);
    pad.gain = legacyPadGain(get(params, "Volume"), pad.gain);
    const auto pitch = get(params, "Pitch");
    // Original 1.6.2 retains Params.Note on reload without changing sampler
    // or sequencer routing. Keep the older top-level identity separate from it;
    // explicit output pitches are applied later from Sampler.Mapping.
    pad.midiNote = static_cast<std::uint8_t>(legacyMidiNote(get(sourcePad, "Note"), pad.midiNote));
    pad.rootNote = static_cast<std::uint8_t>(legacyMidiNote(get(pitch, "Root"), pad.rootNote));
    pad.pitchSemitones = legacyNumber(get(pitch, "Tune"), 0.0f);
    pad.fineCents = legacyNumber(get(pitch, "Fine"), 0.0f);
    pad.highPass = legacyHighPass(params, 0.0f);
    pad.hpfBypass = !legacyEnabled(get(get(params, "Enable"), "HipassEnable"), true);
    const auto filter = get(params, "Filter");
    pad.filterEnabled = legacyEnabled(get(filter, "Enable"), true);
    pad.cutoff = legacyCutoff(get(filter, "Cutoff"), pad.cutoff);
    pad.resonance = legacyResonance(get(filter, "Reso"), pad.resonance);
    const auto drive = get(params, "Drive");
    const auto driveEnable = get(get(params, "Enable"), "DriveEnable");
    // Native factory loading ignores the obsolete Drive.Enable and defaults to On.
    pad.driveEnabled = legacyEnabled(driveEnable, true);
    pad.driveGainDb = std::clamp(legacyNumber(get(drive, "Gain"), 0.0f), 0.0f, 24.0f);
    pad.nativeDriveInsert = true;
    pad.compression = percentOrUnit(get(params, "Compressor"), 0.0f);
    pad.crush = percentOrUnit(get(params, "BitCrush"), 0.0f);
    const auto aux = get(params, "Aux");
    pad.room = percentOrUnit(get(aux, "Aux1"), 0.0f);
    pad.reverb = percentOrUnit(get(aux, "Aux2"), 0.0f);
    pad.auxGain = percentOrUnit(get(aux, "Aux4"), 0.0f);
    pad.delay = 0.0f;
    const auto distortionSend = get(aux, "Aux3");
    pad.independentDistortion = true;
    pad.distortionMix = percentOrUnit(distortionSend, 0.0f);
    return true;
}

void readLegacyAuxiliaryConfiguration(const juce::var& params, KitState& kit, MasterState& master)
{
    master.reverbReturn = legacyControlAmount(params, "Reverb", 1.0f);
    master.roomReturn = legacyControlAmount(params, "Room", 1.0f);
    const float distortionDrive = legacyControlAmount(params, "DistDrive", 0.5f);
    for (auto& pad : kit.pads)
    {
        pad.distortionDrive = distortionDrive;
    }
}

void readLegacyMaster(const juce::var& params, MasterState& master)
{
    const auto masterParams = get(params, "Master");
    master.compression = percentOrUnit(get(params, "MasterComp"), 0.0f);
    master.crush = percentOrUnit(get(params, "MasterCrush"), 0.0f);
    // The native parameter named Delay is the Aux3 distortion return.
    master.distortionReturn = legacyControlAmount(params, "Delay", 0.0f);
    master.delay = 0.0f;
    // These legacy values configure the pad auxiliaries, not master inserts.
    master.distortion = master.reverb = master.room = 0.0f;
    if (masterParams.isObject())
    {
        const auto masterVolume = get(masterParams, "Volume");
        master.gain = legacyLinearGain(masterVolume.isVoid() ? get(masterParams, "Gain")
                                                             : masterVolume,
                                       master.gain);
    }
    else
    {
        master.gain = legacyLinearGain(masterParams, master.gain);
    }
    const auto filter = get(params, "Filter");
    master.filterEnabled = legacyEnabled(get(filter, "Enable"), true);
    master.cutoff = legacyCutoff(get(filter, "Cutoff"), master.cutoff);
    master.resonance = legacyResonance(get(filter, "Reso"), master.resonance);
}

juce::var parseJson(const juce::String& json)
{
    if (json.getNumBytesAsUTF8() > maximumJsonBytes) return {};
    return juce::JSON::parse(json);
}

bool decodeCanonicalBase64(const std::string& encoded, juce::MemoryBlock& decoded)
{
    if (encoded.empty() || encoded.size() > ((maximumEmbeddedSampleBytes + 2u) / 3u) * 4u)
        return false;
    juce::MemoryOutputStream output(decoded, false);
    if (!juce::Base64::convertFromBase64(output, juce::String(encoded)))
        return false;
    output.flush();
    return juce::Base64::toBase64(decoded.getData(), decoded.getSize()).toStdString() == encoded;
}

bool decodeLegacyJuceBase64(const std::string& encoded, std::size_t remainingBytes,
                            juce::MemoryBlock& decoded)
{
    const auto separator = encoded.find('.');
    if (separator == std::string::npos || separator == 0)
        return false;
    if (separator > 1 && encoded.front() == '0')
        return false;

    std::size_t declaredBytes = 0;
    for (std::size_t index = 0; index < separator; ++index)
    {
        const auto character = static_cast<unsigned char>(encoded[index]);
        if (!std::isdigit(character))
            return false;
        const auto digit = static_cast<std::size_t>(character - static_cast<unsigned char>('0'));
        if (declaredBytes > remainingBytes / 10u
            || (declaredBytes == remainingBytes / 10u && digit > remainingBytes % 10u))
            return false;
        declaredBytes = declaredBytes * 10u + digit;
        if (declaredBytes > remainingBytes)
            return false;
    }

    if (declaredBytes > (std::numeric_limits<std::size_t>::max() - 5u) / 8u)
        return false;
    const std::size_t expectedCharacters = (declaredBytes * 8u + 5u) / 6u;
    if (encoded.size() - separator - 1u != expectedCharacters)
        return false;
    constexpr std::string_view alphabet =
        ".ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+";
    if (!std::all_of(encoded.begin() + static_cast<std::ptrdiff_t>(separator + 1u),
                     encoded.end(), [&](char character) {
                         return alphabet.find(character) != std::string_view::npos;
                     }))
        return false;

    if (!decoded.fromBase64Encoding(juce::String(encoded))
        || decoded.getSize() != declaredBytes
        || decoded.toBase64Encoding().toStdString() != encoded)
        return false;
    return true;
}

bool validateAndNormalizeEmbedded(KitState& kit, int version)
{
    std::size_t totalBytes = 0;
    for (auto& pad : kit.pads)
    {
        if (!pad.customSampleLayered && !pad.customSamples[1].empty())
            return false;
        for (auto& sample : pad.customSamples)
        {
            if (sample.empty()) continue;
            if (sample.name.empty() || sample.sha256.empty() || sample.base64.empty())
                return false;

            juce::MemoryBlock decoded;
            if (!decodeCanonicalBase64(sample.base64.value(), decoded))
            {
                if (version != 1
                    || !decodeLegacyJuceBase64(sample.base64.value(),
                                               maximumEmbeddedSampleBytes - totalBytes, decoded))
                    return false;
                sample.base64 = juce::Base64::toBase64(decoded.getData(), decoded.getSize())
                                    .toStdString();
            }
            if (!fitsEmbeddedSampleBudget(totalBytes, decoded.getSize()))
                return false;
            totalBytes += decoded.getSize();
            if (juce::SHA256(decoded).toHexString().toStdString() != sample.sha256)
                return false;
        }
    }
    return true;
}

bool validateContent(const ProjectState& state)
{
    if (!state.isValid())
        return false;
    auto kit = state.kit;
    return validateAndNormalizeEmbedded(kit, stateVersion);
}

void readMaster(const juce::var& encoded, MasterState& master, int version)
{
    master.filterEnabled = readBool(encoded, "filterEnabled", master.filterEnabled);
    master.cutoff = readFloat(encoded, "cutoff", master.cutoff);
    master.resonance = readFloat(encoded, "resonance", master.resonance);
    master.delay = readFloat(encoded, "delay", master.delay);
    // Older own-format states used an unconditional distortion return.
    master.distortionReturn = readFloat(encoded, "distortionReturn", 1.0f);
    master.roomReturn = readFloat(encoded, "roomReturn", 1.0f);
    master.reverbReturn = readFloat(encoded, "reverbReturn", 1.0f);
    master.distortion = readFloat(encoded, "distortion", master.distortion);
    master.reverb = readFloat(encoded, "reverb", master.reverb);
    master.room = readFloat(encoded, "room", master.room);
    master.crush = readFloat(encoded, "crush", master.crush);
    master.compression = readFloat(encoded, "compression", master.compression);
    master.gain = readFloat(encoded, "gain", master.gain);
    if (version == 1)
        master.filterEnabled = true;
}

void writeMaster(juce::var& encoded, const MasterState& master)
{
    set(encoded, "filterEnabled", master.filterEnabled);
    set(encoded, "cutoff", master.cutoff);
    set(encoded, "resonance", master.resonance);
    set(encoded, "delay", master.delay);
    set(encoded, "distortionReturn", master.distortionReturn);
    set(encoded, "roomReturn", master.roomReturn);
    set(encoded, "reverbReturn", master.reverbReturn);
    set(encoded, "distortion", master.distortion);
    set(encoded, "reverb", master.reverb);
    set(encoded, "room", master.room);
    set(encoded, "crush", master.crush);
    set(encoded, "compression", master.compression);
    set(encoded, "gain", master.gain);
}

} // namespace

bool canReplaceEmbeddedSample(const KitState& kit, std::size_t replacementPad,
                              std::size_t incomingBytes) noexcept
{
    if (replacementPad >= kit.pads.size()) return false;
    std::size_t retained = 0;
    for (std::size_t pad = 0; pad < kit.pads.size(); ++pad)
    {
        if (pad == replacementPad) continue;
        for (const auto& sample : kit.pads[pad].customSamples)
        {
            const auto& encoded = sample.base64.value();
            if (encoded.empty()) continue;
            // Active states use canonical Base64; full decoding and SHA validation
            // remain the codec's responsibility. Count bytes without another copy.
            if (encoded.size() % 4 != 0
                || encoded.size() > ((maximumEmbeddedSampleBytes + 2u) / 3u) * 4u)
                return false;
            const auto padding = static_cast<std::size_t>(encoded.back() == '=')
                               + static_cast<std::size_t>(encoded[encoded.size() - 2] == '=');
            const auto bytes = encoded.size() / 4u * 3u - padding;
            if (!fitsEmbeddedSampleBudget(retained, bytes)) return false;
            retained += bytes;
        }
    }
    return fitsEmbeddedSampleBudget(retained, incomingBytes);
}

juce::MemoryBlock encode(const ProjectState& state)
{
    if (!validateContent(state))
        return {};
    const auto json = encodePresetJson(state);
    if (json.isEmpty()) return {};
    juce::MemoryOutputStream output;
    output.write("BSLX", 4);
    output.writeInt(stateVersion);
    {
        juce::GZIPCompressorOutputStream gzip(&output, 9, false);
        gzip.write(json.toRawUTF8(), static_cast<std::size_t>(json.getNumBytesAsUTF8()));
    }
    return output.getMemoryBlock();
}

juce::String encodePresetJson(const ProjectState& state)
{
    if (!validateContent(state)) return {};
    auto json = juce::JSON::toString(projectToVar(state), true);
    return json.getNumBytesAsUTF8() <= maximumJsonBytes ? json : juce::String {};
}

bool decodePresetJson(const juce::String& json, ProjectState& destination)
{
    if (json.isEmpty())
        return false;
    auto candidate = destination;
    if (!projectFromVar(parseJson(json), candidate))
        return false;
    destination = std::move(candidate);
    return true;
}

juce::String encodeKitJson(const KitState& kit, const MasterState& master)
{
    auto validation = ProjectState::makeDefault();
    validation.kit = kit;
    validation.master = master;
    if (!validateContent(validation))
        return {};
    auto root = object();
    set(root, "schemaVersion", stateVersion);
    juce::Array<juce::var> pads;
    for (const auto& pad : kit.pads)
        pads.add(padToVar(pad));
    set(root, "pads", pads);
    auto encodedMaster = object();
    writeMaster(encodedMaster, master);
    set(root, "master", encodedMaster);
    return juce::JSON::toString(root, true);
}

bool decodeKitJson(const juce::String& json, KitState& kit, MasterState& master)
{
    const auto root = parseJson(json);
    const auto* pads = get(root, "pads").getArray();
    const int version = readInt(root, "schemaVersion", 0);
    if (!root.isObject() || version < oldestSupportedStateVersion || version > stateVersion
        || pads == nullptr || pads->size() != static_cast<int>(padCount))
        return false;
    auto candidateKit = ProjectState::makeDefault().kit;
    for (std::size_t index = 0; index < padCount; ++index)
        if (!readPad(pads->getReference(static_cast<int>(index)), candidateKit.pads[index], version))
            return false;
    if (!validateAndNormalizeEmbedded(candidateKit, version))
        return false;
    auto candidateMaster = MasterState {};
    readMaster(get(root, "master"), candidateMaster, version);
    auto validation = ProjectState::makeDefault();
    validation.kit = candidateKit;
    validation.master = candidateMaster;
    if (!validateContent(validation))
        return false;
    kit = std::move(candidateKit);
    master = candidateMaster;
    return true;
}

juce::String encodeRandomizerJson(const RandomizerSettings& settings)
{
    if (!settings.isValid())
        return {};
    auto root = object();
    set(root, "schemaVersion", stateVersion);
    set(root, "randomizer", randomizerToVar(settings));
    return juce::JSON::toString(root, true);
}

bool decodeRandomizerJson(const juce::String& json, RandomizerSettings& destination)
{
    const auto root = parseJson(json);
    const int version = readInt(root, "schemaVersion", 0);
    if (!root.isObject() || version < oldestSupportedStateVersion || version > stateVersion)
        return false;
    auto candidate = destination;
    if (!readRandomizer(get(root, "randomizer"), candidate))
        return false;
    destination = std::move(candidate);
    return true;
}

bool decode(const void* data, std::size_t size, ProjectState& destination)
{
    if (data == nullptr || size < 12 || size > maximumSerializedBytes)
        return false;
    juce::MemoryInputStream input(data, size, false);
    char magic[4] {};
    if (input.read(magic, 4) != 4 || std::memcmp(magic, "BSLX", 4) != 0)
        return false;
    const int envelopeVersion = input.readInt();
    if (envelopeVersion < oldestSupportedStateVersion || envelopeVersion > stateVersion)
        return false;
    juce::GZIPDecompressorInputStream gzip(&input, false);
    juce::MemoryOutputStream expanded;
    std::array<char, 65536> chunk;
    for (;;)
    {
        const int count = gzip.read(chunk.data(), static_cast<int>(chunk.size()));
        if (count <= 0) break;
        if (static_cast<std::size_t>(count) > maximumJsonBytes - expanded.getDataSize())
            return false;
        expanded.write(chunk.data(), static_cast<std::size_t>(count));
    }
    const auto json = juce::String::fromUTF8(static_cast<const char*>(expanded.getData()),
                                          static_cast<int>(expanded.getDataSize()));
    if (json.isEmpty())
        return false;
    const auto parsed = parseJson(json);
    if (readInt(parsed, "schemaVersion", 0) != envelopeVersion)
        return false;
    auto candidate = destination;
    return projectFromVar(parsed, candidate) ? (destination = std::move(candidate), true) : false;
}

bool importLegacyRandomizerJson(const juce::String& json, RandomizerSettings& destination)
{
    const auto root = parseJson(json);
    const auto source = get(root, "Randomize");
    if (!source.isObject())
        return false;
    RandomizerSettings candidate;
    candidate.noteSelectionEnabled = readBool(source, "noteNumbers", true);
    candidate.triggeringEnabled = readBool(source, "noteOnOff", true);
    candidate.fillEmptyOnly = readBool(source, "onlyFillEmpty", false);
    candidate.slicingEnabled = readBool(source, "slice", true);
    candidate.velocityEnabled = readBool(source, "velocity", true);
    candidate.spacing = readFloat(source, "spacing", 0.5f);
    candidate.triggerChance = readFloat(source, "triggerChance", 0.5f);
    if (const auto* values = get(source, "possibleNotes").getArray())
        for (const auto& value : *values)
        {
            juce::int64 index;
            if (!readIndex(get(value, "value"), 0, padCount - 1, index)) return false;
            candidate.selectedPads.push_back(static_cast<std::uint8_t>(index));
        }
    if (const auto* values = get(source, "possibleSlices").getArray())
        for (const auto& value : *values)
        {
            juce::int64 index;
            if (!readIndex(get(value, "value"), 1, maximumSubdivision, index)) return false;
            candidate.selectedSubdivisions.push_back(static_cast<std::size_t>(index));
        }
    const auto range = get(source, "velocityRange");
    candidate.minimumVelocity = readFloat(range, "start", 0.4f);
    candidate.maximumVelocity = readFloat(range, "end", 1.0f);
    if (!candidate.isValid())
        return false;
    destination = std::move(candidate);
    return true;
}

bool importLegacyPresetJson(const juce::String& json, ProjectState& destination)
{
    const auto root = parseJson(json);
    if (!root.isObject())
        return false;
    ProjectState candidate = ProjectState::makeDefault();
    if (root.hasProperty("Channel"))
    {
        juce::int64 channel;
        if (!readIndex(get(root, "Channel"), 0, 16, channel)) return false;
        candidate.global.midiChannel = static_cast<int>(channel);
    }
    const auto nestedRandomizer = get(get(root, "Seq"), "Randomize");
    if (root.hasProperty("Randomize"))
    {
        if (!importLegacyRandomizerJson(json, candidate.randomizer)) return false;
    }
    else if (!nestedRandomizer.isVoid()
             && !importLegacyRandomizerJson(juce::JSON::toString(nestedRandomizer), candidate.randomizer))
        return false;
    const auto sequencer = get(get(root, "Seq"), "Seq");
    const auto live = get(get(sequencer, "Slots"), "Live");
    if (live.hasProperty("quantize"))
    {
        const auto value = get(live, "quantize");
        if (!value.isDouble() && !value.isInt() && !value.isInt64()) return false;
        const std::array<std::pair<double, PatternQuantization>, 6> choices {{
            {4.0, PatternQuantization::whole}, {2.0, PatternQuantization::half},
            {1.0, PatternQuantization::quarter}, {0.5, PatternQuantization::eighth},
            {0.25, PatternQuantization::sixteenth}, {0.125, PatternQuantization::thirtySecond}
        }};
        const auto found = std::find_if(choices.begin(), choices.end(), [&value](const auto& choice) {
            return static_cast<double>(value) == choice.first;
        });
        if (found == choices.end()) return false;
        candidate.global.quantization = found->second;
    }
    const auto transport = get(sequencer, "Transport");
    const auto legacySwing = get(get(root, "Params"), "Swing");
    candidate.global.swingPercent = legacyNumber(legacySwing.isVoid()
        ? get(get(transport, "Swing"), "Value") : legacySwing, 0.0f);
    const auto swingReference = get(get(transport, "SwingRef"), "Value");
    if (!swingReference.isVoid())
    {
        const auto value = swingReference.toString();
        if (value == "1/8") candidate.global.swingReference = SwingReference::eighth;
        else if (value == "1/4") candidate.global.swingReference = SwingReference::quarter;
        else if (value == "1/2") candidate.global.swingReference = SwingReference::half;
        else return false;
    }
    candidate.global.beatsPerMinute = legacyNumber(get(get(transport, "BPM"), "value"), 120.0f);

    const auto sequenceRoot = get(get(root, "Seq"), "Patterns");
    const auto* patterns = get(sequenceRoot, "Patterns").getArray();
    if (patterns == nullptr || patterns->isEmpty())
        return false;
    candidate.patterns.clear();
    for (int patternIndex = 0; patternIndex < patterns->size(); ++patternIndex)
    {
        const auto& sourcePattern = patterns->getReference(patternIndex);
        PatternState pattern;
        pattern.name = readString(sourcePattern, "name", "Pattern " + std::to_string(patternIndex + 1));
        pattern.triggerNote = static_cast<std::uint8_t>(std::min(127, 60 + patternIndex));
        const auto events = get(sourcePattern, "Events");
        const auto* bars = get(get(events, "LoopTime"), "Bars").getArray();
        const auto* lanes = get(events, "Sequences").getArray();
        if (bars == nullptr || bars->isEmpty() || lanes == nullptr || lanes->isEmpty())
            return false;
        for (const auto& sourceBar : *bars)
        {
            const int numerator = readInt(sourceBar, "num", 4);
            const int denominator = readInt(sourceBar, "denum", 4);
            if (numerator == std::numeric_limits<int>::min()
                || denominator == std::numeric_limits<int>::min())
                return false;
            pattern.bars.push_back(BarState::make(numerator, denominator));
        }
        std::size_t loopBeatCount = 0;
        for (const auto& bar : pattern.bars)
            loopBeatCount += static_cast<std::size_t>(bar.numerator);
        for (const auto& sourceLane : *lanes)
        {
            LaneState lane;
            lane.name = readString(sourceLane, "name", "Lane");
            lane.muted = readBool(sourceLane, "mute", false);
            lane.solo = readBool(sourceLane, "solo", false);
            const auto* beats = get(sourceLane, "Sequences").getArray();
            if (beats == nullptr || static_cast<std::size_t>(beats->size()) < loopBeatCount)
                return false;
            // Legacy files retain records after a shortened loop. Bars define
            // the active pattern extent; surplus records must not extend it.
            for (std::size_t beatIndex = 0; beatIndex < loopBeatCount; ++beatIndex)
            {
                const auto& sourceBeat = beats->getReference(static_cast<int>(beatIndex));
                const auto* steps = get(sourceBeat, "Steps").getArray();
                if (steps == nullptr || steps->isEmpty()
                    || steps->size() > static_cast<int>(maximumSubdivision))
                    return false;
                BeatState beat;
                for (const auto& step : *steps)
                {
                    const auto event = get(step, "Event");
                    SliceState slice;
                    const int note = readInt(event, "noteNum", 36);
                    if (note == std::numeric_limits<int>::min()) return false;
                    slice.padIndex = static_cast<std::uint8_t>(std::clamp(note, 0, 127));
                    slice.velocity = readFloat(event, "velocity", 0.8f);
                    slice.enabled = readBool(step, "enabled", false);
                    slice.velocityAssigned = true;
                    const auto time = get(step, "Time");
                    if (!get(time, "start").isVoid())
                    {
                        // Legacy starts are already fractions of the beat, including
                        // half- and eighth-note beats. Preserve their saved rounding.
                        const double fraction = readDouble(time, "start", 0.0);
                        const double nominal = static_cast<double>(beat.slices.size()) / steps->size();
                        if (std::isfinite(fraction) && fraction >= 0.0 && fraction < 1.0
                            && std::abs(fraction - nominal) <= 1.0e-12)
                            slice.importedStartFraction = fraction;
                    }
                    beat.slices.push_back(slice);
                }
                lane.beats.push_back(std::move(beat));
            }
            pattern.lanes.push_back(std::move(lane));
        }
        candidate.patterns.push_back(std::move(pattern));
    }

    const auto sampler = get(root, "Sampler");
    const auto liveEnable = get(sampler, "LiveEnable");
    candidate.global.samplerEnabled = readBool(liveEnable, "sampler", true);
    candidate.global.auxEnabled = readBool(liveEnable, "aux", true);
    candidate.global.masterEnabled = readBool(liveEnable, "master", true);
    if (const auto* pads = get(get(sampler, "Pads"), "Pads").getArray())
    {
        for (int index = 0; index < std::min(static_cast<int>(padCount), pads->size()); ++index)
        {
            const auto& sourcePad = pads->getReference(index);
            auto& pad = candidate.kit.pads[static_cast<std::size_t>(index)];
            if (!readLegacyPad(sourcePad, pad)) return false;
        }
    }
    readLegacyMaster(get(sampler, "Params"), candidate.master);
    readLegacyAuxiliaryConfiguration(get(sampler, "Params"), candidate.kit, candidate.master);

    for (auto& pattern : candidate.patterns)
        for (auto& lane : pattern.lanes)
            for (auto& beat : lane.beats)
                for (auto& slice : beat.slices)
                    slice.padIndex = legacyNoteToPadIndex(slice.padIndex, candidate.kit);

    readLegacyOutputMapping(sampler, candidate.kit);
    if (!candidate.normalizePatternTriggerNotes() || !validateContent(candidate))
        return false;
    destination = std::move(candidate);
    return true;
}

bool importLegacyKitJson(const juce::String& json, KitState& kit, MasterState& masterState)
{
    const auto root = parseJson(json);
    const auto* pads = get(get(root, "Pads"), "Pads").getArray();
    if (!root.isObject() || pads == nullptr || pads->isEmpty())
        return false;
    auto candidateKit = ProjectState::makeDefault().kit;
    auto candidateMaster = MasterState {};
    for (int index = 0; index < std::min(static_cast<int>(padCount), pads->size()); ++index)
    {
        const auto& sourcePad = pads->getReference(index);
        auto& pad = candidateKit.pads[static_cast<std::size_t>(index)];
        if (!readLegacyPad(sourcePad, pad)) return false;
    }
    readLegacyOutputMapping(root, candidateKit);
    readLegacyMaster(get(root, "Params"), candidateMaster);
    readLegacyAuxiliaryConfiguration(get(root, "Params"), candidateKit, candidateMaster);
    auto validation = ProjectState::makeDefault();
    validation.kit = candidateKit;
    validation.master = candidateMaster;
    if (!validateContent(validation))
        return false;
    kit = std::move(candidateKit);
    masterState = candidateMaster;
    return true;
}

} // namespace bsl::statecodec
