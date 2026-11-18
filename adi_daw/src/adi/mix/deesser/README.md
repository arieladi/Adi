# Wide de-esser

`adi_mix_deesser` is a framework-free, stereo, zero-latency processing component.
Mix View registers an Allround Wide instance as the native De-esser function.
It exposes Threshold (−180 to 0 dB). Its fixed Range is 12 dB, its detector is
3–14 kHz and the channels are fully linked. The device accepts a routed
external key and mirrors mono input into its two detector lanes.
It uses the common precise matched-section solver and Direct Form I runtime.

The prepared graph includes fourth-order high-pass and low-pass key filters,
their coupled narrow-band compensation section, an inclusive 5 ms peak hold,
logarithmic reduction, a 50 Hz smoothing section and a range-dependent envelope.
Single Vocal adds two filtered classifier branches, inclusive 3 ms holds and two
Schmitt states per channel. Filter and envelope history is double; each signal
section publishes float. Double input/output deliberately uses this same float
engine. Ordinary finite double samples within float's range round on entry.

The original fixed-settings interface remains available. Both Allround and Single Vocal
support internal/external stereo key, normal output, filtered-key audition and
removed-signal audition. Input gain/pan precedes programme and internal key;
external key bypasses it. Output gain/pan applies to normal output only. The
link control is normalized: 0 is independent, 0.5 is 100% linked and 1 is 200%.
Allround also supports selective Mid/Side linking above 100%. Single Vocal above
100% is explicitly unsupported in this tier.

Other units are physical: threshold/range in dB, cutoffs in Hz, linear gain and
bipolar balance pan. Admission is threshold `[-180,0]` dB, range 0..24 dB,
approximately 2..20 kHz cutoffs, finite linear gains 0..64 and
pan -1..1. Invalid arguments are distinguished from unsupported capabilities.
The normalized threshold helper covers the complete piecewise curve. Its lower
endpoint is finite -180 dB, even if a presentation labels that endpoint as silence.
Zero Range and zero Threshold produce unity reduction while preserving the
active graph, histories and audition routing. Singular/unsupported coefficient
designs fail preparation without replacing the previous stream.

Conversion helpers are stateless. `ScalarControlState` separately tracks an
admitted raw target for Threshold, Range, Level or Pan, with an absolute float
epsilon deadband. It compares each request with the current target and retains
that target when ignored. Individual defaults are raw Threshold 0.4, Range 6 dB,
Level 0 and Pan 0; the last two have a bipolar raw domain. These are distinct from
the convenience defaults in `Settings`. The utility does not own UI/undo state,
host serialization, smoothing or audio automation. Its normalized getter is the
raw target's normalization, not an inverse display-text conversion. The complete
threshold curve preserves interpolation rounding, which can differ from the
previous helper's algebraically simplified upper branch.

Accepted sample rates are 44.1..768 kHz; coefficients use the float-rounded rate.
Generated checks cover 44.1, 48, 96, 176.4, 192, 384 and 768 kHz, plus
equal-rounded fractional rates. Reference audio above 96 kHz remains unverified. This does not establish reference equality at every accepted rate or
cutoff. Split Band, oversampling, lookahead, bypass transitions, moving filter controls,
mono layout and changed-state restore are not implemented or silently ignored.

`processThreshold` accepts threshold automation on Allround Wide with normal output.
Changes preserve the active filters and envelope. The two detector bounds ramp
independently, including when another edit arrives before either has settled.
The gain scale follows the requested range and threshold at the segment boundary.

`prepare` starts a completely fresh stream, including cleared classifier states.
`reset` and same-rate `reprepare` clear filters, holds and envelopes but retain
the two classifier Schmitt states per channel. Reprepare may change block
capacity; a different rate/layout needs fresh prepare. Identical settings restore
retains all history. Every failed preparation preserves the complete old stream.

One serialized audio owner supplies each physical block followed by contiguous
segments. Main pointers address the physical block start, not the segment start.
All settings, context, layout and pointer-span checks precede writes or history
advancement. Refused segments can be corrected and retried at the same offset.
Two complete main planes and either zero or two complete key planes are required.
An absent external key is temporary silence on the same route; it still runs the
active graph and preserves tails. Exact and crossed key/main aliases are safe
because both key samples are read before either main output is written. Partial
overlaps are refused. Source identity and channel-layout migration are host
lifecycle responsibilities, not inferred from pointer values.

Preparation owns allocations and coefficient construction. Callbacks allocate
and free nothing, create no worker/timer and use no SDK or lock. The fixed plan
is calculated once and copied to independent channel histories; no detector or
history is shared merely because current samples happen to match. The current
sample loop is scalar, with the shared precise section boundary. This is no CPU
parity or whole-product completion claim.

The generated test target covers queue expiry/reset, control conversion,
physical-block and segment invariance, float/double I/O, key aliasing, explicit
silence, monitor routing, failed allocation continuation, lifecycle/refusal and
callback allocation/free counts. It contains no external recordings or private
reference data. Standalone build: configure this directory with CMake, build
`adi_mix_deesser_tests`, then run CTest.

Programme samples that are non-finite or unrepresentable as float become zero
before filtering; external key samples are sanitized while read, without modifying
the caller's key memory. Finite programme and key samples keep their original path.
