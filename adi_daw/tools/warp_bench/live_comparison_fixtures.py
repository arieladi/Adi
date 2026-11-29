#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Generate original four-bar WAVs and exact clock labels for Live Warp comparisons."""

import argparse
from array import array
from decimal import Decimal, ROUND_HALF_UP, localcontext
from fractions import Fraction
import hashlib
import io
import json
from pathlib import Path
import wave


RATE = 48_000
SOURCE_BPM = 120
BEATS = 16
FRAMES_PER_BEAT = RATE * 60 // SOURCE_BPM
FRAMES = BEATS * FRAMES_PER_BEAT
PEAK = (1 << 23) - 1
OSC_PEAK = 32768
CYCLE = RATE * 1000
TABLE_SIZE = 4096


def sine_table():
    # Fixed decimal constants and integer sample arithmetic keep WAV hashes
    # independent of the platform's libm and Python's random implementation.
    with localcontext() as context:
        context.prec = 48
        pi = Decimal("3.1415926535897932384626433832795028841971693993751")
        quarter = []
        for index in range(TABLE_SIZE // 4 + 1):
            x = 2 * pi * index / TABLE_SIZE
            term = value = x
            for order in range(1, 16):
                term *= -x * x / (2 * order * (2 * order + 1))
                value += term
            quarter.append(int((value * OSC_PEAK).to_integral_value(rounding=ROUND_HALF_UP)))
        half = quarter + quarter[-2:0:-1]
        return tuple(half + [-sample for sample in half] + [0])


SINE = sine_table()


def sine(phase):
    index, fraction = divmod((phase % CYCLE) * TABLE_SIZE, CYCLE)
    return SINE[index] + (SINE[index + 1] - SINE[index]) * fraction // CYCLE


def noise(state):
    while True:
        state = (1_664_525 * state + 1_013_904_223) & 0xFFFFFFFF
        yield (state >> 16) - OSC_PEAK


def kick():
    phase = CYCLE // 4
    length = 9_600
    for frame in range(length):
        sweep = max(0, 2_400 - frame)
        phase += 49_000 + 114_000 * sweep * sweep // 2_400**2
        body = sine(phase) * 3_100_000 * (length - frame)**3 // (OSC_PEAK * length**3)
        click = sine(frame * 1_947_000 + CYCLE // 4) * 510_000 * max(0, 320 - frame) // (OSC_PEAK * 320)
        yield body + click


def snare(seed):
    source = noise(seed)
    previous = 0
    length = 6_400
    for frame in range(length):
        sample = next(source)
        texture = (sample - previous) // 2
        previous = sample
        shell = (3 * sine(frame * 181_000 + CYCLE // 4) + sine(frame * 343_000)) // 4
        tone = 540_000 * shell * max(0, 2_900 - frame)**2 // (OSC_PEAK * 2_900**2)
        yield 1_520_000 * texture * (length - frame)**2 // (OSC_PEAK * length**2) + tone


def hat(seed, length):
    source = noise(seed)
    previous = 0
    for frame in range(length):
        sample = next(source)
        texture = (sample - previous) // 2
        previous = sample
        partial = (sine(frame * 5_123_000) + sine(frame * 7_749_000 + CYCLE // 4)) // 2
        yield (11 * texture + 3 * partial) * 1_220_000 * (length - frame)**2 // (14 * OSC_PEAK * length**2)


def bass_note(frequency, length):
    for frame in range(length):
        phase = frame * frequency + CYCLE // 4
        tone = (16 * sine(phase) + 4 * sine(2 * phase) + 2 * sine(3 * phase + CYCLE // 8)) // 22
        edge = min(frame + 1, (length - frame) // 5, 240)
        decay = 100 - 24 * frame // length
        yield tone * 2_390_000 * edge * decay // (OSC_PEAK * 240 * 100)


def harmony_note(frequency, length, phase):
    for frame in range(length):
        position = frame * frequency + phase
        tone = (5 * sine(position) + 2 * sine(2 * position + CYCLE // 5) + sine(3 * position)) // 8
        edge = min(frame + 1, (length - frame) // 2, 512)
        yield tone * 1_170_000 * edge // (OSC_PEAK * 512)


def silence():
    return array("i", [0]) * FRAMES


def add(lanes, first, samples, gains):
    for frame, sample in enumerate(samples, first):
        if frame >= FRAMES:
            break
        for lane, gain in zip(lanes, gains):
            lane[frame] += sample * gain // 100


def onset(frame, kind, primary=False):
    return {"source_frame": frame, "beat": str(Fraction(frame, FRAMES_PER_BEAT)),
            "kind": kind, "primary": primary}


def drums():
    left, right = lanes = (silence(), silence())
    onsets = []
    kick_pcm = tuple(kick())
    for beat in range(BEATS):
        frame = beat * FRAMES_PER_BEAT
        strength = (100, 71, 86, 77)[beat % 4]
        add(lanes, frame, kick_pcm, (strength, strength))
        onsets.append(onset(frame, "kick", primary=True))
        if beat % 2 == 1:
            add(lanes, frame, snare(117 + beat), (86, 100))
            onsets.append(onset(frame, "snare"))
        if beat % 4 == 3:
            pickup = frame + 3 * FRAMES_PER_BEAT // 4
            add(lanes, pickup, kick_pcm, (55, 56))
            onsets.append(onset(pickup, "pickup-kick"))
        for part in (0, 1, 2, 3):
            hat_frame = frame + part * FRAMES_PER_BEAT // 4 + (211 if part % 2 else 0)
            opened = part == 2 and beat % 2 == 0
            skip = part == 1 and beat % 4 == 3
            if skip:
                continue
            strength = (52, 38, 73, 44)[part]
            gains = (strength, strength * 3 // 5) if (beat + part) % 2 else (strength * 2 // 3, strength)
            add(lanes, hat_frame, hat(229 + beat * 5 + part, 3_900 if opened else 1_140), gains)
            onsets.append(onset(hat_frame, "open-hat" if opened else "closed-hat"))
    return (left, right), onsets


BASS_NOTES = (
    ("A2", 110_000), ("A2", 110_000), ("C3", 130_813), ("E3", 164_814),
    ("F2", 87_307), ("F2", 87_307), ("A2", 110_000), ("C3", 130_813),
    ("D3", 146_832), ("A2", 110_000), ("F2", 87_307), ("D3", 146_832),
    ("E3", 164_814), ("B2", 123_471), ("G2", 97_999), ("E3", 164_814),
)


def bass():
    lane = silence()
    onsets = []
    probes = []
    for beat, (name, frequency) in enumerate(BASS_NOTES):
        frame = beat * FRAMES_PER_BEAT
        length = FRAMES_PER_BEAT - (2_400, 3_800, 6_000, 3_100)[beat % 4]
        add((lane,), frame, bass_note(frequency, length), ((100, 86, 94, 81)[beat % 4],))
        onsets.append(onset(frame, "bass-" + name, primary=True))
        probes.append({"source_first_frame": frame + 3_600, "source_end_frame": frame + 15_600,
                       "fundamental_hz": frequency / 1000, "channel": "mono", "note": name})
    return lane, onsets, probes


def mix(drum_lanes, drum_onsets, bass_lane, bass_onsets, bass_probes):
    lanes = tuple(array("i", ((drum * 70 + bass * gain) // 100 for drum, bass in zip(lane, bass_lane)))
                  for lane, gain in zip(drum_lanes, (82, 71)))
    onsets = [*drum_onsets, *(dict(item, primary=False) for item in bass_onsets)]
    probes = [dict(probe, channel="left") for probe in bass_probes]
    chords = ((523_251, 659_255), (698_456, 880_000), (587_330, 698_456), (659_255, 783_991))
    for beat, (_, frequency) in enumerate(BASS_NOTES):
        frame = beat * FRAMES_PER_BEAT
        for part, chord_tone in enumerate(chords[beat // 4]):
            pad_frame = frame + part * FRAMES_PER_BEAT // 2 + 480
            phase = part * CYCLE // 3
            gains = (54, 18) if part == 0 else (20, 62)
            add(lanes, pad_frame, harmony_note(chord_tone, 15_200, phase), gains)
            onsets.append(onset(pad_frame, "harmony-" + ("left" if part == 0 else "right")))
        echo_frame = frame + 8_400
        add(lanes, echo_frame, harmony_note(4 * frequency, 7_200, CYCLE // 7), (17, 44))
        onsets.append(onset(echo_frame, "arpeggio"))
    return lanes, onsets, probes


def wave_payload(lanes):
    pcm = bytearray()
    minimum = min(min(lane) for lane in lanes)
    maximum = max(max(lane) for lane in lanes)
    if minimum < -PEAK or maximum > PEAK:
        raise ValueError(f"generated source would clip: {minimum}, {maximum}")
    for frame in zip(*lanes):
        for value in frame:
            pcm.extend(value.to_bytes(3, "little", signed=True))
    output = io.BytesIO()
    with wave.open(output, "wb") as wav:
        wav.setparams((len(lanes), 3, RATE, FRAMES, "NONE", "not compressed"))
        wav.writeframes(pcm)
    return output.getvalue(), pcm, max(-minimum, maximum)


def write_fixture(path, content):
    if path.exists() and path.read_bytes() == content:
        return
    with path.open("xb") as file:
        file.write(content)


def labelled_range(first, end, **details):
    return {"source_first_frame": first, "source_end_frame": end, **details}


def source(directory, source_id, lanes, onsets, probes):
    audio = f"sources/{source_id}.wav"
    wav, pcm, peak = wave_payload(lanes)
    write_fixture(directory / audio, wav)
    align = FRAMES_PER_BEAT
    return {
        "id": source_id, "audio": audio, "channels": len(lanes), "frames": FRAMES,
        "sha256": hashlib.sha256(wav).hexdigest(), "pcm_sha256": hashlib.sha256(pcm).hexdigest(),
        "peak_pcm24": peak, "beat_frames": list(range(0, FRAMES + 1, FRAMES_PER_BEAT)),
        "onsets": sorted(onsets, key=lambda item: (item["source_frame"], not item["primary"], item["kind"])),
        "pitch_probes": probes,
        "alignment_probe": labelled_range(align - 1_920, align + 3_840, source_frame=align),
        "level_windows": [labelled_range(0, FRAMES, kind="full", channel="all"),
                          *(labelled_range(bar, bar + 4 * FRAMES_PER_BEAT, kind="bar", channel="all")
                            for bar in range(0, FRAMES, 4 * FRAMES_PER_BEAT))],
    }


def elapsed_frames(beat, start, end):
    with localcontext() as context:
        context.prec = 48
        beat = Decimal(beat.numerator) / beat.denominator
        start = Decimal(start)
        delta = Decimal(end) - start
        if delta:
            frames = RATE * 60 * BEATS / delta * ((start + delta * beat / BEATS) / start).ln()
        else:
            frames = RATE * 60 * beat / start
        return int(frames.to_integral_value(rounding=ROUND_HALF_UP))


def tempo_case(identifier, start, end):
    beat_frames = [elapsed_frames(Fraction(beat), start, end) for beat in range(BEATS + 1)]
    return {"id": identifier, "clock": "constant" if start == end else "linear-in-beat",
            **({"bpm": start} if start == end else {"start_bpm": start, "end_bpm": end}),
            "target_frames": beat_frames[-1], "beat_frames": beat_frames}


def generate(directory):
    (directory / "sources").mkdir(parents=True, exist_ok=True)
    drum_lanes, drum_onsets = drums()
    bass_lane, bass_onsets, bass_probes = bass()
    mix_lanes, mix_onsets, mix_probes = mix(drum_lanes, drum_onsets, bass_lane, bass_onsets, bass_probes)
    manifest = {
        "schema": 1, "source_encoding": "little-endian signed 24-bit PCM WAV",
        "source_sample_rate_hz": RATE, "source_bpm": SOURCE_BPM, "source_meter": [4, 4],
        "source_frames": FRAMES, "source_beats": BEATS,
        "source_label_clock": "Integer source sample frames counting from zero. End is exclusive.",
        "tempo_cases": [tempo_case(identifier, start, end) for identifier, start, end in (
            ("unity", 120, 120), ("slow-05", 114, 114), ("fast-05", 126, 126),
            ("slow-30", 84, 84), ("fast-30", 156, 156), ("ramp", 84, 156),
        )],
        "sources": [source(directory, "drums", drum_lanes, drum_onsets, []),
                    source(directory, "bass", (bass_lane,), bass_onsets, bass_probes),
                    source(directory, "mix", mix_lanes, mix_onsets, mix_probes)],
        "workstation": {
            "mode_order": ["re-pitch", "beats", "complex-pro"],
            "render_sample_rate_hz": RATE, "render_channels": 2, "render_bits": 32,
            "render_encoding": "IEEE float",
            "normalization": False, "dither": False, "clip_gain_db": 0,
            "source_anchor_frames": [0, FRAMES], "render_beat_range": [0, BEATS],
            "instructions": [
                "Use manual 120 BPM source anchors at 1.1.1 and 5.1.1, with looping and fades off.",
                "Render the four bars from 1.1.1 up to 5.1.1 as 48 kHz stereo 32-bit float WAV.",
                "Keep effects, normalization and dither off.",
                "Make the 84 to 156 BPM ramp linear in musical beat from 1.1.1 to 5.1.1.",
                "For each export record host version, Warp mode, mode parameters and measured frame count.",
                "Keep independently imported copies free from old analysis sidecars.",
            ],
        },
    }
    write_fixture(directory / "manifest.json", (json.dumps(manifest, indent=2) + "\n").encode("utf-8"))
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="output directory outside the checkout")
    args = parser.parse_args()
    try:
        manifest = generate(args.directory)
    except FileExistsError as error:
        parser.error(f"existing different fixture {error.filename}; use a fresh directory")
    print(f"Wrote {len(manifest['sources'])} WAV fixtures and manifest.json in {args.directory}")


if __name__ == "__main__":
    main()
