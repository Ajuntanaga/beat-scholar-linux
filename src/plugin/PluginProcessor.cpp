#include "plugin/PluginProcessor.h"
#include "audio/DriveTaper.h"
#include "core/PadGain.h"
#include "plugin/DataPaths.h"
#include "plugin/PluginEditor.h"
#include "plugin/StateCodec.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

class SwingReferenceParameter final : public juce::AudioParameterChoice
{
public:
    SwingReferenceParameter()
        : AudioParameterChoice(juce::ParameterID { "swingReference", 1 }, "SwingRef",
                               juce::StringArray { "1/8", "1/4", "1/2" }, 1)
    {
        range_.interval = 1.0f;
    }
    const juce::NormalisableRange<float>& getNormalisableRange() const override { return range_; }
private:
    // Captured original formatting keeps the lower tie at 1/8 and the upper at 1/2.
    juce::NormalisableRange<float> range_ { 0.0f, 2.0f,
        [](float, float, float v) { return v * 2.0f; },
        [](float, float, float v) { return v * 0.5f; },
        [](float, float, float v) { return v <= 0.5f ? 0.0f : v < 1.5f ? 1.0f : 2.0f; } };
};

// Native sampler conversion preserves the MIDI midpoint in fourteen-bit space.
// Both incoming MIDI and internal sequencer notes use this conversion.
float samplerVelocity(int velocity) noexcept
{
    const int expanded = velocity == 127 ? 16383
        : velocity * 128 + 2 * std::max(0, velocity - 64);
    return static_cast<float>(expanded) / 16383.0f;
}

constexpr std::array padControlMembers {
    &bsl::PadState::gain, &bsl::PadState::pan, &bsl::PadState::pitchSemitones,
    &bsl::PadState::fineCents, &bsl::PadState::highPass, &bsl::PadState::cutoff,
    &bsl::PadState::resonance, &bsl::PadState::compression, &bsl::PadState::crush, &bsl::PadState::driveGainDb, &bsl::PadState::auxGain, &bsl::PadState::room, &bsl::PadState::reverb, &bsl::PadState::distortionMix, &bsl::PadState::damp, &bsl::PadState::attackSeconds, &bsl::PadState::decaySeconds, &bsl::PadState::sustainLevel, &bsl::PadState::releaseSeconds
};
constexpr std::array padControlHistory {
    bsl::HistoryParameters::padGain, bsl::HistoryParameters::padPan,
    bsl::HistoryParameters::padPitch, bsl::HistoryParameters::padFine,
    bsl::HistoryParameters::padHighPass, bsl::HistoryParameters::padCutoff,
    bsl::HistoryParameters::padResonance, bsl::HistoryParameters::padCompression,
    bsl::HistoryParameters::padCrush, bsl::HistoryParameters::padDrive, bsl::HistoryParameters::padAuxGain, bsl::HistoryParameters::padRoom, bsl::HistoryParameters::padReverb, bsl::HistoryParameters::padAux3, bsl::HistoryParameters::padLength, bsl::HistoryParameters::padAttack, bsl::HistoryParameters::padDecay, bsl::HistoryParameters::padSustain, bsl::HistoryParameters::padRelease
};
constexpr int totalOutputChannels = 34;
constexpr std::array<const char*, 4> padBypassNames { "Lpf", "Hpf", "Drive", "Crush" };
constexpr std::array<const char*, 4> padBypassLabels { "LPF", "HPF", "Drive", "Crush" };

juce::String padBypassId(std::size_t pad, std::size_t effect)
{
    return "pad" + juce::String(static_cast<int>(pad + 1)) + padBypassNames[effect] + "Bypass";
}

constexpr std::array padEnableMembers { &bsl::PadState::filterEnabled };
constexpr std::array<const char*, 1> padEnableNames { "Filter" };

juce::String padEnableId(std::size_t pad, std::size_t effect)
{
    return "pad" + juce::String(static_cast<int>(pad + 1)) + padEnableNames[effect] + "Enabled";
}

std::optional<bsl::SampleData> decodeSampleBytes(const void* data, std::size_t size)
{
    if (data == nullptr || size == 0) return std::nullopt;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    auto input = std::make_unique<juce::MemoryInputStream>(data, size, false);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(std::move(input)));
    if (reader == nullptr || !BeatScholarLinuxProcessor::supportsDecodedSample(reader->lengthInSamples, reader->numChannels)
        || !std::isfinite(reader->sampleRate) || reader->sampleRate <= 0.0)
        return std::nullopt;
    const auto length = static_cast<std::size_t>(reader->lengthInSamples);
    bsl::SampleData sample;
    sample.sampleRate = reader->sampleRate;
    sample.channels.resize(std::min<unsigned int>(2, reader->numChannels));
    juce::AudioBuffer<float> decoded(static_cast<int>(sample.channels.size()),
                                     static_cast<int>(length));
    if (!reader->read(&decoded, 0, static_cast<int>(length), 0, true, true))
        return std::nullopt;
    for (int channel = 0; channel < decoded.getNumChannels(); ++channel)
        for (int frame = 0; frame < decoded.getNumSamples(); ++frame)
            if (!std::isfinite(decoded.getSample(channel, frame))) return std::nullopt;
    for (std::size_t channel = 0; channel < sample.channels.size(); ++channel)
        sample.channels[channel].assign(decoded.getReadPointer(static_cast<int>(channel)),
                                        decoded.getReadPointer(static_cast<int>(channel)) + length);
    return sample;
}

bool validEmbeddedAudio(const bsl::KitState& kit)
{
    for (const auto& pad : kit.pads)
    {
        for (const auto& sample : pad.customSamples)
        {
            const auto& encoded = sample.base64.value();
            if (encoded.empty()) continue;
            juce::MemoryOutputStream bytes;
            if (!juce::Base64::convertFromBase64(bytes, juce::String(encoded))
                || !decodeSampleBytes(bytes.getData(), bytes.getDataSize())) return false;
        }
    }
    return true;
}

bool readableStateFile(const juce::File& file)
{
    return file.existsAsFile() && file.getSize() > 0
        && file.getSize() <= static_cast<juce::int64>(bsl::statecodec::maximumSerializedBytes);
}

juce::String legacyPresetKitFile(const juce::String& json)
{
    const auto sampler = juce::JSON::parse(json).getProperty("Sampler", {});
    const auto id = sampler.getProperty("id", {}).toString();
    const auto name = sampler.getProperty("name", {}).toString();
    if (id.isEmpty() && name.isEmpty()) return {};
    juce::StringArray idMatches, nameMatches;
    for (const auto& file : bsl::dataRoot().getChildFile("Factory/Kits")
                               .findChildFiles(juce::File::findFiles, true, "*.json"))
    {
        if (!readableStateFile(file)) continue;
        const auto kit = juce::JSON::parse(file);
        const auto pads = kit.getProperty("Pads", {}).getProperty("Pads", {});
        if (!kit.isObject() || !pads.isArray() || pads.size() == 0) continue;
        if (id.isNotEmpty() && kit.getProperty("id", {}).toString() == id)
            idMatches.add(file.getFullPathName());
        if (name.isNotEmpty() && file.getFileNameWithoutExtension() == name)
            nameMatches.add(file.getFullPathName());
    }
    if (idMatches.size() == 1) return idMatches[0];
    if (idMatches.size() > 1) return {};
    return nameMatches.size() == 1 ? nameMatches[0] : juce::String {};
}

} // namespace

juce::AudioProcessor::BusesProperties BeatScholarLinuxProcessor::makeBuses()
{
    BusesProperties result;
    result = result.withOutput("Main", juce::AudioChannelSet::stereo(), true);
    for (int pad = 0; pad < static_cast<int>(bsl::padCount); ++pad)
        result = result.withOutput("Pad " + juce::String(pad + 1), juce::AudioChannelSet::stereo(), false);
    return result;
}

juce::String BeatScholarLinuxProcessor::padControlId(std::size_t pad, std::size_t control)
{
    constexpr std::array suffixes { "Gain", "Pan", "Pitch", "Fine", "HighPass", "Cutoff", "Resonance", "Compression", "Crush", "Drive", "AuxGain", "Room", "Reverb", "Aux3", "Length", "Attack", "Decay", "Sustain", "Release" };
    return "pad" + juce::String(static_cast<int>(pad + 1)) + suffixes.at(control);
}

juce::AudioProcessorValueTreeState::ParameterLayout BeatScholarLinuxProcessor::makeParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { "swing", 1 }, "Swing", juce::NormalisableRange<float> { -200.0f, 200.0f, 0.1f }, 0.0f));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { "bpm", 1 }, "Standalone BPM", juce::NormalisableRange<float> { 1.0f, 999.0f, 0.01f }, 120.0f));
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { "routing", 1 }, "Routing", juce::StringArray { "Stereo", "Multi" }, 0));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { "masterGain", 1 }, "Master Gain", juce::NormalisableRange<float> { 0.0f, 1.9952623844146729f, 0.0f, 0.3344777524471283f }, 1.0f));
    // Append the documented host-only switches so existing parameter indices
    // and IDs retain their meaning in saved DAW projects.
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (std::size_t effect = 0; effect < padBypassNames.size(); ++effect)
            layout.add(std::make_unique<juce::AudioParameterBool>(
                juce::ParameterID { padBypassId(pad, effect), 1 },
                "Pad " + juce::String(static_cast<int>(pad + 1)) + " "
                    + padBypassLabels[effect] + " Bypass", false));
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
    {
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID { padControlId(pad, false), 1 },
            "Pad " + juce::String(static_cast<int>(pad + 1)) + " Volume",
            juce::NormalisableRange<float> { 0.0f, bsl::padGainMaximum,
                [](float, float, float value) { return bsl::padGainFromNormalized(value); },
                [](float, float, float value) { return bsl::padGainToHostNormalized(value); } }, 1.0f));
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID { padControlId(pad, true), 1 },
            "Pad " + juce::String(static_cast<int>(pad + 1)) + " Pan",
            juce::NormalisableRange<float> { -1.0f, 1.0f }, 0.0f));
    }
    // Append pitch controls after the existing pad mix parameters.
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (std::size_t control = 2; control < 4; ++control)
            layout.add(std::make_unique<juce::AudioParameterFloat>(
                juce::ParameterID { padControlId(pad, control), 1 },
                "Pad " + juce::String(static_cast<int>(pad + 1)) + (control == 2 ? " Pitch Tune" : " Pitch Fine"),
                control == 2 ? juce::NormalisableRange<float> { -12.0f, 12.0f, 1.0f }
                             : juce::NormalisableRange<float> { -100.0f, 100.0f, 0.01f }, 0.0f));
    // Keep all previous parameter indices stable when adding filter automation.
    constexpr std::array filterLabels { " HPF", " Filter Cutoff", " Filter Reso" };
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (std::size_t filter = 0; filter < 3; ++filter)
            layout.add(std::make_unique<juce::AudioParameterFloat>(
                juce::ParameterID { padControlId(pad, filter + 4), 1 },
                "Pad " + juce::String(static_cast<int>(pad + 1)) + filterLabels[filter],
                juce::NormalisableRange<float> { 0.0f, 1.0f },
                filter == 0 ? 0.0f : filter == 1 ? 1.0f : bsl::defaultFilterResonance,
                juce::AudioParameterFloatAttributes()
                    .withStringFromValueFunction([filter](float value, int) {
                        if (filter == 2) return juce::String(bsl::filterResonanceQ(value), 2);
                        const auto hz = filter == 0 ? bsl::padHighPassCutoffHz(value) : bsl::filterCutoffHz(value);
                        return hz < 1000.0f ? juce::String(juce::roundToInt(hz)) + " Hz"
                                            : juce::String(hz / 1000.0f, 2) + " kHz";
                    })
                    .withValueFromStringFunction([filter](const juce::String& text) {
                        const auto value = text.getFloatValue();
                        if (filter == 2) return std::clamp((value - 0.1f) / 2.4f, 0.0f, 1.0f);
                        const auto hz = value * (text.containsIgnoreCase("khz") ? 1000.0f : 1.0f);
                        return filter == 0 ? bsl::normalizedPadHighPassCutoff(hz) : bsl::normalizedFilterCutoff(hz);
                    })));
    // Append without changing previously published parameter indices.
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (std::size_t control = 7; control < 9; ++control)
            layout.add(std::make_unique<juce::AudioParameterFloat>(
                juce::ParameterID { padControlId(pad, control), 1 },
                "Pad " + juce::String(static_cast<int>(pad + 1))
                    + (control == 7 ? " Compressor" : " BitCrush"),
                juce::NormalisableRange<float> { 0.0f, 1.0f }, 0.0f));
    const juce::NormalisableRange<float> driveDbRange(0.0f, 24.0f,
        [](float, float, float position) {
            auto decibels = juce::Decibels::gainToDecibels(bsl::padDriveGainFromNormalized(position));
            // The logarithm can round to a neighbouring dB float whose forward
            // mapping loses a normalized ULP. Choose the closest representable
            // inverse before APVTS performs its additional conversion round trip.
            auto mapped = bsl::padDriveGainToNormalized(bsl::padDriveGainFromDb(decibels));
            auto error = std::abs(mapped - position);
            const auto direction = mapped < position ? 24.0f : 0.0f;
            auto probe = decibels;
            for (int step = 0; step < 8 && error != 0.0f; ++step)
            {
                probe = std::nextafter(probe, direction);
                const auto next = bsl::padDriveGainToNormalized(bsl::padDriveGainFromDb(probe));
                const auto nextError = std::abs(next - position);
                if (nextError < error)
                {
                    decibels = probe;
                    error = nextError;
                }
                if ((mapped < position && next >= position) || (mapped > position && next <= position))
                    break;
            }
            return decibels;
        },
        [](float, float, float decibels) {
            return bsl::padDriveGainToNormalized(bsl::padDriveGainFromDb(decibels));
        });
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID { padControlId(pad, 9), 1 },
            "Pad " + juce::String(static_cast<int>(pad + 1)) + " Drive Gain",
            driveDbRange, 0.0f,
            juce::AudioParameterFloatAttributes()
                .withStringFromValueFunction([](float value, int) { return juce::String(value, 2) + " dB"; })
                .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue(); })));
    // Native Aux4 is an independent parallel gain send (0..100 percent).
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID { padControlId(pad, 10), 1 },
            "Pad " + juce::String(static_cast<int>(pad + 1)) + " Aux4",
            juce::NormalisableRange<float>(0.0f, 1.0f), 0.0f,
            juce::AudioParameterFloatAttributes()
                .withStringFromValueFunction([](float value, int) { return juce::String(value * 100.0f, 1) + "%"; })
                .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue() / 100.0f; })));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { "masterRoomReturn", 1 }, "Room Return",
        juce::NormalisableRange<float>(0.0f, 1.0f), 1.0f,
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction([](float value, int) { return juce::String(value * 100.0f, 1) + "%"; })
            .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue() / 100.0f; })));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { "masterReverbReturn", 1 }, "Reverb Return",
        juce::NormalisableRange<float>(0.0f, 1.0f), 1.0f,
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction([](float value, int) { return juce::String(value * 100.0f, 1) + "%"; })
            .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue() / 100.0f; })));
    // Append raw ambience sends after existing return parameters.
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (std::size_t control = 11; control < 13; ++control)
            layout.add(std::make_unique<juce::AudioParameterFloat>(
                juce::ParameterID { padControlId(pad, control), 1 },
                "Pad " + juce::String(static_cast<int>(pad + 1)) + (control == 11 ? " Room" : " Reverb"),
                juce::NormalisableRange<float>(0.0f, 1.0f), 0.0f,
                juce::AudioParameterFloatAttributes()
                    .withStringFromValueFunction([](float value, int) { return juce::String(value * 100.0f, 1) + "%"; })
                    .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue() / 100.0f; })));
    // Append Aux3 after ambience sends to keep existing host indices stable.
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID { padControlId(pad, 13), 1 },
            "Pad " + juce::String(static_cast<int>(pad + 1)) + " Aux3",
            juce::NormalisableRange<float>(0.0f, 1.0f), 0.0f,
            juce::AudioParameterFloatAttributes()
                .withStringFromValueFunction([](float value, int) { return juce::String(value * 100.0f, 1) + "%"; })
                .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue() / 100.0f; })));
    for (const auto* id : { "masterCrush", "masterCompression" })
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID { id, 1 }, juce::String(id) == "masterCrush" ? "Master Crush" : "Master Compression",
            juce::NormalisableRange<float>(0.0f, 1.0f,
                juce::String(id) == "masterCompression" ? 0.01f : 0.0f), 0.0f));
    for (int control = 0; control < 2; ++control)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID { control == 0 ? "masterCutoff" : "masterResonance", 1 },
            control == 0 ? "Master Filter Cutoff" : "Master Filter Reso",
            juce::NormalisableRange<float>(0.0f, 1.0f),
            control == 0 ? 1.0f : bsl::defaultFilterResonance,
            juce::AudioParameterFloatAttributes()
                .withStringFromValueFunction([control](float value, int) {
                    if (control == 1) return juce::String(bsl::filterResonanceQ(value), 2);
                    const auto hz = bsl::filterCutoffHz(value);
                    return hz < 1000.0f ? juce::String(juce::roundToInt(hz)) + " Hz"
                                       : juce::String(hz / 1000.0f, 2) + " kHz";
                })
                .withValueFromStringFunction([control](const juce::String& text) {
                    const auto value = text.getFloatValue();
                    if (control == 1) return std::clamp((value - 0.1f) / 2.4f, 0.0f, 1.0f);
                    return bsl::normalizedFilterCutoff(value * (text.containsIgnoreCase("khz") ? 1000.0f : 1.0f));
                })));
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { "masterDistortionDrive", 1 }, "Master DistDrive",
        juce::NormalisableRange<float>(0.0f, 1.0f), 0.5f,
        juce::AudioParameterFloatAttributes()
            .withStringFromValueFunction([](float value, int) { return juce::String(value, 2); })
            .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue(); })));
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID { "masterFilterEnabled", 1 }, "Master Filter Enable", true,
        juce::AudioParameterBoolAttributes()
            .withStringFromValueFunction([](bool value, int) { return value ? juce::String("On") : juce::String("Off"); })
            .withValueFromStringFunction([](const juce::String& text) { return text.equalsIgnoreCase("On") || text.getIntValue() != 0; })));
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (std::size_t effect = 0; effect < padEnableMembers.size(); ++effect)
            layout.add(std::make_unique<juce::AudioParameterBool>(
                juce::ParameterID { padEnableId(pad, effect), 1 },
                "Pad " + juce::String(static_cast<int>(pad + 1)) + " " + padEnableNames[effect] + " Enable", true,
                juce::AudioParameterBoolAttributes()
                    .withStringFromValueFunction([](bool value, int) { return value ? juce::String("On") : juce::String("Off"); })
                    .withValueFromStringFunction([](const juce::String& text) { return text.equalsIgnoreCase("On") || text.getIntValue() != 0; })));
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID { padControlId(pad, 14), 1 },
            "Pad " + juce::String(static_cast<int>(pad + 1)) + " Length",
            juce::NormalisableRange<float> { 0.0f, 1.0f }, 0.0f,
            juce::AudioParameterFloatAttributes()
                .withStringFromValueFunction([](float value, int) { return juce::String(value, 2); })
                .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue(); })));
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            juce::ParameterID { padControlId(pad, 15), 1 },
            "Pad " + juce::String(static_cast<int>(pad + 1)) + " Attack",
            juce::NormalisableRange<float> { 0.0f, 1.0f, 0.01f }, 0.0f,
            juce::AudioParameterFloatAttributes()
                .withStringFromValueFunction([](float value, int) { return juce::String(value, 2); })
                .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue(); })));
    for (std::size_t control = 16; control < 19; ++control)
        for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        {
            const auto id = padControlId(pad, control);
            layout.add(std::make_unique<juce::AudioParameterFloat>(
                juce::ParameterID { id, 1 },
                "Pad " + juce::String(static_cast<int>(pad + 1)) + " "
                    + (control == 16 ? "Decay" : control == 17 ? "Sustain" : "Release"),
                juce::NormalisableRange<float> { 0.0f, 1.0f, 0.01f }, control == 18 ? 0.03f : 1.0f,
                juce::AudioParameterFloatAttributes()
                    .withStringFromValueFunction([](float value, int) { return juce::String(value, 2); })
                    .withValueFromStringFunction([](const juce::String& text) { return text.getFloatValue(); })));
        }
    layout.add(std::make_unique<SwingReferenceParameter>());
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        layout.add(std::make_unique<juce::AudioParameterBool>(
            juce::ParameterID { "pad" + juce::String(static_cast<int>(pad + 1)) + "OneShot", 1 },
            "Pad " + juce::String(static_cast<int>(pad + 1)) + " One Shot", true));
    return layout;
}

BeatScholarLinuxProcessor::BeatScholarLinuxProcessor()
    : AudioProcessor(makeBuses()),
      parameters_(*this, nullptr, "BeatScholarLinuxState", makeParameterLayout())
{
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (std::size_t effect = 0; effect < padBypassNames.size(); ++effect)
            padBypassParameters_[pad][effect] = parameters_.getRawParameterValue(padBypassId(pad, effect));
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (std::size_t control = 0; control < 19; ++control)
            padControlParameters_[pad][control] = parameters_.getRawParameterValue(padControlId(pad, control));
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (std::size_t effect = 0; effect < padEnableMembers.size(); ++effect)
            padEnableParameters_[pad][effect] = parameters_.getRawParameterValue(padEnableId(pad, effect));
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        padOneShotParameters_[pad] = parameters_.getRawParameterValue(
            "pad" + juce::String(static_cast<int>(pad + 1)) + "OneShot");
    // Defaults belong only to a new instance. Audio re-preparation must never
    // replace an intentionally empty or partially populated restored kit.
    loadFactoryDefaultsIfAvailable();
    syncParametersFromProject();
    // MidiBuffer stores six header bytes per event in addition to its payload.
    // Reserve the covered dense-input workload without imposing an event limit.
    constexpr std::size_t midiInputReserveBytes = 8193 * (3 + 6);
    incomingMidi_.ensureSize(midiInputReserveBytes);
    sequencerPlayback_.reset();
    sequencerMidiChannels_ = {};
    inputMidiGates_ = {};
    for (std::size_t index = 0; index < stateSnapshots_.size(); ++index)
    {
        stateSnapshots_[index] = projectEditor_.state();
        playbackPlans_[index] = bsl::SequencerPlayback::prepareProject(stateSnapshots_[index]);
        visualSlicePlans_[index] = bsl::SequencerPlayback::prepareVisualProject(stateSnapshots_[index]);
    }
    const auto& state = projectEditor_.state();
    lastPublishedActivePattern_ = state.patterns[state.activePattern].runtimeId;
    audioPattern_.store(lastPublishedActivePattern_);
}

std::optional<juce::String> BeatScholarLinuxProcessor::getNameForMidiNoteNumber(int note, int midiChannel)
{
    if (note < 0 || note > 127 || midiChannel < 1 || midiChannel > 16) return std::nullopt;
    // Host metadata queries use the published project. Holding the publication
    // mutex prevents its slot being reused while the string is copied; the
    // audio callback never takes this mutex.
    const std::lock_guard lock(statePublishMutex_);
    const auto& state = stateSnapshots_[static_cast<std::size_t>(publishedStateIndex_.load(std::memory_order_seq_cst))];
    if (const auto pad = state.padIndexForMidiNote(static_cast<std::uint8_t>(note)))
        return juce::String(state.kit.pads[*pad].name);
    return std::nullopt;
}

int BeatScholarLinuxProcessor::takeRequestedPatternForUi() noexcept
{
    const auto id = requestedPatternForUi_.exchange(0);
    if (pendingUiPattern_.load(std::memory_order_acquire) != 0) return -1;
    const auto& patterns = projectEditor_.state().patterns;
    const auto found = std::find_if(patterns.begin(), patterns.end(), [id](const auto& pattern) {
        return pattern.runtimeId == id;
    });
    return found == patterns.end() ? -1 : static_cast<int>(std::distance(patterns.begin(), found));
}

void BeatScholarLinuxProcessor::selectPatternFromUi(std::size_t index)
{
    auto& state = projectEditor_.state();
    if (index >= state.patterns.size()) return;
    state.activePattern = index;
    markProjectDirty();
    publishProjectStateIfNeeded();
    requestedPatternForUi_.store(0, std::memory_order_release);
    // A direct click cancels a queued switch, even when the model already has
    // this selection and the audio thread is ahead of the display timer.
    pendingUiPattern_.store(state.patterns[index].runtimeId, std::memory_order_release);
}

void BeatScholarLinuxProcessor::publishProjectStateIfNeeded()
{
    const std::lock_guard lock(statePublishMutex_);
    const auto editorRevision = projectEditor_.revision();
    const auto explicitRevision = explicitRevision_.load(std::memory_order_relaxed);
    if (editorRevision == lastPublishedEditorRevision_
        && explicitRevision == lastPublishedExplicitRevision_)
        return;
    // The reader's claim and publication recheck must share a total order
    // with slot selection. Acquire/release on separate atomics permits a
    // publisher to miss a live claim and overwrite storage being read.
    const int published = publishedStateIndex_.load(std::memory_order_seq_cst);
    const int reading = readingStateIndex_.load(std::memory_order_seq_cst);
    int target = 0;
    while (target == published || target == reading)
        ++target;
    stateSnapshots_[static_cast<std::size_t>(target)] = projectEditor_.state();
    const auto& snapshot = stateSnapshots_[static_cast<std::size_t>(target)];
    playbackPlans_[static_cast<std::size_t>(target)] = bsl::SequencerPlayback::prepareProject(snapshot);
    visualSlicePlans_[static_cast<std::size_t>(target)] = bsl::SequencerPlayback::prepareVisualProject(snapshot);
    const auto activePattern = snapshot.patterns[snapshot.activePattern].runtimeId;
    publishedStateIndex_.store(target, std::memory_order_seq_cst);
    if (activePattern != lastPublishedActivePattern_)
    {
        audioPattern_.store(activePattern, std::memory_order_release);
        lastPublishedActivePattern_ = activePattern;
    }
    lastPublishedEditorRevision_ = editorRevision;
    lastPublishedExplicitRevision_ = explicitRevision;
}

bool BeatScholarLinuxProcessor::restoreProjectHistory(bool redo)
{
    struct SampleIdentity
    {
        std::array<std::string, 2> factory;
        std::array<std::string, 2> customHashes;
        std::array<bool, 2> hasCustom {};
        std::array<double, 2> customRates {};
        bool customLayered = false;
    };
    if (redo ? !projectEditor_.canRedo() : !projectEditor_.canUndo()) return false;
    std::array<SampleIdentity, bsl::padCount> samples;
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
    {
        const auto& sound = projectEditor_.state().kit.pads[pad];
        samples[pad].factory = sound.factorySampleIds;
        samples[pad].customLayered = sound.customSampleLayered;
        for (std::size_t layer = 0; layer < 2; ++layer)
        {
            samples[pad].customHashes[layer] = sound.customSamples[layer].sha256;
            samples[pad].hasCustom[layer] = !sound.customSamples[layer].base64.empty();
            samples[pad].customRates[layer] = sound.customSamples[layer].sampleRate;
        }
    }
    syncAutomatedValuesToProject();
    if (!(redo ? projectEditor_.redo() : projectEditor_.undo())) return false;
    const auto& state = projectEditor_.state();
    const auto parameters = projectEditor_.restoredParameters();
    if (parameters == bsl::HistoryParameters::swingReference)
    {
        auto* reference = parameters_.getParameter("swingReference");
        reference->setValueNotifyingHost(reference->convertTo0to1(static_cast<float>(state.global.swingReference)));
    }
    if (parameters == bsl::HistoryParameters::kit)
        parameters_.getParameter("masterFilterEnabled")->setValueNotifyingHost(state.master.filterEnabled ? 1.0f : 0.0f);
    if (parameters == bsl::HistoryParameters::masterCutoff || parameters == bsl::HistoryParameters::kit)
        parameters_.getParameter("masterCutoff")->setValueNotifyingHost(state.master.cutoff);
    if (parameters == bsl::HistoryParameters::masterResonance || parameters == bsl::HistoryParameters::kit)
        parameters_.getParameter("masterResonance")->setValueNotifyingHost(state.master.resonance);
    if (parameters == bsl::HistoryParameters::masterCrush || parameters == bsl::HistoryParameters::kit)
        parameters_.getParameter("masterCrush")->setValueNotifyingHost(state.master.crush);
    if (parameters == bsl::HistoryParameters::masterCompression || parameters == bsl::HistoryParameters::kit)
        parameters_.getParameter("masterCompression")->setValueNotifyingHost(state.master.compression);
    if (parameters == bsl::HistoryParameters::masterDistortionDrive || parameters == bsl::HistoryParameters::kit)
        parameters_.getParameter("masterDistortionDrive")->setValueNotifyingHost(state.kit.pads[0].distortionDrive);
    if (parameters == bsl::HistoryParameters::masterGain || parameters == bsl::HistoryParameters::kit)
        if (auto* master = parameters_.getParameter("masterGain"))
            master->setValueNotifyingHost(master->convertTo0to1(state.master.gain));
    if (parameters == bsl::HistoryParameters::kit)
        if (auto* room = parameters_.getParameter("masterRoomReturn"))
            room->setValueNotifyingHost(state.master.roomReturn);
    if (parameters == bsl::HistoryParameters::kit)
        if (auto* reverb = parameters_.getParameter("masterReverbReturn"))
            reverb->setValueNotifyingHost(state.master.reverbReturn);
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
        for (int control = 0; control < 19; ++control)
            if (parameters == bsl::HistoryParameters::kit
                || (pad == projectEditor_.restoredPad()
                    && parameters == padControlHistory[control]))
            {
                auto* parameter = parameters_.getParameter(padControlId(pad, control));
                parameter->setValueNotifyingHost(parameter->convertTo0to1(
                    control == 15 && state.kit.pads[pad].attackSeconds == 0.0f
                        ? state.kit.pads[pad].attackNormalized : state.kit.pads[pad].*padControlMembers[control]));
            }
    std::array<bool, bsl::padCount> changedSamples {};
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
    {
        const auto& sound = state.kit.pads[pad];
        if (parameters == bsl::HistoryParameters::kit
            || (parameters == bsl::HistoryParameters::padOneShot && pad == projectEditor_.restoredPad()))
            parameters_.getParameter("pad" + juce::String(static_cast<int>(pad + 1)) + "OneShot")
                ->setValueNotifyingHost(sound.oneShot ? 1.0f : 0.0f);
        if (parameters == bsl::HistoryParameters::kit)
            for (std::size_t effect = 0; effect < padEnableMembers.size(); ++effect)
                parameters_.getParameter(padEnableId(pad, effect))->setValueNotifyingHost(
                    sound.*padEnableMembers[effect] ? 1.0f : 0.0f);
        const std::array bypass { sound.lpfBypass, sound.hpfBypass, sound.driveBypass, sound.crushBypass };
        for (std::size_t effect = 0; effect < bypass.size(); ++effect)
            if (parameters == bsl::HistoryParameters::kit)
                parameters_.getParameter(padBypassId(pad, effect))->setValueNotifyingHost(bypass[effect] ? 1.0f : 0.0f);
        changedSamples[pad] = samples[pad].factory != sound.factorySampleIds
            || samples[pad].customLayered != sound.customSampleLayered;
        for (std::size_t layer = 0; layer < 2; ++layer)
            changedSamples[pad] = changedSamples[pad]
                || samples[pad].customRates[layer] != sound.customSamples[layer].sampleRate
                || samples[pad].customHashes[layer] != sound.customSamples[layer].sha256
                || samples[pad].hasCustom[layer] != !sound.customSamples[layer].base64.empty();
    }
    if (std::any_of(changedSamples.begin(), changedSamples.end(), [](bool changed) { return changed; }))
    {
        suspendProcessing(true);
        for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
            if (changedSamples[pad])
            {
                loadBuiltInPreviewKit(pad);
                loadFactorySamples(pad);
            }
        suspendProcessing(false);
    }
    markProjectDirty();
    publishProjectStateIfNeeded();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
    return true;
}

void BeatScholarLinuxProcessor::prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock)
{
    // Preparation fulfils resets already requested by releaseResources.
    // A new request arriving during preparation must still reach processBlock.
    (void) resetRequest_.consume();
    const auto maximumBlockSize = static_cast<std::size_t>(std::max(1, maximumExpectedSamplesPerBlock));
    ambience_.prepareFromFactory(bsl::dataRoot().getChildFile("Factory/ImpulseResponses"),
                                  sampleRate, maximumBlockSize);
    audioEngine_.setAmbienceProcessor(&ambience_);
    audioEngine_.prepare(sampleRate, maximumBlockSize);
    const auto driveResponse = bsl::AmbienceConvolution::loadDriveResponse(
        bsl::dataRoot().getChildFile("Factory/ImpulseResponses"), sampleRate);
    std::array<std::vector<float>, 2> driveChannels;
    if (driveResponse.getNumChannels() == 2)
        for (int channel = 0; channel < 2; ++channel)
            driveChannels[static_cast<std::size_t>(channel)].assign(
                driveResponse.getReadPointer(channel),
                driveResponse.getReadPointer(channel) + driveResponse.getNumSamples());
    audioEngine_.setDistortionResponse(std::move(driveChannels));
    scratch_.assign(totalOutputChannels,
                    std::vector<float>(static_cast<std::size_t>(std::max(1, maximumExpectedSamplesPerBlock))));
    for (auto& peak : padPeaks_) peak.store(0.0f, std::memory_order_relaxed);
    for (auto& rms : padGlowRms_) rms.store(0.0f, std::memory_order_relaxed);
    for (auto& peak : outputPeaks_) peak.store(0.0f, std::memory_order_relaxed);
    sequencerPlayback_.reset();
    sequencerMidiChannels_ = {};
    inputMidiGates_ = {};
    activityEpoch_.fetch_add(1, std::memory_order_release);
    midiWasPlaying_ = false;
    samplerWasEnabled_ = true;
    fallbackSamplePosition_.store(0);
    fallbackQuarterNotePosition_ = 0.0;
    fallbackTempoOrigin_ = fallbackTempo_ = fallbackClockRate_ = 0.0;
    fallbackTempoFrames_ = 0;
    patternScheduler_.reset(audioPattern_.load(std::memory_order_acquire));
    loadBuiltInPreviewKit();
    loadFactorySamples();
    markProjectDirty();
    publishProjectStateIfNeeded();
}

bool BeatScholarLinuxProcessor::publishPlaybackActivity(const PlaybackActivity& activity) noexcept
{
    int start1, size1, start2, size2;
    activityFifo_.prepareToWrite(1, start1, size1, start2, size2);
    if (size1 != 0) pendingActivity_[static_cast<std::size_t>(start1)] = activity;
    activityFifo_.finishedWrite(size1);
    return size1 != 0;
}

bool BeatScholarLinuxProcessor::takePlaybackActivity(PlaybackActivity& activity) noexcept
{
    int start1, size1, start2, size2;
    activityFifo_.prepareToRead(1, start1, size1, start2, size2);
    if (size1 != 0) activity = pendingActivity_[static_cast<std::size_t>(start1)];
    activityFifo_.finishedRead(size1);
    return size1 != 0;
}

void BeatScholarLinuxProcessor::releaseResources()
{
    resetRequest_.request();
    for (auto& rms : padGlowRms_) rms.store(0.0f, std::memory_order_relaxed);
}

bool BeatScholarLinuxProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;
    for (int bus = 1; bus < layouts.outputBuses.size(); ++bus)
    {
        const auto set = layouts.getChannelSet(false, bus);
        if (!set.isDisabled() && set != juce::AudioChannelSet::stereo())
            return false;
    }
    return true;
}

void BeatScholarLinuxProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const int samplesInBlock = buffer.getNumSamples();
    if (samplesInBlock <= 0 || scratch_.empty()
        || static_cast<std::size_t>(samplesInBlock) > scratch_.front().size())
    {
        buffer.clear();
        for (auto& rms : padGlowRms_) rms.store(0.0f, std::memory_order_relaxed);
        return;
    }

    const bool resetRequested = resetRequest_.consume();
    if (activityRefreshRequested_.exchange(false, std::memory_order_acquire) || resetRequested)
        lastVisualActivities_.fill({});
    if (resetRequested)
    {
        audioEngine_.reset();
        fallbackSamplePosition_.store(0, std::memory_order_release);
        fallbackQuarterNotePosition_ = 0.0;
        fallbackTempoOrigin_ = fallbackTempo_ = fallbackClockRate_ = 0.0;
        fallbackTempoFrames_ = 0;
        patternScheduler_.reset(audioPattern_.load(std::memory_order_acquire));
    }

    int snapshotIndex = 0;
    do
    {
        snapshotIndex = publishedStateIndex_.load(std::memory_order_seq_cst);
        readingStateIndex_.store(snapshotIndex, std::memory_order_seq_cst);
    } while (snapshotIndex != publishedStateIndex_.load(std::memory_order_seq_cst));
    const auto& state = stateSnapshots_[static_cast<std::size_t>(snapshotIndex)];
    // Disabling the sampler ends its voices and tails. Pausing its renderer
    // alone would replay stale audio on enable, including notes released while off.
    if (samplerWasEnabled_ && !state.global.samplerEnabled && !resetRequested)
        audioEngine_.reset();
    samplerWasEnabled_ = state.global.samplerEnabled;
    const auto findPattern = [&](bsl::PatternId id) {
        return std::find_if(state.patterns.begin(), state.patterns.end(), [id](const auto& pattern) {
            return pattern.runtimeId == id;
        });
    };
    auto uiPattern = pendingUiPattern_.load(std::memory_order_acquire);
    const bool directSelection = uiPattern != 0 && findPattern(uiPattern) != state.patterns.end();
    auto requestedAudioPattern = directSelection ? uiPattern : audioPattern_.load(std::memory_order_acquire);
    if (findPattern(requestedAudioPattern) == state.patterns.end())
        requestedAudioPattern = state.patterns[state.activePattern].runtimeId;
    if (directSelection || requestedAudioPattern != patternScheduler_.activePattern())
        patternScheduler_.reset(requestedAudioPattern);
    if (directSelection)
    {
        audioPattern_.store(requestedAudioPattern, std::memory_order_release);
        requestedPatternForUi_.store(0, std::memory_order_release);
        // A newer, different click arriving during this callback stays pending.
        pendingUiPattern_.compare_exchange_strong(uiPattern, 0, std::memory_order_acq_rel);
    }
    else if (uiPattern != 0 && snapshotIndex == publishedStateIndex_.load(std::memory_order_seq_cst))
    {
        // The clicked pattern may have been removed or replaced before audio
        // saw it. Keep a request only while this snapshot predates publication.
        pendingUiPattern_.compare_exchange_strong(uiPattern, 0, std::memory_order_acq_rel);
    }
    // Cancel before planning: skipping a deleted target's render segment would
    // otherwise leave a silent gap and make its reused list position playable.
    patternScheduler_.removeMissingPatterns(state.patterns);

    const bool standalone = wrapperType == juce::AudioProcessor::wrapperType_Standalone;
    // The standalone wrapper enables only the main stereo bus.
    const auto routing = !standalone && parameters_.getRawParameterValue("routing")->load() >= 0.5f
                             ? bsl::RoutingMode::multi : bsl::RoutingMode::stereo;
    audioEngine_.setRoutingMode(routing);

    patternTriggerCollector_.clear();
    for (const auto metadata : midi)
    {
        const auto message = metadata.getMessage();
        if (message.isNoteOn())
        {
            const auto note = static_cast<std::uint8_t>(message.getNoteNumber());
            const auto found = std::find_if(state.patterns.begin(), state.patterns.end(),
                                            [note](const auto& pattern) {
                                                return pattern.triggerNote == note;
                                            });
            if (found != state.patterns.end())
            {
                patternTriggerCollector_.push({
                    std::clamp(metadata.samplePosition, 0, samplesInBlock),
                    found->runtimeId,
                    state.global.quantization.value_or(found->quantization)
                });
            }
        }
    }

    // Preserve input separately while rebuilding sequencer and fixed drum-input
    // output events in timestamp order below.
    // Keep the host buffer's capacity for forwarded and generated output.
    incomingMidi_.clear();
    incomingMidi_.addEvents(midi, 0, -1, 0);
    midi.clear();

    bsl::TransportFrame frame;
    frame.sampleRate = getSampleRate();
    frame.bpm = parameters_.getRawParameterValue("bpm")->load();
    frame.absoluteSampleStart = fallbackSamplePosition_.load();
    // Preserve musical time across pause and BPM changes; device sample
    // time alone cannot reconstruct the tempo history.
    if (standalone || (wrapperType == juce::AudioProcessor::wrapperType_Undefined
                       && getPlayHead() == nullptr))
        frame.quarterNotePosition = fallbackQuarterNotePosition_;
    frame.blockSize = samplesInBlock;
    // Undefined is the unwrapped processor used by offline tools/tests.
    // Hosted wrappers require affirmative transport information from the host.
    frame.playing = (standalone || wrapperType == juce::AudioProcessor::wrapperType_Undefined)
        && standalonePlaying_.load();
    frame.swingPercent = parameters_.getRawParameterValue("swing")->load();
    frame.swingReference = static_cast<bsl::SwingReference>(static_cast<int>(parameters_.getRawParameterValue("swingReference")->load()));
    // AudioProcessorPlayer supplies device time, not musical transport.
    // Its clock keeps advancing while paused and its isPlaying stays false.
    if (!standalone)
        if (const auto position = getPlayHead() != nullptr ? getPlayHead()->getPosition() : std::nullopt)
        {
            frame.playing = position->getIsPlaying();
            if (const auto bpm = position->getBpm())
                frame.bpm = *bpm;
            if (const auto sample = position->getTimeInSamples())
                frame.absoluteSampleStart = *sample;
            if (const auto ppq = position->getPpqPosition())
                frame.quarterNotePosition = *ppq;
        }
    effectiveBpm_.store(frame.bpm, std::memory_order_relaxed);
    transportPlaying_.store(frame.playing, std::memory_order_release);
    const bool midiPlaying = frame.playing && state.global.sequencerEnabled;
    const bool midiDiscontinuity = midiWasPlaying_
        && (frame.absoluteSampleStart != midiExpectedSample_
            || bsl::hostPpqDiscontinuous(midiPreviousPpq_, frame.quarterNotePosition,
                midiPreviousPpqAdvance_, midiPreviousBlockTempoScale_ * frame.bpm));
    if (resetRequested || midiDiscontinuity || midiPlaying != midiWasPlaying_)
        activityEpoch_.fetch_add(1, std::memory_order_release);
    const bool midiStopped = midiWasPlaying_ && !midiPlaying;
    if (midiStopped)
        inputMidiGates_ = {};
    midiWasPlaying_ = midiPlaying;
    midiExpectedSample_ = frame.absoluteSampleStart + samplesInBlock;
    midiPreviousPpq_ = frame.quarterNotePosition;
    midiPreviousBlockTempoScale_ = static_cast<double>(samplesInBlock) / (frame.sampleRate * 60.0);
    midiPreviousPpqAdvance_ = midiPreviousBlockTempoScale_ * frame.bpm;


    const bsl::SchedulerTransport schedulerTransport {
        frame.sampleRate,
        frame.bpm,
        frame.absoluteSampleStart,
        frame.blockSize,
        frame.playing,
        frame.quarterNotePosition
    };
    const auto segmentCount = patternScheduler_.planBlock(
        schedulerTransport,
        patternTriggerCollector_.triggers(),
        renderSegments_);
    const auto scheduledPattern = patternScheduler_.activePattern();
    if (scheduledPattern != audioPattern_.load(std::memory_order_acquire))
    {
        audioPattern_.store(scheduledPattern, std::memory_order_release);
        requestedPatternForUi_.store(scheduledPattern, std::memory_order_release);
    }

    for (std::size_t pad = 0; pad < state.kit.pads.size(); ++pad)
    {
        const auto& sound = state.kit.pads[pad];
        auto settings = bsl::makePadPlaybackSettings(sound);
        settings.oneShot = padOneShotParameters_[pad]->load() >= 0.5f;
        const auto& bypass = padBypassParameters_[pad];
        // Read cached atomics directly: no string construction, model mutation,
        // or allocation on the audio thread. Automation preserves knob values.
        settings.filterEnabled = padEnableParameters_[pad][0]->load() >= 0.5f && bypass[0]->load() < 0.5f;
        settings.highPassEnabled = bypass[1]->load() < 0.5f;
        settings.driveEnabled = sound.driveEnabled && bypass[2]->load() < 0.5f;
        settings.crush = bypass[3]->load() >= 0.5f ? 0.0f : padControlParameters_[pad][8]->load();
        settings.gain = padControlParameters_[pad][0]->load();
        settings.pan = padControlParameters_[pad][1]->load();
        settings.pitchSemitones = padControlParameters_[pad][2]->load();
        settings.fineCents = padControlParameters_[pad][3]->load();
        settings.highPass = padControlParameters_[pad][4]->load();
        settings.cutoff = padControlParameters_[pad][5]->load();
        settings.resonance = padControlParameters_[pad][6]->load();
        settings.compression = padControlParameters_[pad][7]->load();
        settings.driveGainDb = padControlParameters_[pad][9]->load();
        settings.auxGain = padControlParameters_[pad][10]->load();
        settings.room = padControlParameters_[pad][11]->load();
        settings.reverb = padControlParameters_[pad][12]->load();
        settings.distortionMix = padControlParameters_[pad][13]->load();
        settings.damp = padControlParameters_[pad][14]->load();
        settings.attackSeconds = padControlParameters_[pad][15]->load();
        settings.attackNormalized = settings.attackSeconds;
        settings.decaySeconds = padControlParameters_[pad][16]->load();
        settings.sustainLevel = padControlParameters_[pad][17]->load();
        settings.releaseSeconds = padControlParameters_[pad][18]->load();
        // Old own-format projects used this field for an insert mix. Keep that
        // route on recall; a changed Aux3 control explicitly selects the send.
        settings.independentDistortion = sound.independentDistortion
            || settings.distortionMix != sound.distortionMix;
        audioEngine_.setPadSettings(pad, settings);
    }
    auto masterSettings = bsl::makeMasterPlaybackSettings(
        state.master, parameters_.getRawParameterValue("masterGain")->load());
    masterSettings.roomReturn = parameters_.getRawParameterValue("masterRoomReturn")->load();
    masterSettings.reverbReturn = parameters_.getRawParameterValue("masterReverbReturn")->load();
    masterSettings.cutoff = parameters_.getRawParameterValue("masterCutoff")->load();
    masterSettings.resonance = parameters_.getRawParameterValue("masterResonance")->load();
    masterSettings.crush = parameters_.getRawParameterValue("masterCrush")->load();
    masterSettings.compression = parameters_.getRawParameterValue("masterCompression")->load();
    masterSettings.filterEnabled = parameters_.getRawParameterValue("masterFilterEnabled")->load() >= 0.5f;
    masterSettings.distortionDrive = parameters_.getRawParameterValue("masterDistortionDrive")->load();
    audioEngine_.setMasterSettings(masterSettings);
    audioEngine_.setModuleEnables(state.global.auxEnabled, state.global.masterEnabled);
    audioEngine_.beginBlock(scratch_, static_cast<std::size_t>(samplesInBlock));
    std::size_t audioCursor = 0;
    const auto advanceAudio = [&](int offset, bool finishBlock = false) {
        const auto requested = static_cast<std::size_t>(std::clamp(offset, 0, samplesInBlock));
        const auto target = finishBlock ? requested : bsl::AudioEngine::eventRenderCursor(audioCursor, requested);
        if (state.global.samplerEnabled && target > audioCursor)
            audioEngine_.renderRange(scratch_, audioCursor, target);
        audioCursor = target;
    };
    auto input = incomingMidi_.begin();
    const auto inputEnd = incomingMidi_.end();
    const auto consumeInputThrough = [&](int offset) {
        while (input != inputEnd && (*input).samplePosition <= offset)
        {
            const auto metadata = *input++;
            const auto message = metadata.getMessage();
            if ((message.isNoteOn() || message.isNoteOff())
                && state.padIndexForInputMidiNote(static_cast<std::uint8_t>(message.getNoteNumber())))
            {
                // Native drum input is forwarded even with the sampler bypassed.
                // Its fixed input note is independent of the editable output map.
                auto forwarded = message;
                if (state.global.midiChannel != 0)
                    forwarded.setChannel(state.global.midiChannel);
                auto& inputGate = inputMidiGates_[static_cast<std::size_t>(forwarded.getChannel() - 1)]
                                                 [static_cast<std::size_t>(message.getNoteNumber())];
                if (message.isNoteOn() && inputGate != 1)
                    for (auto& lane : sequencerMidiChannels_)
                    {
                        auto& channel = lane[static_cast<std::size_t>(message.getNoteNumber())];
                        if (channel == forwarded.getChannel())
                        {
                            midi.addEvent(juce::MidiMessage::noteOff(channel, message.getNoteNumber(),
                                message.getVelocity()), metadata.samplePosition);
                            channel = 0;
                            break; // Native input replaces only the first matching lane.
                        }
                    }
                if (message.isNoteOn() && inputGate == 1)
                    midi.addEvent(juce::MidiMessage::noteOff(forwarded.getChannel(),
                        message.getNoteNumber(), message.getVelocity()), metadata.samplePosition);
                if (message.isNoteOn() || inputGate == 1)
                    midi.addEvent(forwarded, metadata.samplePosition);
                inputGate = message.isNoteOn() ? 1 : 0;
            }
            if (!state.global.samplerEnabled)
                continue;
            if (message.isAllSoundOff() || message.isAllNotesOff())
            {
                advanceAudio(metadata.samplePosition);
                if (message.isAllSoundOff()) audioEngine_.endBlock(scratch_);
                audioEngine_.stopMidiChannel(static_cast<std::uint8_t>(message.getChannel()),
                                             message.isAllSoundOff());
                continue;
            }
            if (!message.isNoteOn() && !message.isNoteOff())
                continue;
            if (const auto pad = state.padIndexForInputMidiNote(static_cast<std::uint8_t>(message.getNoteNumber())))
            {
                if (message.isNoteOff() && !audioEngine_.acceptsNoteOff(
                        static_cast<std::uint8_t>(36 + *pad), static_cast<std::uint8_t>(message.getChannel())))
                    continue;
                advanceAudio(metadata.samplePosition);
                if (message.isNoteOn())
                {
                    audioEngine_.noteOn(static_cast<std::uint8_t>(36 + *pad),
                                        samplerVelocity(message.getVelocity()),
                                        0, true, static_cast<std::uint8_t>(message.getChannel()));
                }
                else
                    audioEngine_.noteOff(static_cast<std::uint8_t>(36 + *pad),
                                         static_cast<std::uint8_t>(message.getChannel()));
            }
        }
    };
    int auditionStart1, auditionCount1, auditionStart2, auditionCount2;
    auditionFifo_.prepareToRead(auditionFifo_.getNumReady(),
                               auditionStart1, auditionCount1, auditionStart2, auditionCount2);
    const auto playAuditions = [&](int start, int count) {
        if (!state.global.samplerEnabled) return;
        for (int i = start; i < start + count; ++i)
        {
            const auto& audition = pendingTriggers_[static_cast<std::size_t>(i)];
            audioEngine_.noteOn(static_cast<std::uint8_t>(36 + audition.pad), audition.velocity, 0, false);
        }
    };
    playAuditions(auditionStart1, auditionCount1);
    playAuditions(auditionStart2, auditionCount2);
    auditionFifo_.finishedRead(auditionCount1 + auditionCount2);

    const auto playSequencerFrame = [&](const bsl::TransportFrame& playbackFrame,
                                         std::size_t patternIndex, int baseOffset) {
        const auto& plans = playbackPlans_[static_cast<std::size_t>(snapshotIndex)];
        const auto plan = patternIndex < plans.size()
            ? std::span<const bsl::PlaybackStep>(plans[patternIndex]) : std::span<const bsl::PlaybackStep>();
        bsl::PlaybackCursor cursor;
        while (!cursor.exhausted)
        {
            const auto count = sequencerPlayback_.renderBatch(state, playbackFrame, patternIndex, plan,
                                                               sequencerEvents_, cursor);
            for (std::size_t index = 0; index < count; ++index)
            {
                const auto& event = sequencerEvents_[index].event;
                const int offset = event.sampleOffset + baseOffset;
                const auto samplerPad = state.padIndexForInputMidiNote(
                    state.kit.pads[event.padIndex].samplerNote);
                consumeInputThrough(offset);
                advanceAudio(offset);
                auto& midiChannel = sequencerMidiChannels_[sequencerEvents_[index].laneIndex][event.note];
                if (event.velocity == 0)
                {
                    // Forced stop releases every scheduled lane, including
                    // one whose ordinary off was replaced by incoming MIDI.
                    if (midiChannel != 0 || !playbackFrame.playing)
                        midi.addEvent(juce::MidiMessage::noteOff(event.channel, event.note,
                            static_cast<juce::uint8>(sequencerEvents_[index].releaseVelocity)), offset);
                    midiChannel = 0;
                    if (samplerPad)
                        audioEngine_.sequencerNoteOff(static_cast<std::uint8_t>(36 + *samplerPad),
                                                      sequencerEvents_[index].laneIndex);
                }
                else
                {
                    auto& inputGate = inputMidiGates_[event.channel - 1][event.note];
                    if (inputGate == 1)
                    {
                        midi.addEvent(juce::MidiMessage::noteOff(event.channel, event.note,
                            static_cast<juce::uint8>(event.velocity)), offset);
                        inputGate = 2;
                    }
                    midi.addEvent(juce::MidiMessage::noteOn(event.channel, event.note,
                        static_cast<juce::uint8>(event.velocity)), offset);
                    midiChannel = event.channel;
                    const auto& hit = sequencerEvents_[index];
                    publishPlaybackActivity({ state.patterns[patternIndex].runtimeId,
                        hit.laneIndex, hit.beatIndex, hit.sliceIndex, event.padIndex,
                        audioActivityFrame_ + static_cast<std::uint64_t>(offset),
                        activityEpoch_.load(std::memory_order_relaxed) });
                    if (state.global.samplerEnabled && samplerPad)
                        audioEngine_.sequencerNoteOn(static_cast<std::uint8_t>(36 + *samplerPad),
                                                     samplerVelocity(event.velocity), sequencerEvents_[index].laneIndex);
                }
            }
        }
        // Visual intervals are scanned only after the audible plan is complete.
        // This leaves native equal-time MIDI/note ownership order bit-identical
        // and gives real hits priority if the bounded UI queue is nearly full.
        const auto& visualPlans = visualSlicePlans_[static_cast<std::size_t>(snapshotIndex)];
        const auto visualPlan = patternIndex < visualPlans.size()
            ? std::span<const bsl::VisualSliceStep>(visualPlans[patternIndex])
            : std::span<const bsl::VisualSliceStep>();
        bsl::VisualSliceCursor visualCursor;
        while (!visualCursor.exhausted)
        {
            const auto count = bsl::SequencerPlayback::renderVisualBatch(
                state, playbackFrame, patternIndex, visualPlan, visualSliceEvents_, visualCursor);
            for (std::size_t index = 0; index < count; ++index)
            {
                const auto& interval = visualSliceEvents_[index];
                const int offset = interval.sampleOffset + baseOffset;
                const PlaybackActivity activity { state.patterns[patternIndex].runtimeId,
                    interval.laneIndex, interval.beatIndex, interval.sliceIndex, 0,
                    audioActivityFrame_ + static_cast<std::uint64_t>(offset),
                    activityEpoch_.load(std::memory_order_relaxed), false,
                    audioActivityFrame_ + static_cast<std::uint64_t>(baseOffset + interval.endSampleOffset) };
                auto& previous = lastVisualActivities_[interval.laneIndex];
                const auto endDifference = std::max(activity.endFrame, previous.endFrame)
                    - std::min(activity.endFrame, previous.endFrame);
                // A held sector needs one notification, not one per audio block.
                // Re-publish changed timing and editor refreshes; tolerate the
                // one-sample rounding variation in block-relative endpoints.
                if (activity.pattern != previous.pattern || activity.epoch != previous.epoch
                    || activity.beat != previous.beat || activity.slice != previous.slice
                    || endDifference > 1)
                    if (publishPlaybackActivity(activity)) previous = activity;
            }
        }
    };
    if (resetRequested || !midiPlaying || midiDiscontinuity)
    {
        auto stoppedFrame = frame;
        stoppedFrame.playing = false;
        playSequencerFrame(stoppedFrame, 0, 0);
    }

    for (std::size_t segmentIndex = 0; segmentIndex < segmentCount; ++segmentIndex)
    {
        const auto& segment = renderSegments_[segmentIndex];
        const auto pattern = findPattern(segment.patternId);
        if (pattern == state.patterns.end()) continue;
        const auto patternIndex = static_cast<std::size_t>(std::distance(state.patterns.begin(), pattern));
        auto segmentFrame = frame;
        segmentFrame.absoluteSampleStart += segment.sampleOffset;
        segmentFrame.blockSize = segment.sampleCount;
        segmentFrame.patternPhaseQuarterNotes = segment.phaseQuarterNotes;
        segmentFrame.patternOriginQuarterNotes = segment.originQuarterNotes;
        if (std::isfinite(segmentFrame.quarterNotePosition))
        {
            const double samplesPerQuarter = segmentFrame.sampleRate * 60.0 / segmentFrame.bpm;
            segmentFrame.quarterNotePosition += static_cast<double>(segment.sampleOffset) / samplesPerQuarter;
        }
        playSequencerFrame(segmentFrame, patternIndex, segment.sampleOffset);
    }
    consumeInputThrough(samplesInBlock);
    advanceAudio(samplesInBlock, true);
    audioEngine_.endBlock(scratch_);
    audioActivityFrame_ += static_cast<std::uint64_t>(samplesInBlock);
    activityFrame_.store(audioActivityFrame_, std::memory_order_release);

    const auto publishPeak = [](std::atomic<float>& meter, float peak) {
        if (!std::isfinite(peak)) return;
        auto previous = meter.load(std::memory_order_relaxed);
        while (previous < peak && !meter.compare_exchange_weak(previous, peak, std::memory_order_relaxed)) {}
    };
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
    {
        if (state.global.samplerEnabled)
            publishPeak(padPeaks_[pad], audioEngine_.padPeaks()[pad]);
        const auto rms = state.global.samplerEnabled ? audioEngine_.padGlowRms(pad) : 0.0f;
        padGlowRms_[pad].store(std::isfinite(rms) ? rms : 0.0f, std::memory_order_relaxed);
    }
    for (std::size_t channel = 0; channel < 2; ++channel)
    {
        float peak = 0.0f;
        for (int frameIndex = 0; frameIndex < samplesInBlock; ++frameIndex)
            peak = std::max(peak, std::abs(scratch_[channel][static_cast<std::size_t>(frameIndex)]));
        publishPeak(outputPeaks_[channel], peak);
    }
    buffer.clear();
    // JUCE packs only enabled buses into the callback buffer. The engine's
    // scratch channels retain fixed logical bus positions, so copy by bus.
    for (int bus = 0; bus < getBusCount(false); ++bus)
        for (int channel = 0; channel < getChannelCountOfBus(false, bus); ++channel)
        {
            const int destination = getChannelIndexInProcessBlockBuffer(false, bus, channel);
            const int source = bus * 2 + channel;
            if (destination < buffer.getNumChannels() && source < totalOutputChannels)
                buffer.copyFrom(destination, 0, scratch_[static_cast<std::size_t>(source)].data(), samplesInBlock);
        }
    if (frame.playing)
    {
        fallbackSamplePosition_.store(frame.absoluteSampleStart + samplesInBlock);
        if (std::isfinite(frame.bpm) && frame.bpm > 0.0
            && std::isfinite(frame.sampleRate) && frame.sampleRate > 0.0)
        {
            // Anchor each constant-tempo span to integer samples instead of
            // accumulating rounding error once per callback.
            if (fallbackTempo_ != frame.bpm || fallbackClockRate_ != frame.sampleRate)
            {
                fallbackTempoOrigin_ = fallbackQuarterNotePosition_;
                fallbackTempoFrames_ = 0;
                fallbackTempo_ = frame.bpm;
                fallbackClockRate_ = frame.sampleRate;
            }
            fallbackTempoFrames_ += samplesInBlock;
            fallbackQuarterNotePosition_ = fallbackTempoOrigin_
                + static_cast<double>(fallbackTempoFrames_) / frame.sampleRate * frame.bpm / 60.0;
        }
    }
    readingStateIndex_.store(-1, std::memory_order_seq_cst);
}

void BeatScholarLinuxProcessor::getStateInformation(juce::MemoryBlock& destination)
{
    auto state = projectEditor_.state();
    copyParameterValuesToState(state);
    // MIDI switches run even with the editor closed. Save the executed
    // selection, not merely its pending UI notification or a queued trigger.
    const auto pendingUi = pendingUiPattern_.load(std::memory_order_acquire);
    const auto activeId = audioPattern_.load(std::memory_order_acquire);
    const auto active = std::find_if(state.patterns.begin(), state.patterns.end(),
        [activeId](const auto& pattern) { return pattern.runtimeId == activeId; });
    // A structural UI edit can select a new pattern before timer publication.
    // Preserve that newer selection instead of restoring the previous audio ID.
    if (pendingUi == 0 && active != state.patterns.end()
        && state.patterns[state.activePattern].runtimeId == lastPublishedActivePattern_)
        state.activePattern = static_cast<std::size_t>(std::distance(state.patterns.begin(), active));
    destination = bsl::statecodec::encode(state);
}

void BeatScholarLinuxProcessor::setStateInformation(const void* data, int size)
{
    if (data == nullptr || size <= 0)
        return;
    auto restored = projectEditor_.state();
    if (!bsl::statecodec::decode(data, static_cast<std::size_t>(size), restored)
        || !validEmbeddedAudio(restored.kit))
        return;
    projectEditor_ = bsl::ProjectEditor(std::move(restored));
    syncParametersFromProject();
    suspendProcessing(true);
    loadBuiltInPreviewKit();
    loadFactorySamples();
    suspendProcessing(false);
    markProjectDirty();
    publishProjectStateIfNeeded();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
}

void BeatScholarLinuxProcessor::copyParameterValuesToState(bsl::ProjectState& state) const
{
    state.global.swingPercent = parameters_.getRawParameterValue("swing")->load();
    state.global.swingReference = static_cast<bsl::SwingReference>(static_cast<int>(parameters_.getRawParameterValue("swingReference")->load()));
    state.global.beatsPerMinute = parameters_.getRawParameterValue("bpm")->load();
    state.global.multiOutput = wrapperType != juce::AudioProcessor::wrapperType_Standalone
        && parameters_.getRawParameterValue("routing")->load() >= 0.5f;
    state.master.filterEnabled = parameters_.getRawParameterValue("masterFilterEnabled")->load() >= 0.5f;
    state.master.cutoff = parameters_.getRawParameterValue("masterCutoff")->load();
    state.master.resonance = parameters_.getRawParameterValue("masterResonance")->load();
    state.master.crush = parameters_.getRawParameterValue("masterCrush")->load();
    state.master.compression = parameters_.getRawParameterValue("masterCompression")->load();
    state.master.gain = parameters_.getRawParameterValue("masterGain")->load();
    state.master.roomReturn = parameters_.getRawParameterValue("masterRoomReturn")->load();
    state.master.reverbReturn = parameters_.getRawParameterValue("masterReverbReturn")->load();
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
    {
        auto& sound = state.kit.pads[pad];
        sound.oneShot = padOneShotParameters_[pad]->load() >= 0.5f;
        for (std::size_t effect = 0; effect < padEnableMembers.size(); ++effect)
            sound.*padEnableMembers[effect] = padEnableParameters_[pad][effect]->load() >= 0.5f;
        sound.distortionDrive = parameters_.getRawParameterValue("masterDistortionDrive")->load();
        const auto& bypass = padBypassParameters_[pad];
        sound.gain = padControlParameters_[pad][0]->load();
        sound.pan = padControlParameters_[pad][1]->load();
        // Preserve imported precision when the host value still represents
        // that saved value; only actual automation should replace it.
        for (std::size_t control = 2; control < 19; ++control)
        {
            auto& value = sound.*padControlMembers[control];
            const auto* parameter = parameters_.getParameter(padControlId(pad, control));
            const auto represented = parameter->convertFrom0to1(parameter->convertTo0to1(
                control == 15 && value == 0.0f ? sound.attackNormalized : value));
            const auto automated = padControlParameters_[pad][control]->load();
            if (automated != represented)
            {
                if (control == 13) sound.independentDistortion = true;
                value = automated;
                if (control == 15) sound.attackNormalized = automated;
            }
        }
        sound.lpfBypass = bypass[0]->load() >= 0.5f;
        sound.hpfBypass = bypass[1]->load() >= 0.5f;
        sound.driveBypass = bypass[2]->load() >= 0.5f;
        sound.crushBypass = bypass[3]->load() >= 0.5f;
    }
}

void BeatScholarLinuxProcessor::syncParametersFromProject()
{
    auto& state = projectEditor_.state();
    if (wrapperType == juce::AudioProcessor::wrapperType_Standalone)
        state.global.multiOutput = false;
    if (auto* swing = parameters_.getParameter("swing"))
        swing->setValueNotifyingHost(swing->convertTo0to1(static_cast<float>(state.global.swingPercent)));
    auto* reference = parameters_.getParameter("swingReference");
    reference->setValueNotifyingHost(reference->convertTo0to1(static_cast<float>(state.global.swingReference)));
    if (auto* bpm = parameters_.getParameter("bpm"))
        bpm->setValueNotifyingHost(bpm->convertTo0to1(static_cast<float>(state.global.beatsPerMinute)));
    if (auto* routing = parameters_.getParameter("routing"))
        routing->setValueNotifyingHost(state.global.multiOutput ? 1.0f : 0.0f);
    if (auto* master = parameters_.getParameter("masterGain"))
        master->setValueNotifyingHost(master->convertTo0to1(state.master.gain));
    if (auto* room = parameters_.getParameter("masterRoomReturn"))
        room->setValueNotifyingHost(state.master.roomReturn);
    if (auto* reverb = parameters_.getParameter("masterReverbReturn"))
        reverb->setValueNotifyingHost(state.master.reverbReturn);
    parameters_.getParameter("masterDistortionDrive")->setValueNotifyingHost(state.kit.pads[0].distortionDrive);
    parameters_.getParameter("masterFilterEnabled")->setValueNotifyingHost(state.master.filterEnabled ? 1.0f : 0.0f);
    parameters_.getParameter("masterCutoff")->setValueNotifyingHost(state.master.cutoff);
    parameters_.getParameter("masterResonance")->setValueNotifyingHost(state.master.resonance);
    parameters_.getParameter("masterCrush")->setValueNotifyingHost(state.master.crush);
    parameters_.getParameter("masterCompression")->setValueNotifyingHost(state.master.compression);
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
    {
        const auto& sound = state.kit.pads[pad];
        parameters_.getParameter("pad" + juce::String(static_cast<int>(pad + 1)) + "OneShot")
            ->setValueNotifyingHost(sound.oneShot ? 1.0f : 0.0f);
        for (int control = 0; control < 19; ++control)
        {
            auto* parameter = parameters_.getParameter(padControlId(pad, control));
            parameter->setValueNotifyingHost(parameter->convertTo0to1(control == 15 && sound.attackSeconds == 0.0f
                ? sound.attackNormalized : sound.*padControlMembers[control]));
        }
        for (std::size_t effect = 0; effect < padEnableMembers.size(); ++effect)
            parameters_.getParameter(padEnableId(pad, effect))->setValueNotifyingHost(
                sound.*padEnableMembers[effect] ? 1.0f : 0.0f);
        const std::array bypass { sound.lpfBypass, sound.hpfBypass, sound.driveBypass, sound.crushBypass };
        for (std::size_t effect = 0; effect < bypass.size(); ++effect)
            parameters_.getParameter(padBypassId(pad, effect))
                ->setValueNotifyingHost(bypass[effect] ? 1.0f : 0.0f);
    }
}

void BeatScholarLinuxProcessor::triggerPad(std::size_t pad, float velocity) noexcept
{
    if (pad >= bsl::padCount || !std::isfinite(velocity) || velocity <= 0.0f) return;
    int start1, count1, start2, count2;
    auditionFifo_.prepareToWrite(1, start1, count1, start2, count2);
    const PadAudition audition { static_cast<std::uint8_t>(pad), std::min(velocity, 1.0f) };
    if (count1 > 0) pendingTriggers_[static_cast<std::size_t>(start1)] = audition;
    if (count2 > 0) pendingTriggers_[static_cast<std::size_t>(start2)] = audition;
    auditionFifo_.finishedWrite(count1 + count2);
}

void BeatScholarLinuxProcessor::stopStandalone() noexcept
{
    standalonePlaying_.store(false);
    resetRequest_.request();
}

bool BeatScholarLinuxProcessor::supportsDecodedSample(std::int64_t frames, unsigned int channels) noexcept
{
    if (frames <= 0 || channels == 0 || frames > std::numeric_limits<int>::max()) return false;
    const auto storedChannels = std::min(2u, channels);
    return static_cast<std::uint64_t>(frames)
        <= maximumDecodedSampleBytes / (sizeof(float) * storedChannels);
}

bool BeatScholarLinuxProcessor::installSampleBytes(std::size_t pad, const void* data, std::size_t size,
                                                    double sampleRate,
                                                    std::optional<std::size_t> layer)
{
    if (pad >= bsl::padCount || (layer && *layer >= 2)) return false;
    auto sample = decodeSampleBytes(data, size);
    if (!sample) return false;
    if (sampleRate > 0.0) sample->sampleRate = sampleRate;
    if (layer)
        audioEngine_.setPadLayerSample(pad, *layer, std::move(*sample));
    else
        audioEngine_.setPadSample(pad, std::move(*sample));
    return true;
}

juce::Result BeatScholarLinuxProcessor::loadCustomSample(std::size_t pad, const juce::File& file)
{
    if (pad >= bsl::padCount || !file.existsAsFile() || file.getSize() <= 0)
        return juce::Result::fail("Could not read sample");
    if (file.getSize() > static_cast<juce::int64>(bsl::statecodec::maximumEmbeddedSampleBytes))
        return juce::Result::fail("Sample exceeds the 128 MiB project storage limit");
    juce::MemoryBlock bytes;
    if (!file.loadFileAsData(bytes))
        return juce::Result::fail("Could not read sample");
    if (!bsl::statecodec::canReplaceEmbeddedSample(projectEditor_.state().kit, pad, bytes.getSize()))
        return juce::Result::fail("Custom sample storage limit reached (128 MiB per project)");
    suspendProcessing(true);
    const bool installed = installSampleBytes(pad, bytes.getData(), bytes.getSize());
    suspendProcessing(false);
    if (!installed)
        return juce::Result::fail("Could not decode sample audio (128 MiB decoded limit)");
    projectEditor_.checkpoint();
    auto& state = projectEditor_.state().kit.pads[pad];
    state.customSamples[0].sampleRate = 0.0;
    state.customSamples[0].name = file.getFileName().toStdString();
    state.customSamples[0].sha256 = juce::SHA256(bytes).toHexString().toStdString();
    state.customSamples[0].base64 = juce::Base64::toBase64(bytes.getData(), bytes.getSize()).toStdString();
    state.customSamples[1].clear();
    state.customSampleLayered = false;
    markProjectDirty();
    publishProjectStateIfNeeded();
    return juce::Result::ok();
}

bool BeatScholarLinuxProcessor::setFactorySample(std::size_t pad, std::size_t layer,
                                                  const juce::String& sampleId)
{
    if (pad >= bsl::padCount || layer >= 2 || (layer == 1 && pad > 1)
        || (sampleId.isNotEmpty() && juce::File(sampleId).getFileName() != sampleId))
        return false;
    const auto file = bsl::dataRoot().getChildFile("Factory/Samples")
                          .getChildFile(sampleId);
    if (sampleId.isNotEmpty() && !file.existsAsFile())
        return false;
    projectEditor_.checkpoint();
    auto& state = projectEditor_.state().kit.pads[pad];
    if (state.customSampleLayered)
    {
        state.customSamples[layer].clear();
        if (state.customSamples[0].empty() && state.customSamples[1].empty())
            state.customSampleLayered = false;
    }
    else
    {
        state.customSamples[0].clear();
        state.customSamples[1].clear();
    }
    state.factorySampleIds[layer] = sampleId.toStdString();
    if (pad > 1)
        state.factorySampleIds[1].clear();
    suspendProcessing(true);
    loadBuiltInPreviewKit(pad);
    loadFactorySamples(pad);
    suspendProcessing(false);
    markProjectDirty();
    publishProjectStateIfNeeded();
    return true;
}

void BeatScholarLinuxProcessor::clearCustomSample(std::size_t pad)
{
    if (pad >= bsl::padCount)
        return;
    projectEditor_.checkpoint();
    auto& state = projectEditor_.state().kit.pads[pad];
    state.customSamples[0].clear();
    state.customSamples[1].clear();
    state.customSampleLayered = false;
    suspendProcessing(true);
    loadBuiltInPreviewKit(pad);
    loadFactorySamples(pad);
    suspendProcessing(false);
    markProjectDirty();
    publishProjectStateIfNeeded();
}

bool BeatScholarLinuxProcessor::loadPresetFile(const juce::File& file)
{
    if (!readableStateFile(file))
        return false;
    auto restored = projectEditor_.state();
    juce::MemoryBlock bytes;
    if (!file.loadFileAsData(bytes))
        return false;
    const bool hostEnvelope = bytes.getSize() >= 4
                              && std::memcmp(bytes.getData(), "BSLX", 4) == 0;
    const auto json = hostEnvelope ? juce::String {}
        : juce::String::fromUTF8(static_cast<const char*>(bytes.getData()), static_cast<int>(bytes.getSize()));
    const bool loaded = hostEnvelope
        ? bsl::statecodec::decode(bytes.getData(), bytes.getSize(), restored)
        : (file.hasFileExtension("bslpreset")
               ? bsl::statecodec::decodePresetJson(json, restored)
               : bsl::statecodec::importLegacyPresetJson(json, restored));
    if (!loaded)
        return false;
    // Resolve the displayed kit identity without reloading or replacing the
    // sampler settings embedded in this preset. Native state keeps its path.
    if (!hostEnvelope && !file.hasFileExtension("bslpreset"))
    {
        restored.ui.kitFile = legacyPresetKitFile(json).toStdString();
        // Original factory preset navigation retains the application's MIDI
        // display and theme choices; legacy musical presets do not carry them.
        const auto& ui = projectEditor_.state().ui;
        restored.ui.midiFlats = ui.midiFlats;
        restored.ui.middleCOctave = ui.middleCOctave;
        restored.ui.midiNoteNames = ui.midiNoteNames;
        restored.ui.darkMode = ui.darkMode;
        const auto& global = projectEditor_.state().global;
        restored.global.sequencerEnabled = global.sequencerEnabled;
        restored.global.samplerEnabled = global.samplerEnabled;
        restored.global.auxEnabled = global.auxEnabled;
        restored.global.masterEnabled = global.masterEnabled;
    }
    const bool preserveKit = projectEditor_.state().global.kitLocked;
    auto current = projectEditor_.state();
    copyParameterValuesToState(current);
    const auto preservedKit = current.kit;
    if (preserveKit)
    {
        restored.kit = preservedKit;
        restored.ui.kitFile = current.ui.kitFile;
        restored.global.kitLocked = true;
    }
    if (!validEmbeddedAudio(restored.kit)) return false;
    restored.ui.presetFile = file.getFullPathName().toStdString();
    projectEditor_ = bsl::ProjectEditor(std::move(restored));
    syncParametersFromProject();
    suspendProcessing(true);
    loadBuiltInPreviewKit();
    loadFactorySamples();
    suspendProcessing(false);
    markProjectDirty();
    publishProjectStateIfNeeded();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
    return true;
}

bool BeatScholarLinuxProcessor::savePresetFile(const juce::File& file)
{
    auto state = projectEditor_.state();
    copyParameterValuesToState(state);
    state.ui.presetFile = file.getFullPathName().toStdString();
    const auto json = bsl::statecodec::encodePresetJson(state);
    if (json.isEmpty() || !file.replaceWithText(json)) return false;
    projectEditor_.state().ui.presetFile = state.ui.presetFile;
    markProjectDirty();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
    return true;
}

bool BeatScholarLinuxProcessor::loadKitFile(const juce::File& file)
{
    if (!readableStateFile(file))
        return false;
    auto kit = projectEditor_.state().kit;
    auto master = projectEditor_.state().master;
    const auto json = file.loadFileAsString();
    const bool loaded = file.hasFileExtension("bslkit")
                            ? bsl::statecodec::decodeKitJson(json, kit, master)
                            : bsl::statecodec::importLegacyKitJson(json, kit, master);
    if (!loaded || !validEmbeddedAudio(kit))
        return false;
    // Capture the audible host-automated values before replacing the kit.
    // This also prevents a kit load from resetting unrelated global automation.
    copyParameterValuesToState(projectEditor_.state());
    projectEditor_.checkpoint(bsl::HistoryParameters::kit);
    projectEditor_.state().kit = std::move(kit);
    projectEditor_.state().master = master;
    projectEditor_.state().ui.kitFile = file.getFullPathName().toStdString();
    syncParametersFromProject();
    suspendProcessing(true);
    loadBuiltInPreviewKit();
    loadFactorySamples();
    suspendProcessing(false);
    markProjectDirty();
    publishProjectStateIfNeeded();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
    return true;
}

bool BeatScholarLinuxProcessor::saveKitFile(const juce::File& file)
{
    auto state = projectEditor_.state();
    copyParameterValuesToState(state);
    const auto json = bsl::statecodec::encodeKitJson(state.kit, state.master);
    if (json.isEmpty() || !file.replaceWithText(json)) return false;
    projectEditor_.state().ui.kitFile = file.getFullPathName().toStdString();
    markProjectDirty();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
    return true;
}

void BeatScholarLinuxProcessor::resetPresetToInit()
{
    auto current = projectEditor_.state();
    copyParameterValuesToState(current);
    auto initialized = bsl::ProjectState::makeMainInit();

    // Display preferences are application choices, not preset content.
    initialized.ui.selectedPad = current.ui.selectedPad;
    initialized.ui.darkMode = current.ui.darkMode;
    initialized.ui.midiNoteNames = current.ui.midiNoteNames;
    initialized.ui.midiFlats = current.ui.midiFlats;
    initialized.ui.middleCOctave = current.ui.middleCOctave;

    // Main Init replaces musical content while retaining live performance controls.
    initialized.randomizer = std::move(current.randomizer);
    initialized.ui.randomizerFile = std::move(current.ui.randomizerFile);
    initialized.global.quantization = current.global.quantization;
    initialized.global.midiChannel = current.global.midiChannel;
    initialized.global.sequencerEnabled = current.global.sequencerEnabled;
    initialized.global.samplerEnabled = current.global.samplerEnabled;
    initialized.global.auxEnabled = current.global.auxEnabled;
    initialized.global.masterEnabled = current.global.masterEnabled;
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
    {
        initialized.kit.pads[pad].muted = current.kit.pads[pad].muted;
        initialized.kit.pads[pad].solo = current.kit.pads[pad].solo;
    }
    if (current.global.kitLocked)
    {
        initialized.kit = std::move(current.kit);
        initialized.ui.kitFile = std::move(current.ui.kitFile);
        initialized.global.kitLocked = true;
    }

    // Main preset loads replace the undo domain; Init follows the same scope.
    projectEditor_ = bsl::ProjectEditor(std::move(initialized));
    syncParametersFromProject();
    suspendProcessing(true);
    loadBuiltInPreviewKit();
    loadFactorySamples();
    suspendProcessing(false);
    markProjectDirty();
    publishProjectStateIfNeeded();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
}

void BeatScholarLinuxProcessor::resetKitToInit()
{
    auto initialized = bsl::ProjectState::makeMainInit();
    // The sampler's Init cache is populated after the initial Clear SvN load.
    // Use the owner's local factory kit, then apply the sampler initializer's
    // four overrides. Keep the neutral Main Init fallback without factory data.
    const auto kitFile = bsl::dataRoot().getChildFile("Factory/Kits/Classic/Clear SvN.json");
    auto kit = initialized.kit;
    auto master = initialized.master;
    if (readableStateFile(kitFile)
        && bsl::statecodec::importLegacyKitJson(kitFile.loadFileAsString(), kit, master)
        && validEmbeddedAudio(kit))
    {
        kit.pads[0].factorySampleIds[0] = initialized.kit.pads[0].factorySampleIds[0];
        kit.pads[0].driveGainDb = 0.0f;
        kit.pads[0].damp = 0.36f;
        kit.pads[5].highPass = bsl::normalizedPadHighPassCutoff(711.0f);
        initialized.kit = std::move(kit);
        initialized.master = master;
    }
    copyParameterValuesToState(projectEditor_.state());
    projectEditor_.checkpoint(bsl::HistoryParameters::kit);
    projectEditor_.state().kit = std::move(initialized.kit);
    projectEditor_.state().master = initialized.master;
    projectEditor_.state().ui.kitFile.clear();
    syncParametersFromProject();
    suspendProcessing(true);
    loadBuiltInPreviewKit();
    loadFactorySamples();
    suspendProcessing(false);
    markProjectDirty();
    publishProjectStateIfNeeded();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
}

void BeatScholarLinuxProcessor::resetRandomizerToInit()
{
    projectEditor_.checkpoint();
    projectEditor_.state().randomizer = bsl::RandomizerSettings::makeInitPreset();
    projectEditor_.state().ui.randomizerFile.clear();
    markProjectDirty();
    publishProjectStateIfNeeded();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
}

bool BeatScholarLinuxProcessor::loadRandomizerFile(const juce::File& file)
{
    if (!readableStateFile(file))
        return false;
    auto settings = projectEditor_.state().randomizer;
    const auto json = file.loadFileAsString();
    const bool loaded = file.hasFileExtension("bslrandom")
                            ? bsl::statecodec::decodeRandomizerJson(json, settings)
                            : bsl::statecodec::importLegacyRandomizerJson(json, settings);
    if (!loaded)
        return false;
    projectEditor_.checkpoint();
    projectEditor_.state().randomizer = std::move(settings);
    projectEditor_.state().ui.randomizerFile = file.getFullPathName().toStdString();
    markProjectDirty();
    publishProjectStateIfNeeded();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
    return true;
}

bool BeatScholarLinuxProcessor::saveRandomizerFile(const juce::File& file)
{
    const auto json = bsl::statecodec::encodeRandomizerJson(projectEditor_.state().randomizer);
    if (json.isEmpty() || !file.replaceWithText(json)) return false;
    projectEditor_.state().ui.randomizerFile = file.getFullPathName().toStdString();
    markProjectDirty();
    restoredStateRevision_.fetch_add(1, std::memory_order_release);
    return true;
}

void BeatScholarLinuxProcessor::loadFactoryDefaultsIfAvailable()
{
    // A fresh native instance opens the complete tutorial preset. Resolve it
    // from the owner's local factory content; never bundle commercial assets.
    const auto presetFile = bsl::dataRoot().getChildFile("Factory/Presets/Tutorial/This is Beat Scholar.json");
    if (readableStateFile(presetFile))
    {
        const auto json = presetFile.loadFileAsString();
        auto restored = projectEditor_.state();
        if (bsl::statecodec::importLegacyPresetJson(json, restored)
            && validEmbeddedAudio(restored.kit))
        {
            restored.ui.kitFile = legacyPresetKitFile(json).toStdString();
            restored.ui.presetFile = presetFile.getFullPathName().toStdString();
            projectEditor_ = bsl::ProjectEditor(std::move(restored));
            return;
        }
    }

    const auto& firstPad = projectEditor_.state().kit.pads.front();
    if (!firstPad.factorySampleIds.front().empty() || !firstPad.customSamples[0].base64.empty())
        return;
    const auto kitFile = bsl::dataRoot().getChildFile("Factory/Kits/Acoustic Power/Acoustic Power.json");
    if (!readableStateFile(kitFile))
        return;
    auto kit = projectEditor_.state().kit;
    auto master = projectEditor_.state().master;
    if (bsl::statecodec::importLegacyKitJson(kitFile.loadFileAsString(), kit, master)
        && validEmbeddedAudio(kit))
    {
        projectEditor_.state().kit = std::move(kit);
        projectEditor_.state().master = master;
    }
}

void BeatScholarLinuxProcessor::loadFactorySamples(std::optional<std::size_t> onlyPad)
{
    const auto samples = bsl::dataRoot().getChildFile("Factory/Samples");
    for (std::size_t pad = 0; pad < projectEditor_.state().kit.pads.size(); ++pad)
    {
        if (onlyPad && pad != *onlyPad) continue;
        const auto& state = projectEditor_.state().kit.pads[pad];
        const bool singleCustom = !state.customSampleLayered
                                  && !state.customSamples[0].base64.empty();
        if (singleCustom)
            continue;
        for (std::size_t layer = 0; layer < state.factorySampleIds.size(); ++layer)
        {
            if (state.customSampleLayered && !state.customSamples[layer].base64.empty())
                continue;
            const auto& id = state.factorySampleIds[layer];
            if (id.empty())
                continue;
            juce::MemoryBlock bytes;
            const auto file = samples.getChildFile(juce::String(id));
            if (file.getSize() > static_cast<juce::int64>(bsl::statecodec::maximumEmbeddedSampleBytes)
                || !file.loadFileAsData(bytes))
                continue;
            auto sample = decodeSampleBytes(bytes.getData(), bytes.getSize());
            if (sample) audioEngine_.setPadLayerSample(pad, layer, std::move(*sample));
        }
    }
}

void BeatScholarLinuxProcessor::loadBuiltInPreviewKit(std::optional<std::size_t> onlyPad)
{
    const double rate = getSampleRate() > 0.0 ? getSampleRate() : 48000.0;
    const auto length = static_cast<std::size_t>(rate * 0.22);
    for (std::size_t pad = 0; pad < bsl::padCount; ++pad)
    {
        if (onlyPad && pad != *onlyPad) continue;
        const auto& state = projectEditor_.state().kit.pads[pad];
        if (state.factorySampleIds[0].empty() && state.customSamples[0].base64.empty())
        {
            // An empty first layer must stay empty even when layer two is loaded.
            audioEngine_.setPadSample(pad, {});
            continue;
        }
        bsl::SampleData sample;
        sample.sampleRate = rate;
        sample.channels.resize(1);
        sample.channels.front().resize(length);
        const double frequency = 48.0 + static_cast<double>(pad) * 28.0;
        for (std::size_t frame = 0; frame < length; ++frame)
        {
            const double time = static_cast<double>(frame) / rate;
            const double envelope = std::exp(-time * (14.0 + static_cast<double>(pad) * 0.45));
            sample.channels.front()[frame] = static_cast<float>(std::sin(time * frequency * juce::MathConstants<double>::twoPi)
                                                                * envelope * 0.55);
        }
        audioEngine_.setPadSample(pad, std::move(sample));
    }

    for (std::size_t pad = 0; pad < projectEditor_.state().kit.pads.size(); ++pad)
    {
        if (onlyPad && pad != *onlyPad) continue;
        const auto& padState = projectEditor_.state().kit.pads[pad];
        const auto installEmbedded = [&](std::size_t layer, bool replacePad) {
            const auto& embedded = padState.customSamples[layer];
            const auto& encoded = embedded.base64.value();
            if (encoded.empty()) return;
            juce::MemoryBlock bytes;
            juce::MemoryOutputStream decoded(bytes, false);
            if (juce::Base64::convertFromBase64(decoded, juce::String(encoded)))
            {
                decoded.flush();
                installSampleBytes(pad, bytes.getData(), bytes.getSize(), embedded.sampleRate,
                                   replacePad ? std::optional<std::size_t>{}
                                              : std::optional<std::size_t>{ layer });
            }
        };
        if (padState.customSampleLayered)
        {
            installEmbedded(0, false);
            installEmbedded(1, false);
        }
        else
            installEmbedded(0, true);
    }
}

juce::AudioProcessorEditor* BeatScholarLinuxProcessor::createEditor()
{
    return new BeatScholarLinuxEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new BeatScholarLinuxProcessor();
}
