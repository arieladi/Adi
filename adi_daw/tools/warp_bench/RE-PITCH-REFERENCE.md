# Independent Re-Pitch reference

The source is four 4/4 bars at 48 kHz and 120 BPM. Musical quarter `q` corresponds to source frame `24,000q`. At constant tempo `b` the output frame is `48,000 × 60q/b`. For a BPM ramp linear in musical position, `b(q) = b0 + a q`. The elapsed time is `t(q) = (60/a) log(1 + a q/b0)` and its inverse is `q(t) = (b0/a) expm1(a t/60)`. The local Re-Pitch ratio is `b(q(t))/120`, and the expected frequency of a known input fundamental is its source frequency multiplied by that ratio.

The output start is physical frame zero. The end is the continuous physical position of the sixteenth quarter. The oracle reports both nearest, with exact half rounded later, and first integer frame at or after the ideal end. Only the nearest convention is used for the kit's default scored extent.

| Condition | Tempo | Nearest frames | First at or after | Instantaneous ratio |
|---|---|---:|---:|---|
| unity | 120 | 384,000 | 384,000 | 1 |
| slow-05 | 114 | 404,211 | 404,211 | 0.95 |
| fast-05 | 126 | 365,714 | 365,715 | 1.05 |
| slow-30 | 84 | 548,571 | 548,572 | 0.70 |
| fast-30 | 156 | 295,385 | 295,385 | 1.30 |
| ramp | 84 → 156 over 16 quarters | 396,185 | 396,186 | 0.70 → 1.30 |

Use Python 3.11 or later with NumPy and SciPy. No ADI or Live code is used by these commands.

```sh
python repitch_oracle.py summary --manifest /path/to/kit/manifest.json --output /tmp/re-pitch-labels.json
python repitch_oracle.py reference --case ramp --source /path/to/kit/sources/bass.wav \
    --stereo --output /tmp/bass-ramp-reference.wav
python repitch_oracle.py compare --case ramp --source /path/to/kit/sources/bass.wav \
    --rendered /path/to/kit/adi/re-pitch/ramp/bass.wav
python oracle_matrix.py --kit /path/to/kit \
    --json /tmp/re-pitch-matrix.json --csv /tmp/re-pitch-matrix.csv
python test_repitch_oracle.py --write-controls /path/outside/kit/to/synthetic-controls
```

The waveform reference uses a centered 128-tap Kaiser-windowed sinc, zero extension, and a cutoff that follows instantaneous source advance when downsampling. It leaves a steady unity source unchanged at integer sample centers. The matrix verifies the SHA-256 of each source before scoring. It records raw and gain-fitted signed waveform differences at zero lag, then reports a separate diagnostic integer lag without shifting the comparison. Mono source duplication into a stereo export is explicit. The pitch estimator maps each labelled fixed-tone window back onto source time and measures its fundamental with an interpolated Hann FFT. Point-by-point output phase remains an independent signal metric.

Broadband differences include resampler cutoffs and filter shape. `--frequency-diagnostics` reports the residual in separate output frequency bands. The score leaves unavailable renders as missing and their numeric columns blank. Values from the synthetic controls measure the oracle itself. Keep the synthetic files outside the actual kit and leave Live export paths for original workstation results.
