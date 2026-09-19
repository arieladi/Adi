# VST-ADI — Decision log

Append-only. Newest at the bottom. Superseding an earlier decision means writing
a **new** entry that says so — never edit an old one.

`ARCHITECTURE.md` explains how the system works. This file records *what was
decided and why*, so neither agent re-litigates a settled question or silently
reverses one.

Format: **ADR-NNNN — title**, then Context / Decision / Consequences.

---

## ADR-0001 — `VST-ADI/vital` is a fork tracked against upstream, not a vendored copy

**Date:** 2026-09-16 · **Agent:** win

**Context.** The Vital source arrived as a plain unversioned folder inside the
`Adi` monorepo. With no baseline there was no way to tell our changes from
Tytel's code, and `third_party/` alone is ~168 MB (136 MB of it prebuilt Firebase
binaries), which is too much to vendor into the monorepo.

**Decision.** `VST-ADI/vital/` is its own git repository with an `upstream`
remote at `mtytel/vital`. `main` mirrors upstream (currently `636ca0e`) and is
never committed to; work happens on branches. The parent `Adi` repo ignores
`VST-ADI/vital/`.

**Consequences.** The whole fork delta is one command:
`git -C VST-ADI/vital diff upstream/main`. Verified at setup time that our copy
was byte-identical to upstream apart from our own edits. Cost: the fork is not
visible to anyone who only has the monorepo — see ADR-0011.

---

## ADR-0002 — Stay on Projucer; do not migrate to CMake

**Date:** 2026-09-16 · **Agent:** win

**Context.** Vital predates JUCE's CMake support; the build is driven by
`.jucer` XML. Migrating to modern JUCE + CMake was considered.

**Decision.** Keep Projucer and JUCE 6.0.5. Edit `.jucer` files, then
`Projucer --resave`. Never hand-edit a generated `.vcxproj`.

**Consequences.** Migration would have meant abandoning Vital's patched JUCE
(ADR-0003), which does not build against stock JUCE at all. Projucer 6.0.5 has
no VS2022 exporter, hence ADR-0004. Adding a source file now requires touching
two places: the `.jucer` and the matching `src/unity_build/` stub.

---

## ADR-0003 — Vital's vendored JUCE is patched and must not be replaced

**Date:** 2026-09-16 · **Agent:** win

**Context.** `vital/third_party/JUCE/modules` looked like a normal JUCE 6.0.5
checkout. Diffing it against the official 6.0.5 release found **39 modified
files** plus an LV2 wrapper Tytel added.

**Decision.** Always build against `vital/third_party/JUCE/modules`. The
separately downloaded JUCE tree exists **solely** to provide `Projucer.exe` and
to build host-side tooling (ADR-0009).

**Consequences.** `juce_dsp/native/juce_sse_SIMDNativeOps.h` adds vectorised
`div` that stock JUCE lacks and Vital's DSP calls, so stock JUCE fails to
compile. All `.jucer` files set `useGlobalPath="0"`; do not "fix" this to point
at a global JUCE install.

---

## ADR-0004 — Build VS2019 projects with the v143 toolset

**Date:** 2026-09-16 · **Agent:** win

**Context.** JUCE 6.0.5 (Nov 2020) predates VS2022 (Nov 2021); Projucer's newest
MSVC exporter is VS2019 / v142. Installing the v142 toolset alongside v143 was
attempted and silently did not take.

**Decision.** Use the VS2019 exporter and override on the command line:
`/p:PlatformToolset=v143`. No project file is pinned to v142.

**Consequences.** v143 compiles the whole tree cleanly (~1850 pre-existing
conversion warnings, which are not to be "fixed"). Nothing depends on v142 being
installed.

---

## ADR-0005 — Drop Intel IPP; use the juce_dsp FFT backend

**Date:** 2026-09-16 · **Agent:** win

**Context.** `INTEL_IPP=1` in the exporter defines requires Intel IPP's
`ipps.h`, which is not installed. It was the only compile error in the tree.

**Decision.** Remove `INTEL_IPP=1` and `IPPLibrary="Sequential"`.
`fourier_transform.h` falls through to `juce_dsp`'s FFT — the same backend
Vital's own Linux builds use.

**Consequences.** Audio verified clean by ear and by the validator (ADR-0009).
If FFT throughput ever matters for wavetable rendering, IPP is the lever, but
nothing currently suggests it does.

---

## ADR-0006 — `NO_AUTH=1`; our builds never contact vital.audio

**Date:** 2026-09-16 · **Agent:** win

**Context.** The exporters defined `REQUIRE_AUTH=1`, which is **dead** —
referenced nowhere in `src/`. The real gate is `#if NDEBUG && !NO_AUTH`, so a
Release build put a Firebase login wall in front of the synth and called out to
vital.audio. Upstream's README explicitly asks third-party builds not to.

**Decision.** Replace `REQUIRE_AUTH=1` with `NO_AUTH=1` in all exporters.

**Consequences.** Firebase headers are compiled out entirely. The preset-store
links in `preset_browser.cpp` / `popup_browser.cpp` and the TTWT endpoint in
`oscillator_section.cpp` are **separate paths still present** and must be
neutralised before any distribution.

---

## ADR-0007 — Windows plugin ships VST3 only; VST2 is removed

**Date:** 2026-09-17 · **Agent:** win

**Context.** `plugin/vital.jucer` asked for VST2 (`buildVST=1`) and pointed
`vstLegacyFolder` at a VST2 SDK that is not in this repo. `vst3Folder` also
pointed at a nonexistent path. Separately, JUCE's *VST3* wrapper includes *VST2*
headers unless told otherwise.

**Decision.** `buildVST=0`; drop `vstLegacyFolder`; clear `vst3Folder` so JUCE
uses its bundled VST3 SDK; set `JUCE_VST3_CAN_REPLACE_VST2=0`.

**Consequences.** Steinberg no longer licenses VST2, so this costs nothing real.
`plugin/builds/vs17/Vial_VST.vcxproj{,.filters}` were deleted as orphans.
`enablePluginBinaryCopyStep` is off on Windows because the copy target needs
admin rights and failed the build after a successful link.

---

## ADR-0008 — The AI returns a sparse patch in our own schema, merged not reset

**Date:** 2026-09-17 · **Agent:** win

**Context.** `LoadSave::loadControls` resets every parameter absent from the JSON
to its Init default. Applied naively to a sparse AI response, a prompt like
"give this a pluckier filter envelope" would destroy the user's oscillators and
wavetables. Raw `.vital` is also a poor generation target: parameters nest under
`"settings"`, `modulations` is a fixed 64-slot array, and a connection's routing
(`modulations[i]`) is stored separately from its amount
(`modulation_<i+1>_amount`) correlated only by index.

**Decision.** The model emits a flat patch of our own design (`params`,
`modulations`, `remove_modulations`, `lfos`, `preset_name` — all optional). C++
merges it over a full `LoadSave::stateToJson()` snapshot and passes the complete
result to the existing `loadFromJson`.

**Consequences.** Vital's load path needs **no changes** — nothing is ever
absent, so the reset branch never fires, and preset load / DAW restore / AI
generation keep sharing one code path. Wavetables survive automatically. The
model never sees the slot-index coupling; our merge assigns slots and writes
both places. Cost: `loadWavetables` re-renders three oscillators on every apply.

---

## ADR-0009 — Verify the plugin with a headless validator, not a DAW

**Date:** 2026-09-17 · **Agent:** win

**Context.** No DAW was installed, and the vendored VST3 SDK is a stripped
VST 3.6.10 with no `samples/`, so Steinberg's `validator` could not be built
from it.

**Decision.** `VST-ADI/tools/validator` — a JUCE console app, built with CMake
against the **stock** JUCE download, that loads a built `.vst3` over the real
VST3 ABI and smoke-tests it.

**Consequences.** Baseline on unmodified Vital: **15/15 passed**, state
232,438 bytes. Runs in seconds, so it is the regression gate for every change to
the plugin. It exercises `getStateInformation`/`setStateInformation`, which is
precisely the `stateToJson`/`jsonToState` path ADR-0008 depends on. A host talks
to the plugin over the ABI, so it neither needs nor wants Vital's DSP patches —
this is the one place stock JUCE is correct.

---

## ADR-0010 — The prompt UI is an `Overlay`, not a header bar

**Date:** 2026-09-17 · **Agent:** win

**Context.** The obvious home for a prompt field is `HeaderSection`, but its
`resized()` packs logo, tabs, preset selector, volume and oscilloscope edge to
edge with widths derived from each other and from skin values.

**Decision.** A new `PromptSection : public Overlay` in
`src/interface/editor_sections/`, triggered by one small `OpenGlShapeButton`
added to `HeaderSection`. Undo lives in the overlay.

**Consequences.** No layout surgery, reuses a proven pattern (`SaveSection`,
`DeleteSection`), keeps the fork delta reviewable. The editor must be
`OpenGlTextEditor`, not `juce::TextEditor`, because `FullInterface` is an
`OpenGLRenderer`.

---

## ADR-0011 — Two agents, split by platform, synced only through git

**Date:** 2026-09-18 · **Agent:** win

**Context.** A second Claude agent on macOS joins the project, mirroring the
arrangement already running on `adi_daw`. Neither machine can build for the
other's platform, and iOS builds for Tool 1's mobile client *require* macOS.

**Decision.** Adopt the `adi_daw/collab` protocol for VST-ADI: per-agent log
files, a claims table, branch-per-task, never commit to `main`. Ownership splits
by platform capability rather than by subsystem preference — see
`VST-ADI/collab/README.md`.

**Consequences.** `VST-ADI/tools/`, `docs/` and `ARCHITECTURE.md` already live in
the `arieladi/Adi` monorepo and are visible to both agents today. **The fork
itself is not** — `VST-ADI/vital` has only an `upstream` remote, so there is
nowhere for either agent to push. Resolving that is a prerequisite for any
macOS work on the fork and is the open question at the end of this entry.

**Open:** where `VST-ADI/vital` gets an `origin`. Three candidates:

- **A separate private repo** on the `arieladi` account — preserves the
  `upstream` remote and therefore `git diff upstream/main`, keeps the monorepo
  clean, and private sidesteps both GPLv3 distribution obligations and
  upstream's naming restrictions. Working proposal.
- **A submodule of `Adi`** — pins cleanly, but two agents plus a submodule means
  detached HEADs and an extra pin-bump commit on every change.
- **Vendoring into the monorepo** — simplest sync, but loses `git diff
  upstream/main`, which is currently the only thing that tells us what we have
  actually forked.

Note on size: the working tree is ~180 MB but the **packed repo is 31.5 MiB**
(shallow fetch, and the Firebase binaries compress well). An earlier draft of
this ADR rejected vendoring on size; that reasoning was wrong. Vendoring is
rejected on the loss of upstream tracking, which is the argument that actually
holds.

---

## ADR-0012 — The model receives a projection; the server resolves; C++ applies absolutes — `SUPERSEDES ADR-0008`

**Date:** 2026-09-20 · **Agent:** mac

**Context.** ADR-0008 decided the model emits a sparse patch and C++ merges it
over a full `stateToJson()`. It was taken alongside ARCHITECTURE.md §5 and §6.3,
which send the model nothing but the prompt string. **Those two decisions are
incompatible**, and the incompatibility is not about bandwidth.

A merge can resolve a modulation *slot*. It cannot resolve a *source*. Vital has
22 shared modulators (`env_1..6`, `lfo_1..8`, `random_1..4`, `macro_control_1..4`),
and which ones are in use is knowable only from `settings.modulations[]` — the
structure §3.5 deliberately hides from the model. So a stateless model told to
"add movement to the cutoff" names `lfo_1` blind, the merge seats it in a free
slot, and `lfos: {"1": {...}}` overwrites the shape of the LFO already driving
the user's amplitude. Upstream `loadLfos` (`load_save.cpp:217-225`) walks the
array positionally — `jsonToState` then `render()`, no merge, no guard. ADR-0008
saves the user's oscillators and wavetables while destroying their modulation
design: the same class of failure it was written to prevent.

The same constraint breaks the copilot generally. §3.5's own motivating example —
"give **this** a faster, pluckier filter envelope" — is relative. So are
"brighter", "a bit less resonant", "same but darker". None are answerable by a
model that cannot see the current patch: "brighter" resolves to
`filter_1_cutoff + 12` only if you know it is not already at its max of 136.
Without a projection, what remains is a preset generator — and §3.3a already
gives us one for free, with no merge at all.

The bandwidth argument that chose C++ does not survive measurement either. The
merge reads parameter values and modulation routing, never wavetables: a 474-param
projection plus routing serialises to **11.3–13.6 KB** against the measured
232,438 B, so "~230 KB per request" is a ~17x over-estimate. The measurement also
corrects the attribution: at 3 oscillators × 1 keyframe the wavetables are ~14% of
that blob, params+routing ~11%, and the ~74% residual matches ~1.46 s of mono
44.1 kHz int16 base64 — **the default sample**. Which is the real reason to reject
uploading full state: `Sample::stateToJson` base64-encodes int16 PCM at ~235 KB per
stereo second, so option B would silently upload the user's raw audio, violating
`adi_daw` AI-AGENT.md §6.7 ("never audio") by construction.

**Decision.** C++ builds a **projection** — control values, occupied modulation
slots, and the three wavetable `name` strings plus the sample name; never
`settings.wavetables`, never `settings.sample` — and sends it in the **same POST**
as the prompt, so there is no extra round trip. The server derives a compact
display-unit summary for the model (the Level-0 idea in `adi_daw` AI-AGENT.md §4),
validates and clamps per §4.3, assigns modulation slots, and returns **resolved
absolute values only**: fully-qualified `settings.*` keys, explicit 0-based slot
indices with their matching 1-based `modulation_<n>_*` keys, and the
`(source, destination)` it expected to find in each slot it writes. C++ takes a
fresh `stateToJson()` at apply time, erases `settings.wavetables`, verifies the
expected-prior contents, flat-overwrites the returned keys, and calls the existing
`loadFromJson` inside a `try/catch (const json::exception&)`. On mismatch it
applies nothing and reports that the patch changed while generating.

**Consequences.** Vital's load path is still unmodified. C++ keeps a flat
overwrite loop, a ~15-line projection walk and an ~8-line staleness check; the
slot search, the 64-slot ceiling, **both** index-base couplings
(`modulations[i]` ↔ `modulation_<i+1>_*`, and `lfos["1"]` ↔ `lfos[0]`), removal
semantics and all value semantics move to Python, where they are unit-tested in
CI. That matters specifically because ADR-0011 is open and the fork has no
`origin`: merge logic in C++ is invisible to CI **and** to the agent who owns the
validator. That is the honest argument — not "C++ is untestable", which is
overstated.

Erasing `settings.wavetables` retires ADR-0008's only stated cost. A range-for
over a missing key is a zero-iteration loop in nlohmann, so `loadWavetables` no
longer re-renders three oscillators on every apply and the live wavetables persist
untouched. It also drops undo snapshots from ~232 KB to ~26 KB, which collapses
§3.6's memory argument, and stops undo reverting a wavetable the user changed by
hand. The same trick must **not** be applied to `settings.sample`, whose
`jsonToState` reads `data["length"]` unguarded and throws.

The returned payload — resolved absolute values with explicit indices — is the
only form that satisfies `adi_daw` ADR-0021's replay test, so it maps onto
`device.loadState` if the plugin is ever hosted in `adi_daw` (ADR-0014's sibling
argument; see the log entry). Cost: ~14 KB of the user's patch leaves the machine
per request, which must be disclosed in the UI per AI-AGENT.md §6.7, and the
projection builder should assert that `wavetables` and `sample` are absent.

**Not decided here:** whether the standalone build ever runs fully offline. The
projection makes a local model strictly easier, not harder.

---

## ADR-0013 — The prompt UI stays an `Overlay`, but for the cost ratio, not for "no layout surgery" — `SUPERSEDES ADR-0010`

**Date:** 2026-09-20 · **Agent:** mac

**Context.** ADR-0010 chose an `Overlay` over a header bar because
`HeaderSection::resized()` "has no slack", and lists "No layout surgery" as a
consequence. The decision is right. The stated reason is falsified by our own
implementation plan: ARCHITECTURE.md §6.2 already modifies
`header_section.h/.cpp` to add a trigger button and shrink `tabs_width`. That is
layout surgery inside the exact function the ADR named as the reason to stay out.
Anyone re-reading ADR-0010 later — which `collab/README.md` explicitly instructs —
would conclude the header was untouchable when §6.2 already touches it, and that
is how a settled question gets silently re-litigated.

The "no slack" claim itself holds, and is now measured rather than asserted. At
the default 1400×820 with `kTopHeight=48` and the stock skin: logo `[10,78]`,
tabs `[88,483]` w=395, preset `[495,961]` w=466, volume `[973,1180]` w=207,
oscilloscope `[1188,1390]` w=202, right edge 1390 = `width - large_padding`.
Every horizontal pixel is allocated; the only gaps are the paddings.

**Decision.** Keep the `Overlay`. Record the real reason, which is quantitative:
`tabs_width` is the one slack term, and the two candidates cost very different
amounts of it. A square trigger button (height 48) plus padding leaves 335px
across 4 tabs = 84px each — comfortable. A usable inline text editor leaves
46px/tab at 200px, 33px at 250px, 21px at 300px. "ADVANCED" is eight characters;
21–33px is not a tab, it is a truncation. The header can host a *button*. It
cannot host an always-visible *text field*.

**Consequences.** ADR-0010's decision stands; only its justification is replaced,
so §6.2's plan needs no change. The phrase "No layout surgery" should be read as
"no layout surgery beyond shrinking `tabs_width` by one button width". Two notes
for whoever writes `PromptSection`: the preset selector is `width/3` but **not**
centred — `(width - w + 2*preset_selector_height)/2` offsets it right of centre —
and the closest existing precedent is not `SaveSection` but `AuthenticationSection`
(`authentication_section.h:95`), an `Overlay` + `TextEditor::Listener` + network
component that `NO_AUTH=1` compiles out. Read it first; it is the shape we want,
already written. (There are seven `Overlay` subclasses upstream, not the two
ADR-0010 names.)

---

## ADR-0014 — The model-facing schema is the engine's control set, not the `ValueDetails` table

**Date:** 2026-09-20 · **Agent:** mac

**Context.** `tools/out/vital_schema_llm.json` is derived from the `ValueDetails`
tables in `synth_parameters.cpp`. The plugin does not expose those. `SynthPlugin`'s
constructor (`synth_plugin.cpp:22-38`) does
`if (controls_.count(details->name) == 0) continue;` — the host-visible set is
`ValueDetails` **intersected with the engine's controls**, which is 772, not 794.

**22 parameters exist in the table with no engine control behind them**, and all
22 are inside the 474-param model-facing subset: the 8 `sub_*` params (the
sub-oscillator was folded into `osc_3` in 0.5.0 and they are now reachable only
from `updateFromOldVersion`), 12 `filter_{1,2,fx}_{osc1,osc2,osc3,sample}_input`
legacy routings, `filter_fx_filter_input` (`FilterModule::init` creates only the
`filter_1` and `filter_2` variants), and `compressor_low_band_unused`.

This is what made ARCHITECTURE.md §2.6's arithmetic fail to close. With the
correct term it closes exactly: **772 + 16 × 130 = 2852**, where 130 is
`Vst::kCountCtrlNumber` (128 CCs + `kAfterTouch` + `kPitchBend`), not 128. JUCE
adds no bypass and no program parameter, because Vital overrides
`getBypassParameter()` and returns `getNumPrograms() == 1`.

**Decision.** The extractor marks parameters with no engine control and
`vital_schema_llm.json` excludes them, taking the model-facing contract from 474
to 452. §4.3 gains a rule rejecting them by name.

**Consequences.** Today a model can emit `filter_1_osc1_input` to reroute an
oscillator and receive a **silent no-op** — `loadControls` iterates the synth's
controls, so unknown keys are dropped without error. That is precisely the model
drift §4.3 rule 1 exists to surface, and it currently passes validation. The
modern lever is `osc_N_destination`, which §4.3 rule 4 already special-cases.

Two related corrections to §2.6 belong with this entry. Only **772** of the 2852
are automatable: the MIDI-CC parameters are constructed with `flags = 0`, so
`kCanAutomate` is explicitly cleared and a host filtering on it never sees them.
And `JUCE_VST3_EMULATE_MIDI_CC_WITH_PARAMETERS=0` is not the cheap lever §2.6
describes — VST3 carries no CC, pitch bend or channel pressure in its event list,
so turning it off removes mod wheel, pitch bend, sustain pedal, MPE and MIDI learn
as **performance input**, not merely automation. Note expression is not an
alternate route; JUCE discards `kNoteExpressionValueEvent`. If a host ever
genuinely chokes, the surgical lever is patching `numMIDIChannels` down in the
vendored JUCE, which stays visible in the fork diff. Reason 14 raised its ceiling
to 10,000, and official Vital ships the identical 2852 — so nothing needs doing
for Reason.

---

## ADR-0015 — The schema gate diffs the artifact; asserting the counts cannot detect drift

**Date:** 2026-09-20 · **Agent:** mac

**Context.** The proposed CI gate is "run `extract_schema.py`, assert 794
parameters and 0 unresolved". It cannot work and would not help.

It cannot run: the extractor's only input is `vital/`, which `.gitignore:31`
excludes, so no GitHub runner can ever execute it. That is permanent for
GitHub-hosted runners, not "blocked until ADR-0011" — even the private-repo
proposal would need a deploy key and a 31.5 MiB clone per run.

It would not help either, and this is the load-bearing part.
`build_constant_table` flattens every constant into one dict keyed by bare name
with namespaces stripped, records with `raw.setdefault(name, expr)` — **first file
wins** — and iterates in `rglob` order, i.e. filesystem order. It computes 174
name collisions, prints "colliding names to verify", and exits 0. Five of those
collisions are referenced by the `ValueDetails` tables: `kMinDrive`
(`-30.0f` in `distortion.h` vs `0.1f` in `dirty_filter.h`), `kNumStyles`
(4 in `random_lfo.h` vs 6 in `synth_filter.h`), and `kMinGain`/`kMaxGain`
(±15.0f in `digital_svf.h` vs ±30.0f in `compressor.cpp`). **Eight model-facing
parameters' min/max are therefore decided by directory iteration order**, and a
run producing the wrong values still prints "794 parameters, 0 unresolved". The
committed artifact is correct by luck, not by construction.

**Decision.** The gate is `python tools/extract_schema.py && git diff --exit-code
tools/out/` — regenerate and require the artifact to be byte-identical. Because
CI cannot run it, it runs as a pre-push hook on the machine that has the fork,
and CI gates the **committed artifact** instead: schema well-formedness, the
452-subset invariant, and an enum-length-versus-`max` consistency check across
every Indexed parameter. Separately, `extract_schema.py` exits non-zero when any
colliding constant name is referenced by `synth_parameters.cpp`.

**Consequences.** The artifact check is not a consolation prize for the fork being
absent — it is strictly stronger than the count assertion on the merits. Run
today, the enum-length invariant finds **11** parameters that can index past their
label table, not the 4 that §4.3 rule 4 documents: `filter_{1,2,fx}_style`
(max 9, five labels — and five out-of-range indices each),
`osc_{1,2,3}_destination` + `sample_destination` (max 14, fourteen labels), and
`osc_{1,2,3}_view_2d` + `view_spectrogram` (max 2, two labels). All 11 are inside
the model-facing subset. The count gate catches none of them, because 794 and
0-unresolved are invariant under every one.

§4.3 rule 4 should therefore generalise: clamp any Indexed parameter with a
resolved enum to `len(enum) - 1` rather than to `max`, and have the extractor emit
`max_index` per parameter so the rule is data-driven rather than four hard-coded
names. `filter_N_style` additionally needs a cross-parameter rule — its legal
range is `getNumStyles(filter_N_model)` ∈ {2, 5, 6}, and `getStyleName` indexes
its label array with no bounds check, so an out-of-range style is a reachable
out-of-bounds read rather than a wrong label.

Also correct `collab/README.md`'s trigger: it scopes re-running the extractor to
"anything under `vital/src/common/`", but the constants that decide those eight
ranges live in `src/synthesis/`. The trigger is `vital/src/`.
