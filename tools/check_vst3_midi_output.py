#!/usr/bin/env python3
"""Exercise tutorial MIDI workflows through the built VST3 ABI, using synthetic audio."""
from __future__ import annotations

import argparse
import copy
import json
import math
from pathlib import Path
import subprocess

from measure_effect_parity import (module_path, native_state, read_pcm24,
                                   sha256_file, write_impulse_pcm24)

SAMPLE_RATE = 48000
TEMPO = 140
FRAMES_PER_QUARTER = SAMPLE_RATE * 60 / TEMPO
BLOCK_SIZES = (64, 257, 1024)


def rounded(value: float) -> int:
    return math.floor(value + 0.5)


def note(sample: int, kind: str, pitch: int, velocity: int = 0, channel: int = 1) -> tuple:
    return sample, kind, channel, pitch, velocity


def canonical(events: list[dict]) -> list[tuple]:
    return sorted((e['sample'], e['type'], e['channel'], e.get('note'), e.get('velocity'))
                  for e in events)


def beat(count: int, *, alternating: bool = False) -> list[dict]:
    return [{'padIndex': i % 2 if alternating else 1,
             'velocity': (0.25, 0.5, 0.75, 1.0)[i % 4] if alternating else 0.75,
             'enabled': True, 'velocityAssigned': True} for i in range(count)]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--host', type=Path, required=True)
    parser.add_argument('--artifacts-dir', type=Path, required=True)
    args = parser.parse_args()
    args.artifacts_dir.mkdir(parents=True, exist_ok=True)
    impulse = args.artifacts_dir / 'synthetic-impulse.wav'
    write_impulse_pcm24(impulse)
    state = native_state(impulse)
    state['global'].update(sequencerEnabled=True, samplerEnabled=False)
    # The saved standalone tempo deliberately disagrees with the host.
    state['pads'][0]['midiNote'] = 60
    state['pads'][1]['midiNote'] = 61
    digest = sha256_file(module_path(args.plugin))
    cases = []

    def run_case(name: str, project: dict, active_frames: int, inputs: list[tuple],
                 expected: list[tuple], block: int, tempo: float = TEMPO, *, pre_stop_only: bool = False,
                 legacy_immediate: bool = False, controllers: tuple = (), post_stop_frames: int | None = None,
                 restart_frames: int = 0, ordered_expected: list[tuple] | None = None) -> None:
        case_dir = args.artifacts_dir / f'{name}-{block}'
        case_dir.mkdir(exist_ok=True)
        preset = case_dir / 'state.json'
        preset.write_text(json.dumps(project))
        output = case_dir / 'audio.wav'
        command = [str(args.host), '--plugin', str(args.plugin), '--state', str(preset),
                   '--output', str(output), '--expect-sha256', digest,
                   '--sample-rate', str(SAMPLE_RATE), '--block-size', str(block),
                   '--active-frames', str(active_frames), '--post-stop-frames', str(block if post_stop_frames is None else post_stop_frames),
                   '--play-sequencer', '--tempo', str(tempo)]
        if restart_frames:
            command.extend(('--restart-frames', str(restart_frames)))
        for event in inputs:
            command.extend(('--midi', ':'.join(map(str, event))))
        for event in controllers:
            command.extend(('--cc', ':'.join(map(str, event))))
        proc = subprocess.run(command, text=True, capture_output=True, timeout=120)
        (case_dir / 'stderr.log').write_text(proc.stderr)
        (case_dir / 'host.json').write_text(proc.stdout)
        errors = []
        report = {}
        if proc.returncode:
            errors.append(f'host exited {proc.returncode}: {proc.stderr[-1000:]}')
        else:
            report = json.loads(proc.stdout)
            if restart_frames and (report.get('restart_frames') != restart_frames or
                                   report.get('restart_capture_sample') != active_frames + post_stop_frames):
                errors.append('restart capture metadata differs from requested transport')
            if ordered_expected is not None:
                ordered_actual = [(e['sample'], e['type'], e['channel'], e.get('note'), e.get('velocity'))
                                  for e in report['output_midi_events']]
                if ordered_actual != ordered_expected:
                    errors.append('raw MIDI event order differs from original capture')
            actual = canonical(report['output_midi_events'])
            if pre_stop_only:
                actual = [event for event in actual if event[0] < active_frames]
            if legacy_immediate:
                # Off is candidate-only compatibility, not a native mode. The
                # trigger and host stop must be exact; the intervening musical
                # grid allows one sample for continuous-clock quantization.
                wanted = sorted(expected)
                matches = len(actual) == len(wanted) and all(
                    event[1:] == target[1:] and abs(event[0] - target[0]) <=
                    (0 if target[0] in (1001, active_frames) else 1)
                    for event, target in zip(actual, wanted))
            else:
                matches = actual == sorted(expected)
            if not matches:
                errors.append('MIDI events differ from expected sample positions, notes, velocities or gates')
            sample_rate, audio = read_pcm24(output)
            if sample_rate != SAMPLE_RATE or audio.any():
                errors.append('sampler-disabled MIDI mode must output silent audio')
        result = {'name': name, 'block_size': block, 'host_tempo': tempo, 'pass': not errors, 'errors': errors,
                  'expected': sorted(expected), 'actual': canonical(report.get('output_midi_events', [])),
                  'host_report': str(case_dir / 'host.json'), 'pre_stop_only': pre_stop_only,
                  'timing_contract': ('legacy compatibility: exact trigger/stop, other events within one sample'
                                      if legacy_immediate else 'exact expected event samples')}
        if ordered_expected is not None:
            result['ordered_expected'] = ordered_expected
            result['ordered_actual'] = [
                (e['sample'], e['type'], e['channel'], e.get('note'), e.get('velocity'))
                for e in report.get('output_midi_events', [])]
        cases.append(result)
        print(f"{name}/{block}: {'PASS' if not errors else 'FAIL: ' + '; '.join(errors)}", flush=True)

    # Direct original captures: fixed drum input survives sampler bypass and
    # editable output remapping. Unmapped notes are not general MIDI thru.
    fixed_inputs = {36, 38, 37, 39, 42, 46, 49, 51, 57, 55, 43, 41, 54, 40, 53, 56}
    # Any mode also preserves incoming channels 7 and 16 in original captures.
    for channel, input_channel in ((0, 1), (1, 1), (2, 1), (0, 7), (0, 16)):
        forwarded = copy.deepcopy(state)
        forwarded['global']['midiChannel'] = channel
        for pattern in forwarded['patterns']:
            for lane in pattern['lanes']:
                for slices in lane['beats']:
                    for segment in slices:
                        segment['enabled'] = False
        inputs, expected = [], []
        for pitch in range(35, 59):
            frame = 1000 + (pitch - 35) * 200
            inputs.extend(((frame, pitch, 100, input_channel),
                           (frame + 80, pitch, 0, input_channel)))
            if pitch in fixed_inputs:
                expected.extend((note(frame, 'note_on', pitch, 100, channel or input_channel),
                                 note(frame + 80, 'note_off', pitch, 0, channel or input_channel)))
        for block in BLOCK_SIZES:
            run_case(f'fixed-drum-input-{channel}-incoming-{input_channel}', forwarded, 6000, inputs, expected, block)

    # Original fixed channel 2 remaps input channel 7 rather than filtering it.
    remapped_input = copy.deepcopy(forwarded)
    remapped_input['global']['midiChannel'] = 2
    for block in BLOCK_SIZES:
        run_case('incoming-fixed-channel-remap', remapped_input, 6000,
                 [(64, 36, 100, 7), (80, 36, 0, 7)],
                 [note(64, 'note_on', 36, 100, 2),
                  note(80, 'note_off', 36, 0, 2)], block)

    # Direct original capture: an input retrigger releases the previous input
    # with the new velocity; the first off closes it and the second is ignored.
    retrigger = copy.deepcopy(forwarded)
    retrigger['global']['midiChannel'] = 1
    for block in BLOCK_SIZES:
        run_case('incoming-retrigger', retrigger, 6000,
                 [(64, 36, 100), (72, 36, 90), (80, 36, 0), (96, 36, 0)],
                 [note(64, 'note_on', 36, 100), note(72, 'note_off', 36, 90),
                  note(72, 'note_on', 36, 90), note(80, 'note_off', 36)], block)

    # Original emits nothing for releases without a held incoming gate.
    for block in BLOCK_SIZES:
        run_case('incoming-orphan-release', retrigger, 6000,
                 [(64, 36, 0), (80, 36, 0)], [], block)

    # Original CC123 is not forwarded and does not consume the held input gate.
    for block in BLOCK_SIZES:
        run_case('incoming-all-notes-off', retrigger, 6000,
                 [(64, 36, 100), (80, 36, 0)],
                 [note(64, 'note_on', 36, 100), note(80, 'note_off', 36)], block,
                 controllers=((72, 123, 0),))

    # Incoming input replaces the first matching lane, not all held lanes and
    # not necessarily the oldest note. Other lanes retain their scheduled off.
    for reversed_lanes in (False, True):
        layered = copy.deepcopy(retrigger)
        layered['pads'][0]['midiNote'] = 36
        first_lane = layered['patterns'][0]['lanes'][0]
        second_lane = copy.deepcopy(first_lane)
        layered['patterns'][0]['lanes'] = [first_lane, second_lane]
        full = [{'padIndex': 0, 'velocity': 0.5, 'enabled': True,
                 'velocityAssigned': True}]
        divided = [{'padIndex': 0, 'velocity': 0.75, 'enabled': i == 1,
                    'velocityAssigned': True} for i in range(4)]
        first_lane['beats'][0] = copy.deepcopy(divided if reversed_lanes else full)
        second_lane['beats'][0] = copy.deepcopy(full if reversed_lanes else divided)
        expected = [note(0, 'note_on', 36, 64), note(6000, 'note_on', 36, 95),
                    note(7000, 'note_off', 36, 100), note(7000, 'note_on', 36, 100),
                    note(8000, 'note_off', 36),
                    note(23520 if reversed_lanes else 11880, 'note_off', 36,
                         64 if reversed_lanes else 95)]
        for block in BLOCK_SIZES:
            run_case(f'incoming-layered-{int(reversed_lanes)}', layered, 30000,
                     [(7000, 36, 100), (8000, 36, 0)], expected, block, tempo=120)
            # Original captures in both lane orders release every scheduled lane,
            # including the input-replaced one, and consume the input gate.
            run_case(f'incoming-layered-stop-{int(reversed_lanes)}', layered, 7001,
                     [(7000, 36, 100), (8000, 36, 0)],
                     expected[:4] + [note(7001, 'note_off', 36, 64),
                                     note(7001, 'note_off', 36, 95)],
                     block, tempo=120, post_stop_frames=4096,
                     ordered_expected=expected[:4] + [
                         note(7001, 'note_off', 36, 95 if reversed_lanes else 64),
                         note(7001, 'note_off', 36, 64 if reversed_lanes else 95)])
            # Original stop-gap-restart captures match both lane orders, including
            # simultaneous release order and the restarted beat at capture 11097.
            run_case(f'incoming-layered-restart-{int(reversed_lanes)}', layered, 7001,
                     [(7000, 36, 100), (8000, 36, 0)],
                     expected[:4] + [note(7001, 'note_off', 36, 64),
                                     note(7001, 'note_off', 36, 95),
                                     note(11097, 'note_on', 36, 64),
                                     note(12097, 'note_off', 36, 64)],
                     block, tempo=120, post_stop_frames=4096, restart_frames=1000,
                     ordered_expected=expected[:4] + [
                         note(7001, 'note_off', 36, 95 if reversed_lanes else 64),
                         note(7001, 'note_off', 36, 64 if reversed_lanes else 95),
                         note(11097, 'note_on', 36, 64),
                         note(12097, 'note_off', 36, 64)])
            repeated = expected[:4] + [note(7500, 'note_off', 36, 90),
                                       note(7500, 'note_on', 36, 90)] + expected[4:]
            run_case(f'incoming-layered-repeat-{int(reversed_lanes)}', layered, 30000,
                     [(7000, 36, 100), (7500, 36, 90), (8000, 36, 0)],
                     repeated, block, tempo=120)

    # Original direct capture: incoming drum retrigger closes the sequencer gate
    # with the incoming velocity, then replaces it (no later scheduled off).
    overlap = copy.deepcopy(forwarded)
    overlap['global']['midiChannel'] = 1
    overlap['pads'][0]['midiNote'] = 36
    first = overlap['patterns'][0]['lanes'][0]['beats'][0]
    first[:] = [{'padIndex': 0, 'velocity': 0.5, 'enabled': True,
                 'velocityAssigned': True}]
    for block in BLOCK_SIZES:
        run_case('incoming-sequencer-overlap', overlap, 48000,
                 [(64, 36, 100), (80, 36, 0)],
                 [note(0, 'note_on', 36, 64), note(64, 'note_off', 36, 100),
                  note(64, 'note_on', 36, 100), note(80, 'note_off', 36)],
                 block, tempo=120)

    reverse = copy.deepcopy(overlap)
    beats = reverse['patterns'][0]['lanes'][0]['beats']
    beats[1] = copy.deepcopy(beats[0])
    beats[0][0]['enabled'] = False
    for block in BLOCK_SIZES:
        run_case('sequencer-incoming-overlap', reverse, 48000,
                 [(64, 36, 100), (47900, 36, 0)],
                 [note(64, 'note_on', 36, 100), note(24000, 'note_off', 36, 64),
                  note(24000, 'note_on', 36, 64), note(47520, 'note_off', 36, 64)],
                 block, tempo=120)

    # Owned-original captures, 2026-11-15: 48 kHz, 100 BPM, block 64.
    # Fixed channels route every lane together; Any (0) is one channel per lane.
    for channel in (0, 1, 7, 16):
        routed = copy.deepcopy(state)
        routed['global']['midiChannel'] = channel
        for pad, pitch in enumerate((36, 46, 42, 38)):
            routed['pads'][pad]['midiNote'] = pitch
        pattern = routed['patterns'][0]
        pattern['lanes'] = [copy.deepcopy(pattern['lanes'][0]) for _ in range(2)]
        for lane, entry in enumerate(pattern['lanes']):
            entry['beats'] = [[dict(padIndex=lane * 2 + min(index, 1), velocity=0.5,
                                   enabled=index < 2, velocityAssigned=True)] for index in range(4)]
        captured = ((0, 'note_on', 36, 0), (0, 'note_on', 42, 1),
                    (28224, 'note_off', 36, 0), (28224, 'note_off', 42, 1),
                    (28800, 'note_on', 46, 0), (28800, 'note_on', 38, 1),
                    (57024, 'note_off', 46, 0), (57024, 'note_off', 38, 1))
        expected = [note(sample, kind, pitch, 64, lane + 1 if channel == 0 else channel)
                    for sample, kind, pitch, lane in captured]
        run_case(f'midi-channel-{channel}', routed, 57025, [], expected, 64, tempo=100)

    # Original captures, 2026-11-27: three, four and sixteen simultaneous
    # lanes, including repeated notes on a fixed channel. Preserve duplicates
    # and raw ordering, not only the set of routed notes.
    for lane_count in (3, 4, 16):
        for channel in (0, 7):
            routed = copy.deepcopy(state)
            routed['global']['midiChannel'] = channel
            routed['pads'][0]['midiNote'] = 36
            pattern = routed['patterns'][0]
            pattern['bars'] = [{'numerator': 4, 'denominator': 4}]
            lane = copy.deepcopy(pattern['lanes'][0])
            lane['beats'] = [[dict(padIndex=0, velocity=0.5, enabled=i == 0,
                                   velocityAssigned=True)] for i in range(4)]
            pattern['lanes'] = [copy.deepcopy(lane) for _ in range(lane_count)]
            expected = [note(sample, kind, 36, 64, i + 1 if channel == 0 else channel)
                        for sample, kind in ((0, 'note_on'), (28224, 'note_off'))
                        for i in range(lane_count)]
            run_case(f'midi-channel-{channel}-lanes-{lane_count}', routed, 28801,
                     [], expected, 64, tempo=100, ordered_expected=expected)

    # Controlled original capture: triggering the second 7/8 pattern at frame
    # zero and loading that pattern first produced identical eight-second PCM.
    # Use synthetic notes here to isolate selection/phase from sample identity.
    arrangement = copy.deepcopy(state)
    arrangement['global']['quantization'] = 'whole'
    first = arrangement['patterns'][0]
    first['bars'] = [{'numerator': 7, 'denominator': 8}] * 2
    first['lanes'][0]['beats'] = [[dict(padIndex=0, velocity=0.5,
                                     enabled=False, velocityAssigned=True)] for _ in range(14)]
    target = copy.deepcopy(first)
    target.update(name='Seven eighths target', triggerNote=61)
    target['bars'] = [{'numerator': 7, 'denominator': 8}]
    target['lanes'][0]['beats'] = [beat(1) for _ in range(7)]
    arrangement['patterns'].append(target)
    # Original post-plugin MIDI captures, 48 kHz / 100 BPM, two 7/8 loops.
    # Preserve measured one-sample gate differences and cycle-entry timing;
    # idealized sample rounding does not reproduce the reference.
    captured_samples = {
        64: [0, 14112, 14400, 28512, 28800, 42912, 43200, 57311, 57600, 71712, 72000, 86112, 86400, 100512, 100800, 114911, 115200, 129311, 129600, 143711, 144000, 158111, 158400, 172512, 172800, 186911, 187200, 201312],
        257: [0, 14112, 14400, 28512, 28800, 42912, 43200, 57312, 57600, 71712, 71999, 86112, 86400, 100512, 100801, 114912, 115200, 129311, 129599, 143712, 143999, 158111, 158400, 172512, 172800, 186912, 187200, 201312],
        1024: [0, 14112, 14400, 28512, 28800, 42912, 43200, 57312, 57600, 71712, 72000, 86112, 86400, 100512, 100801, 114911, 115200, 129311, 129600, 143711, 144000, 158111, 158399, 172512, 172800, 186912, 187200, 201312],
    }
    loaded = copy.deepcopy(arrangement)
    loaded['patterns'].reverse()
    for block in BLOCK_SIZES:
        expected = [note(sample, 'note_on' if index % 2 == 0 else 'note_off', 61, 95)
                    for index, sample in enumerate(captured_samples[block])]
        run_case('seven-eighths-loaded-first', loaded, 201600, [], expected, block, tempo=100)
        run_case('seven-eighths-trigger-at-start', arrangement, 201600,
                 [(0, 61, 127), (1200, 61, 0)], expected, block, tempo=100)

    # Longer original capture distinguishes cycle entry from a blanket +1 shift:
    # onsets at 100801 / 201601 / 302400, with ordinary gates unchanged.
    four_loop_samples = [0, 14112, 14400, 28512, 28800, 42912, 43200, 57312, 57600, 71712, 71999, 86112, 86400, 100512, 100801, 114912, 115200, 129311, 129599, 143712, 143999, 158111, 158400, 172512, 172800, 186912, 187200, 201312, 201601, 215711, 216000, 230111, 230400, 244511, 244800, 258912, 259199, 273312, 273600, 287712, 287999, 302112, 302400, 316511, 316800, 330911, 331200, 345312, 345600, 359711, 360000, 374112, 374400, 388512, 388800, 402912]
    expected = [note(sample, 'note_on' if index % 2 == 0 else 'note_off', 61, 95)
                for index, sample in enumerate(four_loop_samples)]
    run_case('seven-eighths-four-loops', loaded, 403200, [], expected, 257, tempo=100)

    # Odd subdivisions, ghost velocities and a stop during the final long gate.
    subdivisions = (5, 7, 9, 1)
    odd = copy.deepcopy(state)
    odd['patterns'][0]['lanes'][0]['beats'] = [beat(n, alternating=True) for n in subdivisions]
    active = 70001
    expected = []
    for quarter, count in enumerate(subdivisions):
        for i in range(count):
            start = rounded((quarter + i / count) * FRAMES_PER_QUARTER)
            end = min(active, rounded((quarter + (i + 0.98) / count) * FRAMES_PER_QUARTER))
            pitch = 60 + i % 2
            velocity = rounded((0.25, 0.5, 0.75, 1.0)[i % 4] * 127)
            expected.extend((note(start, 'note_on', pitch, velocity), note(end, 'note_off', pitch, velocity)))
    for block in BLOCK_SIZES:
        # Neither ordinary input notes nor the mapped drum input may leak to MIDI out.
        # Original capture at 48k/140 BPM, blocks 64/257/1024; nearest-frame rounding is
        # incorrect for these odd divisions. The final host-stop release
        # remains a separate expectation because the capture ran longer.
        # Evidence: validation/native-odd-midi-2026-11-13/midi.txt.
        captured_samples = (
            0, 4032, 4114, 8146, 8228, 12260, 12342, 16374, 16457, 20489,
            20571, 23451, 23510, 26390, 26448, 29328, 29387, 32267,
            32326, 35206, 35265, 38145, 38204, 41084, 41142, 43382,
            43428, 45668, 45714, 47954, 48000, 50240, 50285, 52525,
            52571, 54811, 54857, 57097, 57142, 59382, 59428, 61668, 61714,
        )
        assert len(expected) == len(captured_samples) + 1
        block_expected = [(sample, *event[1:])
                          for sample, event in zip(captured_samples, expected)] + [expected[-1]]
        run_case('odd-subdivisions', odd, active,
                 [(1001, 100, 127), (2001, 100, 0), (3041, 60, 64), (4041, 60, 0)], block_expected, block)

    # Original-plugin overlap captures at 48 kHz / 100 BPM / block 64:
    # on0, on0, off7056, off28224 in both lane orders. Independent lanes
    # retain their own releases even when they play the same pad and pitch.
    # Source: validation/native-overlap-2026-11-13/result.json.
    for short_lane in (0, 1):
        shared = copy.deepcopy(state)
        pattern = shared['patterns'][0]
        template = copy.deepcopy(pattern['lanes'][0])
        pattern['lanes'] = []
        for lane_index in (0, 1):
            lane = copy.deepcopy(template)
            lane['beats'] = [beat(4 if lane_index == short_lane else 1)] + [beat(1) for _ in range(3)]
            for quarter, slices in enumerate(lane['beats']):
                for index, hit in enumerate(slices):
                    hit.update(padIndex=0, velocity=0.758928596973419,
                               enabled=quarter == 0 and index == 0)
            pattern['lanes'].append(lane)
        expected = [note(0, 'note_on', 60, 96), note(0, 'note_on', 60, 96),
                    note(7056, 'note_off', 60, 96), note(28224, 'note_off', 60, 96)]
        if short_lane == 0:
            captured_overlap = copy.deepcopy(shared)
        run_case(f'captured-overlap-short-lane-{short_lane}', shared, 40001,
                 [], expected, 64, tempo=100)

    # Exact original same-pad overlap at 140 BPM. Callback PPQ arithmetic
    # makes the short release 5039 at block 257, but 5040 at block 1024.
    # Evidence: validation/native-overlap140-midi-2026-11-13.
    for block, short_end in ((257, 5039), (1024, 5040)):
        captured = copy.deepcopy(captured_overlap)
        for lane in captured['patterns'][0]['lanes']:
            for slices in lane['beats']:
                for hit in slices:
                    hit['velocity'] = 0.75
        run_case('captured-overlap-140', captured, 40001, [],
                 [note(0, 'note_on', 60, 95), note(0, 'note_on', 60, 95),
                  note(short_end, 'note_off', 60, 95), note(20160, 'note_off', 60, 95)],
                 block)

    # Retain the distinct-pad/shared-output-pitch coverage at every host block
    # size. Original explicit output-map captures confirm separate releases
    # at 5039/20160 for block 257 with either pad owning the short note.
    # Evidence: native-trigger-midi-2026-11-13/shared-map-short-pad-{0,1}-257.
    for short_pad in (0, 1):
        shared = copy.deepcopy(state)
        shared['pads'][0]['midiNote'] = shared['pads'][1]['midiNote'] = 60
        pattern = shared['patterns'][0]
        template = copy.deepcopy(pattern['lanes'][0])
        pattern['lanes'] = []
        for pad in (0, 1):
            lane = copy.deepcopy(template)
            lane['beats'] = [beat(4 if pad == short_pad else 1)] + [beat(1) for _ in range(3)]
            for quarter, slices in enumerate(lane['beats']):
                for index, hit in enumerate(slices):
                    hit.update(padIndex=pad, enabled=quarter == 0 and index == 0)
            pattern['lanes'].append(lane)
        expected = [note(0, 'note_on', 60, 95), note(0, 'note_on', 60, 95),
                    note(rounded(0.245 * FRAMES_PER_QUARTER), 'note_off', 60, 95),
                    note(rounded(0.98 * FRAMES_PER_QUARTER), 'note_off', 60, 95)]
        for block in BLOCK_SIZES:
            captured_expected = copy.deepcopy(expected)
            if block == 257:
                captured_expected = [note(0, 'note_on', 60, 95), note(0, 'note_on', 60, 95),
                                     note(5039, 'note_off', 60, 95), note(20160, 'note_off', 60, 95)]
            run_case(f'shared-note-short-pad-{short_pad}', shared, 40001, [], captured_expected, block)

    # Fixed captured timestamps, independent of scheduler arithmetic. The original
    # fixture spans 52 beats, with only the target's first four enabled.
    captures = json.loads((Path(__file__).resolve().parents[1] /
                           'tests/fixtures/native_pattern_triggers.json').read_text())
    for capture in captures['cases']:
        triggered = copy.deepcopy(state)
        target = copy.deepcopy(triggered['patterns'][0])
        triggered['global']['quantization'] = capture['quantization']
        # Deliberately conflicting legacy fields prove the shared setting wins.
        target.update(name='Captured target', triggerNote=61, quantization='off')
        target['lanes'][0]['beats'] = [beat(1) for _ in range(4)]
        triggered['patterns'].append(target)
        for pattern in triggered['patterns']:
            pattern['bars'] = [{'numerator': 4, 'denominator': 4} for _ in range(13)]
            for lane in pattern['lanes']:
                lane['beats'].extend([[{'padIndex': 0, 'velocity': 0.75,
                                       'enabled': False, 'velocityAssigned': True}]
                                     for _ in range(52 - len(lane['beats']))])
        expected = [note(sample, kind, 61, velocity)
                    for sample, kind, velocity in capture['expected']]
        run_case('captured-' + capture['name'], triggered, captures['active_frames'],
                 [(capture['trigger_on'], 61, 127), (capture['trigger_off'], 61, 0)],
                 expected, capture.get('block_size', captures['block_size']),
                 captures['tempo'], pre_stop_only=True)

    # Start from a silent pattern and switch via its separate pattern-note mapping.
    for quantization, quarters in [('off', None), ('quarter', 1), ('sixteenth', 0.25),
                                   ('thirtySecond', 0.125)]:
        triggered = copy.deepcopy(state)
        target = copy.deepcopy(triggered['patterns'][0])
        if quantization == 'off':
            triggered['global'].pop('quantization', None)  # Older reconstruction compatibility.
        else:
            triggered['global']['quantization'] = quantization
        target.update(name='Triggered', triggerNote=13, quantization='off')
        target['lanes'][0]['beats'] = [beat(1) for _ in range(4)]
        triggered['patterns'].append(target)
        switch = 1001 if quarters is None else rounded(quarters * FRAMES_PER_QUARTER)
        expected = []
        for index in range(4):
            start = switch + rounded(index * FRAMES_PER_QUARTER)
            if start >= active:
                break
            end = min(active, switch + rounded((index + 0.98) * FRAMES_PER_QUARTER))
            expected.extend((note(start, 'note_on', 61, 95), note(end, 'note_off', 61, 95)))
        for block in BLOCK_SIZES:
            block_expected = expected
            if quarters is not None:
                grid = captures['early_grid']
                assert active == grid['active_frames']
                capture = next(c for c in grid['cases']
                               if c['mode'] == quantization and c['block'] == block)
                block_expected = [note(sample, kind, 61, velocity)
                                  for sample, kind, velocity in capture['events']]
                # Reference capture continues playing; independently require the
                # candidate to release its outstanding note when this host stops.
                if block_expected and block_expected[-1][1] == 'note_on':
                    block_expected.append(note(active, 'note_off', 61, 95))
            run_case(('legacy-pattern-' if quarters is None else 'pattern-') + quantization, triggered, active,
                     [(1001, 13, 127), (2001, 13, 0)], block_expected, block,
                     legacy_immediate=quarters is None)

    report = {'status': 'pass' if all(c['pass'] for c in cases) else 'fail',
              'module_sha256': digest, 'host_tempo': TEMPO, 'saved_tempo': 120,
              'sample_rate': SAMPLE_RATE, 'cases': cases,
              'scope': 'Actual VST3 ABI MIDI events and silent sampler-disabled audio; not DAW drag/drop or reference timbre'}
    (args.artifacts_dir / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    return 0 if report['status'] == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
