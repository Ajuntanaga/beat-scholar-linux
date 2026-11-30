#pragma once

#include "core/Sequencer.h"
#include <array>
#include <tuple>

namespace bsl {

struct PlaybackEvent
{
    MidiEvent event; // velocity zero denotes release.
    std::size_t ordinal = 0;
    std::size_t laneIndex = 0;
    std::uint8_t releaseVelocity = 0;
    std::size_t beatIndex = 0;
    std::size_t sliceIndex = 0;
    bool orphanRelease = false;
    auto operator<=>(const PlaybackEvent& other) const noexcept
    {
        return std::tuple(event.sampleOffset, !orphanRelease, ordinal)
            <=> std::tuple(other.event.sampleOffset, !other.orphanRelease, other.ordinal);
    }
    bool operator==(const PlaybackEvent& other) const noexcept = default;
};

struct PlaybackCursor
{
    PlaybackEvent after;
    bool started = false;
    bool exhausted = false;
};

// Prepared on the publishing thread, in the original whole-pattern tie order.
// Keeping this beside the immutable project snapshot avoids sorting/allocation
// in the audio callback. Swing and MIDI mapping still use the live snapshot.
struct PlaybackStep
{
    double start = 0;
    double end = 0;
    std::size_t laneIndex = 0;
    std::uint8_t pad = 0;
    std::uint8_t velocity = 0;
    std::size_t beatIndex = 0;
    std::size_t sliceIndex = 0;
};
using PatternPlaybackPlan = std::vector<PlaybackStep>;

// Every slice participates in visible progression, including rests and the
// final 2% beyond a note's MIDI gate. Keep this independent of note ordering.
struct VisualSliceStep
{
    double start = 0;
    double end = 0;
    std::size_t laneIndex = 0;
    std::size_t beatIndex = 0;
    std::size_t sliceIndex = 0;
};
using PatternVisualSlicePlan = std::vector<VisualSliceStep>;

struct VisualSliceEvent
{
    int sampleOffset = 0;
    std::int64_t endSampleOffset = 0; // May extend beyond this callback.
    std::size_t ordinal = 0;
    std::size_t laneIndex = 0;
    std::size_t beatIndex = 0;
    std::size_t sliceIndex = 0;
    auto operator<=>(const VisualSliceEvent& other) const noexcept
    {
        return std::tie(sampleOffset, ordinal)
            <=> std::tie(other.sampleOffset, other.ordinal);
    }
    bool operator==(const VisualSliceEvent& other) const noexcept = default;
};

struct VisualSliceCursor
{
    VisualSliceEvent after;
    bool started = false;
    bool exhausted = false;
};

// Callback-aware native note ownership. Each batch rescans from the callback's
// initial state so bounded caller storage never drops dense or simultaneous hits.
class SequencerPlayback
{
public:
    static PatternPlaybackPlan preparePattern(const PatternState&);
    static std::vector<PatternPlaybackPlan> prepareProject(const ProjectState&);
    static PatternVisualSlicePlan prepareVisualPattern(const PatternState&);
    static std::vector<PatternVisualSlicePlan> prepareVisualProject(const ProjectState&);
    static std::size_t renderVisualBatch(const ProjectState&, const TransportFrame&,
                                         std::size_t patternIndex,
                                         std::span<const VisualSliceStep>,
                                         std::span<VisualSliceEvent>,
                                         VisualSliceCursor&) noexcept;
    void reset() noexcept { notes_ = {}; patternId_.reset(); previousRunStart_ = 0.0; }
    std::size_t renderBatch(const ProjectState&, const TransportFrame&, std::size_t patternIndex,
                            std::span<const PlaybackStep>, std::span<PlaybackEvent>, PlaybackCursor&) noexcept;
private:
    std::optional<PatternId> patternId_;
    double previousRunStart_ = 0.0;
    struct Note
    {
        std::uint8_t state = 1; // 1: off, 0: touched this callback, 2: previous callback.
        std::uint8_t pad = 0;
        std::uint8_t velocity = 0;
        std::uint8_t channel = 1;
    };
    std::array<std::array<Note, 128>, maximumLaneCount> notes_ {};
    std::array<std::array<Note, 128>, maximumLaneCount> initial_ {};
};

} // namespace bsl
