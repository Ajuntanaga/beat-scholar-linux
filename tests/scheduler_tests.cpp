#include "native_dense_timing.h"
#include "core/PatternScheduler.h"
#include "core/Sequencer.h"
#include "core/SequencerPlayback.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <span>
#include <string>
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

bsl::SchedulerTransport transport(std::int64_t sampleStart,
                                  int blockSize,
                                  double ppq = std::numeric_limits<double>::quiet_NaN())
{
    return { 48000.0, 120.0, sampleStart, blockSize, true, ppq };
}

void testUnquantizedTriggerUsesEventOffset()
{
    struct Case
    {
        bsl::PatternQuantization quantization;
        int expectedOffset;
    };
    constexpr std::array cases {
        Case { bsl::PatternQuantization::off, 100 },
        // Quantized callback timing is covered by captured fixtures below.
    };

    for (const auto& test : cases)
    {
        bsl::PatternScheduler scheduler(0);
        std::array<bsl::PatternTrigger, 1> triggers {
            bsl::PatternTrigger { 100, 1, test.quantization }
        };
        std::array<bsl::PatternRenderSegment, 3> segments {};
        const auto count = scheduler.planBlock(
            transport(0, 100000, 0.0), triggers, segments);
        check(count == 2, "quantized change splits the block once");
        if (count == 2)
        {
            check(segments[0].patternId == 0 && segments[0].sampleOffset == 0,
                  "old pattern renders before its boundary");
            check(segments[1].patternId == 1
                      && segments[1].sampleOffset == test.expectedOffset,
                  "new pattern starts at the selected quantization boundary");
            check(std::abs(segments[1].phaseQuarterNotes) < 1.0e-12,
                  "new pattern phase is zero at the boundary");
        }
    }
}

void testHostPpqOverridesSampleTimeline()
{
    bsl::PatternScheduler scheduler(0);
    const std::array triggers {
        bsl::PatternTrigger { 0, 1, bsl::PatternQuantization::quarter }
    };
    std::array<bsl::PatternRenderSegment, 3> segments {};
    const auto count = scheduler.planBlock(transport(999999, 20000, 3.1), triggers, segments);
    check(count == 1 && segments[0].patternId == 0 && segments[0].sampleOffset == 0,
          "host PPQ, not absolute samples, chooses the boundary when PPQ is available");
}

void testAbsoluteSampleAndBpmFallbackChoosesBoundary()
{
    bsl::PatternScheduler scheduler(0);
    const std::array triggers {
        bsl::PatternTrigger { 0, 1, bsl::PatternQuantization::quarter }
    };
    std::array<bsl::PatternRenderSegment, 3> segments {};
    const auto count = scheduler.planBlock(transport(12000, 20000), triggers, segments);
    check(count == 1 && segments[0].patternId == 1 && segments[0].sampleOffset == 0,
          "absolute samples and BPM provide the grid when host PPQ is absent");
}

void testTempoChangesPreserveTheQuantizationGrid()
{
    for (const bool hostPpq : { false, true })
        for (const bool queuedBeforeChange : { false, true })
            for (const double nextBpm : { 60.0, 240.0 })
            {
                bsl::PatternScheduler scheduler(0);
                std::array<bsl::PatternRenderSegment, 4> segments {};
                const std::array initialTriggers {
                    bsl::PatternTrigger { 6000, 3, bsl::PatternQuantization::off },
                    bsl::PatternTrigger { 6001, 1, bsl::PatternQuantization::quarter },
                };
                // Start off-grid so the callback-level trigger remains pending.
                auto first = transport(2400, 12000);
                if (hostPpq) first.quarterNotePosition = 0.1;
                scheduler.planBlock(first,
                    std::span(initialTriggers).first(queuedBeforeChange ? 2 : 1), segments);
                check(scheduler.activePattern() == 3,
                      "quantized trigger remains queued before the next beat");

                auto second = transport(14400, 1000);
                second.bpm = nextBpm;
                if (hostPpq) second.quarterNotePosition = 0.6;
                const std::array trigger {
                    bsl::PatternTrigger { 0, 1, bsl::PatternQuantization::quarter }
                };
                scheduler.planBlock(second,
                    std::span(trigger).first(queuedBeforeChange ? 0 : 1), segments);
                check(scheduler.activePattern() == 3,
                      "tempo change does not consume a boundary beyond this callback");
                auto third = transport(15400, 20000);
                third.bpm = nextBpm;
                if (hostPpq)
                    third.quarterNotePosition = 0.6 + 1000.0 / (48000.0 * 60.0 / nextBpm);
                const auto count = scheduler.planBlock(third, {}, segments);
                check(count == 1 && segments[0].patternId == 1
                          && segments[0].sampleOffset == 0
                          && std::abs(segments[0].phaseQuarterNotes) < 1.0e-12,
                      "new and queued triggers switch at the callback containing the next beat");
            }
}

void testTempoRampPreservesPhaseAndPendingTrigger()
{
    for (const double rampPpq : { 0.55, 0.65 })
    {
        bsl::PatternScheduler scheduler(0);
        std::array<bsl::PatternRenderSegment, 4> segments {};
        const std::array triggers {
            bsl::PatternTrigger { 6000, 3, bsl::PatternQuantization::off },
            bsl::PatternTrigger { 6001, 1, bsl::PatternQuantization::quarter },
        };
        scheduler.planBlock(transport(2400, 12000, 0.1), triggers, segments);
        auto ramp = transport(14400, 1000, rampPpq);
        ramp.bpm = rampPpq < 0.6 ? 96.0 : 144.0;
        auto count = scheduler.planBlock(ramp, {}, segments);
        check(count == 1 && segments[0].patternId == 3
                  && std::abs(segments[0].phaseQuarterNotes - (rampPpq - 0.35)) < 1.0e-10,
              "tempo ramp retains the MIDI-started pattern origin");
        auto next = transport(15400, 20000,
            rampPpq + 1000.0 * ramp.bpm / (48000.0 * 60.0));
        next.bpm = ramp.bpm;
        count = scheduler.planBlock(next, {}, segments);
        check(count == 1 && segments[0].patternId == 1,
              "tempo ramp retains the pending quantized trigger");
    }
}

void testForwardPpqOnlySeekClearsPendingTrigger()
{
    bsl::PatternScheduler scheduler(0);
    std::array<bsl::PatternRenderSegment, 4> segments {};
    const std::array triggers {
        bsl::PatternTrigger { 0, 3, bsl::PatternQuantization::off },
        bsl::PatternTrigger { 1, 1, bsl::PatternQuantization::whole },
    };
    scheduler.planBlock(transport(0, 1024, 0.1), triggers, segments);
    const auto count = scheduler.planBlock(transport(1024, 1024, 8.0), {}, segments);
    check(count == 1 && segments[0].patternId == 3
              && std::abs(segments[0].phaseQuarterNotes - 8.0) < 1.0e-10,
          "forward PPQ seek with contiguous fallback samples clears pending triggers and resets phase");
}

void testSchedulerRejectsUnrepresentablePositions()
{
    bsl::PatternScheduler scheduler(0);
    std::array<bsl::PatternRenderSegment, 4> segments {};
    const std::array trigger {
        bsl::PatternTrigger { 0, 1, bsl::PatternQuantization::quarter }
    };
    for (const double ppq : { -1.0e30, 1.0e30 })
        check(scheduler.planBlock(transport(0, 512, ppq), trigger, segments) == 0,
              "scheduler rejects unrepresentable PPQ before converting offsets");
    auto slow = transport(0, 512, 0.1);
    slow.bpm = 1.0e-320;
    check(scheduler.planBlock(slow, trigger, segments) == 0,
          "scheduler rejects non-finite samples per quarter");
    slow.bpm = 1.0e-20;
    check(scheduler.planBlock(slow, trigger, segments) == 1 && scheduler.activePattern() == 0,
          "a distant finite trigger stays pending without integer overflow");
    check(scheduler.planBlock(transport(0, 512, 0.0), trigger, segments) == 1,
          "scheduler recovers for a normal transport frame");
}

void testLatestTriggerForOneBoundaryWins()
{
    bsl::PatternScheduler scheduler(0);
    const std::array triggers {
        bsl::PatternTrigger { 100, 1, bsl::PatternQuantization::quarter },
        bsl::PatternTrigger { 500, 2, bsl::PatternQuantization::quarter },
    };
    std::array<bsl::PatternRenderSegment, 4> segments {};
    const auto count = scheduler.planBlock(transport(0, 30000, 0.0), triggers, segments);
    check(count == 1, "same-boundary triggers produce one change");
    check(count == 1 && segments[0].sampleOffset == 0 && segments[0].patternId == 2,
          "last trigger targeting the boundary wins");
}

void testBoundedCollectorRetainsTheLatestSameBoundaryTrigger()
{
    bsl::PatternTriggerCollector collector;
    for (std::size_t index = 1; index <= 65; ++index)
        collector.push({ static_cast<std::int32_t>(index), index,
                         bsl::PatternQuantization::quarter });

    bsl::PatternScheduler scheduler(0);
    std::array<bsl::PatternRenderSegment, 3> segments {};
    const auto count = scheduler.planBlock(
        transport(0, 30000, 0.0), collector.triggers(), segments);
    check(count == 1 && segments[0].sampleOffset == 0
              && segments[0].patternId == 65,
          "bounded process-block collection retains the 65th and latest same-boundary trigger");
}

void testMidBlockSplitAdvancesOldPhaseAndZerosNewPhase()
{
    bsl::PatternScheduler scheduler(3);
    std::array<bsl::PatternRenderSegment, 3> segments {};
    const std::array noTriggers = std::array<bsl::PatternTrigger, 0> {};
    auto count = scheduler.planBlock(transport(0, 6000, 0.0), noTriggers, segments);
    check(count == 1, "initial block renders one pattern");

    const std::array trigger {
        bsl::PatternTrigger { 6000, 4, bsl::PatternQuantization::off }
    };
    count = scheduler.planBlock(transport(6000, 10000, 0.25), trigger, segments);
    check(count == 2, "mid-block boundary splits old and new patterns");
    if (count == 2)
    {
        check(segments[0].patternId == 3
                  && std::abs(segments[0].phaseQuarterNotes - 0.25) < 1.0e-12,
              "old pattern resumes at its accumulated phase");
        check(segments[0].sampleCount == 6000,
              "old pattern stops exactly at the half-quarter boundary");
        check(segments[1].patternId == 4 && segments[1].sampleOffset == 6000
                  && std::abs(segments[1].phaseQuarterNotes) < 1.0e-12,
              "new pattern starts at phase zero without pre-boundary emission");
    }
}

void testSegmentedRenderingEmitsNewPatternOnlyAtBoundary()
{
    auto state = bsl::ProjectState::makeDefault();
    auto second = state.patterns.front();
    second.name = "Pattern 2";
    second.triggerNote = 13;
    second.quantization = bsl::PatternQuantization::quarter;
    second.lanes.front().beats.front().slices.front() = { 1, 1.0f, true };
    state.patterns.push_back(second);

    bsl::PatternScheduler scheduler(0);
    const std::array trigger {
        bsl::PatternTrigger { 100, 1, bsl::PatternQuantization::quarter }
    };
    std::array<bsl::PatternRenderSegment, 3> segments {};
    const auto segmentCount = scheduler.planBlock(
        transport(0, 30000, 0.0), trigger, segments);

    std::array<bsl::MidiEvent, 16> events {};
    std::size_t eventCount = 0;
    for (std::size_t index = 0; index < segmentCount; ++index)
    {
        bsl::TransportFrame frame;
        frame.sampleRate = 48000.0;
        frame.bpm = 120.0;
        frame.absoluteSampleStart = segments[index].sampleOffset;
        frame.blockSize = segments[index].sampleCount;
        frame.playing = true;
        frame.patternPhaseQuarterNotes = segments[index].phaseQuarterNotes;
        const auto count = bsl::Sequencer::renderInto(
            state, frame, segments[index].patternId,
            std::span<bsl::MidiEvent>(events).subspan(eventCount));
        for (std::size_t event = 0; event < count; ++event)
            events[eventCount + event].sampleOffset += segments[index].sampleOffset;
        eventCount += count;
    }
    check(eventCount == 1 && events[0].sampleOffset == 0 && events[0].padIndex == 1,
          "segmented render emits the new pattern at its boundary and never before it");
}

void testPendingTriggerSurvivesUntilFutureBlock()
{
    bsl::PatternScheduler scheduler(0);
    std::array<bsl::PatternRenderSegment, 3> segments {};
    const std::array trigger {
        bsl::PatternTrigger { 1, 1, bsl::PatternQuantization::quarter }
    };
    auto count = scheduler.planBlock(transport(2400, 12000, 0.1), trigger, segments);
    check(count == 1 && segments[0].patternId == 0,
          "future boundary does not activate in an earlier block");
    const std::array noTriggers = std::array<bsl::PatternTrigger, 0> {};
    count = scheduler.planBlock(transport(14400, 16000, 0.6), noTriggers, segments);
    check(count == 1 && segments[0].sampleOffset == 0 && segments[0].patternId == 1,
          "queued trigger activates in the block containing its boundary");
}

void testStopClearsPendingAndPhaseState()
{
    bsl::PatternScheduler scheduler(0);
    std::array<bsl::PatternRenderSegment, 3> segments {};
    const std::array trigger {
        bsl::PatternTrigger { 100, 1, bsl::PatternQuantization::whole }
    };
    scheduler.planBlock(transport(0, 1000, 0.1), trigger, segments);
    auto stopped = transport(1000, 1000, 0.041666666666666664);
    stopped.playing = false;
    check(scheduler.planBlock(stopped, {}, segments) == 0,
          "stopped transport renders no pattern segments");
    const auto count = scheduler.planBlock(transport(0, 1000, 0.0), {}, segments);
    check(count == 1 && segments[0].patternId == 0
              && std::abs(segments[0].phaseQuarterNotes) < 1.0e-12,
          "restart clears the pending trigger and restarts phase at zero");
}

void testTransportDiscontinuityClearsPendingAndPhaseState()
{
    bsl::PatternScheduler scheduler(0);
    std::array<bsl::PatternRenderSegment, 3> segments {};
    const std::array trigger {
        bsl::PatternTrigger { 100, 1, bsl::PatternQuantization::whole }
    };
    scheduler.planBlock(transport(0, 1000, 0.1), trigger, segments);
    const auto count = scheduler.planBlock(transport(50000, 1000, 8.0), {}, segments);
    check(count == 1 && segments[0].patternId == 0
              && std::abs(segments[0].phaseQuarterNotes - 8.0) < 1.0e-12,
          "sample-position discontinuity drops pending work and aligns to the host phase");
}

void testHostStartAndSeekPhaseLockThePattern()
{
    auto state = bsl::ProjectState::makeDefault();
    auto& pattern = state.patterns.front();
    pattern.bars = { bsl::BarState::make(4, 4) };
    pattern.lanes = { bsl::LaneState::make(4) };
    for (auto& beat : pattern.lanes.front().beats)
    {
        beat = bsl::BeatState::withSubdivision(1, 0, 1.0f);
        beat.slices.front().enabled = false;
    }
    pattern.lanes.front().beats.front().slices.front().enabled = true;

    bsl::PatternScheduler scheduler(0);
    std::array<bsl::PatternRenderSegment, 3> segments {};
    // Deliberately disagreeing sample/PPQ clocks prove host PPQ wins. A
    // beat-zero-only 4/4 pattern must not restart at this PPQ=1 position.
    auto count = scheduler.planBlock(transport(999999, 64, 1.0), {}, segments);
    check(count == 1 && std::abs(segments[0].phaseQuarterNotes - 1.0) < 1.0e-12,
          "initial host PPQ becomes the active pattern phase");
    bsl::TransportFrame frame { 48000.0, 120.0, 999999, 64, true };
    frame.patternPhaseQuarterNotes = segments[0].phaseQuarterNotes;
    std::array<bsl::MidiEvent, 4> events {};
    check(bsl::Sequencer::renderInto(state, frame, 0, events) == 0,
          "starting the host one quarter into the loop does not replay beat zero");

    // A seek is a discontinuity. PPQ 3.999 is 24 samples before the next
    // 4/4 loop boundary at this rate/BPM, so the beat-zero hit must land 24
    // samples into this block rather than disappearing or restarting at zero.
    count = scheduler.planBlock(transport(95976, 64, 3.999), {}, segments);
    check(count == 1 && std::abs(segments[0].phaseQuarterNotes - 3.999) < 1.0e-12,
          "seeked host PPQ replaces rather than clears pattern phase");
    frame.absoluteSampleStart = 95976;
    frame.patternPhaseQuarterNotes = segments[0].phaseQuarterNotes;
    const auto eventCount = bsl::Sequencer::renderInto(state, frame, 0, events);
    check(eventCount == 1 && events[0].sampleOffset == 24,
          "seeked host phase emits the next loop start at its exact offset");

    // Backward seek through a negative lead-in must retain the negative PPQ
    // phase. The next beat-zero event is 24 samples ahead, not at block zero.
    count = scheduler.planBlock(transport(-24, 64, -0.001), {}, segments);
    check(count == 1 && std::abs(segments[0].phaseQuarterNotes + 0.001) < 1.0e-12,
          "backward negative-PPQ seek becomes the active pattern phase");
    frame.absoluteSampleStart = -24;
    frame.patternPhaseQuarterNotes = segments[0].phaseQuarterNotes;
    const auto negativeLeadInCount = bsl::Sequencer::renderInto(state, frame, 0, events);
    check(negativeLeadInCount == 1 && events[0].sampleOffset == 24,
          "negative lead-in emits the first loop beat at the correct future offset");

    // Unlike host start/seek, an explicit MIDI-triggered switch deliberately
    // restarts the newly selected pattern at phase zero.
    const std::array trigger { bsl::PatternTrigger { 0, 1, bsl::PatternQuantization::off } };
    count = scheduler.planBlock(transport(48000, 64, 2.0), trigger, segments);
    check(count == 1 && segments[0].patternId == 1
              && std::abs(segments[0].phaseQuarterNotes) < 1.0e-12,
          "explicit pattern trigger restarts its pattern at phase zero");
}
void testHostPhaseDoesNotAccumulateCallbackDrift()
{
    bsl::PatternScheduler scheduler(0);
    std::array<bsl::PatternRenderSegment, 8> segments {};
    double origin = 0.0;
    bool exact = true;
    for (int block = 0; block < 1000; ++block)
    {
        auto frame = transport(block * 64, 64, static_cast<double>(block * 64) / 48000.0 * 100.0 / 60.0);
        frame.bpm = 100.0;
        const std::array trigger { bsl::PatternTrigger { 0, 1, bsl::PatternQuantization::off } };
        const bool switchPattern = block == 127;
        if (switchPattern) origin = frame.quarterNotePosition;
        const auto count = scheduler.planBlock(frame,
            switchPattern ? std::span<const bsl::PatternTrigger>(trigger) : std::span<const bsl::PatternTrigger>(), segments);
        exact = exact && count == 1 && segments[0].phaseQuarterNotes == frame.quarterNotePosition - origin;
    }
    check(exact, "host phase uses a fixed pattern origin without callback accumulation drift");
}

void testCapturedSimultaneousOrder()
{
    // Synthetic original-plugin capture: four lanes, twelve triplets per lane,
    // one disabled slice. Muting lane 1 and soloing the other lanes agree.
    const std::array<std::string_view, 12> all {
        "0231", "0312", "0312", "0312", "031", "0123",
        "1203", "1203", "2013", "2013", "1203", "1203"
    };
    const std::array<std::string_view, 12> filtered {
        "032", "032", "032", "032", "03", "023",
        "203", "023", "023", "203", "203", "203"
    };
    for (int mode = 0; mode < 3; ++mode)
        for (std::size_t capacity : { 1U, 16U })
        {
            auto state = bsl::ProjectState::makeDefault();
            auto& pattern = state.patterns[0];
            pattern.bars = { bsl::BarState::make(4, 4) };
            pattern.lanes.assign(4, bsl::LaneState::make(4));
            for (std::size_t lane = 0; lane < 4; ++lane)
            {
                for (auto& beat : pattern.lanes[lane].beats)
                    beat = bsl::BeatState::withSubdivision(3, static_cast<std::uint8_t>(lane), .5f);
                pattern.lanes[lane].muted = mode == 1 && lane == 1;
                pattern.lanes[lane].solo = mode == 2 && lane != 1;
            }
            pattern.lanes[2].beats[1].slices[1].enabled = false;
            const auto plans = bsl::SequencerPlayback::prepareProject(state);
            bsl::SequencerPlayback playback;
            std::array<bsl::PlaybackEvent, 16> events;
            std::array<std::string, 12> observed;
            for (int base = 0; base < 115200; base += 32)
            {
                bsl::TransportFrame frame { 48000.0, 100.0, base, 32, true };
                frame.quarterNotePosition = static_cast<double>(base) / 48000.0 * 100.0 / 60.0;
                frame.patternPhaseQuarterNotes = frame.quarterNotePosition;
                bsl::PlaybackCursor cursor;
                while (!cursor.exhausted)
                {
                    const auto count = playback.renderBatch(state, frame, 0, plans[0],
                        std::span(events).first(capacity), cursor);
                    for (std::size_t i = 0; i < count; ++i)
                    {
                        if (events[i].event.velocity == 0) continue;
                        const int absolute = base + events[i].event.sampleOffset;
                        check(absolute % 9600 == 0, "simultaneous triplet onsets match native sample positions");
                        observed[static_cast<std::size_t>(absolute / 9600)] +=
                            static_cast<char>('0' + events[i].laneIndex);
                    }
                }
            }
            const auto& expected = mode == 0 ? all : filtered;
            check(std::equal(observed.begin(), observed.end(), expected.begin(), expected.end()),
                "simultaneous note order matches native with disabled slices, mute and solo");
        }
}

void testImportedTimingReachesPlayback()
{
    auto state = bsl::ProjectState::makeDefault();
    auto& pattern = state.patterns[0];
    pattern.bars = { bsl::BarState::make(1, 4) };
    pattern.lanes.assign(2, bsl::LaneState::make(1));
    for (std::size_t lane = 0; lane < 2; ++lane)
    {
        auto& beat = pattern.lanes[lane].beats[0];
        beat = bsl::BeatState::withSubdivision(2, static_cast<std::uint8_t>(lane), .8f);
        beat.slices[0].enabled = false;
    }
    const double captured = std::nextafter(0.5, 0.0);
    pattern.lanes[1].beats[0].slices[1].importedStartFraction = captured;
    const auto plan = bsl::SequencerPlayback::preparePattern(pattern);
    check(plan.size() == 2 && plan[0].laneIndex == 1 && plan[0].start == captured,
          "prepared playback preserves imported timing and orders the earlier lane first");
    bsl::SequencerPlayback playback;
    bsl::TransportFrame frame { 48000.0, 120.0, 0, 24000, true };
    frame.quarterNotePosition = 0.0;
    frame.patternPhaseQuarterNotes = 0.0;
    std::array<bsl::PlaybackEvent, 16> events;
    bsl::PlaybackCursor cursor;
    const auto count = playback.renderBatch(state, frame, 0, plan, events, cursor);
    std::string order;
    for (std::size_t i = 0; i < count; ++i)
        if (events[i].event.velocity != 0)
            order += static_cast<char>('0' + events[i].laneIndex);
    check(order == "10", "rendered note-on order retains the imported sub-sample timing");
    pattern.lanes[1].beats[0].slices[1].importedStartFraction.reset();
    const auto nominal = bsl::SequencerPlayback::preparePattern(pattern);
    playback.reset();
    cursor = {};
    order.clear();
    const auto nominalCount = playback.renderBatch(state, frame, 0, nominal, events, cursor);
    for (std::size_t i = 0; i < nominalCount; ++i)
        if (events[i].event.velocity != 0)
            order += static_cast<char>('0' + events[i].laneIndex);
    check(order == "01", "nominal timing control distinguishes loss of the imported hint");
}

void testPlaybackRejectsAbsurdHostPositions()
{
    auto state = bsl::ProjectState::makeDefault();
    state.patterns[0].lanes[0].beats[0] = bsl::BeatState::withSubdivision(2, 0, 0.5f);
    const auto plans = bsl::SequencerPlayback::prepareProject(state);
    bsl::SequencerPlayback playback;
    std::array<bsl::PlaybackEvent, 16> events;
    bsl::TransportFrame frame { 48000.0, 120.0, 0, 512, true };
    frame.quarterNotePosition = 0.0;
    frame.patternPhaseQuarterNotes = 0.0;
    bsl::PlaybackCursor control;
    check(playback.renderBatch(state, frame, 0, plans[0], events, control) > 0,
          "control frame plays through the batch renderer");
    for (const double position : { 1.0e30, -1.0e30 })
    {
        auto bad = frame;
        bad.quarterNotePosition = position;
        bad.patternPhaseQuarterNotes = position;
        bsl::PlaybackCursor cursor;
        playback.reset();  // the control frame left notes sounding; their releases are legitimate output
        check(playback.renderBatch(state, bad, 0, plans[0], events, cursor) == 0 && cursor.exhausted,
              "an absurd host position plays nothing and ends the cursor");
    }
    const auto visualPlan = bsl::SequencerPlayback::prepareVisualPattern(state.patterns[0]);
    for (const double bpm : { 1.0e-12, 1.0e12, 1.0e300 })
    {
        auto bad = frame;
        bad.bpm = bpm;
        playback.reset();
        bsl::PlaybackCursor cursor;
        check(playback.renderBatch(state, bad, 0, plans[0], events, cursor) == 0
                  && cursor.exhausted, "extreme finite tempo ends audio cursor");
        std::array<bsl::VisualSliceEvent, 16> visuals;
        bsl::VisualSliceCursor visualCursor;
        check(bsl::SequencerPlayback::renderVisualBatch(state, bad, 0, visualPlan,
                  visuals, visualCursor) == 0 && visualCursor.exhausted,
              "extreme finite tempo ends visual cursor");
    }

}

void testCapturedDenseTiming()
{
    for (int block : {128, 16384})
    {
        auto state = bsl::ProjectState::makeDefault();
        auto& pattern = state.patterns[0];
        pattern.bars = {bsl::BarState::make(1, 16)};
        pattern.lanes.assign(1, bsl::LaneState::make(1));
        pattern.lanes[0].beats[0] = bsl::BeatState::withSubdivision(45, 0, .5f);
        const auto plan = bsl::SequencerPlayback::preparePattern(state.patterns[0]);
        bsl::SequencerPlayback playback;
        std::vector<int> observed;
        std::array<bsl::PlaybackEvent, 16> events;
        for (int base = 0; base < 16384; base += block)
        {
            bsl::TransportFrame frame {48000.0, 300.0, base, block, true};
            bsl::PlaybackCursor cursor;
            while (!cursor.exhausted)
            {
                auto count = playback.renderBatch(state, frame, 0, plan, events, cursor);
                for (std::size_t i = 0; i < count; ++i)
                {
                    check((events[i].event.velocity != 0) == (observed.size() % 2 == 0),
                        "dense native event polarity matches");
                    observed.push_back(base + events[i].event.sampleOffset);
                }
            }
        }
        const auto& expected = block == 128 ? nativeDense128 : nativeDense16384;
        check(std::equal(observed.begin(), observed.end(), expected.begin(), expected.end()),
            "dense native onset and release samples match captured callback size");
    }
}

void testCapturedCallbackReleaseLifecycle()
{
    struct Case { double swing; int quantum; std::array<int, 6> offsets; };
    const std::array cases {
        Case { -200, 64, { 0, 705, 754, 7264, 7510, 28168 } },
        Case { -100, 64, { 0, 3073, 3200, 12545, 12800, 28417 } },
        Case { 50, 64, { 0, 13487, 13673, 21728, 21877, 28669 } },
        Case { 100, 64, { 0, 18102, 18254, 24237, 24339, 28720 } },
        Case { 150, 64, { 0, 21632, 21743, 25895, 25962, 28750 } },
        Case { 200, 64, { 0, 24274, 24349, 27028, 27069, 28770 } },
        Case { 150, 128, { 0, 21743, 21743, 25895, 25962, 28750 } },
    };
    for (const auto& test : cases)
        for (const std::size_t capacity : { 1U, 16U })
        for (const bool automatedReference : { false, true })
        {
            auto state = bsl::ProjectState::makeDefault();
            for (auto& lane : state.patterns[0].lanes)
                for (auto& beat : lane.beats)
                    for (auto& slice : beat.slices) slice.enabled = false;
            state.patterns[0].lanes[0].beats[0].slices.assign(3, { 0, 1.0f, true });
            state.global.swingPercent = test.swing;
            state.global.swingReference = automatedReference ? bsl::SwingReference::half
                                                             : bsl::SwingReference::quarter;
            const auto plan = bsl::SequencerPlayback::preparePattern(state.patterns[0]);
            bsl::SequencerPlayback playback;
            std::vector<std::pair<int, bool>> observed;
            std::array<bsl::PlaybackEvent, 16> events;
            for (int base = 0; base < 28800; base += test.quantum)
            {
                bsl::TransportFrame frame { 48000.0, 100.0, base, test.quantum, true };
                if (automatedReference) frame.swingReference = bsl::SwingReference::quarter;
                frame.quarterNotePosition = static_cast<double>(base) / 48000.0 * 100.0 / 60.0;
                frame.patternPhaseQuarterNotes = frame.quarterNotePosition;
                bsl::PlaybackCursor cursor;
                while (!cursor.exhausted)
                {
                    const auto count = playback.renderBatch(state, frame, 0, plan,
                        std::span(events).first(capacity), cursor);
                    for (std::size_t i = 0; i < count; ++i)
                        observed.emplace_back(base + events[i].event.sampleOffset, events[i].event.velocity == 0);
                }
            }
            bool matches = observed.size() == test.offsets.size();
            for (std::size_t i = 0; i < std::min(observed.size(), test.offsets.size()); ++i)
                matches = matches && observed[i].first == test.offsets[i] && observed[i].second == (i % 2 == 1);
            check(matches, "captured native triplet lifecycle matches at both callback and batch sizes");
            if (!matches)
            {
                std::cerr << "swing=" << test.swing << " block=" << test.quantum << " batch=" << capacity << ':';
                for (const auto& event : observed) std::cerr << ' ' << event.first << (event.second ? "off" : "on");
                std::cerr << '\n';
            }
        }
}

void testOrphanReleasePrecedesNewCallbackHits()
{
    for (std::size_t capacity : { 1U, 16U })
    {
        auto state = bsl::ProjectState::makeDefault();
        bsl::SequencerPlayback playback;
        std::array<bsl::PlaybackEvent, 16> storage;
        const auto collect = [&](double phase, const bsl::PatternPlaybackPlan& plan) {
            bsl::TransportFrame frame { 48000.0, 100.0, 0, 64, true };
            frame.quarterNotePosition = phase;
            frame.patternPhaseQuarterNotes = phase;
            bsl::PlaybackCursor cursor;
            std::vector<bsl::PlaybackEvent> result;
            while (!cursor.exhausted)
            {
                auto n = playback.renderBatch(state, frame, 0, plan,
                    std::span(storage).first(capacity), cursor);
                result.insert(result.end(), storage.begin(), storage.begin() + n);
            }
            return result;
        };
        const auto first = collect(0.0, {{0.0, 0.9, 0, 4, 14}});
        check(first.size() == 1, "old pattern starts a held note");
        const auto switched = collect(0.1, {{0.1, 0.9, 0, 0, 102}, {0.1, 0.9, 1, 8, 102}});
        check(switched.size() == 3 && switched[0].event.velocity == 0
                  && switched[0].event.note == state.kit.pads[4].midiNote
                  && switched[1].event.velocity == 102 && switched[2].event.velocity == 102,
              "orphan release precedes new callback hits, matching live-switch capture");
    }
}

void testPatternChangeFlushesHeldNotesBeforeNewHits()
{
    for (std::size_t capacity : { 1U, 16U })
    {
        auto state = bsl::ProjectState::makeDefault();
        state.patterns[0].runtimeId = 1;
        bsl::SequencerPlayback playback;
        std::array<bsl::PlaybackEvent, 16> storage;
        const auto collect = [&](double phase, const bsl::PatternPlaybackPlan& plan) {
            bsl::TransportFrame frame { 48000.0, 100.0, 0, 64, true };
            frame.quarterNotePosition = phase;
            frame.patternPhaseQuarterNotes = phase;
            bsl::PlaybackCursor cursor;
            std::vector<bsl::PlaybackEvent> result;
            while (!cursor.exhausted)
            {
                const auto n = playback.renderBatch(state, frame, 0, plan,
                    std::span(storage).first(capacity), cursor);
                result.insert(result.end(), storage.begin(), storage.begin() + n);
            }
            return result;
        };
        check(collect(0.1, {{0.0, 0.9, 0, 0, 127}, {0.0, 0.9, 1, 1, 28},
                       {0.0, 0.9, 2, 12, 1}}).size() == 3, "switch fixture holds three notes");
        // A new runtime identity at the same index also represents a new pattern;
        // its start rewinds the preceding run's phase.
        state.patterns[0].runtimeId = 2;
        const auto switched = collect(0.0, {{0.0, 0.9, 0, 0, 127}, {0.0, 0.9, 2, 12, 127}});
        bool matches = switched.size() == 5;
        const std::array<std::uint8_t, 5> pads { 0, 1, 12, 0, 12 };
        for (std::size_t i = 0; matches && i < pads.size(); ++i)
            matches = switched[i].event.sampleOffset == 0
                && switched[i].event.note == state.kit.pads[pads[i]].midiNote
                && switched[i].event.velocity == (i < 3 ? 0 : 127);
        check(matches, "pattern change releases all outgoing notes in lane order before incoming hits");
    }
}

void testPatternChangeAfterLoopRetainsLaneOwnership()
{
    // Fresh Cakes captures: a 4-quarter Fill loops in the preceding callback;
    // an 8-quarter copy with identical notes does not. Moving the loop one
    // callback earlier also restores the ordinary release-first order.
    for (std::size_t capacity : { 1U, 16U })
    for (const int quarters : { 4, 8 })
    for (const bool interveningCallback : { false, true })
    for (const std::size_t heldLane : { 1U, 2U })
    {
        auto state = bsl::ProjectState::makeDefault();
        auto& pattern = state.patterns[0];
        pattern.runtimeId = 1;
        pattern.bars = { bsl::BarState::make(quarters, 4) };
        pattern.lanes.assign(3, bsl::LaneState::make(quarters));
        bsl::SequencerPlayback playback;
        std::array<bsl::PlaybackEvent, 16> storage;
        const auto collect = [&](double phase, const bsl::PatternPlaybackPlan& plan) {
            bsl::TransportFrame frame { 44100.0, 100.0, 0, 512, true };
            frame.quarterNotePosition = phase;
            frame.patternPhaseQuarterNotes = phase;
            bsl::PlaybackCursor cursor;
            std::vector<bsl::PlaybackEvent> result;
            while (!cursor.exhausted)
            {
                const auto n = playback.renderBatch(state, frame, 0, plan,
                    std::span(storage).first(capacity), cursor);
                result.insert(result.end(), storage.begin(), storage.begin() + n);
            }
            return result;
        };
        constexpr double samplesPerQuarter = 26460.0;
        const double first = 4.0 - 368.0 / samplesPerQuarter;
        const double start = quarters == 4 ? 0.0 : 4.0;
        const bsl::PatternPlaybackPlan outgoing { { start, start + 0.49, heldLane, 0, 96 } };
        check(collect(first, outgoing).size() == 1, "switch fixture holds kick across the callback edge");
        if (interveningCallback)
            check(collect(first + 512.0 / samplesPerQuarter, outgoing).empty(),
                  "held kick persists through the following callback");
        pattern.runtimeId = 2;
        pattern.bars = { bsl::BarState::make(4, 4) };
        pattern.lanes.assign(3, bsl::LaneState::make(4));
        const auto switched = collect(0.0, { { 0.0, 0.49, 0, 14, 96 },
            { 0.0, 0.49, 1, 6, 96 }, { 0.0, 0.49, 2, 0, 96 } });
        const bool retainsOwnership = quarters == 4 && !interveningCallback;
        const std::array<std::uint8_t, 4> pads = retainsOwnership
            ? std::array<std::uint8_t, 4> { 14, 6, 0, 0 }
            : std::array<std::uint8_t, 4> { 0, 14, 6, 0 };
        const std::size_t releaseIndex = retainsOwnership ? (heldLane == 2 ? 2 : 3) : 0;
        bool matches = switched.size() == pads.size();
        for (std::size_t i = 0; matches && i < pads.size(); ++i)
            matches = switched[i].event.sampleOffset == 0
                && switched[i].event.note == state.kit.pads[pads[i]].midiNote
                && switched[i].event.velocity == (i == releaseIndex ? 0 : 96);
        check(matches, "captured post-loop switch preserves retrigger and unmatched-release order");
    }
}

void testPatternChangeUsesCapturedLoopRunStart()
{
    // Original 44.1 kHz / 100 BPM / 512-frame captures: Fresh Cakes retains
    // ownership after its first loop, but releases first after its second.
    // This DJ Sucks releases first after both loops. The prior run starts at
    // exactly zero only in the first case; preserve the host's PPQ arithmetic.
    struct Capture { std::int64_t origin, block; bool retains; };
    const std::array captures {
        Capture { 105472, 210944, true }, Capture { 105472, 316928, false },
        Capture { 422912, 528384, false }, Capture { 422912, 634368, false }
    };
    for (const auto& capture : captures)
    for (const std::size_t capacity : { 1U, 16U })
    for (const std::size_t heldLane : { 1U, 2U })
    {
        auto state = bsl::ProjectState::makeDefault();
        auto& pattern = state.patterns[0];
        pattern.runtimeId = 1;
        pattern.bars = { bsl::BarState::make(4, 4) };
        pattern.lanes.assign(3, bsl::LaneState::make(4));
        bsl::SequencerPlayback playback;
        std::array<bsl::PlaybackEvent, 16> storage;
        const auto collect = [&](std::int64_t block, std::int64_t origin,
                                 const bsl::PatternPlaybackPlan& plan) {
            bsl::TransportFrame frame { 44100.0, 100.0, block, 512, true };
            frame.quarterNotePosition = static_cast<double>(block) / 44100.0 * 100.0 / 60.0;
            frame.patternOriginQuarterNotes = static_cast<double>(origin) / 44100.0 * 100.0 / 60.0;
            bsl::PlaybackCursor cursor;
            std::vector<bsl::PlaybackEvent> result;
            while (!cursor.exhausted)
            {
                const auto n = playback.renderBatch(state, frame, 0, plan,
                    std::span(storage).first(capacity), cursor);
                result.insert(result.end(), storage.begin(), storage.begin() + n);
            }
            return result;
        };
        check(collect(capture.block, capture.origin, {{0.0, 0.49, heldLane, 0, 96}}).size() == 1,
              "captured loop starts a note held across the switch");
        pattern.runtimeId = 2;
        const auto switched = collect(capture.block + 512, capture.block + 512,
            {{0.0, 0.49, 0, 14, 96}, {0.0, 0.49, 1, 6, 96}, {0.0, 0.49, 2, 0, 96}});
        const std::array<std::uint8_t, 4> pads = capture.retains
            ? std::array<std::uint8_t, 4> {14, 6, 0, 0}
            : std::array<std::uint8_t, 4> {0, 14, 6, 0};
        const std::size_t releaseIndex = capture.retains ? (heldLane == 2 ? 2 : 3) : 0;
        bool matches = switched.size() == pads.size();
        for (std::size_t i = 0; matches && i < pads.size(); ++i)
            matches = switched[i].event.sampleOffset == 0
                && switched[i].event.note == state.kit.pads[pads[i]].midiNote
                && switched[i].event.velocity == (i == releaseIndex ? 0 : 96);
        check(matches, "captured loop-run start determines pattern-switch release order");
    }
}

void testDenseSwingLoopSkipsGatesBeforeFirstCycleSample()
{
    // Swing to Pitch reference: 44.1 kHz / 100 BPM / 512 frames. The
    // floating-point host clock first reaches the next loop at sample 211681.
    // Both first gates have already ended then; the second slices sound once.
    for (std::size_t capacity : { 1U, 16U })
    {
        auto state = bsl::ProjectState::makeDefault();
        state.global.swingPercent = -200.0;
        state.global.swingReference = bsl::SwingReference::quarter;
        auto& pattern = state.patterns[0];
        pattern.bars = { bsl::BarState::make(4, 4), bsl::BarState::make(4, 4) };
        pattern.lanes.assign(2, bsl::LaneState::make(8));
        pattern.lanes[0].beats[0] = bsl::BeatState::withSubdivision(32, 1, 0.75f);
        pattern.lanes[1].beats[0] = bsl::BeatState::withSubdivision(24, 0, 0.75f);
        const auto plan = bsl::SequencerPlayback::preparePattern(pattern);
        bsl::SequencerPlayback playback;
        bsl::TransportFrame frame { 44100.0, 100.0, 211456, 512, true };
        frame.quarterNotePosition = 211456.0 / 44100.0 * 100.0 / 60.0;
        frame.patternOriginQuarterNotes = 0.0;
        std::array<bsl::PlaybackEvent, 16> events;
        bsl::PlaybackCursor cursor;
        int boundaryOns = 0, boundaryOffs = 0, earlyEvents = 0;
        while (!cursor.exhausted)
        {
            const auto count = playback.renderBatch(state, frame, 0, plan,
                std::span(events).first(capacity), cursor);
            for (std::size_t i = 0; i < count; ++i)
            {
                const auto& event = events[i].event;
                if (event.sampleOffset < 225) ++earlyEvents;
                if (event.sampleOffset == 225)
                {
                    if (event.velocity) ++boundaryOns;
                    else ++boundaryOffs;
                }
            }
        }
        check(boundaryOns == 2 && boundaryOffs == 0 && earlyEvents == 0,
              "dense swung loop skips expired sub-sample gates and catches up once per lane");
    }
}

void testExpiredNoteReleasedBeforeLoopRetrigger()
{
    for (std::size_t capacity : { 1U, 16U })
    {
        auto state = bsl::ProjectState::makeDefault();
        const double duration = state.patterns[0].durationInQuarterNotes();
        bsl::PatternPlaybackPlan plan {
            { 0.0, 0.49, 0, 4, 55 },
            { duration - 0.5, duration - 0.01, 0, 4, 55 }
        };
        bsl::SequencerPlayback playback;
        std::array<bsl::PlaybackEvent, 16> storage;
        const auto collect = [&](double phase, int blockSize) {
            bsl::TransportFrame frame { 44100.0, 100.0, 0, blockSize, true };
            frame.quarterNotePosition = phase;
            frame.patternPhaseQuarterNotes = phase;
            bsl::PlaybackCursor cursor;
            std::vector<bsl::PlaybackEvent> result;
            while (!cursor.exhausted)
            {
                auto n = playback.renderBatch(state, frame, 0, plan,
                    std::span(storage).first(capacity), cursor);
                result.insert(result.end(), storage.begin(), storage.begin() + n);
            }
            return result;
        };
        check(collect(duration - 0.5, 64).size() == 1, "loop tail note starts");
        // The previous gate ended between callbacks; the next cycle begins
        // later in this callback. Original DaasSeven captures release at zero.
        const auto events = collect(duration - 0.009, 512);
        check(events.size() == 2 && events[0].event.velocity == 0
                  && events[0].event.sampleOffset == 0
                  && events[1].event.velocity == 55
                  && events[1].event.sampleOffset > 0,
              "expired loop note releases at callback start before next-cycle hit");
    }
}

void testCapturedOverlappingLanes()
{
    for (int shortLane : { 0, 1 })
        for (std::size_t capacity : { 1U, 16U })
        {
            auto state = bsl::ProjectState::makeDefault();
            for (auto& lane : state.patterns[0].lanes)
                for (auto& beat : lane.beats)
                    for (auto& slice : beat.slices) slice.enabled = false;
            for (int lane = 0; lane < 2; ++lane)
            {
                auto& slices = state.patterns[0].lanes[lane].beats[0].slices;
                slices.assign(lane == shortLane ? 4 : 1, { 0, 0.75f, false });
                slices[0].enabled = true;
            }
            const auto plan = bsl::SequencerPlayback::preparePattern(state.patterns[0]);
            bsl::SequencerPlayback playback;
            std::vector<std::pair<int, bool>> observed;
            std::array<bsl::PlaybackEvent, 16> events;
            for (int base = 0; base < 28800; base += 64)
            {
                bsl::TransportFrame frame { 48000.0, 100.0, base, 64, true };
                frame.quarterNotePosition = static_cast<double>(base) / 48000.0 * 100.0 / 60.0;
                frame.patternPhaseQuarterNotes = frame.quarterNotePosition;
                bsl::PlaybackCursor cursor;
                while (!cursor.exhausted)
                {
                    auto count = playback.renderBatch(state, frame, 0, plan, std::span(events).first(capacity), cursor);
                    for (std::size_t i = 0; i < count; ++i)
                    {
                        observed.emplace_back(base + events[i].event.sampleOffset, events[i].event.velocity == 0);
                        if (events[i].event.velocity == 0)
                            check(events[i].releaseVelocity == 95, "native release retains onset velocity");
                    }
                }
            }
            const std::vector<std::pair<int, bool>> expected {{0,false},{0,false},{7056,true},{28224,true}};
            check(observed == expected, "native overlapping lanes release independently at either batch capacity");
        }
}

void testCapturedQuantizedArrivalInBoundaryCallback()
{
    // Djenterator at 44.1 kHz / 100 BPM: QN 36 is sample 952560,
    // inside the callback beginning at 952320. Unlike an earlier queued
    // request, an input received here switches at its own MIDI offset.
    for (const auto offset : {80, 239, 240, 241})
        for (const bool replacePending : {false, true})
        {
            bsl::PatternScheduler scheduler(0);
            std::array<bsl::PatternRenderSegment, 3> segments {};
            auto frame = [](std::int64_t sample) {
                return bsl::SchedulerTransport {
                    44100.0, 100.0, sample, 512, true,
                    static_cast<double>(sample) / 26460.0 };
            };
            const std::array queued {
                bsl::PatternTrigger {1, 1, bsl::PatternQuantization::whole}};
            scheduler.planBlock(frame(951808),
                replacePending ? std::span<const bsl::PatternTrigger>(queued)
                               : std::span<const bsl::PatternTrigger>(), segments);
            const std::array arrival {
                bsl::PatternTrigger {offset, 2, bsl::PatternQuantization::whole}};
            const auto count = scheduler.planBlock(frame(952320), arrival, segments);
            check(count == 2, "boundary-callback arrival splits the playing pattern");
            check(count == 2 && segments[0].patternId == 0
                      && segments[0].sampleOffset == 0 && segments[0].sampleCount == offset,
                  "old pattern plays until the incoming quantized MIDI event");
            check(count == 2 && segments[1].patternId == 2
                      && segments[1].sampleOffset == offset
                      && segments[1].sampleCount == 512 - offset
                      && segments[1].phaseQuarterNotes == 0.0,
                  "new boundary request wins at its received offset and starts at zero");
        }
}

void testCapturedWholePatternCallbackTiming()
{
    struct Capture
    {
        int block;
        int input;
        double bpm;
        int boundary;
    };
    // Original-plugin captures: 140 BPM callback rounding and a delayed MIDI61
    // at 100 BPM whose first changed PCM frame is exactly 115200 (2.4 seconds).
    constexpr std::array captures {
        Capture {64, 1001, 140.0, 82285},
        Capture {257, 1001, 140.0, 82285},
        Capture {1024, 1001, 140.0, 82285},
        Capture {1024, 10001, 140.0, 82285},
        Capture {64, 48000, 100.0, 115200},
    };
    for (const auto& capture : captures)
    {
        const auto block = capture.block;
        const auto input = capture.input;
        bsl::PatternScheduler scheduler(0);
        std::array<bsl::PatternRenderSegment, 3> segments {};
        int switched = -1;
        for (int cursor = 0; cursor < capture.boundary + block * 2; cursor += block)
        {
            auto frame = transport(cursor, block,
                static_cast<double>(cursor) / 48000.0 * capture.bpm / 60.0);
            frame.bpm = capture.bpm;
            const std::array trigger { bsl::PatternTrigger {
                input - cursor, 1, bsl::PatternQuantization::whole } };
            const bool receive = input >= cursor && input < cursor + block;
            const auto count = scheduler.planBlock(frame,
                receive ? std::span<const bsl::PatternTrigger>(trigger)
                        : std::span<const bsl::PatternTrigger>(), segments);
            for (std::size_t i = 0; i < count; ++i)
                if (switched < 0 && segments[i].patternId == 1)
                    switched = cursor + segments[i].sampleOffset;
        }
        const int expected = input < block ? 0 : (capture.boundary / block) * block;
        check(switched == expected,
              "captured whole-pattern switch uses the containing callback start");
    }
}

void testCapturedQuarterPatternCallbackTiming()
{
    for (const auto block : {1024})
        for (const auto input : {1001, 10001})
        {
            if (input == 10001 && block != 1024)
                continue;
            bsl::PatternScheduler scheduler(0);
            std::array<bsl::PatternRenderSegment, 3> segments {};
            int switched = -1;
            for (int cursor = 0; cursor < 84000; cursor += block)
            {
                auto frame = transport(cursor, block,
                    static_cast<double>(cursor) / 48000.0 * 140.0 / 60.0);
                frame.bpm = 140.0;
                const std::array trigger { bsl::PatternTrigger {
                    input - cursor, 1, bsl::PatternQuantization::quarter } };
                const bool receive = input >= cursor && input < cursor + block;
                const auto count = scheduler.planBlock(frame,
                    receive ? std::span<const bsl::PatternTrigger>(trigger)
                            : std::span<const bsl::PatternTrigger>(), segments);
                for (std::size_t i = 0; i < count; ++i)
                    if (switched < 0 && segments[i].patternId == 1)
                        switched = cursor + segments[i].sampleOffset;
            }
            const int expected = input < block ? 0 : 20480;
            check(switched == expected,
                  "captured quarter-pattern switch uses the containing callback start");
        }
}

void testCapturedRemainingPatternCallbackTiming()
{
    for (const auto mode : {bsl::PatternQuantization::eighth, bsl::PatternQuantization::half,
                            bsl::PatternQuantization::sixteenth, bsl::PatternQuantization::thirtySecond})
      for (const auto block : {1024})
        for (const auto input : {10001})
        {
            if (input == 10001 && block != 1024)
                continue;
            bsl::PatternScheduler scheduler(0);
            std::array<bsl::PatternRenderSegment, 3> segments {};
            int switched = -1;
            for (int cursor = 0; cursor < 84000; cursor += block)
            {
                auto frame = transport(cursor, block,
                    static_cast<double>(cursor) / 48000.0 * 140.0 / 60.0);
                frame.bpm = 140.0;
                const std::array trigger { bsl::PatternTrigger {
                    input - cursor, 1, mode } };
                const bool receive = input >= cursor && input < cursor + block;
                const auto count = scheduler.planBlock(frame,
                    receive ? std::span<const bsl::PatternTrigger>(trigger)
                            : std::span<const bsl::PatternTrigger>(), segments);
                for (std::size_t i = 0; i < count; ++i)
                    if (switched < 0 && segments[i].patternId == 1)
                        switched = cursor + segments[i].sampleOffset;
            }
            const int expected = mode == bsl::PatternQuantization::half ? 40960 : 10240;
            check(switched == expected,
                  "captured remaining quantized-pattern switch uses the containing callback start");
        }
}

void testAtomicResetRequestIsConsumedExactlyOnce()
{
    bsl::AudioThreadResetRequest request;
    check(!request.consume(), "fresh reset request is clear");
    request.request();
    request.request();
    check(request.consume(), "audio thread consumes a requested reset");
    check(!request.consume(), "one consume clears coalesced reset requests");
}

void testChannelChangeRetainsHeldNoteReleases()
{
    // Larger lane counts extend candidate lifecycle coverage; original captures
    // currently establish routing for two lanes only.
    for (const std::size_t laneCount : { 2u, 3u, 4u, 16u })
    for (const int channel : { 0, 1, 7, 16 })
    for (const bool stop : { false, true })
    {
        auto state = bsl::ProjectState::makeDefault();
        state.global.midiChannel = channel;
        auto& pattern = state.patterns[0];
        pattern.lanes.assign(laneCount, bsl::LaneState::make(4));
        for (std::size_t lane = 0; lane < laneCount; ++lane)
            pattern.lanes[lane].beats[0] = bsl::BeatState::withSubdivision(1, static_cast<std::uint8_t>(lane), 0.5f);
        const auto plan = bsl::SequencerPlayback::preparePattern(pattern);
        bsl::SequencerPlayback playback;
        const auto render = [&](bsl::TransportFrame frame) {
            std::vector<bsl::PlaybackEvent> result;
            std::array<bsl::PlaybackEvent, 1> storage;
            bsl::PlaybackCursor cursor;
            while (!cursor.exhausted && result.size() < laneCount * 2 + 1)
            {
                const auto count = playback.renderBatch(state, frame, 0, plan, storage, cursor);
                for (std::size_t i = 0; i < count; ++i) result.push_back(storage[i]);
            }
            check(cursor.exhausted, "channel lifecycle exhausts bounded output batches");
            return result;
        };
        const auto ons = render({ 48000.0, 100.0, 0, 64, true });
        state.global.midiChannel = channel == 7 ? 16 : 7;
        const auto offs = render({ 48000.0, 100.0, stop ? 64 : 28224, 64, !stop });
        check(ons.size() == laneCount && offs.size() == laneCount, "channel change retains all lane releases at gate or stop");
        for (std::size_t i = 0; i < std::min(ons.size(), offs.size()); ++i)
        {
            const int expected = channel == 0 ? static_cast<int>(ons[i].laneIndex + 1) : channel;
            check(ons[i].event.channel == expected && offs[i].event.channel == expected
                      && ons[i].event.velocity == 64 && offs[i].event.velocity == 0
                      && offs[i].releaseVelocity == 64,
                  "held notes release on their original channel after a live channel change");
        }
    }
}

void testVisualSliceTimingIsSeparateAndBounded()
{
    for (const bool automatedReference : { false, true })
    {
        auto state = bsl::ProjectState::makeDefault();
        state.global.sequencerEnabled = true;
        state.global.swingPercent = 50.0;
        state.global.swingReference = bsl::SwingReference::quarter;
        auto& pattern = state.patterns[0];
        pattern.bars = { bsl::BarState::make(1, 4) };
        pattern.lanes = { bsl::LaneState::make(1) };
        auto& beat = pattern.lanes[0].beats[0];
        beat = bsl::BeatState::withSubdivision(4, 0, 1.0f);
        beat.slices[1].enabled = false;
        beat.slices[3].enabled = false;
        const auto audible = bsl::SequencerPlayback::preparePattern(pattern);
        const auto visual = bsl::SequencerPlayback::prepareVisualPattern(pattern);
        check(audible.size() == 2 && visual.size() == 4
                  && audible[0].end == 0.25 * 0.98 && visual[0].end == 0.25,
              "visual intervals include rests and extend beyond unchanged MIDI gates");

        bsl::TransportFrame frame { 48000.0, 120.0, 240000, 24000, true };
        if (automatedReference) frame.swingReference = bsl::SwingReference::eighth;
        frame.quarterNotePosition = 10.0;
        frame.patternPhaseQuarterNotes = 0.0;
        const auto collect = [&] {
            std::array<bsl::VisualSliceEvent, 1> storage;
            bsl::VisualSliceCursor cursor;
            std::vector<bsl::VisualSliceEvent> observed;
            while (!cursor.exhausted)
            {
                const auto count = bsl::SequencerPlayback::renderVisualBatch(
                    state, frame, 0, visual, storage, cursor);
                observed.insert(observed.end(), storage.begin(), storage.begin()
                    + static_cast<std::ptrdiff_t>(count));
            }
            return observed;
        };
        const auto boundary = [&](double position) {
            return bsl::Sequencer::applySwing(position, 50.0,
                automatedReference ? bsl::SwingReference::eighth : bsl::SwingReference::quarter) * 24000.0;
        };
        const auto observed = collect();
        check(observed.size() == 4, "capacity-one visual cursor retains sounding and silent intervals");
        for (std::size_t i = 0; i < observed.size(); ++i)
            check(std::abs(observed[i].sampleOffset - boundary(static_cast<double>(i) / 4.0)) <= 1
                      && std::abs(observed[i].endSampleOffset - boundary(static_cast<double>(i + 1) / 4.0)) <= 1
                      && observed[i].sliceIndex == i,
                  "slice start and end follow live swing and segment-local phase");

        // A seek inside the 2% tail after note-off must still light the sector.
        const double tail = (boundary(0.25 * 0.98) + boundary(0.25)) * 0.5;
        frame.patternPhaseQuarterNotes = tail / 24000.0;
        frame.blockSize = 16;
        const auto seek = collect();
        check(seek.size() == 1 && seek[0].sampleOffset == 0 && seek[0].sliceIndex == 0
                  && std::abs(seek[0].endSampleOffset - (boundary(0.25) - tail)) <= 1,
              "mid-slice seek lights the sounding sector even after its MIDI gate");
        frame.patternPhaseQuarterNotes = (boundary(0.25) + boundary(0.5)) * 0.5 / 24000.0;
        const auto rest = collect();
        check(rest.size() == 1 && rest[0].sampleOffset == 0 && rest[0].sliceIndex == 1,
              "mid-slice seek lights a silent sector");

        frame.patternPhaseQuarterNotes = 1.0 + tail / 24000.0;
        const auto wrap = collect();
        check(wrap.size() == 1 && wrap[0].sliceIndex == 0
                  && std::abs(wrap[0].endSampleOffset - seek[0].endSampleOffset) <= 1,
              "wrapped cycle retains the same local visual endpoint");

        // Existing intervals must be refreshed without rebuilding the plan.
        frame.patternPhaseQuarterNotes = (0.25 + boundary(0.25) / 24000.0) * 0.5;
        const auto beforeTempo = collect();
        frame.bpm = 60.0;
        const auto afterTempo = collect();
        check(beforeTempo.size() == 1 && afterTempo.size() == 1
                  && afterTempo[0].sliceIndex == 0
                  && std::abs(afterTempo[0].endSampleOffset - 2 * beforeTempo[0].endSampleOffset) <= 1,
              "live tempo change refreshes a held sector's remaining duration");
        frame.swingPercent = 0.0;
        const auto afterSwing = collect();
        check(afterSwing.size() == 1 && afterSwing[0].sliceIndex == 1
                  && afterSwing[0].sampleOffset == 0,
              "live swing change selects the new current sector instead of retaining the old hold");
        frame.playing = false;
        check(collect().empty(), "stopped transport emits no visual intervals");
    }
}

void testSwitchedOriginPreservesCapturedSampleBoundaries()
{
    auto state = bsl::ProjectState::makeDefault();
    auto& pattern = state.patterns[0];
    pattern.bars = { bsl::BarState::make(8, 4) };
    pattern.lanes.assign(1, bsl::LaneState::make(8));
    const double origin = 211456.0 / 44100.0 * 100.0 / 60.0;
    const std::array<double, 3> positions { 1.0 / 12.0, 0.25, 2.0 / 3.0 };
    const std::array<int, 3> expected { 1060381, 1064791, 1075815 };
    for (std::size_t i = 0; i < positions.size(); ++i)
    {
        const int block = expected[i] / 512 * 512;
        bsl::TransportFrame frame { 44100.0, 100.0, block, 512, true };
        frame.quarterNotePosition = static_cast<double>(block) / 44100.0 * 100.0 / 60.0;
        frame.patternPhaseQuarterNotes = frame.quarterNotePosition - origin;
        frame.patternOriginQuarterNotes = origin;
        const std::array<bsl::PlaybackStep, 1> plan {{ { positions[i], positions[i] + 0.01, 0, 4, 96, 0, i } }};
        bsl::SequencerPlayback playback;
        bsl::PlaybackCursor cursor;
        std::array<bsl::PlaybackEvent, 8> events;
        const auto count = playback.renderBatch(state, frame, 0, plan, events, cursor);
        bool matched = false;
        for (std::size_t j = 0; j < count; ++j)
            if (events[j].event.velocity != 0)
                matched = block + events[j].event.sampleOffset == expected[i];
        check(matched, "switched origin retains original hi-hat sample boundaries");
    }
}

} // namespace

int main()
{
    testSwitchedOriginPreservesCapturedSampleBoundaries();
    testVisualSliceTimingIsSeparateAndBounded();
    testChannelChangeRetainsHeldNoteReleases();
    testUnquantizedTriggerUsesEventOffset();
    testHostPpqOverridesSampleTimeline();
    testAbsoluteSampleAndBpmFallbackChoosesBoundary();
    testTempoChangesPreserveTheQuantizationGrid();
    testTempoRampPreservesPhaseAndPendingTrigger();
    testForwardPpqOnlySeekClearsPendingTrigger();
    testSchedulerRejectsUnrepresentablePositions();
    testLatestTriggerForOneBoundaryWins();
    testBoundedCollectorRetainsTheLatestSameBoundaryTrigger();
    testMidBlockSplitAdvancesOldPhaseAndZerosNewPhase();
    testSegmentedRenderingEmitsNewPatternOnlyAtBoundary();
    testPendingTriggerSurvivesUntilFutureBlock();
    testStopClearsPendingAndPhaseState();
    testTransportDiscontinuityClearsPendingAndPhaseState();
    testHostStartAndSeekPhaseLockThePattern();
    testHostPhaseDoesNotAccumulateCallbackDrift();
    testCapturedWholePatternCallbackTiming();
    testCapturedQuantizedArrivalInBoundaryCallback();
    testCapturedQuarterPatternCallbackTiming();
    testCapturedRemainingPatternCallbackTiming();
    testAtomicResetRequestIsConsumedExactlyOnce();
    testCapturedSimultaneousOrder();
    testImportedTimingReachesPlayback();
    testPlaybackRejectsAbsurdHostPositions();
    testCapturedDenseTiming();
    testCapturedCallbackReleaseLifecycle();
    testCapturedOverlappingLanes();
    testDenseSwingLoopSkipsGatesBeforeFirstCycleSample();
    testExpiredNoteReleasedBeforeLoopRetrigger();
    testOrphanReleasePrecedesNewCallbackHits();
    testPatternChangeFlushesHeldNotesBeforeNewHits();
    testPatternChangeAfterLoopRetainsLaneOwnership();
    testPatternChangeUsesCapturedLoopRunStart();
    if (failures != 0)
        return EXIT_FAILURE;
    std::cout << "All scheduler tests passed\n";
    return EXIT_SUCCESS;
}
