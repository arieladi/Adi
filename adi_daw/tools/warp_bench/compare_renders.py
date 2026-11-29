#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Measure paired Live and ADI renders against independently labelled WAV fixtures."""

import argparse
import csv
from fractions import Fraction
import hashlib
import json
import math
from pathlib import Path
import statistics

import numpy as np
from scipy.fft import irfft, next_fast_len, rfft
from scipy.io import wavfile
from scipy.signal import correlate


MODES = ("re-pitch", "beats", "complex-pro")
HOSTS = ("adi", "live")
TARGET_DBFS = -18.0
ATTACK_MS = 10.0
SEARCH_BEFORE_MS = 12.0
SEARCH_AFTER_MS = 24.0
ONSET_RISE = 0.20
PITCH_WINDOW_MS = 120.0
PITCH_HOP_MS = 30.0
PITCH_RANGE_HZ = (32.0, 1_200.0)
YIN_THRESHOLD = 0.18
MIX_PITCH_BAND = (0.55, 1.55)
MIX_PITCH_MIN_CONCENTRATION = 0.60
MIX_PITCH_MIN_SIGNAL_FRACTION = 0.015
MIX_PITCH_MIN_SEPARATION_DB = 6.0


def frames(ms, rate):
    return math.floor(ms * rate / 1_000 + 0.5)


def rms(audio):
    return float(np.sqrt(np.mean(np.square(audio)))) if audio.size else 0.0


def to_db(amplitude):
    return 20.0 * math.log10(amplitude) if amplitude > 0 else None


def difference(first, second):
    return first - second if first is not None and second is not None else None


class CaseClock:
    def __init__(self, row, source_rate, source_bpm, beats):
        self.rate = source_rate
        self.source_bpm = source_bpm
        self.beats = beats
        self.row = row
        if row["clock"] == "constant":
            self.start = float(row["bpm"])
            self.slope = 0.0
        elif row["clock"] == "linear-in-beat":
            self.start = float(row["start_bpm"])
            self.slope = (float(row["end_bpm"]) - self.start) / beats
        else:
            raise ValueError(f"unsupported clock for {row['id']}: {row['clock']}")
        if min(self.start, self.start + self.slope * beats) <= 0:
            raise ValueError(f"nonpositive BPM in {row['id']}")
        if self.beat_frame(beats) != row["target_frames"]:
            raise ValueError(f"inconsistent expected duration for {row['id']}")
        if [self.beat_frame(beat) for beat in range(beats + 1)] != row["beat_frames"]:
            raise ValueError(f"inconsistent independent beat positions for {row['id']}")

    def beat_frame(self, beat):
        elapsed = (60 * beat / self.start if self.slope == 0
                   else 60 / self.slope * math.log1p(self.slope * beat / self.start))
        return math.floor(self.rate * elapsed + 0.5)

    def source_frame(self, frame):
        return self.beat_frame(float(Fraction(frame, 60 * self.rate) * Fraction(str(self.source_bpm))))

    def expected_pitch(self, mode, hz, frame):
        if mode != "re-pitch":
            return hz
        tempo = self.start * math.exp(self.slope * frame / (60 * self.rate))
        return hz * tempo / self.source_bpm


def read_render(path, rate):
    if not path.is_file():
        return None, {"status": "missing", "wav": str(path)}
    identity = hashlib.sha256(path.read_bytes()).hexdigest()
    try:
        actual_rate, audio = wavfile.read(path)
    except (OSError, ValueError) as error:
        return None, {"status": "invalid", "wav": str(path), "sha256": identity, "error": str(error)}
    info = {"wav": str(path), "sha256": identity, "rate_hz": actual_rate,
            "frames": len(audio), "dtype": str(audio.dtype)}
    if (actual_rate != rate or audio.ndim != 2 or audio.shape[1] != 2
            or audio.dtype != np.float32 or not len(audio)):
        return None, {**info, "status": "invalid", "error": "expected nonempty same-rate Stereo Float32 WAV"}
    if not np.all(np.isfinite(audio)):
        return None, {**info, "status": "invalid", "error": "nonfinite PCM"}
    return audio.astype(np.float64), {**info, "status": "present"}


def slice_audio(audio, first, last):
    if first < 0 or last > len(audio) or first >= last:
        return None
    return audio[first:last]


def envelope(audio, rate):
    width = max(1, frames(1.0, rate))
    power = np.mean(audio * audio, axis=1)
    kernel = np.full(width, 1.0 / width)
    return np.sqrt(np.convolve(power, kernel, mode="same"))


def align(reference, candidate, first, last, maximum):
    ref = slice_audio(reference, first, last)
    find = slice_audio(candidate, first - maximum, last + maximum)
    if ref is None or find is None:
        return {"status": "outside_render", "adi_shift_frames": None}
    ref = ref - np.mean(ref)
    centered_energy = float(np.dot(ref, ref))
    if centered_energy <= 1e-12:
        return {"status": "unmeasurable", "adi_shift_frames": None}
    cross = correlate(find, ref, mode="valid", method="fft")
    values = np.insert(np.cumsum(find), 0, 0.0)
    energy = np.insert(np.cumsum(find * find), 0, 0.0)
    count = len(ref)
    summed = values[count:] - values[:-count]
    variance = energy[count:] - energy[:-count] - summed * summed / count
    valid = variance > 1e-12
    if not valid.any():
        return {"status": "unmeasurable", "adi_shift_frames": None}
    scores = np.full(len(cross), -np.inf)
    scores[valid] = cross[valid] / np.sqrt(centered_energy * variance[valid])
    best = np.max(scores)
    tied = np.flatnonzero(np.isclose(scores, best, rtol=0.0, atol=1e-12))
    index = min(tied, key=lambda item: (abs(item - maximum), int(item)))
    shift = int(index - maximum)
    status = "aligned"
    if abs(shift) == maximum and maximum:
        status = "at_search_bound"
    if best < 0.20:
        return {"status": "low_correlation", "adi_shift_frames": None, "correlation": float(best)}
    return {"status": status, "adi_shift_frames": shift, "correlation": float(np.clip(best, -1, 1))}


def level(audio, clock, windows, shift, overlap):
    full_ranges = [window for window in windows if window["kind"] == "full"]
    candidates = full_ranges or windows
    selected = []
    for window in candidates:
        first = max(overlap[0], clock.source_frame(window["source_first_frame"]))
        last = min(overlap[1], clock.source_frame(window["source_end_frame"]))
        if first < last:
            selected.append(audio[first + shift:last + shift])
    count = sum(len(item) for item in selected)
    value = to_db(rms(np.concatenate(selected, axis=0))) if count else None
    return {"status": "matched" if value is not None else "unmeasurable", "analyzed_frames": count,
            "rms_dbfs": value, "gain_db": TARGET_DBFS - value if value is not None else None}


def onset_at(env, target, first, last, begins_at_boundary):
    search = slice_audio(env, first, last)
    if search is None:
        return None, "outside_render"
    cutoff = max(1, min(len(search), target-first))
    background = float(np.quantile(search[:cutoff], 0.20)) if target > first else 0.0
    peak = float(np.max(search))
    rise = peak - background
    if rise < max(background * 0.12, 1e-5):
        return None, "no_rise"
    hit = int(np.flatnonzero(search >= background + ONSET_RISE * rise)[0]) + first
    if hit == first:
        return (hit, "at_common_start_boundary") if begins_at_boundary else (None, "already_active_at_search_start")
    return hit, "measured"


def attack_row(audio, env, expected, before, after, shift, gain, rate, overlap):
    first = max(expected - frames(SEARCH_BEFORE_MS, rate), before, overlap[0])
    last = min(expected + frames(SEARCH_AFTER_MS, rate), after, overlap[1])
    if last <= first:
        return {"status": "outside_common_search_window"}
    observed, status = onset_at(env, expected + shift, first + shift, last + shift, first == overlap[0])
    attack = slice_audio(audio, expected + shift, expected + shift + frames(ATTACK_MS, rate))
    raw_db = to_db(rms(attack)) if attack is not None else None
    return {"status": status, "onset_frame": observed,
            "raw_error_frames": difference(observed, expected),
            "aligned_error_frames": difference(observed, expected + shift),
            "attack_rms_dbfs": raw_db,
            "matched_attack_rms_dbfs": raw_db + gain if raw_db is not None and gain is not None else None}


def pitch_yin(window, rate):
    window = window - window.mean()
    if rms(window) < 1e-4:
        return None
    count = len(window)
    lag_min = max(2, math.floor(rate / PITCH_RANGE_HZ[1]))
    lag_max = min(count // 2, math.ceil(rate / PITCH_RANGE_HZ[0]))
    if lag_max <= lag_min + 1:
        return None
    fft_size = next_fast_len(2 * count - 1, real=True)
    transformed = rfft(window, fft_size)
    cross = irfft(transformed * np.conjugate(transformed), fft_size)[:lag_max + 1]
    square = np.insert(np.cumsum(window * window), 0, 0.0)
    lags = np.arange(1, lag_max + 1)
    delta = np.maximum(0.0, square[count - lags] + square[count] - square[lags] - 2 * cross[1:])
    cumulative = np.cumsum(delta)
    normalized = np.concatenate(([1.0], np.divide(delta * lags, cumulative,
                                 out=np.ones_like(delta), where=cumulative > 0)))
    candidates = np.flatnonzero(normalized[lag_min:lag_max] < YIN_THRESHOLD)
    if not len(candidates):
        return None
    lag = int(candidates[0] + lag_min)
    while lag < lag_max and normalized[lag] > normalized[lag + 1]:
        lag += 1
    if lag == lag_max:
        return None
    before, point, after = normalized[lag - 1:lag + 2]
    denominator = 2 * (before + after - 2 * point)
    refinement = (before - after) / denominator if denominator > 0 else 0.0
    return float(rate / (lag + refinement))


def dechirp_repitch(samples, slope, rate):
    if slope == 0:
        return samples
    # In the ideal clock BPM grows exponentially in output time. Resample
    # the local source phase on a uniform grid with the original center slope.
    curvature = slope / (60 * rate)
    center = len(samples) // 2
    first = math.ceil(math.expm1(-curvature * center) / curvature)
    last = math.floor(math.expm1(curvature * (len(samples) - 1 - center)) / curvature)
    uniform = np.arange(first, last + 1)
    positions = np.log1p(curvature * uniform) / curvature + center
    return np.interp(positions, np.arange(len(samples)), samples)


def pitch_labelled_band(samples, rate, intended):
    samples = samples - samples.mean()
    if rms(samples) < 1e-4:
        return None, "unvoiced", {}
    count = len(samples)
    fft_size = next_fast_len(8 * count, real=True)
    spectrum = np.abs(rfft(samples * np.hanning(count), fft_size))
    hz_per_bin = rate / fft_size
    first = max(1, math.ceil(intended * MIX_PITCH_BAND[0] / hz_per_bin))
    last = min(len(spectrum) - 1, math.floor(intended * MIX_PITCH_BAND[1] / hz_per_bin) + 1)
    core = math.ceil(fft_size / count)
    if last - first <= 2 * core:
        return None, "insufficient_labelled_band", {}
    peak = int(np.argmax(spectrum[first:last])) + first
    # A ridge outside the search may appear only as a slope at its edge.
    if peak - first < core or last - peak <= core:
        return None, "no_interior_band_peak", {}
    occupied = slice(peak - core, peak + core + 1)
    band_energy = float(np.sum(spectrum[first:last] ** 2))
    peak_energy = float(np.sum(spectrum[occupied] ** 2))
    total_energy = float(np.sum(spectrum ** 2))
    floor = np.finfo(float).tiny
    concentration = peak_energy / max(band_energy, floor)
    signal = peak_energy / max(total_energy, floor)
    # Ignore the Hann main lobe when looking for competing maxima.
    skirt = 2 * core
    left = spectrum[first:max(first, peak - skirt)]
    right = spectrum[min(last, peak + skirt + 1):last]
    competitor = max(np.max(left, initial=0), np.max(right, initial=0), floor)
    separation = 20 * (math.log10(max(float(spectrum[peak]), floor)) - math.log10(float(competitor)))
    confidence = {"band_concentration": concentration, "peak_signal_fraction": signal,
                  "next_peak_below_db": separation}
    if (concentration < MIX_PITCH_MIN_CONCENTRATION or signal < MIX_PITCH_MIN_SIGNAL_FRACTION
            or separation < MIX_PITCH_MIN_SEPARATION_DB):
        return None, "ambiguous_labelled_fundamental", confidence
    before, at, after = np.log(np.maximum(spectrum[peak - 1:peak + 2], floor))
    curvature = before - 2 * at + after
    if curvature >= 0:
        return None, "ambiguous_labelled_fundamental", confidence
    return float((peak + (before - after) / (2 * curvature)) * hz_per_bin), "measured", confidence


def pitch_rows(audio, clock, source, mode, shift):
    records = []
    width = frames(PITCH_WINDOW_MS, clock.rate)
    hop = frames(PITCH_HOP_MS, clock.rate)
    labelled_mix = source["id"] == "mix"
    for probe in source.get("pitch_probes", []):
        first = clock.source_frame(probe["source_first_frame"])
        last = clock.source_frame(probe["source_end_frame"])
        channel = probe.get("channel", "mono")
        for start in range(first, last - width + 1, hop):
            waveform = slice_audio(audio, start + shift, start + shift + width)
            center = start + width // 2
            intended = clock.expected_pitch(mode, probe["fundamental_hz"], center)
            measured = None
            status = "outside_render"
            confidence = {}
            if waveform is not None:
                samples = waveform.mean(axis=1) if channel == "mono" else waveform[:, {"left": 0, "right": 1}[channel]]
                if labelled_mix:
                    if mode == "re-pitch":
                        samples = dechirp_repitch(samples, clock.slope, clock.rate)
                    measured, status, confidence = pitch_labelled_band(samples, clock.rate, intended)
                else:
                    measured = pitch_yin(samples, clock.rate)
                    status = "unvoiced" if measured is None else "measured"
            cents = 1_200.0 * math.log2(measured / intended) if measured is not None else None
            records.append({"frame": center, "channel": channel, "status": status,
                            "expected_hz": intended, "measured_hz": measured, "error_cents": cents, **confidence})
    values = [row["error_cents"] for row in records if row["error_cents"] is not None]
    if not source.get("pitch_probes"):
        status = "not_applicable"
    else:
        status = "measured" if values else "unavailable"
    center = statistics.median(values) if values else None
    return {"status": status, "method": "labelled_band" if labelled_mix else "yin",
            "windows": records, "expected_windows": len(records),
            "measured_windows": len(values), "voiced_fraction": len(values) / len(records) if records else None,
            "median_error_cents": center,
            "p95_absolute_error_cents": float(np.percentile(np.abs(values), 95)) if values else None,
            "p95_deviation_from_median_cents": float(np.percentile(np.abs(np.asarray(values) - center), 95)) if values else None}


def stereo(audio, overlap, shift):
    selected = slice_audio(audio, overlap[0] + shift, overlap[1] + shift)
    if selected is None:
        return {"status": "outside_render", "correlation": None}
    left, right = (selected - selected.mean(axis=0)).T
    energy = float(np.sqrt(np.sum(left * left) * np.sum(right * right)))
    return {"status": "measured" if energy > 0 else "silent_channel",
            "analyzed_frames": len(left),
            "correlation": float(np.clip(np.sum(left * right) / energy, -1.0, 1.0)) if energy > 0 else None}


def read_receipts(paths, default_host):
    rows = {}
    for path in paths:
        with path.open(newline="", encoding="utf-8-sig") as source:
            for row in csv.DictReader(source):
                key = (row.get("host") or default_host, row["mode"], row["case"], row["source"])
                if key[0] not in HOSTS:
                    raise ValueError(f"receipt needs host adi or live: {key}")
                rows.setdefault(key, []).append({**row, "receipt_csv": str(path)})
    return rows


def receipt(rows, fields, expected_rate, expected_frames, actual_frames=None):
    for row in rows:
        checks = {"sample_rate_hz": expected_rate, "expected_frames": expected_frames,
                  "actual_frames": actual_frames}
        for field, expected in checks.items():
            if expected is not None and row.get(field) and float(row[field]) != expected:
                return {"status": "metadata_mismatch", "measurements": dict.fromkeys(fields),
                        "mismatch_field": field, "raw": rows}
    context_fields = ("os", "host_version", "device", "buffer_frames", "clock", "cpu_basis",
                      "machine", "build_type", "build", "cpu_scope", "measurement_scope", "warp_start_policy",
                      "page_start_policy")
    if any(len({row[field] for row in rows if row.get(field)}) > 1 for field in context_fields):
        return {"status": "multiple_contexts", "measurements": dict.fromkeys(fields), "raw": rows}
    means = {}
    for field in fields:
        values = []
        for row in rows:
            if row.get(field):
                number = float(row[field])
                if not math.isfinite(number) or number < 0:
                    raise ValueError(f"invalid receipt measurement {field}: {number}")
                values.append(number)
        means[field] = statistics.median(values) if values else None
    status = "missing"
    if rows:
        status = "captured" if all(value is not None for value in means.values()) else "incomplete"
    return {"status": status, "measurements": means, "raw": rows}


def report_case(kit, mode, source, clock, maximum, export_rows, callback_rows):
    key = (mode, clock.row["id"], source["id"])
    row = dict(zip(("mode", "case", "source"), key))
    length = clock.row["target_frames"]
    row.update(expected_frames=length, sample_rate_hz=clock.rate)
    audio, envelopes, outputs = {}, {}, {}
    for host in HOSTS:
        wav = kit.joinpath(host, *key).with_suffix(".wav")
        audio[host], outputs[host] = read_render(wav, clock.rate)
        outputs[host]["frame_error"] = difference(outputs[host].get("frames"), length)

        outputs[host]["export"] = receipt(export_rows.get((host, *key), []),
                                          ("queue_wall_ms", "process_cpu_ms"), clock.rate, length,
                                          outputs[host].get("frames"))
        outputs[host]["callback"] = receipt(callback_rows.get((host, *key), []),
                                             ("callback_latency_frames", "host_cpu_percent", "underruns", "read_errors",
                                              "callback_p50_us", "callback_p99_us", "callback_max_us",
                                              "callback_deadline_misses", "graph_pdc_frames"), clock.rate, length)
        if audio[host] is not None:
            envelopes[host] = envelope(audio[host], clock.rate)
    probe = source["alignment_probe"]
    first = clock.source_frame(probe["source_first_frame"])
    last = clock.source_frame(probe["source_end_frame"])
    limit = frames(maximum, clock.rate)
    alignment = (align(envelopes["live"], envelopes["adi"], first, last, limit)
                 if len(envelopes) == 2 else {"status": "missing_pair", "adi_shift_frames": None})
    alignment.update(first_expected_frame=first, last_expected_frame=last, search_frames=limit)
    shift = alignment["adi_shift_frames"]
    shifts = {"live": 0, "adi": shift if shift is not None else 0}
    available = [host for host in HOSTS if audio[host] is not None]
    overlap = (max([0] + [-shifts[host] for host in available]),
               min([length] + [len(audio[host]) - shifts[host] for host in available]))
    alignment["common_nominal_range"] = overlap
    for host, item in audio.items():
        result = outputs[host]
        if item is None:
            result["pitch"] = {"status": result["status"] + "_render"}
            continue
        result["level"] = level(item, clock, source["level_windows"], shifts[host], overlap)
        result["pitch"] = pitch_rows(item, clock, source, mode, shifts[host])
        result["stereo"] = stereo(item, overlap, shifts[host])
    groups = {}
    for event in source["onsets"]:
        target = clock.beat_frame(float(Fraction(event["beat"])))
        groups.setdefault(target, []).append(event)
    attacks = []
    targets = sorted(groups)
    for index, expected in enumerate(targets):
        before = (targets[index - 1] + expected + 1)//2 if index else -frames(SEARCH_BEFORE_MS, clock.rate)
        after = (targets[index + 1] + expected + 1)//2 if index + 1 < len(targets) else length
        event = {"expected_frame": expected, "source_labels": groups[expected],
                 "primary": any(label["primary"] for label in groups[expected])}
        for host in HOSTS:
            result = outputs[host]
            if audio[host] is None:
                event[host] = {"status": result["status"]}
                continue
            event[host] = attack_row(audio[host], envelopes[host], expected, before, after, shifts[host],
                                     result["level"]["gain_db"], clock.rate, overlap)
            if shift is None:
                event[host]["aligned_error_frames"] = None
        event["adi_minus_live_raw_onset_frames"] = difference(
            event["adi"].get("raw_error_frames"), event["live"].get("raw_error_frames"))
        event["adi_minus_live_aligned_onset_frames"] = difference(
            event["adi"].get("aligned_error_frames"), event["live"].get("aligned_error_frames"))
        event["adi_minus_live_matched_attack_db"] = (
            difference(event["adi"].get("matched_attack_rms_dbfs"), event["live"].get("matched_attack_rms_dbfs"))
            if shift is not None else None)
        attacks.append(event)
    return {**row, "outputs": outputs, "alignment": alignment, "attacks": attacks}


def flatten(row):
    flat = {key: row[key] for key in ("mode", "case", "source", "sample_rate_hz", "expected_frames")}
    flat["alignment_status"] = row["alignment"]["status"]
    flat["adi_global_alignment_frames"] = row["alignment"]["adi_shift_frames"]
    flat["labelled_attacks"] = len(row["attacks"])
    primary = [event for event in row["attacks"] if event["primary"]]
    flat["labelled_primary_attacks"] = len(primary)
    flat["adi_minus_live_stereo_correlation"] = difference(
        *(row["outputs"][host].get("stereo", {}).get("correlation") for host in HOSTS))
    for host in HOSTS:
        out = row["outputs"][host]
        flat[f"{host}_wav_status"] = out["status"]
        flat[f"{host}_actual_frames"] = out.get("frames")
        flat[f"{host}_frame_error"] = out["frame_error"]
        flat[f"{host}_level_gain_db"] = out.get("level", {}).get("gain_db")
        flat[f"{host}_stereo_correlation"] = out.get("stereo", {}).get("correlation")
        pitch = out.get("pitch", {})
        for field in ("status", "voiced_fraction", "median_error_cents", "p95_absolute_error_cents",
                      "p95_deviation_from_median_cents"):
            flat[f"{host}_pitch_{field}"] = pitch.get(field)
        for kind in ("export", "callback"):
            flat[f"{host}_{kind}_status"] = out[kind]["status"]
            for field, value in out[kind]["measurements"].items():
                flat[f"{host}_{field}"] = value
        attack_levels = [event[host].get("matched_attack_rms_dbfs") for event in primary]
        measured_levels = [value for value in attack_levels if value is not None]
        flat[f"{host}_primary_attack_median_dbfs"] = statistics.median(measured_levels) if measured_levels else None
        for comparison in ("raw", "aligned"):
            values = [event[host].get(f"{comparison}_error_frames") for event in row["attacks"]]
            found = [abs(value) for value in values if value is not None]
            primary_found = [abs(event[host][f"{comparison}_error_frames"]) for event in primary
                             if event[host].get(f"{comparison}_error_frames") is not None]
            flat[f"{host}_{comparison}_onsets_matched"] = len(found)
            flat[f"{host}_{comparison}_onset_p95_abs_ms"] = (
                float(np.percentile(found, 95))*1_000/row["sample_rate_hz"] if found else None)
            flat[f"{host}_{comparison}_primary_onsets_matched"] = len(primary_found)
            flat[f"{host}_{comparison}_primary_onset_p95_abs_ms"] = (
                float(np.percentile(primary_found, 95))*1_000/row["sample_rate_hz"]
                if primary_found else None)
    paired_onsets = [event["adi_minus_live_aligned_onset_frames"] for event in row["attacks"]
                     if event["adi_minus_live_aligned_onset_frames"] is not None]
    flat["aligned_onsets_matched_in_both"] = len(paired_onsets)
    flat["adi_minus_live_aligned_onset_p95_abs_ms"] = (
        float(np.percentile(np.abs(paired_onsets), 95)) * 1_000 / row["sample_rate_hz"]
        if paired_onsets else None)
    for field in ("aligned_primary_onset_p95_abs_ms", "pitch_p95_absolute_error_cents"):
        flat[f"adi_minus_live_{field}"] = difference(flat[f"adi_{field}"], flat[f"live_{field}"])
    pairs = [event["adi_minus_live_matched_attack_db"] for event in row["attacks"]]
    values = [value for value in pairs if value is not None]
    flat["matched_attacks_with_db"] = len(values)
    flat["adi_minus_live_median_attack_db"] = statistics.median(values) if values else None
    flat["adi_minus_live_p95_abs_attack_db"] = (
        float(np.percentile(np.abs(values), 95)) if values else None)
    return flat


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kit", type=Path, required=True)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--json", type=Path, required=True)
    parser.add_argument("--csv", type=Path, required=True)
    parser.add_argument("--adi-export-csv", type=Path, action="append", default=[])
    parser.add_argument("--live-export-csv", type=Path, action="append", default=[])
    parser.add_argument("--callback-csv", type=Path, action="append", default=[])
    parser.add_argument("--max-alignment-ms", type=float, default=30.0)
    args = parser.parse_args()
    if not math.isfinite(args.max_alignment_ms) or args.max_alignment_ms < 0:
        parser.error("alignment search bound must be finite and nonnegative")
    manifest = args.manifest or args.kit / "manifest.json"
    metadata = json.loads(manifest.read_text(encoding="utf-8"))
    rate = metadata["source_sample_rate_hz"]
    bpm = metadata["source_bpm"]
    beats = metadata["source_beats"]
    for source in metadata["sources"]:
        wav = manifest.parent / source["audio"]
        if hashlib.sha256(wav.read_bytes()).hexdigest() != source["sha256"]:
            parser.error(f"source hash changed: {wav}")
    clocks = [CaseClock(row, rate, bpm, beats) for row in metadata["tempo_cases"]]
    exports = read_receipts(args.adi_export_csv, "adi")
    for key, data in read_receipts(args.live_export_csv, "live").items():
        exports.setdefault(key, []).extend(data)
    callbacks = read_receipts(args.callback_csv, None)
    rows = [report_case(args.kit, mode, source, clock, args.max_alignment_ms, exports, callbacks)
            for mode in MODES for clock in clocks for source in metadata["sources"]]
    report = {"schema": 1, "source_manifest": str(manifest),
              "source_manifest_sha256": hashlib.sha256(manifest.read_bytes()).hexdigest(),
              "level_target_dbfs": TARGET_DBFS, "attack_window_ms": ATTACK_MS,
              "onset_search_ms": [-SEARCH_BEFORE_MS, SEARCH_AFTER_MS],
              "onset_rise_fraction": ONSET_RISE, "pitch_window_ms": PITCH_WINDOW_MS,
              "pitch_hop_ms": PITCH_HOP_MS, "pitch_range_hz": PITCH_RANGE_HZ,
              "mix_pitch": {"band_as_expected_ratio": MIX_PITCH_BAND,
                            "minimum_band_concentration": MIX_PITCH_MIN_CONCENTRATION,
                            "minimum_peak_signal_fraction": MIX_PITCH_MIN_SIGNAL_FRACTION,
                            "minimum_peak_separation_db": MIX_PITCH_MIN_SEPARATION_DB,
                            "ramped_re_pitch": "dechirped about each window center"},
              "rows": rows}
    args.json.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    flat = [flatten(row) for row in rows]
    with args.csv.open("w", newline="", encoding="utf-8") as output:
        writer = csv.DictWriter(output, fieldnames=list(flat[0]))
        writer.writeheader()
        writer.writerows(flat)
    print(f"Measured {len(rows)} rows, {sum(row['alignment']['adi_shift_frames'] is not None for row in rows)} alignments")


if __name__ == "__main__":
    main()
