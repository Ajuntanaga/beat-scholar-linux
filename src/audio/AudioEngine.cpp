#include "core/PadPan.h"
#include "audio/AudioEngine.h"
#include "audio/CompressorPower.h"
#include "audio/DriveTaper.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace bsl {
namespace {

float saturate(float value, float gain)
{
    const float denominator = std::tanh(gain);
    return denominator > 0.0f ? std::tanh(value * gain) / denominator : value;
}

float parallelSaturate(float value, float mix, float gain)
{
    const float wet = saturate(value, gain);
    return value + (wet - value) * mix;
}

float distortionReturnGain(float amount)
{
    // Native return range: silence, +6 dB maximum, -12 dB midpoint.
    // Preserve the float skew and inverse order before downstream quantization.
    constexpr float maximum = 1.9952623844146729f;
    constexpr float skew = 0.3344777524471283f;
    return amount > 0.0f ? maximum * std::exp(std::log(amount) / skew) : 0.0f;
}

float auxiliarySendGain(float amount)
{
    // Native Aux1..Aux4 use a gain range with a -12 dB midpoint.
    // Preserve its float skew and inverse operation order; the algebraically
    // equivalent decibel taper rounds differently before nonlinear effects.
    constexpr float skew = 0.501716673374176f;
    return amount > 0.0f ? std::exp(std::log(amount) / skew) : 0.0f;
}

struct CrushParameters
{
    std::size_t holdFrames;
    float quantizationDivisor;
};

CrushParameters crushParameters(float amount)
{
    const auto fromNormalized = [](float value, float minimum, float maximum, float skew) {
        const float curved = value > 0.0f ? std::exp(std::log(value) / skew) : 0.0f;
        return minimum + (maximum - minimum) * curved;
    };
    const auto hold = static_cast<std::size_t>(
        fromNormalized(amount, 1.0f, 64.0f, 0.16730017960071564f));
    const auto bits = static_cast<int>(
        fromNormalized(1.0f - amount, 3.0f, 16.0f, 0.27023816108703613f));
    return { hold, bits < 16 ? std::ldexp(1.0f, bits) : 0.0f };
}

float crushQuantize(float value, float divisor)
{
    if (divisor == 0.0f)
        return value;
    const float quantized = std::nearbyint((value + 1.0f) * divisor * 0.5f);
    return (quantized + quantized) / divisor - 1.0f;
}


} // namespace

bool SampleData::isValid() const
{
    if (!std::isfinite(sampleRate) || sampleRate <= 0.0 || channels.empty()
        || channels.size() > 2 || channels.front().empty())
        return false;
    const auto expected = channels.front().size();
    return std::all_of(channels.begin(), channels.end(), [expected](const auto& channel) {
        return channel.size() == expected;
    });
}

std::size_t SampleData::length() const
{
    return channels.empty() ? 0 : channels.front().size();
}

PadPlaybackSettings makePadPlaybackSettings(const PadState& state) noexcept
{
    PadPlaybackSettings settings;
    settings.layerMix = state.layerMix;
    // The native layer Volume endpoint is +6 dB before the insert chain.
    // Pad volume and the 0.3 output trim follow compression.
    settings.gain = state.gain;
    settings.layerInputGain = 1.9952623844146729f; // Captured native float: 0x3fff64c2.
    settings.outputTrim = 0.3f;
    settings.pan = state.pan;
    settings.importedPanNormalized = state.importedPanNormalized;
    settings.attackSeconds = state.attackSeconds;
    settings.decaySeconds = state.decaySeconds;
    settings.sustainLevel = state.sustainLevel;
    settings.releaseSeconds = state.releaseSeconds;
    settings.attackNormalized = state.attackNormalized;
    settings.damp = state.damp;
    settings.pitchSemitones = state.pitchSemitones;
    settings.fineCents = state.fineCents;
    settings.highPass = state.highPass;
    settings.highPassEnabled = !state.hpfBypass;
    settings.cutoff = state.cutoff;
    settings.resonance = state.resonance;
    settings.filterEnabled = state.filterEnabled && !state.lpfBypass;
    settings.driveEnabled = state.driveEnabled && !state.driveBypass;
    settings.driveGainDb = state.driveGainDb;
    settings.nativeDriveInsert = state.nativeDriveInsert;
    settings.distortionMix = state.distortionMix;
    settings.independentDistortion = state.independentDistortion;
    settings.distortionDrive = state.distortionDrive;
    settings.compression = state.compression;
    settings.crush = state.crushBypass ? 0.0f : state.crush;
    settings.reverb = state.reverb;
    settings.room = state.room;
    settings.delay = state.delay;
    settings.auxGain = state.auxGain;
    settings.oneShot = state.oneShot;
    settings.mono = state.mono;
    settings.muted = state.muted;
    settings.solo = state.solo;
    return settings;
}

MasterPlaybackSettings makeMasterPlaybackSettings(const MasterState& state, float gain) noexcept
{
    MasterPlaybackSettings settings;
    settings.filterEnabled = state.filterEnabled;
    settings.cutoff = state.cutoff;
    settings.resonance = state.resonance;
    settings.delay = state.delay;
    settings.distortionReturn = state.distortionReturn;
    settings.roomReturn = state.roomReturn;
    settings.reverbReturn = state.reverbReturn;
    settings.distortion = state.distortion;
    settings.reverb = state.reverb;
    settings.room = state.room;
    settings.compression = state.compression;
    settings.crush = state.crush;
    settings.gain = gain;
    return settings;
}

void AudioEngine::LinearRamp::setTarget(float value, std::size_t frames) noexcept
{
    const float difference = std::abs(value - target);
    if (difference <= std::numeric_limits<float>::min()
        || difference <= std::max(std::abs(value), std::abs(target))
                             * std::numeric_limits<float>::epsilon())
        return;
    target = value;
    remaining = frames;
    if (frames == 0)
        current = target;
    else
        step = (target - current) / static_cast<float>(frames);
}

float AudioEngine::LinearRamp::next() noexcept
{
    if (remaining > 0)
        current = --remaining == 0 ? target : current + step;
    return current;
}

void AudioEngine::Compressor::setAmount(float value, double sampleRate) noexcept
{
    // Prepare 10 ms amount and 100 ms makeup-gain ramps.
    // The amount duration is float precision before the double-rate product.
    amount.setTarget(value, static_cast<std::size_t>(sampleRate * static_cast<double>(0.01f)));
    gainFrames = static_cast<std::size_t>(sampleRate * 0.1);
    attack = static_cast<float>(std::exp(-6283.185307179586 / (sampleRate * 70.0)));
    release = static_cast<float>(std::exp(-6283.185307179586 / (sampleRate * 10.0)));
}

void AudioEngine::Compressor::snap(float value) noexcept
{
    amount = { value, value };
    const float makeup = 1.0f + value * 0.5499999523162842f;
    gain = { makeup, makeup };
    envelope.fill(0.0f);
}

void AudioEngine::Compressor::process(float& left, float& right) noexcept
{
    const float compression = amount.next();
    if (compression <= 0.001f)
        return;

    // Independent peak envelopes, no hard clipping. Bypass
    // freezes both envelopes and the makeup-gain ramp for pad and master alike.
    const float thresholdDb = 20.0f * std::log10(0.2f + (1.0f - compression) * 0.8f);
    const float threshold = std::pow(10.0f, thresholdDb * 0.05f);
    // Preserve the native rounded reciprocal before reduction (d5dc60).
    const float inverseThreshold = 1.0f / threshold;
    const float exponent = 1.0f / (4.0f + compression * 6.0f) - 1.0f;
    gain.setTarget(1.0f + compression * 0.5499999523162842f, gainFrames);
    const float postGain = gain.next();
    const auto compressChannel = [&](float input, std::size_t channel) {
        const float magnitude = std::abs(input);
        auto& level = envelope[channel];
        const float coefficient = magnitude > level ? attack : release;
        level = magnitude + coefficient * (level - magnitude);
        const float reduction = level < threshold ? 1.0f
            : detail::compressorPower(level * inverseThreshold, exponent);
        return input * reduction * postGain;
    };
    left = compressChannel(left, 0);
    right = compressChannel(right, 1);
}

void AudioEngine::prepare(double newSampleRate, std::size_t maximumBlockSize)
{
    // Construct the logarithm anchors before any real-time Drive updates.
    (void) padGainLog(0.5f);
    if (std::isfinite(newSampleRate) && newSampleRate > 0.0)
        sampleRate_ = newSampleRate;
    distortion_.prepare(sampleRate_, maximumBlockSize);
    for (auto& send : distortionSends_)
        send.assign(std::max<std::size_t>(1, maximumBlockSize), 0.0f);
    for (auto& channel : padDry_)
        channel.assign(std::max<std::size_t>(1, maximumBlockSize), 0.0f);
    settings_.fill({});
    master_ = {};
    const auto delayLength = std::max<std::size_t>(2, static_cast<std::size_t>(sampleRate_ * 0.5));
    for (auto& send : ambienceSends_)
        send.assign(std::max<std::size_t>(1, maximumBlockSize), 0.0f);
    masterEchoLeft_.assign(delayLength, 0.0f);
    masterEchoRight_.assign(delayLength, 0.0f);
    padDelaySendLeft_.assign(std::max<std::size_t>(1, maximumBlockSize), 0.0f);
    padDelaySendRight_.assign(padDelaySendLeft_.size(), 0.0f);
    // Repreparing the original settles its previous target; ordinary reset
    // preserves the ramp. A fresh engine still starts from its zero target.
    masterGain_ = { masterGain_.target, masterGain_.target };
    const auto compressorAmount = masterCompressor_.amount.target;
    const auto compressorGain = masterCompressor_.gain.target;
    const auto distortionReturn = distortionReturn_.target;
    const auto ambienceReturn = ambienceReturn_.target;
    const auto roomReturn = roomReturn_.target;
    reset();
    // These ramps reset during a transport reset, but preparation settles
    // their independent targets before accepting settings at the new rate.
    masterCompressor_.amount = { compressorAmount, compressorAmount };
    masterCompressor_.gain = { compressorGain, compressorGain };
    distortionReturn_ = { distortionReturn, distortionReturn };
    ambienceReturn_ = { ambienceReturn, ambienceReturn };
    roomReturn_ = { roomReturn, roomReturn };
}

void AudioEngine::reset()
{
    padPeaks_.fill(0.0f);
    padGlowEnergy_.fill(0.0f);
    padGlowFrames_ = 0;
    hostNotesStarted_.fill(0);
    hostNotesReleased_.fill(0);
    voices_.fill({});
    nextVoiceOrder_ = 0;
    if (ambience_ != nullptr)
        ambience_->reset();
    padCompressors_.fill({});
    padGains_.fill({});
    padPans_.fill({ 0.5f, 0.5f });
    padAuxGains_.fill({});
    padDistortionSends_.fill({});
    padRoomSends_.fill({});
    padReverbSends_.fill({});
    distortionReturn_ = {};
    ambienceReturn_ = {};
    roomReturn_ = {};
    distortion_.reset();
    padDspResetPending_.fill(false);
    clearMasterState();
}

void AudioEngine::clearMasterState() noexcept
{
    std::fill(masterEchoLeft_.begin(), masterEchoLeft_.end(), 0.0f);
    std::fill(masterEchoRight_.begin(), masterEchoRight_.end(), 0.0f);
    masterCompressor_ = {};
    masterLowPassLeft_ = {};
    masterLowPassRight_ = {};
    masterCrushLeft_ = 0.0f;
    masterCrushRight_ = 0.0f;
    masterCrushFramesElapsed_ = 0;
    masterEchoPosition_ = 0;
}

void AudioEngine::setRoutingMode(RoutingMode newMode) noexcept
{
    if (routingMode_ != newMode)
        clearMasterState();
    routingMode_ = newMode;
}

void AudioEngine::setPadSample(std::size_t padIndex, SampleData sample)
{
    if (padIndex >= padCount)
        return;
    samples_[padIndex][0] = sample.isValid() ? std::move(sample) : SampleData {};
    samples_[padIndex][1] = {};
    layeredSamples_[padIndex] = false;
    for (auto& voice : voices_)
        if (voice.pad == padIndex)
            voice = {};
}

void AudioEngine::setPadLayerSample(std::size_t padIndex, std::size_t layerIndex, SampleData sample)
{
    if (padIndex >= padCount || layerIndex >= 2)
        return;
    samples_[padIndex][layerIndex] = sample.isValid() ? std::move(sample) : SampleData {};
    // Only kick and snare have a native two-slot mixer when a slot is empty.
    layeredSamples_[padIndex] = padIndex < 2
        || (samples_[padIndex][0].isValid() && samples_[padIndex][1].isValid());
    for (auto& voice : voices_)
        if (voice.pad == padIndex)
            voice = {};
}

void AudioEngine::setPadGainPan(std::size_t padIndex, float gain, float pan) noexcept
{
    if (padIndex >= padCount)
        return;
    settings_[padIndex].gain = std::clamp(gain, 0.0f, 4.0f);
    settings_[padIndex].pan = std::clamp(pan, -1.0f, 1.0f);
}

void AudioEngine::setPadSettings(std::size_t padIndex, PadPlaybackSettings settings) noexcept
{
    if (padIndex >= padCount)
        return;
    // Match the native parameter's float interval snapping before gain conversion.
    settings.layerMix = std::floor(std::clamp(settings.layerMix, 0.0f, 1.0f)
                                   / 0.01f + 0.5f) * 0.01f;
    settings.gain = std::clamp(settings.gain, 0.0f, 4.0f);
    settings.pan = std::clamp(settings.pan, -1.0f, 1.0f);
    settings.attackSeconds = std::clamp(settings.attackSeconds, 0.0f, 10.0f);
    settings.decaySeconds = std::isfinite(settings.decaySeconds)
        ? std::clamp(settings.decaySeconds, 0.0f, 10.0f) : 1.0f;
    settings.sustainLevel = std::isfinite(settings.sustainLevel)
        ? std::clamp(settings.sustainLevel, 0.0f, 1.0f) : 1.0f;
    settings.releaseSeconds = std::isfinite(settings.releaseSeconds)
        ? std::clamp(settings.releaseSeconds, 0.0f, 10.0f) : 0.03f;
    settings.attackNormalized = std::clamp(settings.attackNormalized, 0.0f, 1.0f);
    settings.damp = std::clamp(settings.damp, 0.0f, 1.0f);
    // The native Tune parameter is integer-valued, with nearest-even rounding.
    settings.pitchSemitones = std::nearbyint(std::clamp(settings.pitchSemitones, -12.0f, 12.0f));
    // Native Fine snaps on a 0.01-cent grid anchored at -100.
    // Preserve float offset arithmetic; decimal cents change the playback rate.
    settings.fineCents = std::clamp(-100.0f + 0.01f * std::floor(
        (std::clamp(settings.fineCents, -100.0f, 100.0f) + 100.0f) / 0.01f + 0.5f),
        -100.0f, 100.0f);
    settings.highPass = std::clamp(settings.highPass, 0.0f, 1.0f);
    settings.cutoff = std::clamp(settings.cutoff, 0.0f, 1.0f);
    settings.resonance = std::clamp(settings.resonance, 0.0f, 1.0f);
    settings.driveGainDb = settings.nativeDriveInsert
        ? std::clamp(settings.driveGainDb, 0.0f, 24.0f)
        : std::clamp(settings.driveGainDb, -60.0f, 60.0f);
    settings.distortionMix = std::clamp(settings.distortionMix, 0.0f, 1.0f);
    settings.distortionDrive = std::clamp(settings.distortionDrive, 0.0f, 1.0f);
    // Original pad parameter snaps to hundredths with float multiplication.
    settings.compression = std::floor(
        std::clamp(settings.compression, 0.0f, 1.0f) / 0.01f + 0.5f) * 0.01f;
    settings.crush = std::clamp(settings.crush, 0.0f, 1.0f);
    settings.reverb = std::clamp(settings.reverb, 0.0f, 1.0f);
    settings.room = std::clamp(settings.room, 0.0f, 1.0f);
    settings.delay = std::clamp(settings.delay, 0.0f, 1.0f);
    settings.auxGain = std::clamp(settings.auxGain, 0.0f, 1.0f);
    settings_[padIndex] = settings;
}

void AudioEngine::setMasterSettings(MasterPlaybackSettings settings) noexcept
{
    settings.cutoff = std::clamp(settings.cutoff, 0.0f, 1.0f);
    settings.resonance = std::clamp(settings.resonance, 0.0f, 1.0f);
    settings.delay = std::clamp(settings.delay, 0.0f, 1.0f);
    settings.distortionReturn = std::clamp(settings.distortionReturn, 0.0f, 1.0f);
    // Native shared DistDrive rounds on a float hundredth grid.
    settings.distortionDrive = std::floor(
        std::clamp(settings.distortionDrive, 0.0f, 1.0f) / 0.01f + 0.5f) * 0.01f;
    settings.roomReturn = std::clamp(settings.roomReturn, 0.0f, 1.0f);
    settings.reverbReturn = std::clamp(settings.reverbReturn, 0.0f, 1.0f);
    settings.distortion = std::clamp(settings.distortion, 0.0f, 1.0f);
    settings.reverb = std::clamp(settings.reverb, 0.0f, 1.0f);
    settings.room = std::clamp(settings.room, 0.0f, 1.0f);
    settings.compression = std::clamp(settings.compression, 0.0f, 1.0f);
    settings.crush = std::clamp(settings.crush, 0.0f, 1.0f);
    settings.gain = std::clamp(settings.gain, 0.0f, 4.0f);
    master_ = settings;
}

AudioEngine::Voice& AudioEngine::findVoiceToStart(std::size_t pad) noexcept
{
    for (auto& voice : voices_)
        if (!voice.active)
            return voice;

    // Native MPE stealing protects the first held lowest/highest pool slots.
    // Within each priority tier, the oldest note wins, regardless of slot order.
    Voice* lowest = nullptr;
    Voice* highest = nullptr;
    for (auto& voice : voices_)
        if (voice.keyDown)
        {
            if (lowest == nullptr || voice.pad < lowest->pad)
                lowest = &voice;
            if (highest == nullptr || voice.pad > highest->pad)
                highest = &voice;
        }
    if (highest == lowest)
        highest = nullptr;
    const auto priority = [&](const Voice& voice) {
        if (voice.pad == pad) return 0;
        if (&voice != lowest && &voice != highest)
            return voice.keyDown ? 2 : 1;
        return &voice == highest ? 3 : 4;
    };
    auto* oldest = &voices_.front();
    for (auto& voice : voices_)
        if (priority(voice) < priority(*oldest)
            || (priority(voice) == priority(*oldest)
                && voice.noteOnOrder < oldest->noteOnOrder))
            oldest = &voice;
    return *oldest;
}

void AudioEngine::noteOn(std::uint8_t midiNote, float velocity, std::size_t gateFrames,
                         bool followsNoteOff, std::uint8_t midiChannel) noexcept
{
    startVoice(midiNote, velocity, gateFrames, followsNoteOff, midiChannel, false);
}

void AudioEngine::sequencerNoteOn(std::uint8_t midiNote, float velocity, std::size_t laneIndex) noexcept
{
    sequencerNoteOff(midiNote, laneIndex);
    startVoice(midiNote, velocity, 0, false, 1, true, laneIndex);
}

void AudioEngine::sequencerNoteOff(std::uint8_t midiNote, std::size_t laneIndex) noexcept
{
    if (midiNote < 36 || midiNote >= 36 + padCount)
        return;
    const auto pad = static_cast<std::size_t>(midiNote - 36);
    for (auto& voice : voices_)
        if (voice.active && voice.pad == pad && voice.sequencerOwned
            && voice.sequencerLane == laneIndex)
        {
            voice.keyDown = false;
            if (!settings_[pad].oneShot)
                voice.releasing = true;
        }
}

void AudioEngine::startVoice(std::uint8_t midiNote, float velocity, std::size_t gateFrames,
                             bool followsNoteOff, std::uint8_t midiChannel,
                             bool sequencerOwned, std::size_t sequencerLane) noexcept
{
    if (midiNote < 36 || midiNote >= 36 + padCount || midiChannel < 1 || midiChannel > 16)
        return;
    const auto pad = static_cast<std::size_t>(midiNote - 36);
    const auto channelIndex = pad * 16 + midiChannel - 1;
    const auto hostNoteId = gateFrames == 0 && followsNoteOff ? ++hostNotesStarted_[channelIndex] : 0;
    // Empty pads reserve a pool voice too: their inserts advance retained
    // state until renderRange retires the voice at the span boundary.
    // Native gated MIDI retriggers release the preceding held voice. One Shot
    // hits remain polyphonic; scheduled gates and previews own their lifetimes.
    if (hostNoteId != 0 && !settings_[pad].oneShot)
        for (auto& voice : voices_)
            if (voice.active && voice.pad == pad && voice.hostNoteId != 0
                && voice.hostMidiChannel == midiChannel)
            {
                voice.keyDown = false;
                voice.releasing = true;
            }
    if (settings_[pad].mono)
        for (auto& voice : voices_)
            if (voice.pad == pad)
                voice.active = false;
    auto& voice = findVoiceToStart(pad);
    // The original removes the stolen voice before registering its replacement.
    // Replacing a pad's last voice therefore starts a fresh pad DSP lifetime.
    if (std::none_of(voices_.begin(), voices_.end(),
                     [pad, &voice](const Voice& other) {
                         return &other != &voice && other.active && other.pad == pad;
                     }))
        padDspResetPending_[pad] = true;
    // Simultaneous note-ons queued into a reused native outer voice survive
    // until its inner sampler renders. Eight inner slots hold four layer pairs.
    const auto pendingLayerPairs = voice.active && voice.pad == pad
        && voice.elapsedFrames == 0 && !settings_[pad].mono
        ? std::min(std::size_t { 4 }, voice.pendingLayerPairs + 1) : std::size_t { 1 };
    // c97811 resets the native LPF on note start, but preserves the HPF. Its
    // history belongs to this global voice, even when reassigned to another pad.
    const auto highPassLeft = voice.highPassLeft;
    const auto highPassRight = voice.highPassRight;
    // Native 11318c56: note start at 0x180c97520 also leaves the crusher
    // state at voice+0x680 intact. Its hold phase belongs to the pool slot.
    const auto crushLeft = voice.crushLeft;
    const auto crushRight = voice.crushRight;
    const auto crushFramesElapsed = voice.crushFramesElapsed;
    voice = {};
    voice.pendingLayerPairs = pendingLayerPairs;
    voice.highPassLeft = highPassLeft;
    voice.highPassRight = highPassRight;
    voice.crushLeft = crushLeft;
    voice.crushRight = crushRight;
    voice.crushFramesElapsed = crushFramesElapsed;
    voice.pad = pad;
    voice.noteOnOrder = ++nextVoiceOrder_;
    voice.highPassCurrent = voice.highPassTarget = std::min(
        std::max(10.0f, padHighPassCutoffHz(settings_[pad].highPass)),
        static_cast<float>(sampleRate_ * 0.499));
    // A new native voice starts at the current Drive gain, even while bypassed.
    const float driveGain = 0.4f + 0.6f * (1.0f - padDriveAmount(settings_[pad].driveGainDb));
    voice.driveGainCurrent = driveGain;
    voice.driveGainTarget = driveGain;
    // Native captures show a 5% floor for positive note velocities.
    // Keep MIDI/host normalization outside this voice amplitude law.
    const float normalizedVelocity = std::isfinite(velocity) ? std::clamp(velocity, 0.0f, 1.0f) : 0.0f;
    voice.velocity = normalizedVelocity > 0.0f ? 0.05f + 0.95f * normalizedVelocity : 0.0f;
    voice.gateFrames = gateFrames;
    // Original live One Shot captures retain the Length mode of existing voices.
    voice.oneShotEnvelope = settings_[pad].oneShot;
    voice.sequencerOwned = sequencerOwned;
    voice.sequencerLane = sequencerLane;
    voice.hostNoteId = hostNoteId;
    voice.hostMidiChannel = midiChannel;
    voice.active = true;
}

bool AudioEngine::acceptsNoteOff(std::uint8_t midiNote, std::uint8_t midiChannel) const noexcept
{
    if (midiNote < 36 || midiNote >= 36 + padCount || midiChannel < 1 || midiChannel > 16)
        return false;
    const auto index = static_cast<std::size_t>(midiNote - 36) * 16 + midiChannel - 1;
    return hostNotesReleased_[index] != hostNotesStarted_[index];
}

void AudioEngine::noteOff(std::uint8_t midiNote, std::uint8_t midiChannel) noexcept
{
    if (midiNote < 36 || midiNote >= 36 + padCount || midiChannel < 1 || midiChannel > 16)
        return;
    const auto pad = static_cast<std::size_t>(midiNote - 36);
    const auto channelIndex = pad * 16 + midiChannel - 1;
    if (hostNotesReleased_[channelIndex] == hostNotesStarted_[channelIndex])
        return;
    ++hostNotesReleased_[channelIndex];
    for (auto& voice : voices_)
        if (voice.active && voice.pad == pad && voice.hostNoteId != 0
            && voice.hostMidiChannel == midiChannel)
        {
            // MPE key state changes even when One Shot ignores the release.
            voice.keyDown = false;
            if (!settings_[pad].oneShot)
                voice.releasing = true;
        }
}

void AudioEngine::stopMidiChannel(std::uint8_t midiChannel, bool allSoundOff) noexcept
{
    if (midiChannel < 1 || midiChannel > 16)
        return;
    for (std::size_t pad = 0; pad < padCount; ++pad)
    {
        const auto index = pad * 16 + midiChannel - 1;
        hostNotesReleased_[index] = hostNotesStarted_[index];
    }
    bool anyActive = false;
    for (auto& voice : voices_)
    {
        if (voice.active && voice.hostMidiChannel == midiChannel)
        {
            voice.keyDown = false;
            if (allSoundOff || (voice.hostNoteId != 0 && !settings_[voice.pad].oneShot))
                voice.active = false;
        }
        anyActive = anyActive || voice.active;
    }
    // Shared effects cannot be separated by MIDI channel. Clear residual tails
    // when the last voice is silenced, without resetting other channels' voices.
    if (allSoundOff && !anyActive)
    {
        // Earlier frames remain audible in this block after the panic. Keep
        // their UI energy and the whole-block denominator across the DSP reset.
        const auto glowEnergy = padGlowEnergy_;
        const auto glowFrames = padGlowFrames_;
        const auto peaks = padPeaks_;
        reset();
        padGlowEnergy_ = glowEnergy;
        padGlowFrames_ = glowFrames;
        padPeaks_ = peaks;
    }
}

void AudioEngine::process(AudioBlock& output, std::size_t sampleCount) noexcept
{
    process(output, sampleCount, {});
}

void AudioEngine::beginBlock(AudioBlock& output, std::size_t sampleCount) noexcept
{
    effectsStart_ = effectsEnd_ = 0;
    // Native Aux3 clears tiny recursive filter state between host blocks.
    // Do this here so MIDI/event splits do not introduce extra cleanup points.
    distortion_.snapFilterStateToZero();
    padPeaks_.fill(0.0f);
    const auto available = output.empty() ? std::size_t { 0 }
                                          : std::min(sampleCount, output.front().size());
    padGlowEnergy_.fill(0.0f);
    padGlowFrames_ = available;
    for (auto& channel : output)
        std::fill_n(channel.begin(), std::min(available, channel.size()), 0.0f);

}

float AudioEngine::padGlowRms(std::size_t pad) const noexcept
{
    return padGlowFrames_ > 0
        ? std::sqrt(padGlowEnergy_[pad] / static_cast<float>(padGlowFrames_)) : 0.0f;
}

void AudioEngine::process(AudioBlock& output, std::size_t sampleCount,
                          std::span<const TimedNoteEvent> events) noexcept
{
    beginBlock(output, sampleCount);
    const auto available = output.empty() ? std::size_t { 0 }
                                          : std::min(sampleCount, output.front().size());

    if (available == 0 || output.size() < 2)
        return;

    std::size_t cursor = 0;
    for (const auto& event : events)
    {
        if (event.sampleOffset >= available)
            break;
        const bool isNoteOn = event.noteOn && event.velocity > 0.0f;
        if (event.note < 36 || event.note >= 36 + padCount
            || (!isNoteOn && !acceptsNoteOff(event.note)))
            continue;
        const auto offset = eventRenderCursor(cursor, event.sampleOffset);
        if (offset > cursor)
            renderRange(output, cursor, offset);
        if (event.noteOn && event.velocity > 0.0f)
            noteOn(event.note, event.velocity, event.gateFrames);
        else
            noteOff(event.note);
        cursor = offset;
    }
    if (cursor < available)
        renderRange(output, cursor, available);
    endBlock(output);
}

void AudioEngine::renderRange(AudioBlock& output, std::size_t start, std::size_t end) noexcept
{
    // Large offline blocks use the same prepared scratch storage in chunks.
    // Neither a first callback nor a block-size change allocates on this path.
    const auto capacity = padDelaySendLeft_.size();
    if (capacity == 0) return;
    while (start < end)
    {
        if (effectsStart_ == effectsEnd_) effectsStart_ = effectsEnd_ = start;
        const auto next = start + std::min(capacity - (effectsEnd_ - effectsStart_), end - start);
        renderPreparedRange(output, start, next);
        effectsEnd_ = next;
        if (effectsEnd_ - effectsStart_ == capacity) endBlock(output);
        start = next;
    }
}

void AudioEngine::endBlock(AudioBlock& output) noexcept
{
    if (effectsEnd_ > effectsStart_)
    {
        renderPads(output, effectsStart_, effectsEnd_);
        renderEffects(output, effectsStart_, effectsEnd_);
    }
    effectsStart_ = effectsEnd_;
}

void AudioEngine::renderPreparedRange(AudioBlock&, std::size_t start, std::size_t end) noexcept
{
    for (auto& send : ambienceSends_)
        std::fill_n(send.begin() + (start - effectsStart_), end - start, 0.0f);
    std::fill_n(padDelaySendLeft_.begin() + (start - effectsStart_), end - start, 0.0f);
    std::fill_n(padDelaySendRight_.begin() + (start - effectsStart_), end - start, 0.0f);
    const bool hasSolo = std::any_of(settings_.begin(), settings_.end(), [](const auto& settings) {
        return settings.solo;
    });

    masterGain_.setTarget(master_.gain, static_cast<std::size_t>(sampleRate_ * 0.1));
    ambienceReturn_.setTarget(1.9952623844146729f * auxiliarySendGain(master_.reverbReturn * master_.reverbReturn), static_cast<std::size_t>(sampleRate_ * 0.1));
    roomReturn_.setTarget(1.9952623844146729f * auxiliarySendGain(std::pow(master_.roomReturn, 1.5f)),
                          static_cast<std::size_t>(sampleRate_ * 0.1));
    // Smooth the final return gain: scaling a unity ramp afterward changes
    // startup rounding enough to cross downstream bitcrusher thresholds.
    distortionReturn_.setTarget(distortionReturnGain(master_.distortionReturn),
                                static_cast<std::size_t>(sampleRate_ * 0.1));
    for (auto& send : distortionSends_) std::fill_n(send.begin() + (start - effectsStart_), end - start, 0.0f);
    constexpr float halfPi = 1.57079632679489661923f;
    for (std::size_t pad = 0; pad < padCount; ++pad)
    {
        const auto& padSamples = samples_[pad];
        const auto& settings = settings_[pad];
        std::array<Voice*, voiceCount> padVoiceStorage {};
        std::size_t padVoiceCount = 0;
        for (auto& voice : voices_)
            if (voice.active && voice.pad == pad)
                padVoiceStorage[padVoiceCount++] = &voice;
        const std::span<Voice*> padVoices(padVoiceStorage.data(), padVoiceCount);

        // Native layer mix runs from layer 2 to layer 1 with a -3 dB centre.
        // Preserve the Volume range's float log/divide/exp order: an equivalent
        // power curve rounds differently before the recursive filters.
        const auto layerWeight = [](float amount) {
            return amount > 0.0f
                       ? std::exp(std::log(amount) / 1.0034332275390625f) : 0.0f;
        };
        const float layerAngle = std::clamp(settings.layerMix, 0.0f, 1.0f) * halfPi;
        // Round double cosine to float: matches all 101 snapped native mix
        // positions; cosf differs at 0.88 and the HPF amplifies that one ULP.
        const float layerWeights[] {
            layerWeight(std::sin(layerAngle)),
            layerWeight(static_cast<float>(std::cos(static_cast<double>(layerAngle))))
        };
        // Native pitch consumes Fine's normalized float before converting to
        // semitones in double. Dividing cents directly loses that rounding.
        const float normalizedFine = (settings.fineCents + 100.0f) / 200.0f;
        const double semitones = static_cast<double>(settings.pitchSemitones)
                                 + (2.0 * static_cast<double>(normalizedFine) - 1.0);
        const double pitchRatio = std::pow(2.0, semitones / 12.0);
        const float attackSeconds = settings.attackSeconds > 0.0f
                                        ? settings.attackSeconds
                                        : settings.attackNormalized;
        // Native d063d7-d0640e computes the rate in double, then stores float.
        const float attackStep = attackSeconds > 0.0f
            ? static_cast<float>(1.0 / (static_cast<double>(attackSeconds) * sampleRate_))
            : 1.0f;
        // Native Length fades linearly even at zero. Its full duration follows
        // the longest loaded layer, independent of the layer crossfade position.
        float longestLayerSeconds = 0.0f;
        for (const auto& sample : padSamples)
            if (sample.isValid())
                longestLayerSeconds = std::max(longestLayerSeconds,
                    static_cast<float>(static_cast<double>(sample.length()) / sample.sampleRate));
        // Native c936b3/c9371c-c93770 rounds the duration and affine
        // Length calculation in float before the envelope rate uses double.
        // The final fade samples seed the next voice's retained filter state.
        const float lengthSeconds = (1.0f - settings.damp)
            * (longestLayerSeconds - 0.01f) + 0.01f;
        const double lengthFrames = sampleRate_ * static_cast<double>(lengthSeconds);
        const float lowPassFrequency = std::min(filterCutoffHz(settings.cutoff),
                                                static_cast<float>(sampleRate_ * 0.499));
        const float lowPassG = std::tan(3.14159265358979323846f * lowPassFrequency
                                        / static_cast<float>(sampleRate_));
        const float lowPassR = 1.0f / filterResonanceQ(settings.resonance);
        // Native c977f5-c97809 adds r*g + 1 before g*g; float grouping
        // matters because the resulting coefficient feeds recursive state.
        const float lowPassA = 1.0f / (lowPassG * lowPassG + (lowPassR * lowPassG + 1.0f));
        const auto lowPass = [=](float input, auto& stages) {
            for (auto& state : stages)
            {
                const float high = ((input - (lowPassR + lowPassG) * state[0]) - state[1]) * lowPassA;
                const float band = lowPassG * high + state[0];
                const float low = lowPassG * band + state[1];
                state[0] = band + lowPassG * high;
                state[1] = low + lowPassG * band;
                input = low;
            }
            return input;
        };
        const float highPassFrequency = std::min(std::max(10.0f, padHighPassCutoffHz(settings.highPass)),
                                                 static_cast<float>(sampleRate_ * 0.499));
        const float highPassT = std::tan(3.14159265358979323846f * highPassFrequency
                                        / static_cast<float>(sampleRate_));
        // Native type-1 biquad, Q=.5, in transposed direct form II.
        const float highPassB0 = 1.0f / (1.0f + 2.0f * highPassT + highPassT * highPassT);
        const float highPassB1 = -2.0f * highPassB0;
        const float highPassA1 = 2.0f * (highPassT * highPassT - 1.0f) * highPassB0;
        const float highPassA2 = (1.0f - 2.0f * highPassT + highPassT * highPassT) * highPassB0;
        const auto highPass = [](float input, auto& state, float b0, float b1, float a1, float a2) {
            const float result = input * b0 + state[0];
            state[0] = (input * b1 - a1 * result) + state[1];
            state[1] = input * b0 - a2 * result;
            return result;
        };
        // Original coefficient traces show a linear 100 ms frequency ramp
        // on active voices; note start snaps the frequency but retains history.
        for (auto* current : padVoices)
        {
            auto& voice = *current;
            if (voice.active && voice.highPassTarget != highPassFrequency)
            {
                voice.highPassTarget = highPassFrequency;
                voice.highPassRampRemaining = static_cast<std::size_t>(sampleRate_ * 0.1);
                if (voice.highPassRampRemaining == 0)
                    voice.highPassCurrent = highPassFrequency;
                else
                    voice.highPassStep = (highPassFrequency - voice.highPassCurrent)
                        / static_cast<float>(voice.highPassRampRemaining);
            }
        }
        // Native Drive uses the gain parameter's normalized position to
        // shape the insert. It is independent of the Aux3 distortion send.
        const bool nativeDriveActive = settings.nativeDriveInsert && settings.driveEnabled
                                       && settings.driveGainDb > 0.0f;
        const float driveAmount = nativeDriveActive ? padDriveAmount(settings.driveGainDb) : 0.0f;
        const float driveThreshold = 0.1f + 0.9f * (1.0f - driveAmount);
        const float drivePostGain = 0.4f + 0.6f * (1.0f - driveAmount);
        const auto nativeDrive = [=](float input) {
            const float x = std::clamp(input, -driveThreshold, driveThreshold) / driveThreshold;
            return 1.5f * x - 0.5f * x * x * x;
        };
        // Native post-gain ramps over floor(sampleRate * .1) frames. The
        // threshold changes immediately; bypass freezes each voice's ramp.
        if (nativeDriveActive)
        {
            const auto rampFrames = static_cast<std::size_t>(sampleRate_ * 0.1);
            for (auto* current : padVoices)
            {
                auto& voice = *current;
                if (voice.active
                    && std::abs(drivePostGain - voice.driveGainTarget)
                           > std::numeric_limits<float>::epsilon()
                                 * std::max(drivePostGain, voice.driveGainTarget))
                {
                    voice.driveGainTarget = drivePostGain;
                    voice.driveRampRemaining = rampFrames;
                    if (rampFrames == 0)
                        voice.driveGainCurrent = drivePostGain;
                    else
                        voice.driveGainStep = (drivePostGain - voice.driveGainCurrent)
                                                  / static_cast<float>(rampFrames);
                }
            }
        }
        const auto crusher = crushParameters(settings.crush);
        std::array<bool, voiceCount> finishedSamples {};
        for (std::size_t frame = start; frame < end; ++frame)
        {
            float dryLeft = 0.0f;
            float dryRight = 0.0f;
            const bool audible = !settings.muted && (!hasSolo || settings.solo);
            for (auto* current : padVoices)
            {
                auto& voice = *current;
                // Each sequenced voice owns its gate so a shorter overlapping
                // hit cannot cut off another voice on the same pad.
                if (voice.gateFrames > 0 && voice.elapsedFrames >= voice.gateFrames)
                {
                    voice.keyDown = false;
                    if (!settings.oneShot)
                        voice.releasing = true;
                }
                if (!voice.active)
                {
                    continue;
                }
                    float envelope = 1.0f;
                    float releaseInputGain = 1.0f;
                    // Native d0668c accumulates float before rendering each sample.
                    if (voice.attackStep < 0.0f)
                    {
                        voice.attackStep = attackStep;
                        voice.sustainLevel = settings.sustainLevel;
                        // The original captures Release with the voice, before
                        // note-off; automation only changes subsequent voices.
                        voice.releaseDurationFrames = settings.releaseSeconds * sampleRate_;
                        // Native d06420 subtracts in float, divides in double,
                        // then stores a float decrement for the voice.
                        voice.decayStep = settings.decaySeconds > 0.0f
                            ? static_cast<float>(static_cast<double>(1.0f - voice.sustainLevel)
                                / (static_cast<double>(settings.decaySeconds) * sampleRate_))
                            : 1.0f;
                        voice.attackComplete = attackSeconds <= 0.0f;
                        if (voice.attackComplete)
                            voice.attackLevel = 1.0f;
                    }
                    if (!voice.releasing)
                    {
                        if (!voice.attackComplete)
                        {
                            voice.attackLevel = std::min(1.0f, voice.attackLevel + voice.attackStep);
                            voice.attackComplete = voice.attackLevel >= 1.0f;
                        }
                        else
                            voice.attackLevel = std::max(voice.sustainLevel,
                                voice.attackLevel - voice.decayStep);
                    }
                    envelope = voice.attackLevel;
                    if (voice.releasing)
                    {
                        if (voice.releaseFramesElapsed == 0)
                        {
                            voice.releaseStartLevel = voice.attackLevel;
                            voice.releaseOutputRemaining = voice.releaseStartLevel;
                            voice.releaseOutputStep = voice.releaseDurationFrames > 0.0
                                ? static_cast<float>(static_cast<double>(voice.releaseStartLevel)
                                    / voice.releaseDurationFrames) : voice.releaseStartLevel;
                            // Native layer note-off (c93d98) uses two float
                            // divisions; combining them changes the 44.1 kHz tail.
                            voice.releaseInputStep = (voice.releaseInputLevel
                                / static_cast<float>(sampleRate_)) / 0.1f;
                        }
                        ++voice.releaseFramesElapsed;
                        // The native output release accumulates float decrements.
                        // A closed-form ramp diverges during release and the aux
                        // distortion amplifies that otherwise small difference.
                        voice.releaseOutputRemaining = std::max(0.0f,
                            voice.releaseOutputRemaining - voice.releaseOutputStep);
                        // The native sampler has its own 100 ms float release
                        // before the inserts. It keeps advancing after the pad's
                        // output release reaches silence, preserving filter history.
                        voice.releaseInputLevel = std::max(0.0f,
                            voice.releaseInputLevel - voice.releaseInputStep);
                        releaseInputGain = voice.releaseInputLevel;
                        envelope = voice.releaseOutputRemaining;
                    }
                    // Native updates a float accumulator before rendering each
                    // frame; a closed-form fade loses its rate-dependent rounding.
                    // Native initializes Length with the voice's envelope at note-on
                    // (c93770-c93807); automation applies to subsequent voices.
                    if (voice.lengthEnvelopeStep < 0.0f)
                        voice.lengthEnvelopeStep = lengthFrames > 0.0
                            ? static_cast<float>(1.0 / lengthFrames) : 1.0f;
                    if (settings.lengthEnvelopeEnabled && voice.oneShotEnvelope)
                        voice.lengthEnvelope = std::max(0.0f, voice.lengthEnvelope
                            - voice.lengthEnvelopeStep);
                    // Gated voices sustain; Length belongs to the One Shot envelope.
                    const float lengthEnvelope = settings.lengthEnvelopeEnabled && voice.oneShotEnvelope
                        ? voice.lengthEnvelope : 1.0f;
                    voice.retainedInputLevel = std::max(0.0f,
                        voice.retainedInputLevel - voice.retainedInputStep);
                    const float retainedEnvelope = voice.pendingLayerPairs > 1
                        ? lengthEnvelope * voice.retainedInputLevel : 0.0f;
                    const float inputEnvelope = lengthEnvelope * releaseInputGain;
                    float left = 0.0f;
                    float right = 0.0f;
                    bool anyLayerPlaying = false;
                    std::array<float, 2> layerLeft {}, layerRight {}, retainedLeft {}, retainedRight {};
                    // An empty native layer remains silent; it does not normalize
                    // the other layer back to unity. Single-sample previews bypass mixing.
                    for (std::size_t layer = 0; layer < 2; ++layer)
                    {
                        const auto& sample = padSamples[layer];
                        if (!sample.isValid())
                            continue;
                        if (voice.positions[layer] > 1.0
                            || (inputEnvelope <= 0.0f && retainedEnvelope <= 0.0f))
                            continue;
                        const float weight = !layeredSamples_[voice.pad] ? 1.0f
                            : layerWeights[layer];
                        // Native playback maps normalized phase onto the last source frame.
                        // Emit the clamped endpoint once before advancing to the finished sentinel.
                        const double position = voice.positions[layer]
                            * static_cast<double>(sample.length() - 1);
                        const auto index = static_cast<std::size_t>(position);
                        const float fraction = static_cast<float>(position - static_cast<double>(index));
                        const auto interpolate = [&](const auto& channel) {
                            const float previous = channel[index > 0 ? index - 1 : 0];
                            const float current = channel[index];
                            const float next = channel[std::min(index + 1, sample.length() - 1)];
                            const float following = channel[std::min(index + 2, sample.length() - 1)];
                            // Preserve the native polynomial's float operation order.
                            // Horner evaluation changes the input to recursive filters.
                            const float squared = fraction * fraction;
                            const float cubed = squared * fraction;
                            const float quadratic = (4.0f * next
                                + (previous + previous + current * -5.0f)) - following;
                            const float linear = (current + current) + (next - previous) * fraction;
                            const float cubic = (next * -3.0f + (current * 3.0f - previous)) + following;
                            return (cubic * cubed + (quadratic * squared + linear)) * 0.5f;
                        };
                        const float sourceLeft = interpolate(sample.channels.front());
                        const float sourceRight = sample.channels.size() == 1
                            ? sourceLeft : interpolate(sample.channels[1]);
                        // Each native layer applies its envelope and Volume
                        // before summing into HPF, Drive and the other inserts.
                        const float layerGain = weight * settings.layerInputGain;
                        layerLeft[layer] = (sourceLeft * inputEnvelope) * layerGain;
                        layerRight[layer] = (sourceRight * inputEnvelope) * layerGain;
                        retainedLeft[layer] = (sourceLeft * retainedEnvelope) * layerGain;
                        retainedRight[layer] = (sourceRight * retainedEnvelope) * layerGain;
                        voice.positions[layer] = voice.positions[layer] >= 1.0 ? 2.0
                            : std::min(1.0, voice.positions[layer]
                                + (1.0 / sampleRate_)
                                    / (static_cast<double>(sample.length()) / sample.sampleRate)
                                    * pitchRatio);
                        anyLayerPlaying = true;
                    }
                    for (std::size_t pair = 1; pair < voice.pendingLayerPairs; ++pair)
                        for (std::size_t layer = 0; layer < 2; ++layer)
                        {
                            left += retainedLeft[layer];
                            right += retainedRight[layer];
                        }
                    for (std::size_t layer = 0; layer < 2; ++layer)
                    {
                        left += layerLeft[layer];
                        right += layerRight[layer];
                    }
                    // The native outer voice runs its inserts over the remainder
                    // of the current render span after the sampler finishes.
                    // Retire it at the span boundary, preserving that final tail.
                    if (!anyLayerPlaying)
                        finishedSamples[static_cast<std::size_t>(&voice - voices_.data())] = true;
                    if (settings.highPassEnabled)
                    {
                        float b0 = highPassB0, b1 = highPassB1;
                        float a1 = highPassA1, a2 = highPassA2;
                        if (voice.highPassRampRemaining > 0)
                        {
                            --voice.highPassRampRemaining;
                            voice.highPassCurrent = voice.highPassRampRemaining == 0
                                ? voice.highPassTarget : voice.highPassCurrent + voice.highPassStep;
                            const float t = std::tan(3.14159265358979323846f * voice.highPassCurrent
                                                     / static_cast<float>(sampleRate_));
                            b0 = 1.0f / (1.0f + 2.0f * t + t * t);
                            b1 = -2.0f * b0;
                            a1 = 2.0f * (t * t - 1.0f) * b0;
                            a2 = (1.0f - 2.0f * t + t * t) * b0;
                        }
                        left = highPass(left, voice.highPassLeft, b0, b1, a1, a2);
                        right = highPass(right, voice.highPassRight, b0, b1, a1, a2);
                    }
                    if (nativeDriveActive)
                    {
                        if (voice.driveRampRemaining > 0)
                        {
                            --voice.driveRampRemaining;
                            voice.driveGainCurrent = voice.driveRampRemaining == 0
                                ? voice.driveGainTarget : voice.driveGainCurrent + voice.driveGainStep;
                        }
                        left = nativeDrive(left) * voice.driveGainCurrent;
                        right = nativeDrive(right) * voice.driveGainCurrent;
                    }
                    else if (!settings.nativeDriveInsert && settings.driveEnabled
                             && (settings.independentDistortion || settings.distortionMix > 0.0f))
                    {
                        const float gain = std::pow(10.0f, settings.driveGainDb / 20.0f);
                        const float mix = settings.independentDistortion ? 1.0f : settings.distortionMix;
                        left = parallelSaturate(left, mix, gain);
                        right = parallelSaturate(right, mix, gain);
                    }
                    if (crusher.holdFrames >= 2)
                    {
                        if (voice.crushFramesElapsed >= crusher.holdFrames)
                            voice.crushFramesElapsed = 0;
                        if (voice.crushFramesElapsed == 0)
                        {
                            voice.crushLeft = left;
                            voice.crushRight = right;
                        }
                        left = voice.crushLeft;
                        right = voice.crushRight;
                        ++voice.crushFramesElapsed;
                    }
                    // Quantize the held raw sample with the current depth so
                    // automation changes the sound even between hold boundaries.
                    if (crusher.quantizationDivisor != 0.0f)
                    {
                        left = crushQuantize(left, crusher.quantizationDivisor);
                        right = crushQuantize(right, crusher.quantizationDivisor);
                    }
                    if (settings.filterEnabled)
                    {
                        left = lowPass(left, voice.lowPassLeft);
                        right = lowPass(right, voice.lowPassRight);
                    }
                    left *= envelope;
                    right *= envelope;
                    if (audible)
                    {
                        // Native overlapping voices sum before pad pan. Keep
                        // velocity per voice and preserve float summing order.
                        dryLeft += left * voice.velocity;
                        dryRight += right * voice.velocity;
                    }
                    ++voice.elapsedFrames;
            }

            // Original UI RMS is pre gain/compression. Its position relative
            // to pan is not yet established; retain a pre-pan tap here.
            padGlowEnergy_[pad] += dryLeft * dryLeft;
            padDry_[pad * 2][frame - effectsStart_] = dryLeft;
            padDry_[pad * 2 + 1][frame - effectsStart_] = dryRight;
        }
        for (auto* voice : padVoices)
        {
            // Once the outer output envelope is silent, native cleanup releases
            // surviving inner layers at this render-span boundary.
            if (voice->pendingLayerPairs > 1 && voice->retainedInputStep == 0.0f
                && voice->releasing && voice->releaseOutputRemaining <= 0.0f)
                voice->retainedInputStep = (voice->retainedInputLevel
                    / static_cast<float>(sampleRate_)) / 0.1f;
            // Native layers retire at the end of the span in which normalized
            // phase reaches one. The endpoint can repeat inside that span, but
            // must not leak into the next span, even if another layer survives.
            bool anyLayerRemaining = false;
            for (std::size_t layer = 0; layer < padSamples.size(); ++layer)
            {
                if (voice->positions[layer] >= 1.0)
                    voice->positions[layer] = 2.0;
                anyLayerRemaining |= padSamples[layer].isValid()
                    && voice->positions[layer] < 1.0;
            }
            if (!anyLayerRemaining
                || finishedSamples[static_cast<std::size_t>(voice - voices_.data())])
                voice->active = false;
            if (settings.highPassEnabled)
                for (auto* state : { &voice->highPassLeft, &voice->highPassRight })
                    for (auto& value : *state)
                        if (std::abs(value) <= 1.0e-8f)
                            value = 0.0f;
        }
    }

}

void AudioEngine::renderPads(AudioBlock& output, std::size_t start, std::size_t end) noexcept
{
    constexpr float halfPi = 1.57079632679489661923f;
    const bool hasSolo = std::any_of(settings_.begin(), settings_.end(), [](const auto& settings) {
        return settings.solo;
    });
    for (std::size_t pad = 0; pad < padCount; ++pad)
    {
        const auto& settings = settings_[pad];
        const bool audible = !settings.muted && (!hasSolo || settings.solo);
        // Aux4 ramps from zero over 100 ms, including silent time before a hit.
        // It is independent of per-voice and idle-to-active resets.
        auto& auxGain = padAuxGains_[pad];
        auxGain.setTarget(auxiliarySendGain(settings.auxGain),
                          static_cast<std::size_t>(sampleRate_ * 0.1));
        auto& distortionSend = padDistortionSends_[pad];
        distortionSend.setTarget(settings.independentDistortion
                                     ? auxiliarySendGain(settings.distortionMix) : 0.0f,
                                 static_cast<std::size_t>(sampleRate_ * 0.1));
        // Original changing-send captures require a 100 ms gain ramp;
        // fixed sends retain the measured -12 dB per halving taper.
        auto& roomSend = padRoomSends_[pad];
        auto& reverbSend = padReverbSends_[pad];
        roomSend.setTarget(auxiliarySendGain(settings.room), static_cast<std::size_t>(sampleRate_ * 0.1));
        reverbSend.setTarget(auxiliarySendGain(settings.reverb), static_cast<std::size_t>(sampleRate_ * 0.1));
        const std::size_t target = routingMode_ == RoutingMode::stereo ? 0 : 2 + pad * 2;
        if (target + 1 >= output.size())
        {
            for (std::size_t frame = start; frame < end; ++frame)
            { auxGain.next(); distortionSend.next(); roomSend.next(); reverbSend.next(); }
            continue;
        }

        // Original captures snap the initial pan, then ramp normalized pan
        // over 50 ms before converting it to equal-power channel gains.
        auto& pan = padPans_[pad];
        const float normalizedPan = normalizedPadPan(settings.pan, settings.importedPanNormalized);
        pan.setTarget(normalizedPan, static_cast<std::size_t>(sampleRate_ * 0.05));

        auto& compressor = padCompressors_[pad];
        compressor.setAmount(settings.compression, sampleRate_);
        auto& padGain = padGains_[pad];
        padGain.setTarget(settings.gain, static_cast<std::size_t>(sampleRate_ * 0.1));
        if (padDspResetPending_[pad])
        {
            // Apply lifetime resets to the complete host-block pad mix,
            // including samples rendered before the triggering MIDI event.
            compressor.snap(settings.compression);
            padGain = { settings.gain, settings.gain };
            pan = { normalizedPan, normalizedPan };
            // Native c921ac snaps send smoothers on this transition too;
            // c929cb still ramps parameter changes while the pad is active.
            distortionSend = { distortionSend.target, distortionSend.target };
            roomSend = { roomSend.target, roomSend.target };
            reverbSend = { reverbSend.target, reverbSend.target };
            padDspResetPending_[pad] = false;
        }
        for (std::size_t frame = start; frame < end; ++frame)
        {
            float dryLeft = padDry_[pad * 2][frame - effectsStart_];
            float dryRight = padDry_[pad * 2 + 1][frame - effectsStart_];
            const float panAngle = pan.next() * halfPi;
            // Native pan rounds double cosine to float; cosf differs at .88.
            dryLeft *= static_cast<float>(std::cos(static_cast<double>(panAngle)));
            dryRight *= std::sin(panAngle);

            // Pad volume follows the compressor; its detector sees the fixed boost.
            // All sends receive the resulting post-volume, post-compressor signal.
            // Combine gain and trim before applying them to the audio: native
            // isolated captures distinguish this rounding from two multiplies.
            const float padOutputGain = padGain.next() * settings.outputTrim;
            compressor.process(dryLeft, dryRight);
            dryLeft *= padOutputGain;
            dryRight *= padOutputGain;

            const float parallelGain = auxGain.next();
            const float distortionGain = distortionSend.next();
            const float roomSendGain = roomSend.next();
            const float plateSendGain = reverbSend.next();
            if (audible)
            {
                // Sum all post-pad sends before the shared nonlinear processor.
                distortionSends_[0][frame - effectsStart_] += dryLeft * distortionGain;
                distortionSends_[1][frame - effectsStart_] += dryRight * distortionGain;
                if (auxEnabled_)
                {
                    output[0][frame] += dryLeft * parallelGain;
                    output[1][frame] += dryRight * parallelGain;
                }
            }
            if (audible)
            {
                padPeaks_[pad] = std::max(padPeaks_[pad],
                    std::max(std::abs(dryLeft), std::abs(dryRight)));
                output[target][frame] += dryLeft;
                output[target + 1][frame] += dryRight;
                ambienceSends_[0][frame - effectsStart_] += dryLeft * roomSendGain;
                ambienceSends_[1][frame - effectsStart_] += dryRight * roomSendGain;
                ambienceSends_[2][frame - effectsStart_] += dryLeft * plateSendGain;
                ambienceSends_[3][frame - effectsStart_] += dryRight * plateSendGain;
            }
            if (routingMode_ == RoutingMode::stereo)
            {
                padDelaySendLeft_[frame - effectsStart_] += dryLeft * settings.delay;
                padDelaySendRight_[frame - effectsStart_] += dryRight * settings.delay;
            }
        }
    }
}

void AudioEngine::renderEffects(AudioBlock& output, std::size_t start, std::size_t end) noexcept
{
    distortion_.process(distortionSends_[0].data(), distortionSends_[1].data(),
                        end - start, master_.distortionDrive);
    if (ambience_ != nullptr)
        ambience_->process(ambienceSends_[0].data(), ambienceSends_[1].data(),
                           ambienceSends_[2].data(), ambienceSends_[3].data(), end - start);
    // Room/Plate have +3/+6 dB effect gains followed by a separate +6 dB
    // output return each, ramping from zero over 100 ms after reset. Advance both
    // during silence and AUX bypass as well, independently of master processing.
    constexpr float roomEffectGain = 1.4125375747680664f;
    constexpr float plateEffectGain = 1.9952623844146729f;
    for (std::size_t frame = start; frame < end; ++frame)
    {
        const float returnGain = ambienceReturn_.next();
        const float roomGain = roomReturn_.next();
        const float distortionGain = distortionReturn_.next();
        const auto offset = frame - start;
        if (auxEnabled_)
        {
            // Native returns are accumulated separately: Room, Plate, Distortion.
            // Grouping the sums changes rounding before master quantization.
            if (ambience_ != nullptr)
            {
                output[0][frame] += (ambienceSends_[0][offset] * roomEffectGain) * roomGain;
                output[1][frame] += (ambienceSends_[1][offset] * roomEffectGain) * roomGain;
                output[0][frame] += (ambienceSends_[2][offset] * plateEffectGain) * returnGain;
                output[1][frame] += (ambienceSends_[3][offset] * plateEffectGain) * returnGain;
            }
            output[0][frame] += distortionSends_[0][offset] * distortionGain;
            output[1][frame] += distortionSends_[1][offset] * distortionGain;
        }
    }

    const auto crusher = crushParameters(master_.crush);
    if (masterEnabled_)
        masterCompressor_.setAmount(master_.compression, sampleRate_);
    // Native master LPF: two serial TPT stages, Q 0.1..2.5. Original-plugin
    // captures at 48 and 96 kHz retain a 44.1 kHz coefficient rate, including
    // after a cutoff retune. Preserve that response independently of the host.
    constexpr float masterFilterRate = 44100.0f;
    const float frequency = filterCutoffHz(master_.cutoff);
    const float g = std::tan(3.14159265358979323846f * frequency / masterFilterRate);
    const float inverseQ = 1.0f / filterResonanceQ(master_.resonance);
    const float h = 1.0f / (1.0f + inverseQ * g + g * g);
    const auto lowPass = [g, inverseQ, h](float input, auto& stages) {
        for (auto& state : stages)
        {
            const float high = (input - (g + inverseQ) * state[0] - state[1]) * h;
            const float band = g * high + state[0];
            const float low = g * band + state[1];
            // Preserve native TPT rounding: algebraic old-state subtraction
            // differs from these sums in the controlled master-filter replay.
            state[0] = band + g * high;
            state[1] = low + g * band;
            input = low;
        }
        return input;
    };
    for (std::size_t frame = start; frame < end; ++frame)
    {
        float left = output[0][frame];
        float right = output[1][frame];
        if (masterEnabled_)
        {
            masterCompressor_.process(left, right);
            if (crusher.holdFrames >= 2)
            {
                if (masterCrushFramesElapsed_ >= crusher.holdFrames)
                    masterCrushFramesElapsed_ = 0;
                if (masterCrushFramesElapsed_ == 0)
                {
                    masterCrushLeft_ = left;
                    masterCrushRight_ = right;
                }
                left = masterCrushLeft_;
                right = masterCrushRight_;
                ++masterCrushFramesElapsed_;
            }
            // Both native crusher instances hold the raw signal and apply the
            // current depth afterward; a one-frame hold freezes the saved phase.
            left = crushQuantize(left, crusher.quantizationDivisor);
            right = crushQuantize(right, crusher.quantizationDivisor);
            // Native bypass freezes both filter stages until re-enabled.
            if (master_.filterEnabled && master_.cutoff < 0.9999f)
            {
                left = lowPass(left, masterLowPassLeft_);
                right = lowPass(right, masterLowPassRight_);
            }
            if (routingMode_ == RoutingMode::stereo && master_.distortion > 0.0f)
            {
                const float gain = 1.0f + master_.distortion * 15.0f;
                left = parallelSaturate(left, master_.distortion, gain);
                right = parallelSaturate(right, master_.distortion, gain);
            }
        }

        // Individual pad buses already bypass this chain. The shared main
        // return receives master compression, crush and filtering in both modes.
        if (routingMode_ != RoutingMode::stereo)
        {
            const float gain = masterGain_.next();
            output[0][frame] = left * gain;
            output[1][frame] = right * gain;
            continue;
        }

        const auto echoPosition = masterEchoPosition_;
        const auto delayFrames = std::min(masterEchoLeft_.size() - 1,
                                          static_cast<std::size_t>(sampleRate_ * 0.25));
        const auto echoTap = (echoPosition + masterEchoLeft_.size() - delayFrames)
                             % masterEchoLeft_.size();
        const float delayedLeft = masterEchoLeft_[echoTap];
        const float delayedRight = masterEchoRight_[echoTap];
        const float wetLeft = auxEnabled_ ? delayedLeft * master_.delay * 0.65f : 0.0f;
        const float wetRight = auxEnabled_ ? delayedRight * master_.delay * 0.65f : 0.0f;
        masterEchoLeft_[echoPosition] = padDelaySendLeft_[frame - start]
                                         + delayedLeft * master_.delay * 0.38f;
        masterEchoRight_[echoPosition] = padDelaySendRight_[frame - start]
                                          + delayedRight * master_.delay * 0.38f;
        masterEchoPosition_ = (echoPosition + 1) % masterEchoLeft_.size();
        const float gain = masterGain_.next();
        output[0][frame] = (left + wetLeft) * gain;
        output[1][frame] = (right + wetRight) * gain;
    }
}

} // namespace bsl
