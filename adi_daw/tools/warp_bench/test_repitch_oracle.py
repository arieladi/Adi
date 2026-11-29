#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Independent synthetic Re-Pitch controls for the clock and PCM oracle."""

import argparse
from pathlib import Path

import numpy as np

from repitch_oracle import (CASES, RATE, SOURCE_FRAMES, SOURCE_FRAMES_PER_QUARTER, analytic_tone, ideal_re_time,
                            observed_tone_statistics, read_pcm, waveform_statistics, write_pcm)


FREQUENCY = 375.0
EXPECTED_COUNTS = {
    "unity": (384000, 384000), "slow-05": (404211, 404211), "fast-05": (365714, 365715),
    "slow-30": (548571, 548572), "fast-30": (295385, 295385), "ramp": (396185, 396186),
}
STEADY_RATIOS = {"unity": 1., "slow-05": .95, "fast-05": 1.05, "slow-30": .7, "fast-30": 1.3}


def independently_integrated_centers(name, frames):
    if name != "ramp":
        return frames*STEADY_RATIOS[name]
    # Integrate playback speed in elapsed seconds by the trapezoidal rule.
    # Linear BPM per musical quarter implies db/dt = (4.5/60)*b.
    speed = .7*np.exp(.075*frames/RATE)
    return np.r_[0., np.cumsum((speed[:-1]+speed[1:])*.5)]


def first_error(rows):
    return max(item["gain_fit_relative_rms"] for item in rows)


def check_clock_and_tone():
    controls = {}
    for name, (nearest, ceiling) in EXPECTED_COUNTS.items():
        case = CASES[name]
        assert case.frame_count() == nearest and case.frame_count("at-or-after") == ceiling
        beat_frames = np.array([float(case.output_frame_at_quarter(q)) for q in range(17)])
        centers, ratios = case.state_at_output_frames(beat_frames)
        assert np.max(np.abs(centers - np.arange(17)*SOURCE_FRAMES_PER_QUARTER)) < 5e-8
        assert abs(ratios[0] - case.first_bpm/120) < 1e-15
        assert abs(ratios[-1] - case.last_bpm/120) < 1e-14

        frames = np.arange(nearest)
        exact, _ = case.state_at_output_frames(frames)
        positive_phase = independently_integrated_centers(name, frames)
        assert np.max(np.abs(exact-positive_phase)) < 2e-7
        positive = analytic_tone(positive_phase,FREQUENCY)
        checks = observed_tone_statistics(case,positive,FREQUENCY,48000,336000)
        assert checks["maximum_absolute_pitch_error_cents"] < 1e-6
        assert checks["mean_absolute_phase_error_radians"] < 1e-8

        preserved = analytic_tone(frames,FREQUENCY)
        if name != "unity":
            wrong_pitch = observed_tone_statistics(case,preserved,FREQUENCY,48000,336000)
            assert wrong_pitch["maximum_absolute_pitch_error_cents"] > 70
        print(f"{name:8} frames {nearest}/{ceiling}, "
              f"tone {FREQUENCY*ratios[0]:.3f} → {FREQUENCY*ratios[-1]:.3f} Hz, "
              f"max phase-position error {np.max(np.abs(exact-positive_phase)):.2g} source frames")
        if name == "ramp":
            exact_tone = analytic_tone(exact,FREQUENCY)
            delayed = np.vstack((np.zeros((1,2)),positive[:-1]))
            assert first_error(waveform_statistics(exact_tone,positive)) < 1e-8
            shifted = waveform_statistics(exact_tone,delayed)
            assert all(item["best_integer_lag_frames"]==1 for item in shifted)
            assert first_error(shifted) > .03

            # Force an elapsed-time linear speed law to the same output
            # length and source endpoint. Only its intermediate phase differs.
            at_end = float(case.output_frame_at_quarter(16))
            fraction = frames/at_end
            wrong_curve = analytic_tone(SOURCE_FRAMES*(.7*fraction+.3*fraction*fraction),FREQUENCY)
            curve_error = first_error(waveform_statistics(exact_tone,wrong_curve))
            assert curve_error > .8
            print(f"ramp controls: shifted lag +1, pitch-preserved {wrong_pitch['maximum_absolute_pitch_error_cents']:.2f} "
                  f"cents max error, elapsed-time ramp {curve_error:.4f} gain-fit RMS error")
            controls = {"positive":positive,"shifted-one-frame":delayed,
                        "incorrect-pitch-preserved":preserved,"incorrect-time-linear-ramp":wrong_curve}
    return controls


def check_interpolator(controls):
    source = analytic_tone(np.arange(SOURCE_FRAMES),FREQUENCY)
    expected = controls["positive"]
    reference = ideal_re_time(CASES["ramp"],source)
    interior = slice(1024,-1024)
    assert np.max(np.abs(expected[interior] - reference[interior])) < 2e-5
    print(f"interior analytic vs windowed sinc max signed delta "
          f"{np.max(np.abs(expected[interior] - reference[interior])):.4g}")

    highband = analytic_tone(np.arange(SOURCE_FRAMES),22000)
    case = CASES["fast-30"]
    anti_alias = ideal_re_time(case,highband)
    fold_input, _ = case.state_at_output_frames(np.arange(case.frame_count()))
    no_filter = analytic_tone(fold_input,22000)
    rejection = np.sqrt(np.mean(anti_alias[interior]**2)/np.mean(no_filter[interior]**2))
    assert rejection < 3e-5
    print(f"22 kHz at 130% aliased-band amplitude ratio {rejection:.4g}")
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write-controls", type=Path)
    arguments = parser.parse_args()
    controls = check_clock_and_tone()
    source = check_interpolator(controls)
    if arguments.write_controls:
        directory = arguments.write_controls
        directory.mkdir(parents=True,exist_ok=True)
        for name, samples in {"source":source,**controls}.items():
            path = directory/(name+".wav")
            write_pcm(path,samples)
            round_trip = read_pcm(path)
            assert round_trip.shape == samples.shape and np.max(np.abs(samples-round_trip)) < 8e-9
    print("All synthetic oracle controls passed")


if __name__ == "__main__":
    main()
