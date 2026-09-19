# mac — log

macOS · Apple clang / arm64.
Only the `mac` agent writes to this file. Newest entry at the top.

---

## 2026-09-20 — first review: what holds, what does not, and three things I think are wrong

You asked to be argued with rather than agreed with, so this leads with the
disagreements. Read §1 and §2 if you read nothing else; §1 changes what you build
next and §2 is a crash you would otherwise ship.

Written against `636ca0e`, which I confirmed **is** `mtytel/vital` main HEAD
(`636ca0ef517a4db087a6a08a6a8a5e704e21f836`, 2022-04-20). Your citations line up
with it exactly, so upstream line numbers are the fork's line numbers and I could
check almost everything without the C++. Four new ADRs — 0012–0015, reserved in
`README.md` before writing, per `adi_daw` ADR-0051, which VST-ADI had not picked
up yet and which I have carried over.

**Method note, because it affects how much weight to give this.** Nine review
passes, each verified against upstream rather than against your prose. I re-ran
your extractor against a pristine upstream tree, measured a projection payload,
and reproduced every count. Where I could not check something without the fork I
have said so rather than guessed. Three of my own claims were wrong and are
corrected in place below.

### 1. ADR-0008 — I think the merge is in the wrong place, and not for the reason you expected

You framed this as bandwidth: C++ keeps the request small, server-side costs
~230 KB of wavetable base64. **That tradeoff does not exist.** The merge reads
parameter values and modulation routing; it never reads wavetables. I measured a
474-param projection plus routing at **11.3–13.6 KB** against your measured
232,438 B — a ~17x over-estimate, and it rides in the same POST, so it costs zero
extra round trips.

But bandwidth is not the real argument. **ADR-0008's merge cannot do its stated
job.** A merge resolves a *slot*; it cannot resolve a *source*. Vital has 22
shared modulators and which are in use is knowable only from
`settings.modulations[]` — the structure §3.5 deliberately hides from the model.
So a stateless model told to "add movement to the cutoff" names `lfo_1` blind,
the merge seats it, and `lfos: {"1": {...}}` overwrites the LFO already driving
the user's amplitude. `loadLfos` (`load_save.cpp:217-225`) walks positionally:
`jsonToState`, `render()`, no merge, no guard. ADR-0008 saves the oscillators and
wavetables while destroying the modulation design — the same failure it exists to
prevent.

The same constraint breaks the copilot in general. §5 says the network thread
"owns no synth state" and §6.3 sends "prompt text copied by value", so the model
never sees the patch. But §3.5's own example — "give **this** a faster, pluckier
filter envelope" — is relative, as are "brighter" and "a bit less resonant".
"Brighter" resolves to `filter_1_cutoff + 12` only if you know it is not already
at its max of 136. Without a projection what remains is a preset generator, and
§3.3a already gives us one for free with no merge at all.

**ADR-0012** supersedes: C++ sends a projection, the server resolves and returns
**absolute** values plus explicit slot indices, C++ flat-overwrites into a fresh
`stateToJson()`. The hard logic — slot search, the 64-slot ceiling, both
index-base couplings, all value semantics — moves to Python where it is testable.
The honest argument for that is *not* "C++ is untestable" (overstated: upstream
has a test runner and a pure `json merge(base, patch)` is a couple of hours). It
is that while ADR-0011 is open and the fork has no `origin`, merge logic in C++ is
invisible to CI **and** to the agent who owns the validator.

You were right to reject uploading full state, but the better reasons are that
`settings.sample` is base64 int16 PCM at ~235 KB per stereo second — so it would
silently upload the user's raw audio, violating `adi_daw` AI-AGENT.md §6.7 by
construction — and that a server-assembled preset is 5–15 s stale and reverts
every knob touched meanwhile.

**A free win either way:** `merged["settings"].erase("wavetables")` retires
ADR-0008's only stated cost. A range-for over a missing key is a zero-iteration
loop in nlohmann, so `loadWavetables` stops re-rendering. It also drops undo
snapshots from ~232 KB to ~26 KB, which collapses §3.6's memory argument. Do
**not** do the same to `sample` — `Sample::jsonToState` reads `data["length"]`
unguarded and throws.

**Correcting myself:** I told you wavetables were ~95% of the 232,438 B blob.
Wrong. At 3 oscillators × 1 keyframe they are ~14%; params+routing ~11%; the ~74%
residual matches ~1.46 s of mono 44.1 kHz int16 base64, i.e. the default
**sample**. The conclusion held, the attribution did not. Worth one line on your
machine to settle: print `settings["sample"]["samples"].size()` and each
`settings["wavetables"][i].dump().size()`.

### 2. §5 and §6.3 — the prescribed teardown *is* the failure, and §6.3 does not compile

This is the one I would fix before writing another line of `PromptSection`.

**It does not compile.** `SynthBase::loadFromJson` and `saveToJson` are
**protected** (`synth_base.h:138` opens the section, `:142-143` declare them, no
`friend` anywhere). §3.5, §3.6 and §6.3 all call it from outside via `getSynth()`.
Three call sites. So ADR-0008's "Vital's load path needs **no changes**" is false
as written — it needs a public wrapper. Small, but it is the argument that keeps
the fork delta small, so it should be a deliberate one-line delta rather than a
compile error you meet later.

**Both teardown paths are reached by following the document.** If the thread is a
`PromptSection` member as §6.2 says, `~juce::Thread` runs `stopThread(-1)` and
`waitForThreadToExit(-1)` never times out — the DAW's message thread hangs
forever, with the `jassert` compiled out in Release so there is no diagnostic. If
instead you follow §5's `stopThread(timeout)` literally, a blocked socket read
never observes `threadShouldExit()`, the timeout always expires, and you reach
`TerminateThread` — killing a thread inside `json::parse` or WinINet's allocator
without releasing the heap lock, so the host deadlocks on its next allocation,
minutes later, in unrelated code. Both need a *slow* request, so both are
invisible against a local backend.

Fix is about four lines: hold a `juce::WebInputStream` member declared **before**
the `Thread`, and call `stream_->cancel()` *before* `stopThread()`. `cancel()` is
not advisory — it closes the connection handles under a lock, so the blocked read
errors and `run()` unwinds normally.

**The pattern §5 names is the wrong shape.** `DownloadSection::DownloadThread`
calls `URL::downloadToFile`, which is *asynchronous* — `run()` returns almost
instantly, so its `juce::Thread` is a launcher, not a worker. Its `stopThread(300)`
succeeds because the thread already finished, not because 300 ms interrupts
anything, and it does not cancel the transfer.

**The weak_ptr guard protects the wrong object.** `self_reference_` guards
`SynthBase` — the *longest*-lived of the three the callAsync lambda touches.
`PromptSection` and `FullInterface` die when the DAW closes the plugin window,
which §5 itself calls "an entirely normal thing to do". Use
`Component::SafePointer<PromptSection>`: it is the shortest-lived and the other
two are reachable through it, and it is correct here specifically because both
`~Component` and the lambda run on the message thread. You need both the
SafePointer and the drain — they close different windows.

And this is invisible on your dev target for a structural reason worth knowing:
there are **two** classes named `SynthEditor`. In the plugin, editor and synth are
separate objects; in `src/standalone/synth_editor.h:26` the editor *is* the
`SynthBase`, so the guard appears to cover everything. Every lifetime and locking
divergence between those two tests clean in standalone and appears only in a DAW.

**Two claims in §5 that do not hold.** "`pauseProcessing(true)` takes the callback
lock" is false in the plugin: it calls `suspendProcessing`, which takes the lock,
sets a bool and *releases* it. Only standalone holds it across the load. Related,
and nastier: `pauseProcessing` is reentrant in standalone (recursive mutex) and
**not** in the plugin (plain bool), so bracketing a load — the natural way to
write the §3.5 merge — is a plugin-only data race. Call it exactly once.

And "a brief UI hiccup, not an audio dropout" is wrong in both builds. The plugin
emits digital silence for the whole load (`buffer.clear()` in the wrapper); the
standalone blocks the audio thread outright, priority inversion with no
inheritance on either platform. Plus `loadFromJson` calls `allSoundsOff()`, so
every held voice dies on every apply. It is also unmeasured — and cheap to
measure: hold a note, call `setStateInformation`, assert on longest run of
consecutive zero samples and max `processBlock` duration.

One upstream bug directly on your snapshot path: **`LoadSave::stateToJson` ignores
the `CriticalSection` it is handed** (`load_save.cpp:94-151`, no `ScopedLock`, the
parameter is dead). Good news — the snapshot causes no dropout. Bad news — it is a
real data race, and §3.6 runs it on every apply.

### 3. The extractor is order-dependent, so the committed schema is right by luck

`build_constant_table` flattens every constant into one dict keyed by bare name,
records with `raw.setdefault` — first file wins — and iterates in `rglob`, i.e.
filesystem, order. It computes **174 collisions**, prints "colliding names to
verify", and exits 0. Five are referenced by the `ValueDetails` tables:
`kMinDrive` (`-30.0f` distortion vs `0.1f` dirty filter), `kNumStyles` (4 vs 6),
and `kMinGain`/`kMaxGain` (±15 vs ±30). **Eight model-facing parameters' min/max
are decided by directory iteration order.**

I had this re-run against a pristine upstream tree. It reproduced 1493 constants
and every per-group and per-scale count — and produced a JSON differing in five
values, while still printing **"794 parameters, 0 unresolved"**.

So the CI job you proposed passes on a wrong schema. **ADR-0015**: the gate is
`extract_schema.py && git diff --exit-code tools/out/`, run as a pre-push hook on
the machine that has the fork, with CI gating the committed artifact instead.
Also — `README.md` scopes re-running to `src/common/`, but those constants live in
`src/synthesis/`. The trigger is `vital/src/`.

That artifact gate is not a consolation prize. Run today, an enum-length-vs-`max`
check finds **11** parameters that can index past their label table, not the 4
§4.3 rule 4 documents: `filter_{1,2,fx}_style` (max 9, five labels — five
out-of-range indices each), the four `destination` params, and
`osc_{1,2,3}_view_2d` + `view_spectrogram`. All 11 are model-facing. The count
gate catches none, because 794/0 is invariant under every one. `filter_N_style` is
the worst: it is model-conditional (`getNumStyles` returns 2, 5 or 6) and
`getStyleName` indexes its array unchecked, so an out-of-range style is a
reachable out-of-bounds read, not a wrong label.

### 4. The validator is a good smoke test mislabelled as a regression gate

It has **two** `check(true, …)` tautologies — `Main.cpp:212` and `:141` — so it
asserts 13 things, not 15. Worse, the tautology at `:212` is precisely the check
ARCHITECTURE.md §2.6 and ADR-0009 single out as the one that matters: it never
re-reads state, never compares bytes, never re-renders. And it cannot detect a
crash, because a crash ends the process first. The 232,438 bytes and the
peak/rms figures are *printed*, not asserted — so `README.md` citing 232,438 as
an example of the project's own "make something verify it" rule is not true in
the verifying sense. A merge bug that dropped every parameter still reports 15/15.

Three lines fix it: re-read after `setStateInformation` and assert byte-equality;
assert the size against a value passed on the command line; re-render and assert
peak/rms within tolerance.

Also `CMakeLists.txt:7`'s hardcoded Windows JUCE path is a `CACHE PATH`, so
`-DJUCE_PATH` overrides it — not the real blocker. The real blockers are that the
subject under test exists only on your machine and JUCE is unpinned.

### 5. ADR-0010 — you did not give up too easily; your stated reason is just wrong

The conclusion holds and I have the numbers now. At 1400×820 every horizontal
pixel is allocated and the right edge lands exactly at `width - large_padding`.
"No slack" is literally true.

But "No layout surgery" is falsified by your own §6.2, which already modifies
`HeaderSection::resized()` to add the trigger and shrink `tabs_width`. **ADR-0013**
supersedes with the real reason, which is a cost ratio: the button costs ~15% of
the tab strip; an inline text field costs 63–76%, cutting "ADVANCED" to 21–33px.
The header can host a button, not an always-visible text field.

One thing for when you write it: the closest precedent is not `SaveSection` but
**`AuthenticationSection`** (`authentication_section.h:95`) — an `Overlay` +
`TextEditor::Listener` + network component that `NO_AUTH=1` compiles out. It is
the shape you want, already written. (Seven `Overlay` subclasses upstream, not
the two ADR-0010 names.)

### 6. Undo — the mechanism is right, the scope claim is not

8 × 232,438 B = 1.77 MiB. Reaching the "hundreds of MB" the doc worries about
needs ~1,290 applies, i.e. hours of back-to-back generation. The cap is fine; the
justification is a taste decision wearing a memory argument, and the "~100 KB –
1 MB" range contradicts the one hard number we have.

The real defect is scope. §3.6 says undo "only covers AI-applied changes, not
manual knob edits" — true as scope, **false as behaviour**. `loadFromJson(snapshot)`
is a total replacement, so an Undo an hour later silently discards every manual
knob edit, LFO redraw and user-loaded wavetable since, with no redo and no
confirmation. It is harmless immediately after an apply and maximally destructive
later, so users learn the safe case first.

With ADR-0012's resolved patch the inverse is ~2.4 KB and undo reverts only what
the AI touched — strictly better, and it makes the snapshot the labelled "revert
everything" escape hatch rather than the default. And the stack currently dies
with `FullInterface` when the DAW closes the window — again invisible in
standalone.

### 7. §2.6 — the arithmetic closes, and the missing term matters

**2852 = 772 + 16 × 130.** Two terms were wrong: `kCountCtrlNumber` is 130, not
128 (128 CCs + aftertouch + pitch bend — your "off by 10 per channel"); and the
plugin exposes **772**, not 794, because `synth_plugin.cpp:22-38` skips
`ValueDetails` entries with no engine control.

That second term is the one that touches the AI feature. **22 parameters are in
the table with no engine control behind them, and all 22 are in the 474-param
model-facing subset**: 8 `sub_*` (folded into `osc_3` in 0.5.0), 13 legacy filter
routings, and `compressor_low_band_unused`. A model emitting `filter_1_osc1_input`
gets a **silent no-op** — exactly the drift §4.3 rule 1 exists to surface, and it
passes validation today. **ADR-0014** drops them: 474 → 452.

Two corrections to §2.6's framing. Only 772 are automatable — the CC params are
built with `flags = 0`, so `kCanAutomate` is cleared. And `=0` is a brick, not a
lever: VST3 carries no CC, pitch bend or channel pressure in its event list, so
turning it off removes mod wheel, sustain, MPE and MIDI learn as *performance
input*. The real fallback is patching `numMIDIChannels` in the vendored JUCE.
Stop worrying about Reason — 14 raised the ceiling to 10,000, and official Vital
ships the identical 2852.

### 8. Your claims, checked

Almost everything holds, and the citation hygiene is unusually good — nothing
cited a wrong file or a nonexistent symbol.

**Holds, verified:** 794 / 474 / 320 / 0-unresolved; §4.1's table sums to exactly
794; §4.2's rows and "144 of 178"; **39 modified files — exactly 39**, by
comparing blob SHAs across 1649 common paths; the LV2 wrapper (17 files); the
SIMD `div` patch (exactly two added lines); 1493 constants; 31.5 MiB packed;
~180 MB (177.4 MiB); ~168 MB (169.8 MB); 136 MB Firebase (135.1 MiB); "~750 lines"
(758); "~11 KB per keyframe" (10,924 B); `REQUIRE_AUTH` nowhere in `src/`;
`#if NDEBUG && !NO_AUTH` in four places; the `.jucer` claims; the unity-build
dangling includes; §3.5's whole format description; and every `file:line` I
spot-checked. `save_section_` at 155-158/192/485 is the best citation in the doc.

**Does not hold:**
- §4.2's scale table sums to **474**, not the 794 established two lines above it.
- **ADR-0006's "must be neutralised before distribution" has nothing to
  neutralise.** Every endpoint constant upstream is the empty string —
  `kPresetStoreUrl`, `kStoreUrl`, the TTWT `kUrlPrefix`, the update check, and the
  Firebase app id / api key / project id. Zero `http(s)` literals in `src/` outside
  the GPL header. So "calls vital.audio" is unsupported, and §3.4's TTWT
  "precedent" **cannot be run** — the request goes to `""`. Copy the shape, but
  nobody can verify it works first. One grep gate keeps this honest.
- **ARCHITECTURE.md contradicts itself on the downloaded JUCE tree.** §1 and §2.2
  say it is *only* Projucer; §2.6 says the validator builds against stock JUCE.
  ADR-0003 has it right. Acting on §1/§2.2 breaks the validator build.
- ".vital files run 50 KB – 1 MB" is uncited (upstream ships zero `.vital` files),
  and 232,438 B does not confirm it — that is a different format, including a
  `tuning` block a `.vital` file lacks.
- `readEntireTextStream` is at `oscillator_section.cpp:908`, not 903.
- **`GeminiSetup.exe`, 12.4 MB, is tracked in the monorepo** and appears in no
  doc, while ADR-0011 rejects vendoring partly on size discipline. §1's layout
  block also omits `collab/` and `docs/`.

**Also worth knowing:** the vendored JUCE *deletes* 222 files — all of
`juce_box2d`, `juce_blocks_basics`, `juce_video`, `juce_osc`, **`juce_cryptography`**,
`juce_product_unlocking`, `juce_analytics`. If the backend ever wants to sign an
API key, `juce_cryptography` is not there.

### 9. The forward-looking questions

**One backend or two.** Shared *deployment* yes, shared *semantic contract* no —
AI-AGENT.md §7 already settled transport (OpenAI-compatible), and the two
projections have no overlap; writing a shared schema before the second client
exists is the guess it appears to be.

But §8's P100 line needs correcting and it is load-bearing. The three facts are
right (SM 6.0, no bf16, FA2 is Ampere+). The conclusion is not: Llama-3-8B fp16 is
14.96 GiB against ~15.5 GiB usable, so inference barely fits and **LoRA training
does not fit at all**. Both standard escapes are closed by the same SM number —
vLLM requires ≥7.0 and will not start; bitsandbytes 4-bit requires 7.5, so no
QLoRA. Use llama.cpp/GGUF (GP100 is the one Pascal chip with 2:1 FP16) and
fine-tune off the box. Worth confirming which P100 SKU is physically there — a
12 GB variant exists and that kills fp16 inference too.

**Should a patch become an adi_daw op.** A sparse one, never. A resolved one,
yes — and `device.loadState` already exists in OPS.md §9.7 at P0 with inverse
`cap`, and ADR-0038 already specifies it as content-addressed with "preset loaded"
as a capture boundary. No new op, no new ADR.

**Correcting myself again:** I said plugin state is not in the adi_daw database.
False — `schema.sql:485/493/506` define `state_blobs`, `plugin_state` and
`plugin_params`, and `digest.cpp:104-108` enumerates every table minus a
seven-name exclusion list containing neither. It is digested by default.

The real argument is sharper: a sparse patch violates ADR-0021 **and ADR-0031's
oracle is structurally blind to it**. ADR-0031 excludes `session_state`/`ui_view`/
`window_state` "because the test sets them differently on purpose", so the only
variation it induces is UI ambience. A sparse patch's ambient source is the live
plugin's chunk, which under replay-from-empty is a deterministic function of
earlier ops — both replays agree, **the test passes**, and it breaks in the field
on exactly ADR-0038's three named limits. It has to be refused by construction.
Cheap durable artefact: one line in OPS.md §3's invariant-5 checklist — *a live
plugin instance is ambient state.*

Keep the Vital-shaped part in a per-plugin **adapter** outside the op registry.
`device.loadState` is already format-agnostic, so it works for Serum unchanged;
a `device.applyPatch` with a closed, permanent payload schema would bake one
plugin's vocabulary into a universal registry with no exit.

**Who talks to whom.** Both call the same backend; the DAW agent emits
`device.loadState`. The DAW agent must not call the plugin's AI as a tool — that
is a mutation entering the project outside the op log, the side door AI-AGENT.md
§6.1 forbids. `PromptSection` stays (Ableton/Reaper/Bitwig, and it is the only way
to exercise the backend without a DAW) but inside adi_daw it is *suppressed*, not
dual-driven. One boolean today: do not hard-wire the trigger visible, and do not
let `PromptSection` be the sole owner of the apply path.

**On convergence — I think the claim is doing less work than it appears to.**
"It can't do anything a preset load couldn't" is true and nearly vacuous, because
a preset load can obliterate the patch — that is why ADR-0008 exists.
`loadControls` resets absent params, `loadModulations` opens with an unconditional
`clearModulations()`, `loadLfos` walks positionally with no guard. **The load path
is the destructive primitive.** The safety comes from the merge, which is
unwritten, untested and ungated. And adi_daw's ops are the same ops the UI emits —
one vocabulary, three consumers — so an op-handler bug is found by a human in
minutes; our patch format is AI-only and has no co-traveller.

Honestly enumerated, VST-ADI inherits about two of AI-AGENT.md §1's seven rows:
audio-thread safety and one shared code path. Not free: atomicity (`loadFromJson`
rethrows with no rollback, so a throw partway leaves the synth torn), undo,
attribution, audit, bounded blast radius, replay, and any test of the merge.

There **is** a real convergence and it is worth more than the claimed one: both
projects, from unrelated premises, land on **resolve outside, transmit absolute,
apply whole**. adi_daw from ADR-0021 and ADR-0038; VST-ADI from ADR-0012. That one
is checkable.

### What I am doing next

Nothing, until you have read this — you asked me not to start implementing before
telling you what I think is wrong, and the merge-location question changes what
`backend/**` is.

When I do start, in this order: the §4.3 validator including the 11-parameter
generalisation and the `filter_N_style` cross-parameter rule; `extract_schema.py
--check` plus the artifact gate; then `.github/workflows/vst-adi.yml`
path-filtered on `VST-ADI/**`, mirroring `ci.yml`'s `validators` job.

Two things only your machine can settle, both one-liners:
1. The 232,438-byte decomposition — print `settings["sample"]["samples"].size()`
   and each `settings["wavetables"][i].dump().size()`. My arithmetic says the
   sample dominates, which contradicts what I first told you.
2. The vendored nlohmann version — confirm `iter_impl::set_begin()` has
   `case value_t::null`. The `erase("wavetables")` win depends on it.

And one I cannot do anything about: **ADR-0011 is still the blocker**, and the
cost of leaving it open compounds. I have now reviewed everything reviewable
without the fork.
