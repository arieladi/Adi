"""Run deterministic test signals only. Host labels in this directory are placeholders."""

from pathlib import Path
import csv
import json
import math
import shutil
import subprocess
import sys
import tempfile

import numpy as np
from scipy.io import wavfile

here = Path(__file__).resolve().parent
kit = Path(sys.argv[1])
def read_source(mode, name):
    rate, raw = wavfile.read(kit / "sources" / (name + ".wav"))
    data = raw.astype(np.float64) / (1 << 31)
    return np.stack((data, data), axis=1) if data.ndim == 1 else data

with tempfile.TemporaryDirectory(prefix="synthetic-control-", dir=here) as subdir:
    root = Path(subdir)
    (root / "sources").symlink_to(kit / "sources", target_is_directory=True)
    shutil.copyfile(kit / "manifest.json", root / "manifest.json")
    meta = json.loads((root / "manifest.json").read_text())
    rate = meta["source_sample_rate_hz"]
    off = 127

    def write(host, mode, case, name, audio):
        path = root / host / mode / case / (name + ".wav")
        path.parent.mkdir(parents=True, exist_ok=True)
        wavfile.write(path, rate, audio.astype(np.float32))

    for name in ("drums", "bass", "mix"):
        data = read_source("re-pitch", name)
        shifted = np.zeros_like(data)
        shifted[off:] = data[:-off] * 0.5
        write("live", "re-pitch", "unity", name, data)
        write("adi", "re-pitch", "unity", name, shifted)

    data = read_source("beats", "drums")
    clipped = data.copy()
    clipped[46_500:49_500] = 0.0
    write("live", "beats", "unity", "drums", data)
    write("adi", "beats", "unity", "drums", clipped)

    fast = next(row for row in meta["tempo_cases"] if row["id"] == "fast-30")
    relative = fast["bpm"] / meta["source_bpm"]
    data = read_source("re-pitch", "bass")
    indices = np.arange(fast["target_frames"]) * relative
    control = np.stack([np.interp(indices, np.arange(len(data)), data[:, chan]) for chan in range(2)], axis=1)
    for mode in ("re-pitch", "complex-pro"):
        for host in ("adi", "live"):
            write(host, mode, "fast-30", "bass", control)

    csv_path = root / "callback.csv"
    csv_path.write_text("host,mode,case,source,graph_pdc_frames,callback_p99_us,host_cpu_percent\n"
                        "adi,re-pitch,unity,drums,0,93,7\n")
    json_report = root / "report.json"
    csv_report = root / "report.csv"
    subprocess.run([sys.executable, here / "compare_renders.py", "--kit", root,
                    "--json", json_report, "--csv", csv_report, "--callback-csv", csv_path], check=True)
    rows = {(row["mode"], row["case"], row["source"]): row for row in json.loads(json_report.read_text())["rows"]}
    for name in ("drums", "bass", "mix"):
        row = rows["re-pitch", "unity", name]
        assert row["alignment"]["adi_shift_frames"] == off, row["alignment"]
        out = row["outputs"]
        gains = [out[host]["level"]["gain_db"] for host in ("adi", "live")]
        assert math.isclose(gains[0]-gains[1], 20*math.log10(2), abs_tol=1e-10), (name,gains)
        pairs = [event for event in row["attacks"] if event["adi_minus_live_aligned_onset_frames"] is not None]
        assert len(pairs) >= 15, (name,len(pairs))
        assert all(event["adi_minus_live_raw_onset_frames"] == off for event in pairs), (name,[(e["expected_frame"],e["adi"],e["live"]) for e in pairs if e["adi_minus_live_raw_onset_frames"] != off][:4])
        assert all(event["adi_minus_live_aligned_onset_frames"] == 0 for event in pairs)
        assert all(abs(event["adi_minus_live_matched_attack_db"]) < 1e-9 for event in pairs)
        assert abs(out["adi"]["stereo"]["correlation"] - out["live"]["stereo"]["correlation"]) < 1e-10
        print(name, "exact delayed samples", off, "level gain delta", gains[0]-gains[1],
              "measured onsets", len(pairs), "from", len(row["attacks"]))
    row = rows["beats", "unity", "drums"]
    dropped = next(event for event in row["attacks"] if event["expected_frame"] == 48_000)
    assert dropped["adi"]["status"] == "no_rise" and dropped["live"]["status"] == "measured", dropped
    pitch_ok = rows["re-pitch", "fast-30", "bass"]["outputs"]["adi"]["pitch"]
    wrong = rows["complex-pro", "fast-30", "bass"]["outputs"]["adi"]["pitch"]
    assert abs(pitch_ok["median_error_cents"]) < 0.3 and pitch_ok["voiced_fraction"] > 0.9, pitch_ok
    assert abs(wrong["median_error_cents"] - 1200 * math.log2(relative)) < 0.3, wrong
    print("Re-Pitch", pitch_ok["median_error_cents"], "Complex Pro deliberate error", wrong["median_error_cents"])
    receipt = rows["re-pitch", "unity", "drums"]["outputs"]["adi"]["callback"]
    assert receipt["measurements"]["callback_latency_frames"] is None
    assert receipt["measurements"]["callback_p99_us"] == 93
    assert rows["complex-pro", "ramp", "mix"]["outputs"]["live"]["pitch"]["status"] == "missing_render"
    assert len(list(csv.DictReader(csv_report.open()))) == 54
    print("Missing waveform, missing attack, and headless callback provenance are explicit")
