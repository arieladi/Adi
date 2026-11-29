#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Score Re-Pitch exports against the independent clock and decoded original PCM."""

import argparse
import csv
import hashlib
import json
import math
from pathlib import Path

import numpy as np
from scipy.fft import next_fast_len, rfft, rfftfreq
from scipy.signal.windows import tukey

from repitch_oracle import (CASES, RATE, SOURCE_FRAMES_PER_QUARTER, emit_json, ideal_re_time,
                            project_manifest, read_pcm, waveform_statistics)


HOSTS = ("adi", "live")
BARS = tuple(range(0, 17, 4))


def sha256(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def source_to_output(case, source_positions):
    quarter = source_positions / SOURCE_FRAMES_PER_QUARTER
    elapsed = 60 * quarter / case.first_bpm if not case.slope else (
        60 / case.slope * np.log1p(case.slope * quarter / case.first_bpm))
    return elapsed * RATE


def pitch_window(case, audio, item):
    """Map the observed sample positions back to source time, then estimate the fundamental."""
    inset = 512
    channel = 1 if item["channel"] == "right" else 0
    if channel >= audio.shape[1]:
        return {"status": "missing_channel"}
    source = np.arange(item["source_first_frame"] + inset,item["source_end_frame"] - inset)
    if len(source) < RATE // 12:
        return {"status": "short_source_window"}
    coordinates = source_to_output(case,source)
    first = math.floor(coordinates[0])
    last = math.ceil(coordinates[-1])
    if first < 0 or last >= len(audio):
        return {"status": "outside_render"}
    samples = np.interp(coordinates,np.arange(first,last+1),audio[first:last+1,channel])
    samples -= np.mean(samples)
    power = np.mean(samples * samples)
    if power < 1e-8:
        return {"status": "unvoiced"}
    wanted = item["fundamental_hz"]
    count = next_fast_len(8 * len(samples),real=True)
    bins = rfftfreq(count,1/RATE)
    amplitudes = np.abs(rfft(samples * np.hanning(len(samples)),count))
    left = int(np.searchsorted(bins,.55*wanted))
    right = int(np.searchsorted(bins,1.55*wanted))
    peak = int(np.argmax(amplitudes[left:right])) + left
    width = 5 # protect the complete zero-padded Hann main lobe
    concentration = float(np.sum(amplitudes[peak-width:peak+width+1] ** 2) /
                          np.sum(amplitudes[left:right] ** 2))
    if concentration < .20:
        return {"status": "unclear_fundamental", "peak_fraction": concentration}
    before, center, after = np.log(np.maximum(amplitudes[peak-1:peak+2],np.finfo(float).tiny))
    curvature = before - 2*center + after
    offset = .5 * (before-after) / curvature if curvature < 0 else 0.0
    normalized_hz = float((peak+offset)*RATE/count)
    center_source = (item["source_first_frame"]+item["source_end_frame"])/2
    expected_output_hz = case.expected_hz(wanted,center_source)
    return {"status": "measured", "expected_source_hz": wanted, "measured_source_hz": normalized_hz,
            "expected_output_center_hz": expected_output_hz,
            "equivalent_output_center_hz": normalized_hz * expected_output_hz / wanted,
            "error_cents": 1200 * math.log2(normalized_hz/wanted), "peak_fraction": concentration}


def pitch_statistics(case, audio, items):
    values = [{"source_label": item, **pitch_window(case,audio,item)} for item in items]
    errors = np.array([item["error_cents"] for item in values if "error_cents" in item])
    return {"status": "measured" if len(errors) else ("unavailable" if values else "not_applicable"),
            "windows": values, "expected_windows": len(values), "measured_windows": len(errors),
            "median_error_cents": float(np.median(errors)) if len(errors) else None,
            "p95_absolute_error_cents": float(np.quantile(np.abs(errors),.95)) if len(errors) else None,
            "maximum_absolute_error_cents": float(np.max(np.abs(errors))) if len(errors) else None}


def compare_frequency_bands(expected, measured):
    margin = 256
    end = min(len(expected),len(measured)) - margin
    count = end-margin
    if count <= 0:
        return []
    taper = tukey(count,.05)[:,None]
    ref = rfft(expected[margin:end]*taper,axis=0)
    observation = rfft(measured[margin:end]*taper,axis=0)
    hz = rfftfreq(count,1/RATE)
    results = []
    for channel in range(expected.shape[1]):
        for low, high in zip((0,6000,12000,18000),(6000,12000,18000,24001)):
            mask = (low <= hz) & (hz < high)
            template = ref[mask,channel]
            heard = observation[mask,channel]
            energy = float(np.vdot(template,template).real)
            if energy <= 1e-10:
                continue
            gain = float(np.vdot(template,heard).real)/energy
            error = float(np.linalg.norm(heard-template*gain))/math.sqrt(energy)
            results.append({"channel": channel, "output_hz_band": [low,min(high,RATE//2)],
                            "gain_fit_relative_rms": error, "fitted_gain": gain})
    return results


def score(path, case, expected, labels, bands=False):
    if not path.is_file():
        return {"status": "missing", "wav": str(path)}
    try:
        measured = read_pcm(path)
        duplicated = expected.shape[1] == 1 and measured.shape[1] == 2
        if duplicated:
            expected = np.repeat(expected,2,axis=1)
        received_frames = len(measured)
        frame_error = received_frames-len(expected)
        full = waveform_statistics(expected,measured) if min(len(expected),received_frames)>576 else []
        by_bar = []
        for bar, (first, last) in enumerate(zip(BARS,BARS[1:]),start=1):
            begin = case.edge(first)["frame_nearest"]
            end = case.edge(last)["frame_nearest"]
            window = slice(begin,end)
            range_supported = min(end,received_frames)-begin > 576
            channels = waveform_statistics(expected[window],measured[window]) if range_supported else []
            by_bar.append({"bar": bar, "nominal_frame_range": [begin,end],
                           "status": "measured" if channels else "insufficient_audio", "channels": channels})
        results = {"status": "measured" if full else "insufficient_audio", "wav": str(path),
                   "sha256": sha256(path), "frames": received_frames,
                   "length_error_frames": frame_error, "mono_source_duplicated": duplicated,
                   "channels": full, "bars": by_bar, "pitch": pitch_statistics(case,measured,labels["pitch_probes"])}
        if bands:
            results["frequency_bands"] = compare_frequency_bands(expected,measured)
        return results
    except (OSError, ValueError) as error:
        return {"status": "invalid", "wav": str(path), "reason": str(error)}


def max_or_blank(values):
    measured = [value for value in values if value is not None]
    return max(measured) if measured else None


def summary_row(row):
    values = {"case": row["case"], "source": row["source"],
              "expected_nearest_frames": row["expected"]["frame_nearest"],
              "expected_at_or_after_frames": row["expected"]["frame_at_or_after"]}
    for host in HOSTS:
        result = row[host]
        prefix = host + "_"
        values[prefix + "status"] = result["status"]
        values[prefix + "frames"] = result.get("frames")
        values[prefix + "length_error_frames"] = result.get("length_error_frames")
        channels = result.get("channels",[])
        values[prefix + "max_relative_rms"] = max_or_blank([ch.get("zero_lag_relative_rms") for ch in channels])
        values[prefix + "max_gain_fitted_relative_rms"] = max_or_blank([ch.get("gain_fit_relative_rms") for ch in channels])
        lags = [ch.get("best_integer_lag_frames") for ch in channels if ch.get("best_integer_lag_frames") is not None]
        values[prefix + "lag_frames_by_channel"] = "|".join(str(i) for i in lags) if lags else None
        pitch = result.get("pitch",{})
        values[prefix + "pitch_status"] = pitch.get("status")
        values[prefix + "pitch_measured_windows"] = pitch.get("measured_windows")
        values[prefix + "pitch_median_error_cents"] = pitch.get("median_error_cents")
        values[prefix + "pitch_p95_absolute_error_cents"] = pitch.get("p95_absolute_error_cents")
    return values


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kit",type=Path,required=True)
    parser.add_argument("--json",type=Path,required=True)
    parser.add_argument("--csv",type=Path,required=True)
    parser.add_argument("--case",choices=CASES,action="append")
    parser.add_argument("--source",action="append")
    parser.add_argument("--frequency-diagnostics",action="store_true")
    args = parser.parse_args()
    path = args.kit/"manifest.json"
    manifest = json.loads(path.read_text(encoding="utf-8"))
    exact = project_manifest(manifest)
    source_rows = [row for row in manifest["sources"] if not args.source or row["id"] in args.source]
    if not source_rows or (args.source and set(args.source) != {row["id"] for row in source_rows}):
        parser.error("source id is missing from the manifest")
    rows = []
    for labels in source_rows:
        source_id = labels["id"]
        source_path = args.kit/labels["audio"]
        source_hash = sha256(source_path)
        if source_hash != labels["sha256"]:
            parser.error(f"source hash changed: {source_path}")
        pcm = read_pcm(source_path)
        for name in dict.fromkeys(args.case or CASES):
            case = CASES[name]
            row = {"case": name, "source": source_id, "source_sha256": source_hash,
                   "expected": exact["cases"][name]["output_end"]}
            paths = {host: args.kit/host/"re-pitch"/name/(source_id+".wav") for host in HOSTS}
            if any(path.is_file() for path in paths.values()):
                expected = ideal_re_time(case,pcm)
                row.update({host: score(path,case,expected,labels,args.frequency_diagnostics) for host,path in paths.items()})
            else:
                row.update({host: {"status": "missing", "wav": str(path)} for host,path in paths.items()})
            rows.append(row)
            flat = summary_row(row)
            print(source_id,name,flat["adi_status"],flat["adi_frames"],flat["adi_max_gain_fitted_relative_rms"],
                  flat["adi_lag_frames_by_channel"],flat["adi_pitch_p95_absolute_error_cents"],flat["live_status"],flush=True)
    payload = {"schema": 1, "sample_rate_hz": RATE, "mode": "re-pitch", "source_manifest": str(path),
               "length_convention": "nearest half-later", "edge_margin_frames": 256, "lag_search_frames": 64,
               "waveform_reference": "decoded source at continuous phase using 128-tap centered Kaiser sinc",
               "normalization": "zero-lag least-squares scalar gain, independently per channel; raw error retained",
               "pitch_meter": "interior dewarped source-time windows, Hann FFT with interpolated peak",
               "rows": rows}
    emit_json(payload,args.json)
    flattened = [summary_row(row) for row in rows]
    with args.csv.open("x",newline="",encoding="utf-8") as output:
        writer = csv.DictWriter(output,fieldnames=list(flattened[0]))
        writer.writeheader()
        writer.writerows(flattened)


if __name__ == "__main__":
    main()
