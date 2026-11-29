#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Independent Re-Pitch clock, sample reference and WAV comparison for the Live kit."""

import argparse
from dataclasses import dataclass
from decimal import Decimal, ROUND_CEILING, ROUND_HALF_UP, localcontext
import json
import math
from pathlib import Path

import numpy as np
from scipy.io import wavfile
from scipy.signal import correlate


RATE = 48_000
SOURCE_BPM = 120
QUARTERS = 16
SOURCE_FRAMES_PER_QUARTER = RATE * 60 // SOURCE_BPM
SOURCE_FRAMES = QUARTERS * SOURCE_FRAMES_PER_QUARTER


@dataclass(frozen=True)
class TempoCase:
    first_bpm: int
    last_bpm: int

    @property
    def slope(self):
        return (self.last_bpm - self.first_bpm) / QUARTERS

    def output_frame_at_quarter(self, quarter):
        """High precision absolute output frame at a musical position."""
        with localcontext() as context:
            context.prec = 70
            q = Decimal(quarter)
            slope = Decimal(self.last_bpm - self.first_bpm) / QUARTERS
            seconds = 60 * (1 + slope * q / self.first_bpm).ln() / slope if slope else 60 * q / self.first_bpm
            return seconds * RATE

    def state_at_output_frames(self, frames):
        """Continuous source positions in frames and instantaneous playback rates."""
        seconds = np.asarray(frames, dtype=np.float64) / RATE
        if not self.slope:
            return seconds * SOURCE_FRAMES_PER_QUARTER * self.first_bpm / 60, np.full_like(
                seconds, self.first_bpm / SOURCE_BPM)
        progress = np.expm1(seconds * self.slope / 60)
        quarters = (self.first_bpm / self.slope) * progress
        ratio = self.first_bpm * (1 + progress) / SOURCE_BPM
        return quarters * SOURCE_FRAMES_PER_QUARTER, ratio

    def edge(self, quarter):
        at = self.output_frame_at_quarter(quarter)
        return {"frame_exact": str(at), "frame_nearest": int(at.to_integral_value(rounding=ROUND_HALF_UP)),
                "frame_at_or_after": int(at.to_integral_value(rounding=ROUND_CEILING))}

    def source_edge(self, source_frame):
        if not 0 <= source_frame <= SOURCE_FRAMES:
            raise ValueError("source frame outside the sixteen-quarter fixture")
        with localcontext() as context:
            context.prec = 70
            return self.edge(Decimal(source_frame) / SOURCE_FRAMES_PER_QUARTER)

    def expected_hz(self, source_hz, source_frame):
        quarter = source_frame / SOURCE_FRAMES_PER_QUARTER
        return source_hz * (self.first_bpm + self.slope * quarter) / SOURCE_BPM

    def frame_count(self, convention="nearest"):
        if convention not in ("nearest", "at-or-after"):
            raise ValueError("unknown output length convention")
        key = "frame_nearest" if convention == "nearest" else "frame_at_or_after"
        return self.edge(QUARTERS)[key]

    def summary(self):
        return {
            "tempo_bpm": [self.first_bpm, self.last_bpm],
            "slope_bpm_per_quarter": self.slope,
            "output_end": self.edge(QUARTERS),
            "pitch_ratio_at_start": self.first_bpm / SOURCE_BPM,
            "pitch_ratio_at_end": self.last_bpm / SOURCE_BPM,
            "semitones_at_start": 12 * math.log2(self.first_bpm / SOURCE_BPM),
            "semitones_at_end": 12 * math.log2(self.last_bpm / SOURCE_BPM),
            "quarter_frames": [{"quarter": q, **self.edge(q)} for q in range(QUARTERS + 1)],
        }


CASES = {
    "unity": TempoCase(120, 120),
    "slow-05": TempoCase(114, 114),
    "fast-05": TempoCase(126, 126),
    "slow-30": TempoCase(84, 84),
    "fast-30": TempoCase(156, 156),
    "ramp": TempoCase(84, 156),
}


def read_pcm(path):
    rate, pcm = wavfile.read(path)
    if rate != RATE:
        raise ValueError(f"{path} has rate {rate}, expected {RATE}")
    # Scipy represents PCM24 as left-justified signed int32.
    if pcm.dtype.kind == "i":
        values = pcm.astype(np.float64) / (1 << (pcm.dtype.itemsize * 8 - 1))
    elif pcm.dtype == np.uint8:
        values = (pcm.astype(np.float64) - 128) / 128
    elif pcm.dtype.kind == "f":
        values = pcm.astype(np.float64)
    else:
        raise ValueError(f"{path} has unsupported WAV dtype {pcm.dtype}")
    if values.ndim == 1:
        values = values[:, None]
    if values.ndim != 2 or values.shape[1] not in (1, 2) or not values.size or not np.isfinite(values).all():
        raise ValueError(f"{path} must contain finite mono or stereo PCM")
    return values


def write_pcm(path, pcm):
    with path.open("xb") as output:
        wavfile.write(output, RATE, pcm.astype(np.float32))


def ideal_re_time(case, source, convention="nearest", half_width=64, chunk=4096):
    """Centered, zero-extended Kaiser sinc at the exact variable-speed source positions."""
    if source.ndim != 2 or source.shape[0] != SOURCE_FRAMES:
        raise ValueError("reference expects the complete four-bar 48 kHz source")
    if half_width < 2 or chunk < 1:
        raise ValueError("interpolation width and chunk must be positive")
    if case == CASES["unity"]:
        return source.copy()
    result = np.empty((case.frame_count(convention), source.shape[1]), dtype=np.float64)
    beta = 10.0
    inverse_i0 = 1 / np.i0(beta)
    offsets = np.arange(-half_width + 1, half_width + 1)
    for first in range(0, len(result), chunk):
        last = min(first + chunk, len(result))
        position, ratio = case.state_at_output_frames(np.arange(first, last))
        indices = np.floor(position).astype(np.int64)[:, None] + offsets[None, :]
        distance = position[:, None] - indices
        taper = np.i0(beta * np.sqrt(np.maximum(0.0, 1 - (distance / half_width)**2))) * inverse_i0
        cutoff = np.minimum(1.0, 1 / ratio)[:, None]
        kernel = cutoff * np.sinc(distance * cutoff) * taper
        kernel /= np.sum(kernel, axis=1)[:, None]
        in_source = (0 <= indices) & (indices < len(source))
        kernel *= in_source
        aperture = source[np.clip(indices, 0, len(source) - 1)]
        result[first:last] = np.einsum("ij,ijc->ic", kernel, aperture)
    return result


def analytic_tone(source_positions, frequency):
    phase = np.asarray(source_positions, dtype=np.float64) * (2 * math.pi * frequency / RATE)
    return .25 * np.column_stack((np.cos(phase), np.sin(phase)))


def observed_tone_statistics(case, measured, fundamental, source_first, source_end):
    """Fundamental phase/pitch for the synthetic quadrature WAV only."""
    if measured.ndim != 2 or measured.shape[1] != 2:
        raise ValueError("tone measurement needs the generated cosine/sine stereo probe")
    first = max(1, case.source_edge(source_first)["frame_at_or_after"])
    end = min(len(measured), case.source_edge(source_end)["frame_at_or_after"])
    position, _ = case.state_at_output_frames(np.arange(first, end))
    wanted = position * (2 * math.pi * fundamental / RATE)
    observed = measured[first:end, 0] + 1j * measured[first:end, 1]
    if len(observed) < 2 or np.min(np.abs(observed)) < .001:
        raise ValueError("pitch window is empty or contains a tone dropout")
    increments = np.angle(observed[1:] * np.conj(observed[:-1]))
    measured_hz = increments * RATE / (2 * math.pi)
    wanted_hz = np.diff(wanted) * RATE / (2 * math.pi)
    error = None
    if np.all(measured_hz > 0) and np.all(wanted_hz > 0):
        error = float(np.max(np.abs(1200 * np.log2(measured_hz / wanted_hz))))
    absolute = np.angle(observed * np.exp(-1j * wanted))
    return {"source_first_frame": source_first, "source_end_frame": source_end,
            "measured_mean_hz": float(np.mean(measured_hz)), "expected_mean_hz": float(np.mean(wanted_hz)),
            "maximum_absolute_pitch_error_cents": error,
            "mean_absolute_phase_error_radians": float(np.mean(np.abs(absolute)))}


def waveform_statistics(expected, observed, margin=256, max_lag=64):
    """Measure signed zero-lag error and a diagnostic lag without shifting the audio."""
    if expected.ndim != 2 or observed.ndim != 2 or expected.shape[1] != observed.shape[1]:
        raise ValueError("expected and observed PCM must have matching channels")
    if margin < 0 or max_lag < 0:
        raise ValueError("analysis margin and lag must be non-negative")
    last = min(len(expected), len(observed)) - margin
    if last - margin <= max_lag:
        raise ValueError("render is too short for the requested analysis window")
    results = []
    for channel in range(expected.shape[1]):
        ref = expected[margin:last, channel]
        heard = observed[margin:last, channel]
        dot = np.dot(ref, heard)
        rr = float(np.dot(ref, ref))
        hh = float(np.dot(heard, heard))
        if rr == 0:
            results.append({"channel": channel, "reference_silent": True})
            continue
        fitted = float(dot / rr)
        raw_error = float(np.linalg.norm(heard - ref) / math.sqrt(rr))
        fitted_error = float(np.linalg.norm(heard - fitted * ref) / math.sqrt(rr)) if hh else None
        signed = float(np.clip(dot / math.sqrt(rr * hh),-1,1)) if hh else None
        lag = None
        if hh:
            full = correlate(heard, ref, mode="full", method="fft")
            center = len(ref) - 1
            peak = full[center-max_lag:center+max_lag+1]
            lag = int(np.argmax(peak) - max_lag)
        results.append({"channel": channel, "zero_lag_relative_rms": raw_error,
                        "gain_fit_relative_rms": fitted_error, "zero_lag_signed_correlation": signed,
                        "fitted_gain": fitted, "best_integer_lag_frames": lag})
    return results


def describe_labels(case, onsets, pitch_probes):
    return {
        "onsets": [{**item, "expected_output": case.source_edge(item["source_frame"])} for item in onsets],
        "pitch_probes": [
            {**item, "expected_output_begin": case.source_edge(item["source_first_frame"]),
             "expected_output_end": case.source_edge(item["source_end_frame"]),
             "expected_hz_begin": case.expected_hz(item["fundamental_hz"], item["source_first_frame"]),
             "expected_hz_limit": case.expected_hz(item["fundamental_hz"], item["source_end_frame"])}
            for item in pitch_probes],
    }


def summarize(selected=None):
    names = (selected,) if selected is not None else CASES
    return {
        "sample_rate_hz": RATE, "source_bpm": SOURCE_BPM, "source_frames": SOURCE_FRAMES,
        "source_quarters": QUARTERS, "onset_frame": 0,
        "ramp_domain": "linear BPM per musical quarter, with no curvature",
        "cases": {name: CASES[name].summary() for name in names},
    }


def project_manifest(manifest, selected=None):
    expected_header = {"source_sample_rate_hz": RATE, "source_bpm": SOURCE_BPM,
                       "source_frames": SOURCE_FRAMES, "source_beats": QUARTERS}
    for field, value in expected_header.items():
        if manifest[field] != value:
            raise ValueError(f"manifest {field} differs from the benchmark clock")
    payload = summarize(selected)
    for name, clock in payload["cases"].items():
        clock["sources"] = {
            source["id"]: describe_labels(CASES[name], source.get("onsets", []), source.get("pitch_probes", []))
            for source in manifest["sources"]
        }
    return payload


def emit_json(payload, output):
    content = json.dumps(payload, indent=2, allow_nan=False) + "\n"
    if output is None:
        print(content, end="")
    else:
        with output.open("x", encoding="utf-8") as target:
            target.write(content)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    summary = commands.add_parser("summary")
    summary.add_argument("--case", choices=CASES)
    summary.add_argument("--manifest", type=Path, help="project the kit's source onset and pitch labels")
    summary.add_argument("--output", type=Path)
    for name in ("reference", "compare"):
        command = commands.add_parser(name)
        command.add_argument("--case", choices=CASES, required=True)
        command.add_argument("--source", type=Path, required=True)
        command.add_argument("--convention", choices=("nearest", "at-or-after"), default="nearest")
        if name == "reference":
            command.add_argument("--output", type=Path, required=True)
            command.add_argument("--stereo", action="store_true", help="copy a mono source to both output channels")
        else:
            command.add_argument("--rendered", type=Path, required=True)
            command.add_argument("--output", type=Path)
            command.add_argument("--edge-margin-frames", type=int, default=256)
            command.add_argument("--max-lag-frames", type=int, default=64)
    arguments = parser.parse_args()
    try:
        if arguments.command == "summary":
            payload = summarize(arguments.case)
            if arguments.manifest:
                with arguments.manifest.open(encoding="utf-8") as source:
                    payload = project_manifest(json.load(source), arguments.case)
            emit_json(payload, arguments.output)
            return
        case = CASES[arguments.case]
        source = read_pcm(arguments.source)
        expected = ideal_re_time(case, source, arguments.convention)
        if arguments.command == "reference":
            if arguments.stereo and expected.shape[1] == 1:
                expected = np.repeat(expected,2,axis=1)
            write_pcm(arguments.output, expected)
            return
        heard = read_pcm(arguments.rendered)
        channel_mapping = "identity"
        if expected.shape[1] == 1 and heard.shape[1] == 2:
            expected = np.repeat(expected,2,axis=1)
            channel_mapping = "mono-source-to-both-render-channels"
        count = case.edge(QUARTERS)
        payload = {
            "sample_rate_hz": RATE, "case": arguments.case, "length_convention": arguments.convention,
            "source": str(arguments.source), "rendered": str(arguments.rendered), "rendered_frames": len(heard),
            "expected": count, "length_error_frames": len(heard) - len(expected), "channel_mapping": channel_mapping,
            "edge_margin_frames": arguments.edge_margin_frames, "lag_search_frames": arguments.max_lag_frames,
            "channels": waveform_statistics(expected, heard, arguments.edge_margin_frames, arguments.max_lag_frames),
        }
        emit_json(payload, arguments.output)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(2, f"{error}\n")


if __name__ == "__main__":
    main()
