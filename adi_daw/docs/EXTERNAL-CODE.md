# External code — inventory and licence boundary

We are AGPLv3, all of it (ADR-0203 d25; GPLv3 under ADR-0015 until 2026-10-12). Any
open-source code may be copied in; only non-commercial-only and proprietary code are
refused (`OPEN_SOURCE_POLICY.md` §4a). *Where it came from* is still recorded here,
so external code lives in two directories with different rules.

Both are gitignored — each clone is its own git repo, same arrangement as
`VST-ADI/vital`. Nothing here is committed to the monorepo.

Refresh everything with `tools/fetch_external.sh`.

---

## `third_party/` — we link against these and ship them

Permissive or compatible copyleft licences, all AGPLv3-compatible in the direction we need.

| Repo | Licence | Size | Purpose |
|---|---|---|---|
| [Highway](https://github.com/google/highway) | Apache-2.0 | SIMD library | Authored ADI-Q processing, static target selection matching the existing engine (`HWY_COMPILE_ONLY_STATIC`). **1.4.0 / `2607d3b5b0113992fe84d3848859eae13b3b52c1`**, fetched by `--build-only`. Kept behind the framework-free EQ component; does not replace the DAW's shared analyzer FFT. The extracted ZLEqualizer-derived engine retains AGPL notices and its nested FFT's Apache license under `src/adi/mix/eq/detail/ThirdParty`. |
| [Ableton Link](https://github.com/Ableton/link) | GPL-2.0-or-later; standalone Asio Boost-1.0 | Header-only SDK and pinned Asio submodule | Musical tempo/beat/phase and optional start/stop sync (ADR-0185 d7). **Link-4.1.1 / `5ba907ae027a8c2ec8824463e37296dcefc5e9be`**, with Asio gitlink **`8806a6803cde7054c3049d3666d3ec36786568c5`**. LICENSE.md and Asio root LICENSE_1_0.txt read at these pins (Asio1.38.2). `--build-only` fetches both; a private engine adapter exposes no SDK headers to consumers. Networking starts off. Link Audio is compile-time fenced off in the private adapter; no PTP/audio-clock implementation. |
| [FFmpeg](https://github.com/FFmpeg/FFmpeg) | LGPL-2.1-or-later (public headers) | Sparse headers only, two ABIs | Linux AAC-LC through dynamically loaded libavcodec/libavutil (ADR-0204 d5). Header pins **n6.1.3 / 01d3f764f79b2f571174a4cec855e651258f20ec** (codec60/util58), **n7.1.5 / 3a0867c2bfda4a4d4309ca1a8cbdc6175e67f587** (codec61/util59). No FFmpeg implementation is compiled or statically linked. Each shim checks both runtime majors before using public structures. No CLI dependency. Fetched by --build-only; unsupported/missing runtime gives an explicit codec-unavailable error. |
| [`libsamplerate`](https://github.com/libsndfile/libsamplerate) | BSD-2-Clause | 5 MB shallow | Off-callback clip rate conversion, sinc best (ADR-0151); Re-Pitch's variable-ratio resampler (ADR-0188 d2). Pinned **0.2.2 / `c96f5e3de9c4488f4e6c97f59f5245f22fda22f7`**; director-granted row, fetched by `--build-only`. |
| [`utf8proc`](https://github.com/JuliaStrings/utf8proc) | MIT and Unicode data licence | 3 MB shallow | Library NFC/case-fold keys (ADR-0147). Pinned **v2.11.3 / `e5e799221b45bbb90f5fdc5c69b6b8dfbf017e78`**, fetched by `--build-only`; director-granted dependency row. |
| [TagLib](https://github.com/taglib/taglib) | LGPL-2.1 or MPL-1.1. ADI uses the LGPL-2.1 option. | Static metadata parser | TM-MD-04, MD7 read-only sample tags. **v2.3.2 / `deadc2990767dfbda0701e0ab35fdeea653db08f`**, with Boost-1.0 UTF8-CPP v4.2.0 gitlink **`2d8e20b22dcb3e9b3c4f52103182ebda949c6089`**. The build-only fetch preserves the upstream sources and licensing. The worker passes a bounded read-only stream and requests tags without audio properties. |
| [qm-dsp](https://github.com/c4dm/qm-dsp) and the [Mixxx tracker fork](https://github.com/mixxxdj/mixxx) | GPL-2.0-or-later, including the bundled permissively licensed FFT as documented upstream | Static worker DSP | TM-WT-01 and ADR-0226. `qm-vamp-plugins-v1.8.0` / `4d2a4a4e0c2dd0ddf07bf9d2a224ded912712714` and Mixxx `902cfc2543d7ef65bda1678e6f3c3e98be4aa39d`. The shared CMake function lists the exact detector, short-window tracker, DownBeat and support sources. The benchmark can run external reference tools in its own process. |
| [`BLAKE3`](https://github.com/BLAKE3-team/BLAKE3) | CC0-1.0 or Apache-2.0 | 2.5 MB shallow | Media hashes (ADR-0127). Pinned **1.8.7 / `f3149ec5bb5449af877ba20377a11008ff499fa2`**; official C portable implementation only, SIMD disabled. Official test vectors exercise the 32-byte unkeyed hash. Fetched by `--build-only`. |
| [`miniz`](https://github.com/richgel999/miniz) | MIT | 2 MB shallow | Streaming STORE/deflate and ZIP64 for Collect and Export (ADR-0127). Pinned **3.1.2 / `77d0dce8627735138c51770d1799a1ef48f2117d`**; C sources with custom path-aware stream callbacks. Fetched by `--build-only`. |
| [`dr_libs`](https://github.com/mackron/dr_libs) | Public domain (Unlicense) or MIT-0; ADI takes the Unlicense | 1.7 MB shallow | Import decoders, off the callback, into the decoding cache (ADR-0132 d3-d4, ADR-0156): `dr_flac` 0.13.3, `dr_mp3` 0.7.3, `dr_wav` 0.14.5 for AIFF/AIFC and the WAVs `WavReader` refuses. Pinned **wav-0.14.5 / `fa931f3285ced10ace628f7f1ac951e1951e7ea6`**; fetched by `--build-only`. Dependency row added by cloud on the director's instruction. |
| [`miniaudio`](https://github.com/mackron/miniaudio) | `extras/stb_vorbis.c`: MIT or public domain; ADI takes MIT | 17 MB shallow | **Only `extras/stb_vorbis.c` is compiled**: Ogg Vorbis import (ADR-0156). It is byte-identical to `nothings/stb` master's `stb_vorbis.c` v1.22; stb has no tags, and the fetch script pins by tag and commit, so the tagged copy is the one pinned. Pinned **0.11.25 / `9634bedb5b5a2ca38c1ee7108a9358a4e233f14d`**; fetched by `--build-only`. Dependency row added by cloud on the director's instruction. |
| [`libpd`](https://github.com/libpd/libpd) | BSD-3-Clause (the "Standard Improved BSD License", Miller Puckette and others) | 46 MB shallow, submodule included | The Pure Data runtime behind the Pd device tier (ADR-0035, ADR-0183). Pinned **0.16.1 / `ba0dc63262901d658af8bbda5e619a60fa975e78`**, with its `pure-data` submodule at **`f009fd8d7b537e209e09898d487fdf1bf547da2b`** (Pd 0.56-5) — fixed by libpd's own tree, so the pin still answers "what did we build against" with one hash. Fetched by `--build-only`. **A row fetched WITH submodules**, which is why `fetch_external.sh` grew a seventh column: `pure-data` *is* the DSP, and libpd without it is a wrapper around nothing. Built `PD_MULTI` (`PDINSTANCE`), static only — no shared library for anyone to mistake for a plug-in, and no C examples. ADR-0035 requires multi-instance: a single-instance libpd would make every Pd device one session-wide effect sharing one graph, one sample rate and one block size. Licence read at the pinned commit in both `LICENSE.txt` files; `pure-data/src`, `pure-data/extra`, `libpd_wrapper` and `cpp` contain no GPL or LGPL text at all, so nothing we compile here is stronger than BSD-3. |
| [`pffft`](https://github.com/bungee-audio-stretch/pffft) | FFTPACK v5 (NCAR/UCAR) — three-clause BSD in substance; see OPEN_SOURCE_POLICY §3 | 0.4 MB shallow | The FFT behind `dsp::Spectrum` and `dsp::RealFft` (ADR-0183 d7, ADR-0195 d5): the analyser's spectrum, the overlay's per-track worker, and Hybrid Reverb's partitioned convolution. Pinned **v1.0.0 / `02fe7715a5bf8bfd914681c53429600f94e0f536`**, fetched by `--build-only`. **Pinned at the commit bungee already uses** — bungee is the warp engine ADR-0188 d2 chose and carries PFFFT as a submodule, so ADI links this FFT when warp lands; a second FFT, hand-written or otherwise, would be two of them in one binary. The commit was read off bungee's own tree at its pinned commit (`submodules/pffft`), and Bitbucket resolved it as `refs/tags/v1.0.0^{}`. **Nothing reaches into bungee's submodule:** a dependency two levels down that nobody fetched is not a pin. **Fetched from a mirror since 9 December 2026:** upstream's Bitbucket workspace was deactivated for inactivity on 8 December (HTTP 403 to every clone), so the row now reads bungee's own organisation's copy, `bungee-audio-stretch/pffft`, whose `refs/tags/v1.0.0^{}` is the same `02fe7715…`: the pin did not move, and, as with pthreads4w, that equality is the thing to re-check before the URL moves again. `fetch_external.sh` still takes a full URL for a row whose upstream is not GitHub. Wrapped by `src/adi/dsp/spectrum.*` so no other file sees its API: its real transform packs DC in `out[0]` and **Nyquist in `out[1]`**, and `pffft_new_setup` *asserts* rather than returning NULL when the size is not a multiple of 32. |
| [`pthreads4w`](https://github.com/jwinarske/pthreads4w) | Apache-2.0, with five test-only exceptions (below) | 3.6 MB shallow | POSIX threads for Windows, so the Pd tier builds under MSVC (ADR-0192 d5). Pd threads with pthreads and MSVC ships no implementation, so without this libpd's own CMakeLists refuses to configure and `ADI_WITH_PD` stays off (ADR-0183 d24). Pinned **by commit alone, tag `-`**: `8c1d612b376333619c564ef8dadd2410b9ae0563` — the 3.0.0 release line lives on the branch `version_3` and was never tagged, the same case as airwin2rack. **Pinned on a MIRROR, and that was checked rather than trusted:** upstream is SourceForge (`git.code.sf.net/p/pthreads4w/code`) and this script clones from GitHub, so `git ls-remote` was run against both on 2026-09-27 — `refs/heads/version_3` is the same object, `8c1d612b…`, at each. The pin is upstream's own commit reached through a mirror, not a fork's idea of it; re-check that equality before moving it. Built as ONE translation unit (`pthread.c` includes 145 of the other 146 sources) and linked static, `__PTW32_STATIC_LIB`. Fetched by `--build-only`. |
|  |  |  | **Its licence, read at the pinned commit (ADR-0024).** `LICENSE` is Apache-2.0. `NOTICE` excepts **five** files, not the four ADR-0192 d5 expected: `tests/rwlock7.c`, `tests/rwlock7_1.c`, `tests/rwlock8.c` and `tests/rwlock8_1.c` derive from Butenhof's *Programming With POSIX Threads*, and `tests/threestage.c` is taken from Hart's *Windows System Programming*. **All five are in `tests/`, and none is compiled here** — `pthread.c` includes no file under `tests/`, checked one by one. So nothing ADI ships carries anything but Apache-2.0. |
| [`airwin2rack`](https://github.com/baconpaul/airwin2rack) | MIT (Airwindows, Chris Johnson; the registry, Paul Walker) | 31 MB shallow | **Only 16 console algorithms are compiled**, into the engine as native group summing (ADR-0173, ADR-0174): the channel and buss halves of Console9, ConsoleLA, ConsoleMC, ConsoleMD, PurestConsole3, PD, C5Raw and Atmosphere. The newest tag (v2.9.0, 2024) predates Console9, so this is the one row pinned **by commit alone**: **`b6eef0af60cd32641b09837096e41bbcdb030341`**, tag `-`, fetched by that commit by `--build-only`. The same checkout feeds the ADI Airwindows plug-ins (ADR-0166). |
| [`SQLite`](https://www.sqlite.org/download.html) | Public Domain | 3 MB archive | Embedded `.adi` database engine. Official amalgamation **3.55.0** (`sqlite-amalgamation-3550000.zip`, SHA3-256 `d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214`), fetched by `--build-only` and compiled with `SQLITE_OMIT_LOAD_EXTENSION`. |
| [`SQLiteCpp`](https://github.com/SRombauts/SQLiteCpp) | MIT | 14 MB | RAII C++ wrapper over our pinned SQLite C library (`SQLITECPP_INTERNAL_SQLITE=OFF`). Transactions, prepared statements, BLOB binding. Removes an entire class of leak and error-handling bug from the `.adi` reader/writer. |
| [`cpp-httplib`](https://github.com/yhirose/cpp-httplib) | MIT | Header only | The CTL-04 loopback WebSocket server and bridge. `--build-only` fetches **v0.64.0 / `24e58ce5b25d55045af4cd6f463e83a8082fbe6b`**. The control transport keeps the header private. |
| [`json`](https://github.com/nlohmann/json) | MIT | 29 MB | nlohmann/json. We want it for its **CBOR** codec (`to_cbor`/`from_cbor`), not its JSON — for `ops.payload` and `ops.inverse`. See ADR-0016. |
| [Rubber Band](https://github.com/breakfastquay/rubberband) | GPL-2.0-or-later | 3 MB shallow | ADR-0061 / ADR-0188 d2: off-callback R3 for Tones, Complex and Complex Pro. Pinned **v4.0.0 / 1d95888bec3ae0a17c0c4af791810d5a63f6bc35**, fetched by --build-only. At this exact commit rubberband/RubberBandStretcher.h and single/RubberBandSingle.cpp explicitly say "either version 2 of the License, or (at your option) any later version", verifying ADR-0061 d2. Upstream single-file build, unmodified: built-in FFT/BQ resampler, Apple vDSP through Accelerate, no internal worker threads. Its private FFT implements the approved R3 backend; ADI's analyser and convolution continue using their shared PFFFT. |
| [`bungee`](https://github.com/bungee-audio-stretch/bungee) | MPL-2.0 | 426 KB | Time-stretch / pitch-shift. Feeds `audio_clips.warp_markers` (SPEC §6.4). Handles continuous rate change and zero/negative speed, which is what scrubbing needs. |
| [`lockfree`](https://github.com/DNedic/lockfree) | MIT | 2.2 MB | Header-only bounded SPSC/MPMC queues, no dynamic allocation, cache-line padded. For the message-thread→audio-thread handoff in ADR-0010. |
| [`JUCE`](https://github.com/juce-framework/JUCE) | **AGPL-3.0** or commercial | 117 MB shallow | Audio device I/O, the plugin graph and VST3 hosting for step 6, and the UI toolkit after it. **Pinned 9.0.5 / `d60b7a78`. Fetched only by `--with-juce`; `ADI_WITH_JUCE` is OFF by default** so the whole tree builds and every suite passes with no JUCE present (ADR-0036). **The one dependency whose licence is stronger than ours** — see ADR-0048 and the note below. |

**MPL-2.0 note.** Bungee is file-level copyleft. Fine to combine with GPLv3, but
modifications *to Bungee's own files* must stay open and carry MPL headers. Keep
any patches in a separate patch file rather than editing in place, so the
boundary stays obvious.

**On `lockfree`.** It gives us the queue, not the design. ADR-0014 chose C++,
which means the snapshot handoff has no borrow checker behind it — a correct
SPSC queue is necessary and nowhere near sufficient. The lifetime question
(*when is the old snapshot safe to free, given the audio thread may still be
reading it*) is ours to solve and is the part that will be subtly wrong if we
are casual about it.

---


### A note on JUCE, because it is the exception

Every other entry above is permissive — MIT or MPL — and imposes nothing on us
beyond attribution. **JUCE is AGPLv3**, which is stronger than this project's
own GPLv3 (ADR-0015).

The combination is explicitly permitted rather than merely tolerated: GPLv3 §13
grants permission to link with an AGPLv3 work and AGPLv3 §13 grants the mirror.
No exception is needed and neither licence is being stretched.

What changes is what we can say about the result. **A binary that links JUCE is
a GPLv3 + AGPLv3 combination, not "a GPLv3 program"**, and AGPL §13's
network-interaction clause attaches to the JUCE part. That is inert for a
desktop DAW and *not* inert for ADR-0039's RPC boundary, where remote clients
drive the program over a network.

JUCE's **examples** are ISC, not AGPL. Copying from `examples/` is a different
and much easier question than copying from `modules/`.


## `reference/` — we read these. They are never on the include path.

| [`soundcraft`](https://github.com/storytold/soundcraft), [`filmcraft`](https://github.com/storytold/filmcraft) | MIT OR Apache-2.0 | 16 MB, 61 MB | ✅ usable (the director, 2026-10-25) | The ArtCraft integration (ADR-0206, `docs/INTEROP-ARTCRAFT.md`): the control channels, SoundCraft's sample-indexed session model and bounce commands, FilmCraft's interchange and media watcher; and anything useful for ADI itself. Unpinned reference clones, read-only |
| [`audacity`](https://github.com/audacity/audacity) | GPL-3.0 overall; most files GPL-2.0-or-later (its LICENSE.txt) | 256 MB | ✅ usable (the director, 2026-10-26) | Audacity 4 on the Audacity 3 engine: the `.aup3` project is one SQLite file (sample blocks stored in the database, the nearest open design to ADI's `.adi`, which keeps media on disk by ADR-0127); its project-file I/O, undo as project snapshots, the effect and Nyquist hosts, clip and envelope code. Unpinned reference clone, read-only |


All GPL-family. Reading them to understand a problem is normal engineering.
Copying code from them is a licensing act with consequences, so the boundary is
explicit.

| Repo | Licence | Size | Copy? | Read it for |
|---|---|---|---|---|
| [`magda-core`](https://github.com/Conceptual-Machines/magda-core) | GPL-3.0 | 134 MB | ✅ with attribution | The closest existing thing to what we are building. See below. |
| [`tracktion_engine`](https://github.com/Tracktion/tracktion_engine) | GPL-3.0-or-later / commercial | 112 MB | ✅ with attribution | Plugin hosting, latency compensation math, audio graph construction. The most directly applicable JUCE-side reference we have. |
| [`ardour`](https://github.com/Ardour/ardour) | GPL-2.0-**or-later** | 164 MB | ✅ with attribution | Sub-sample fades, region splitting, comping, varispeed. Thirty years of getting the hard editing maths right. |
| [`helio-sequencer`](https://github.com/helio-fm/helio-sequencer) | GPL-3.0 | 19 MB | ✅ with attribution | Readable, modern, pure-JUCE UI. Piano roll rendering and timeline drawing without a UI framework underneath. |
| [`zrythm`](https://github.com/zrythm/zrythm) | **AGPL-3.0** + trademark | 161 MB | ✅ with attribution — makes `adi_daw` AGPLv3 on first copy; never its name | Its undoable-action architecture — the best open-source event-sourced DAW model. |

### DSP references for the plugin roadmap (ADR-0093)

Fetched for specific maths, not for architecture. The **Copy?** column is what
matters: it depends on the licence, and for two of these the licence forbids
what the roadmap was going to do with them.

| Repo | Licence | Size | Copy? | Read it for |
|---|---|---|---|---|
| [`ZLEqualizer`](https://github.com/ZL-Audio/ZLEqualizer) | **AGPL-3.0** | 6 MB | **retired 2026-10-18 (ADR-0204)**: the director's own Pro-Q 4 clone replaces it; nothing of ZL remains in the tree. No longer fetched, as reference or as a pinned plug-in source. | Was read for (ADR-0093, ADR-0195): Dynamic EQ structure, matched-phase ("de-cramped") bells, linear-phase mode. Vicanek, *Matched Second Order Digital Filters* (2016), remains the maths behind the bells. |
| [`lsp-dsp-units`](https://github.com/lsp-plugins/lsp-dsp-units) | LGPL-3.0-or-later | 19 MB | ✅ with attribution | `dynamics/Limiter.h`, `util/Oversampler.h`, `meters/TruePeakMeter.h`, `meters/LoudnessMeter.h` — the true-peak limiter maths. LGPL is GPL-compatible. |
| [`lsp-plugins-limiter`](https://github.com/lsp-plugins/lsp-plugins-limiter) | LGPL-3.0-or-later | 4 MB | ✅ with attribution | How the limiter core is driven: lookahead, oversampling ratio, and its Classic/Mixed/Modern modes. |
| [`vitOTTx`](https://github.com/Sakhnovkrg/vitOTTx) | GPL-3.0 | 1 MB | ✅ with attribution | Vital's OTT multiband upward/downward compressor, extracted standalone. Matt Tytel's original is also in `adi-vst/`'s Vital fork. |
| [`ADAA`](https://github.com/jatinchowdhury18/ADAA) | BSD-3-Clause | 33 MB | ✅ with attribution | The antiderivative anti-aliasing derivations: first- and second-order ADAA, and the ill-conditioned case when consecutive inputs are close. |
| [`chowdsp_utils`](https://github.com/Chowdhury-DSP/chowdsp_utils) | **per module**; `chowdsp_waveshapers` is GPL-3.0 | 19 MB | ✅ waveshapers, with attribution — **check each module's own header first** | `ADAAHardClipper`, `ADAASoftClipper`, `ADAASineClipper`: production ADAA, the part a clipper actually ships. |
| [`KlonCentaur`](https://github.com/jatinchowdhury18/KlonCentaur) | BSD-3-Clause | 220 MB (training data and PDFs; the code is small) | ✅ with attribution | ChowCentaur. A wave-digital-filter diode clipper and the paper describing it. **It contains no ADAA**, which is what it was requested for. |
| [`Audio-Soft-Clip-Distortion`](https://github.com/JDSherbert/Audio-Soft-Clip-Distortion) | MIT | 0.1 MB | ✅ with attribution | Basic hard and soft clip curves with oversampling. Introductory, but MIT. |
| [HIIR](http://ldesoras.free.fr/prod.html) (Laurent de Soras) | WTFPL-2.0 | read, not cloned | ✅ with attribution — public-domain-equivalent, GPL-compatible | The polyphase half-band IIR designer (`PolyphaseIir2Designer`). Its coefficient design is ported in `collab/mac/live-probe/hiir.py` and `tests/test_multiband_dynamics.cpp`, and the eight coefficients it yields sit in `src/adi/dsp/multiband_dynamics.cpp` (the Multiband Dynamics device's 2x oversampler, as Live's). |

### The director's references of 2026-09-27 (ADR-0186, ADR-0187)

Cloned shallow into `reference/`, each licence read from the repository's own files. Three have no licence at all, so the policy (§3) allows reading them and nothing more. The guitar references wait for next year's guitar suite (ADR-0186 d6).

| Repo | Licence | Size | Copy? | Read it for |
|---|---|---|---|---|
| [`ANATOMY`](https://github.com/OTODESK4193/ANATOMY) | **AGPL-3.0** | 11 MB | ✅ with attribution — the project that copies it becomes AGPLv3; `adi_daw` clones the behaviour | OTT-style multiband: `HpssSeparator` splits harmonic and percussive parts with a cos² crossfade, before three-band upward and downward compression |
| [`FrequencyShifter`](https://github.com/Speechrezz/FrequencyShifter) | MIT | 0.2 MB | ✅ with attribution | A frequency shifter on Signalsmith's IIR Hilbert filter: Shifter's Freq mode |
| [`mixxx`](https://github.com/mixxxdj/mixxx) | GPL-2.0-**or-later** (its `LICENSE`; `COPYING` alone says only "version 2") | 208 MB | ✅ with attribution | ADiJ's reference, never forked (ADR-0188 d8): the filter effect (`src/effects/backends/builtin/filtereffect.cpp`) and the beat-grid heuristics (`src/track/beatutils.cpp`), and the NI Stems reader (`src/sources/soundsourcestem.cpp`, ADR-0191). Its rekordbox reader is generated from Deep Symmetry's Kaitai specs (`lib/rekordbox-metadata/*.ksy`), whose old header says **EPL-1.0**; upstream crate-digger now offers the same specs under MPL-2.0 (ADR-0189), so take them from there |
| [`BespokeSynth`](https://github.com/BespokeSynth/BespokeSynth) | GPL-3.0 | 70 MB | ✅ with attribution | Redux: `BitcrushEffect` does sample-and-hold downsampling and bit-depth quantization. It has no jitter |
| [`bitcrusher`](https://github.com/p0p-vst3/bitcrusher) | GPL-3.0 | 0.2 MB | ✅ with attribution | Redux's bits and rate; no jitter |
| [`trainsient`](https://github.com/p0p-vst3/trainsient) | GPL-3.0 | 0.2 MB | ✅ with attribution | A transient designer (ADR-0176 d4) |
| [`d33p`](https://github.com/p0p-vst3/d33p) | GPL-3.0 | 0.2 MB | ✅ with attribution | Beatbox-to-MIDI and a drum rack: a new tab of ADI's drum rack |
| [`BYOD`](https://github.com/Chowdhury-DSP/BYOD) | GPL-3.0 | 14 MB | ✅ with attribution | Overdrive's waveshapers |
| [`bitwig-device-hacks`](https://github.com/zezic/bitwig-device-hacks) | MIT | 0.1 MB | ✅ with attribution | How Bitwig chains devices |
| [`bitwig-docked-plugins`](https://github.com/dreddi/bitwig-docked-plugins) | **none found** | 2.9 MB | ❌ read only (policy §3) | Docking plug-in windows in Bitwig (ADR-0076) |
| [`juce-audio-filters`](https://github.com/w-frank/juce-audio-filters) | **none found** | 0.3 MB | ❌ read only (policy §3) | FIR, IIR and state-variable filters in JUCE |
| [`LowpassHighpassFilter`](https://github.com/SerZeliuk/LowpassHighpassFilter) | **none found** | 0.1 MB | ❌ read only (policy §3); the filter is JUCE's own `StateVariableTPTFilter`, which we have | A DJ-style low-pass/high-pass |
| [`RTNeural`](https://github.com/jatinchowdhury18/RTNeural) | BSD-3-Clause | 16 MB | ✅ with attribution | Real-time neural inference (ADR-0186) |
| [`NeuralAmpModelerCore`](https://github.com/sdatkinson/NeuralAmpModelerCore) | MIT | 5 MB | ✅ with attribution | The NAM engine (ADR-0186) |
| [`AIDA-X`](https://github.com/AidaDSP/AIDA-X) | GPL-3.0 | 2 MB | ✅ with attribution | A neural amp player (ADR-0186) |
| [`Proteus`](https://github.com/GuitarML/Proteus) | GPL-3.0 | 13 MB | ✅ with attribution | Neural pedal and amp capture (ADR-0186) |
| [`AmpForge`](https://github.com/Loursy/AmpForge) | GPL-3.0 | 1.2 MB | ✅ with attribution | A pedalboard, amp and cabinet suite that loads NAM profiles |
| [`soundshed-guitar`](https://github.com/webprofusion/soundshed-guitar) | **AGPL-3.0** | 190 MB | ✅ with attribution — the project that copies it becomes AGPLv3 | A guitar suite around NAM with a signal graph |
| [`ToobAmp`](https://github.com/rerdavies/ToobAmp) | MIT (with bundled BSD-3 and MPL-2.0 parts) | 51 MB | ✅ with attribution; check each bundled part's header | Neural amps and classic pedal models |

### The Pioneer references of 2026-09-27 (ADR-0189)

Gemini's five proposals for ADiJ's rekordbox and CDJ work, and the spec they all cite. Cloned shallow into `reference/`, each licence read from the repository's own files. Rekordbox's desktop database key is a legal question, not a licence one, and it waits for the director (ADR-0189).

| Repo | Licence | Size | Copy? | Read it for |
|---|---|---|---|---|
| [`vynull`](https://github.com/vynulldev/vynull) | GPL-3.0 | 3.6 MB | ✅ with attribution | A virtual CDJ on Pro DJ Link (UDP 50000–50002); a rekordbox USB writer (PDB, ANLZ, settings); imports from rekordbox XML, an encrypted `master.db` (the user supplies the key) and Traktor. Go, Linux; first published 2026 |
| [`rex`](https://github.com/kimtore/rex) | **none found** | 0.7 MB | ❌ read only (policy §3) | A PDB writer for a Mixxx library; no waveforms, beat grids or hot cues; not for gigs, by its README |
| [`rekordcrate`](https://github.com/Holzhaus/rekordcrate) | MPL-2.0 | 6 MB | ✅ file-level: copied files stay MPL | Reads **and writes** PDB, ANLZ and settings files (`binrw`, round-trip tests). Rust |
| [`go-rekordbox`](https://github.com/dvcrn/go-rekordbox) | MIT | 4.4 MB | ✅ with attribution, **but not its key** | Rekordbox 6/7 desktop `master.db` in Go. It hard-codes Rekordbox's SQLCipher key; its examples use macOS paths only |
| [`pyrekordbox`](https://github.com/dylanljones/pyrekordbox) | MIT | 8 MB | ✅ with attribution, **but not its key recovery** | Reads `master.db`, XML, ANLZ and MySettings. It recovers the key from Rekordbox's `options.json` with a constant in `utils.py` |
| [`crate-digger`](https://github.com/Deep-Symmetry/crate-digger) | EPL-2.0, with MPL-2.0 or LGPL-3.0 as secondary licences; the `.ksy` headers say `EPL-2.0 OR MPL-2.0 OR LGPL-3.0-only` | 1.4 MB | ✅ under MPL-2.0 (ADR-0189 d2) | The Kaitai specs of the PDB and ANLZ formats, the source every tool above cites |

**Decided by `OPEN_SOURCE_POLICY.md` (ADR-0094) and closed by ADR-0203 d25.** ADI is
AGPLv3 in full, so everything above may be copied, keeping the original headers and
adding its row here; where a copy lands (the core, a sibling plug-in) is a matter of
structure, not of licence (ADR-0187 d3 as read by ADR-0203).

### The Zrythm rule, as of ADR-0138

Zrythm is **AGPLv3**. Until 2026-09-24 that made it design-only; Adi lifted the
AGPL ban (ADR-0138, `OPEN_SOURCE_POLICY.md` §4), and since 2026-10-12 ADI is AGPLv3
in full (ADR-0203 d25), so its code may be copied anywhere in ADI with attribution.
Its trademark clause (AGPL §7) still applies: never its name.

### Licence corrections worth recording

Two of the repos came to us mislabelled, and both mistakes mattered:

- **Helio.** The suggested `Ahornberg/helio-workstation` is a fork last pushed
  **2022-01-08**, nearly five years stale. The canonical repo is
  `helio-fm/helio-sequencer` (renamed), last pushed 2026-09-15. We cloned the
  canonical one.
- **Zrythm.** Described to us as "built in C (using GTK4)" and implicitly GPL.
  It is **C++**, and it is **AGPLv3**. The language detail is cosmetic; the
  licence detail is not, and it is the single most important constraint on this
  whole list.

Neither was obvious from the repo page — GitHub reports `NOASSERTION` for
Zrythm, Tracktion and Ardour alike, and the actual terms differ sharply between
those three. Check `COPYING`/`LICENSE` in the tree, not the sidebar.

---

## MAGDA is prior art, and we should be honest about it

[MAGDA](https://magda.land/) is an open-source DAW built on C++20, JUCE and
Tracktion Engine, GPL-3.0, actively developed. It already ships:

- Arrangement, **Session and Mix views** with clip launching
- Nestable racks with per-chain volume/pan/mute/solo, 16 macros and 16 bezier
  LFOs per device
- Piano roll with pitchbend and CC lanes
- **An in-app AI agent** that turns natural language into a DSL and executes it

That is a large overlap with the design in this repository, and pretending
otherwise would be silly. Two things follow.

**What we should take.** Their `magda::remote::OperationRegistry` is a
transport-neutral, JSON-Schema-validated operation registry, with every operation
declaring one of five scopes (`read`, `edit`, `transport`, `session`,
`hardware-midi`), an unknown client defaulting to `read` alone, and the registry
*refusing to start* if a write operation has no scope entry. WebSocket/JSON-RPC
and MCP are both projections of that one registry and neither defines operations
of its own.

This is the idea in [`AI-AGENT.md`](AI-AGENT.md) §3 — one op vocabulary, many
consumers — already built and in production. Their scope model is more granular
and better than the three capability tiers in §2, and the "registry refuses to
start with an unscoped write" check is the kind of thing you only think of after
being burned. **Step 3 should start by reading this.**

**Where we still differ, and why the project is still worth doing.** MAGDA
inherits Tracktion Engine's persistence: projects are JUCE `ValueTree`s
serialized to XML, and undo is JUCE's in-memory `UndoManager`. SQLite appears in
their tree only for the plugin-metadata cache and media database — *not* for the
project file. So every argument in [`format/RATIONALE.md`](format/RATIONALE.md)
still stands: incremental saves, atomic commits, forward compatibility by
default, and — the one that is load-bearing for the agent — **an undo history
that persists across restarts and branches**. A `ValueTree` undo stack dies with
the process.

That is a real differentiator, and it is precisely the one we chose to build the
project around. It is also, notably, the thing that is hardest to retrofit into
MAGDA later.

**The strategic question this raises** — contribute to MAGDA, fork it, build on
Tracktion Engine independently, or stay fully independent — is not answered here.
It is a genuine fork in the road and belongs in an ADR. It is currently
unrecorded and open.

Note also that MAGDA requires a **CLA** from contributors, which bears directly
on the open question at the end of ADR-0015.


NI Stems transport reference (read only, no code or fixture vendored):
[Mixxx](https://github.com/mixxxdj/mixxx), GPL-2.0-or-later, observed at
`bc49961fd3e5a46cd46588090c652a0d7ec44e18`: SoundSourceStem,
StemInfoImporter and the stem01 synthetic sine MP4/JSON establish the
master-plus-four layout and `moov/udta/stem` manifest. ADI's bounded MP4
reader/writer and codec adapters are original implementations; see
[ENGINE-NI-STEMS.md](ENGINE-NI-STEMS.md) for the independent interoperability
check. Automated fixtures are generated by ADI's tests.
