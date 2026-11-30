# Where the Mix View's processing sits in a track's chain

ADR-0269 d3, written out as a rule the engine, the project file and the renders can follow.
Drafted 28 November 2026 with GitHub closed. Nothing was built or run. What was read:
`origin/main` at `411b3a5ca`, `origin/win/adr-0269` at `2454a3e70` (ADR-0267 to ADR-0271),
`origin/held/mixview-chain` at `358e56859` and its log `origin/held/held-mixview-log` at `d2b696f3e`.
Line numbers are from `origin/main` unless another branch is named.

## Summary (for the director)

1. Today the Mix View's EQ and Limiter (with its Clip) are ordinary devices in the track's chain, played before the fader. So there is already no second, hidden chain. That part of d3 holds now.
2. The difference: today each function is its own device and can be moved on its own, even into a rack. d3 says one place for each track, shown as one card. That is a real change, and it is choice A below.
3. Freeze already includes the functions wherever they sit, with their automation and latency. But a track whose EQ or Limiter listens to another channel cannot be frozen at all today. ADI refuses it.
4. Export and Bounce render the Clip and the Limiter at their export quality (more oversampling), and Freeze renders at playing quality. So an export is not sample for sample what you heard. That is choice B.
5. The listening-only switches (the Limiter's Audition and Unity, the Clip's Delta and band Solo) are saved in the song, can be automated, and are rendered today. If one is left on, the export is wrong. This breaks d3 and must be fixed. That is a fix, not a choice.
6. Unmask (Carve) and Focus exist as processing code but no device runs them yet. Align only measures. It changes nothing you hear.
7. The default order in the code puts the EQ first. Your ruling of 25 November (ADR-0255 (h)) is Gate, EQ, Compressor, De-esser, Clip/Limiter. The code must follow your ruling.
8. I propose a "stale" rule for a frozen channel that listened to another channel. Changing the other channel is never refused; the frozen channel is marked stale, and Refreeze is one click.

## 1. What the decisions say

- **ADR-0269 d3** (`origin/win/adr-0269`, `docs/DECISIONS.md:21259-21267`): by default after the track's devices and before its fader. The place can be moved, holds one value for each track, and changes in one step of Undo. It shows as a card in the Device View and as the channel's row in the Mix View. There is no second, hidden chain. Freeze and export render up to that place exactly as it plays, with its automation and reported latency. Tools that only change what is heard while judging (Hear Difference, the gain match while comparing) are never in a render. The stale-freeze rule is "owed as a row of its own, not decided here".
- **ADR-0212 d1, d2**: no reserved slots. The built-in feature is written from his plug-ins' source and never hosts their VST3.
- **ADR-0236 d2**: "his tab model": each enabled function is a tab at the end of the chain (EQ first, Clip then Limiter last), and "each tab can be moved anywhere among the track's VST3 and CLAP devices". d3 ("one value for a track", "a card") narrows this. Section 4 and choice A deal with it.
- **ADR-0237 d1 to d3, d5 to d8**: one of each function per channel; added and removed like Live devices; analysers are not chain functions; nothing unseen uses CPU; hovering shows latency in the Info box; a Mix View row shows the track's devices folded compact, each with its name and on/off.
- **ADR-0240 d3**: loading a channel's Mix Set replaces all its native functions in one step of Undo. "Where a set's functions sit among a channel's ordinary plug-ins" was left to a later ADR (DF-M23). d3 now answers that question.
- **ADR-0255 (h)** (`docs/DECISIONS.md`, inside ADR-0255 d3): the default order is Gate, EQ, Compressor, De-esser, Clip/Limiter. "Existing chain edits are kept."
- **ADR-0267 d4** (`origin/win/adr-0269`): Live's EQ Eight is now called **EQ**. The Mix View function is also called "EQ" in the code (`src/adi/mix_functions.cpp:9`). The picture must settle the names (section 9).
- **ADR-0270 d2, d4, d6**: an export never writes a wrong file silently. A background job reads one pinned snapshot. Freeze and the bounces may run as background jobs.
- **ADR-0271 d4**: frozen audio is a kept file and is never evicted.

## 2. The order of processing today (read in the code)

### 2.1 A track's chain, start to end

`Session::trackChain` (`src/adi/engine/session.cpp:1022-1055`) builds the nodes of one track in this order:

1. A summing group's buss half, if the track is such a group (`:1025-1027`).
2. The track's sources: clips, input monitor and MIDI (`Session::playbackSources`, `:947-963`).
3. The device chain from `Session::chainFor` (`:428-461`). Its devices come in their stored `ord` order, from the track's root chain (`device_chains.track_id = track`). Rack devices are skipped there ("a rack, or gone", `:449`).
4. The track's input gain, inserted right after the last device that consumes notes (the instrument), i.e. before the first audio effect (`:1037-1047`).
5. The **strip**: fader, pan, mute ("ADR-0163: the strip is the last node of every chain, after the devices", `:1048-1050`).
6. A summing group child's channel half, after the strip (`:1051-1053`).

The taps (`Session::tapFor`, `:1057-1084`): **PostFx** is the node just before the strip, **PostFader** is the strip, **PreFx** is the instrument's output.

### 2.2 Where the Mix View's functions are

- Each function is one ordinary `devices` row whose `plugin_refs` row has `format='internal'` and a uid `org.adidaw.mix.eq`, `.compressor`, `.deesser`, `.gate` or `.limiter` (`src/adi/mix_functions.cpp:6-12`). The Clip is a mode of the Limiter device, not a device of its own (`src/juce/mix_function_host.cpp:32-37`, `ClipEnable`, `ClipFirst`).
- The loader makes them like any built-in device: `builtin_host.cpp:354` sends an internal mix uid to `makeMixFunction` (`src/juce/mix_function_host.hpp:14-20`).
- So they are ordinary `DeviceNode`s in step 3 above. They are processed **after every device before them in `ord`, and before the strip** (fader). **No second chain exists today.** The only structure shaped like a "channel processor" is in the window's row model: `src/adi/ui/stack_model.hpp:16-20` describes "the cells of its channel processor ... ADI-Q, ducking, Clip and ADI-L". That is the withdrawn slot model (ADR-0212); DF-M26 says nothing draws it and it should be removed.

### 2.3 How a function is placed today

- **Add** (`src/adi/mix_function_edit.cpp:85-137`): refuses a second copy of the same function on a channel (`:96-99`). Finds the "function tail", the run of native functions at the end of the root chain (`:116-118`). An **EQ goes to the front of that tail**; the Limiter goes last; any other function goes just before the Limiter (`:119-123`). Functions the user moved out of the tail are left where they are (header comment `mix_function_edit.hpp:13-15`). Every add is one commit with one label, "Add EQ Function" (`:100`, `:185-192`).
- **Move** (`:138-184`): moves **one function on its own**, before any device of the same channel, **including into a rack's inner chain** (the destination chain is the chain of the `before` device, checked only for the owning channel, `:154-159`). One commit, "Move EQ Function".
- The window: `ProjectDocument::addMixFunction` and `moveMixFunction` (`src/adi/ui/project_document.cpp:2385-2410`). Selecting several devices that include a function refuses a group move: "Move Mix View functions from their own controls." (`:2423-2427`).
- Hot-swap refuses a native function (`src/adi/builtin_insert.cpp:186-188`). Paste allows one copy of each function per channel (`src/adi/device_copy.cpp:185-187`).

### 2.4 Automation and latency

- Function parameters are device parameters. Their lanes are ordinary `automation_lanes` with `owner_kind='device'` (that the export reads them is my inference from ADR-0165 and from the freeze fingerprint, which includes them, `src/adi/freeze_fingerprint.cpp:288-303`).
- Controls that change latency or the prepared shape (Style, Lookahead, Oversampling, True Peak, the Limiter and Clip switches, the Clip's two quality settings, Export Oversampling) **cannot be automated**. They go through the owner's configuration path and Undo, "an audio automation lane must never start a PDC transaction during export" (`src/juce/mix_function_host.cpp:59-66`, `:242-243`).
- The Limiter publishes its latency and bumps an epoch when it changes (`:152-166`, `:284-285`, `:486-487`). The engine's coalescer turns those bumps into a re-tap of the graph (`src/adi/engine/latency.hpp`). Freeze stores the measured latency of both streams (`src/adi/render/freeze_capture.cpp:377-378`).

### 2.5 What freeze, bounce and export render

- **Freeze** loads a second session from a private snapshot, with `offline = true`, `performanceState = false`, and **`exporting` left as the caller's** (`src/adi/render/freeze_capture.cpp:274-276`). It captures the **PreFx** and **PostFx** taps (`:312-313`). PostFx is the node before the strip, so the frozen audio holds **every device, Mix View functions included, wherever they sit**, and nothing of the fader. That matches Live's freeze.
- While a track is frozen, `chainFor` returns no devices (`session.cpp:439-440`) and the track plays its frozen audio into its strip (`:1028-1035`).
- **Export** loads a second session with `performanceState = false` and **`exporting = true`** (`src/adi/render/queue.cpp:501-504`).
- **Bounce** goes through `render::Job` (`src/adi/material_commands.hpp:43-47`). Bounce in Place and Bounce to New Track with mixer settings take **PreFader**, which is the PostFx tap (`src/adi/bounce_commands.cpp:210-211`, `:322`; mapping at `session.cpp:1086-1090`). That it runs with `exporting = true` like Export is my inference from the shared `render::Job` path.
- **The quality differs between the three (read in the code).** With `exporting` set, the Limiter forces 32x oversampling when its Export Oversampling switch is on (`mix_function_host.cpp:111`). The Clip uses its "offline" quality, **8x by default, against 2x while playing** (`src/adi/mix/clip/Values.hpp:39`; selected by `settings(cached_, io.exporting)`, `mix_function_host.cpp:334`). The EQ uses `io.exporting` only for its silence proof (`src/juce/mix_eq_host.cpp:365`). So **Freeze sounds as it plays, while Export and Bounce render the Clip and Limiter at export quality.**
- Held work: the held log's question B (`collab/held/held-mixview.md` on `origin/held/held-mixview-log`) reports that `Graph::runNode` suspends a zero-tail device on silent blocks in every render as well. The Mix View seat wrote two failing checks for it (`tests/test_mix_render_intent.cpp` on the held chain). It is the Engine seat's fix. This rule depends on it: "renders as it plays" must hold for a device that wakes from silence.

### 2.6 Channels that listen to other channels

- A device key is a `routing` row with `kind='sidechain'` and `dst_kind='device'`. Its tap is Pre FX, Post FX or Post Mixer (`src/adi/engine/plan.cpp:149-163`).
- **What listens today (read in the code):** the EQ's External Sidechain (its dynamic bands), the Limiter's Sidechain, and the Compressor's key. **Unmask (Carve) and Focus are not run by any device:** the EQ backend fills only the EQ part of `eq_chain::Settings` (`src/adi/mix/eq/Backend.cpp:40`, `:94`, `:102`), and no file outside `src/adi/mix/` names `carve::` or `focusEnabled`. **Align only measures.** Its tooltip says "Playback stays unchanged." (`src/juce/ui_mix_focus.cpp:96`). It reads two channels' post-fader taps (`src/adi/ui/focus_lag.hpp`, `validSource`). The held chain adds full-rate Align and Focus Scope previews, all of them analysis (`focus_lag.hpp`, `focus_scope.hpp` on `origin/held/mixview-chain`). None of it adds processing.
- **Freeze refuses a keyed track:** "freeze is unavailable while the track receives audio or sidechain input from another track" (`src/adi/freeze_commands.cpp:110-113`). The project check refuses it again (`src/adi/freeze_state.cpp:96-100`).
- **Why it refuses (read, then my inference):** the freeze fingerprint takes in every track that feeds the frozen one, key edges included. The loop at `freeze_fingerprint.cpp:208-224` does not filter out `keyDevice` edges. Then every edit is checked against every frozen fingerprint, and a change is refused: "frozen source changed; unfreeze before editing its material or devices" (`freeze_state.cpp:101-106`). Allowing a keyed freeze as things stand would therefore lock the Kick for as long as the Bass is frozen.
- **A frozen key source:** a Pre FX key read from a frozen track is not connected (`session.cpp:915-917`, `:968-970`), although freeze has captured that track's pre-FX stream (`freeze_capture.cpp:375`). Whether the user is told I could not settle by reading.

### 2.7 Listening-only switches today (read in the code)

| Function | Switch | What it does | Saved | Automatable | In renders |
|---|---|---|---|---|---|
| Limiter | Audition (index 13) | plays the difference (delta) | yes | yes | **yes** |
| Limiter | Unity (index 12) | listens at unity gain | yes | yes | **yes** |
| Limiter's Clip | Delta (`clip::delta`) | plays what the clipper removes | yes | yes | **yes** |
| Limiter's Clip | band Solo (`clip::solo` +0..3) | plays one band | yes | yes | **yes** |
| EQ | band solo, side solo, Loudness Match | in the core only | no (not host parameters) | no | not reachable |
| Carve | audition | in the core only | not wired | no | not reachable |
| Focus | node solo | in the core only | not wired | no | not reachable |
| Key EQ | audition | in the core only | not wired | no | not reachable |
| any device | Hear Difference (MX-38), gain match while comparing (MX-39) | not built | - | - | - |

Sources: `mix_function_host.cpp:34` (the parameter list), `:107-108` (into the DSP settings), `:242` (automatable unless owner configuration), `:425-433` (the saved state holds every parameter); `src/adi/mix/limiter/Dsp/ProcessingChain.h:427-428` (Unity and Audition change the output samples); `src/adi/mix/clip/Dsp.cpp:211, 243, 258, 265` (Delta and Solo change the output); `src/adi/mix/eq/Settings.hpp:54-58` ("Transient audition controls are distinct from the persisted parameter model"); the EQ host's nine globals hold no solo (`mix_eq_host.cpp:40-46`). The settings that go to export differ only in oversampling (`mix_function_host.cpp:111`). So **an export made with Audition or Delta left on renders the difference signal.** That breaks d3 today.

Kept as processing, not listening-only (my reading, to confirm): the EQ's Auto Gain and Static Gain, and the Compressor's auto gain (`src/adi/mix/compressor/Settings.hpp:25`). They are part of the sound the tool makes, as in their sources.

## 3. Where today differs from d3

| d3 says | Today | Kind |
|---|---|---|
| no second, hidden chain | true: functions are device rows in the one chain | holds |
| before the fader by default | true: devices always come before the strip | holds |
| after the track's devices by default | the add code keeps the functions at the tail, EQ first | holds, with the wrong order (next row) |
| default order Gate, EQ, Compressor, De-esser, Clip/Limiter (ADR-0255 (h)) | EQ first, then the others in the order added, Limiter last (`mix_function_edit.cpp:119-123`) | **fix** |
| one place for each track | each function moves on its own (`:138-184`) | **change, choice A** |
| not inside a rack (my reading of "one value for a track") | a function can be moved into a rack's chain (`:154-159`) | **change** |
| after the instrument (my reading; Live has no audio effect before its instrument) | no check; an EQ can be moved before the instrument | **change** |
| shown as one card | each function is its own device panel | **change, picture** |
| freeze renders up to that place with automation and latency | true for a track that listens to no other channel | holds |
| export "exactly as it plays" | Clip and Limiter render at export quality; freeze at playing quality | **choice B** |
| listening-only tools never in a render | Audition, Unity, Delta and band Solo are saved, automatable and rendered | **fix** |
| a frozen channel that listened elsewhere is marked stale | such a channel cannot be frozen | **owed row; proposal in section 6** |

## 4. The rule, as I propose it

**R1. One block.** A track's native functions form one block, the *Mix View processing*. Inside it the order is fixed: Gate, EQ, Compressor, De-esser, Clip/Limiter (ADR-0255 (h)). The user does not reorder inside the block. A function added later takes its fixed place in the block.

**R2. One place.** The block sits at one place in the track's root chain. By default it is the **end** of the chain, just before the fader. A device added "at the end" goes **before** the block while the block is at its default place, so the block stays "after the track's devices" (this is what the `tail` logic at `mix_function_edit.cpp:116-118` already does for functions). Moved elsewhere, the block stays before the device it was put before.

**R3. Where it may go.** In the track's root chain only. Not inside a rack. Not before the last instrument (the last device that consumes notes, the same test as `session.cpp:1039-1040`). Never after the fader. Live has no post-fader inserts, and ADI adds none here.

**R4. Nothing hidden.** The block is the function devices themselves, played as `DeviceNode`s like today. The engine adds no node, chain or wrapper for it. The card is only a view.

**R5. Renders.** Freeze, Bounce and Export use the block's place, its automation and its reported latency, as they play. Freeze already does this through the PostFx tap. Section 5 covers the quality bank (choice B).

**R6. Listening-only tools.** Each listening-only control is a **monitoring state, not a parameter**. It is not saved, cannot be automated, and makes no step of Undo (like Play and Cue, ADR-0269 d9). Every render session starts without it. Section 7 has the details.

## 5. What must change

### 5.1 The stored project

Two ways to store "one place". I recommend **S1**.

- **S1: no new column; the place is where the functions are** (recommended). The function rows stay in `devices` and are kept next to each other in R1's order by every operation that touches the chain. "The place" is the position of the first function. Cost: no change to the file format. An invariant to check on open and on every chain edit.
- **S2: a column on the track** (for example `tracks.mix_before_device_id`, null meaning "at the end"), with the function rows held in a fixed order apart from the other devices. Cost: a format minor; the device-delete operation must also move the place, and Undo must restore both.

**Songs saved before the rule (my proposal; open question 1).** On open, if the functions are next to each other, nothing changes; only their order inside the block may differ from R1. If they are split around other devices, the song still plays as saved and nothing is moved silently. The card shows that it is split, and one named step, "Gather Mix View Processing", gathers them at the first function's place. The same applies to the order inside the block: ADR-0255 (h) says "existing chain edits are kept".

**The Limiter's saved state.** Its version becomes 3. Audition, Unity, Clip Delta and the four band Solos leave the saved parameters. A version 1 or 2 state that holds them loads with them **off** (`mix_function_host.cpp:407-434` is where it is read). Any automation lane on those parameters is dropped on open with a named notice. Whether such lanes exist in real songs I could not tell; they can exist, because the parameters are automatable today.

**Freeze.** If choice C is taken, `frozen_renders` gains a list of *listened sources* (section 6), which is a format minor.

### 5.2 The engine

- **No change to the order of nodes.** `trackChain` and `chainFor` already play the rows in order (R4).
- **Listening-only state on a side channel.** The live session carries a small per-device monitoring mask (Audition, Delta, Solo, Unity, later Hear Difference and the gain match while comparing), set from the window outside the journal and read on the audio thread without locks. Render sessions get no mask. They are separate sessions loaded from the saved project (`queue.cpp:470-505`, `freeze_capture.cpp:269-276`), so with the mask not saved, **a leak into a render is impossible by construction**. Add an assert anyway: a session with `offline || exporting` refuses a mask.
- **Note on the two render flags.** Freeze sets `offline`; Export sets `exporting`. Any rule that is meant for every render must test **both** flags. Today the listening-only switches would pass through Freeze even if Export cleared them.
- **Pre FX key from a frozen source.** Serve it from the frozen pre-FX stream that freeze already captures, instead of returning nothing (`session.cpp:915-917`). Or, if that is not wanted, refuse the freeze by name while a Pre FX key reads the track. Either way, never drop the key silently.
- **Offline suspension (held question B).** The Engine seat's fix to `Graph::runNode` must land for R5 to hold on devices that wake from silence. That is a dependency, not part of this row.

### 5.3 Operations and Undo

All of these run through the one journal (ADR-0269 d7). Each states what it reads and what it changes (ADR-0269 d10).

| Operation | Label | Reads | Changes | Undo |
|---|---|---|---|---|
| Add a function | "Add EQ Function" | the track's root chain rows; the plugin_refs row | one device insert; `device.move`s to keep the block whole and in order | one step; Undo keeps the device identity (`retainedDeviceId`, `project_document.cpp:2388`) |
| Remove a function | "Delete EQ" (as Live's device delete, ADR-0237 d3) | the device row, its state and lanes | device delete | one step; brings back the state, lanes and place |
| Move the block | "Move Mix View Processing" | the track's root chain rows | `device.move` for every function (S1) or one place value (S2) | one step; a drop at the same place makes no step |
| A device moved across the block | as today's device move | the chain rows | ordinary `device.move` | one step |
| Delete the device the block sits before (S2 only) | the device delete | that device row and the place value | the place moves to the next device | the same step |
| Load a channel's Mix Set (ADR-0240 d3) | "Load Mix Set" | the block's rows | replaces the block at **its present place** | one step |
| Bypass one function / the whole block | "EQ Off" / "Mix View Processing Off" | the device rows | `device.setEnabled` | one step, as Live's device activator |
| Turn a listening-only switch on or off | none | the monitoring mask | the monitoring mask only | **none**, outside Undo |
| Gather a split block (old songs) | "Gather Mix View Processing" | the chain rows | `device.move`s | one step |
| Refreeze a stale track | as Freeze | as Freeze | as Freeze | one step, as Freeze |

Refusals change nothing and say why: a place inside a rack, before the instrument, or on another track; a second copy of a function; a move of the block while the track is frozen.

`prepareFunctionMove` (`mix_function_edit.cpp:138-184`) becomes a move of the whole block. The multi-select guard at `project_document.cpp:2423-2427` stays.

## 6. Channels that listen to another channel, when one is frozen

The stale rule is a proposal for the owed row (ADR-0269 d3). It is not decided.

**Which tools listen.** Built today: the EQ's External Sidechain, the Limiter's Sidechain and the Compressor's key. To come: Unmask/Carve and Focus (keyed by default, `src/adi/mix/focus/Settings.hpp`, `externalKey = true`). Align listens only to measure. If its result is ever applied, my inference is that it becomes the track's Track Delay, which is a strip control after the frozen audio (`mixer.setDelay` is already a "live control" for freeze, `freeze_state.cpp:110-121`). So Align never makes a freeze stale.

**Case 1: the listening channel is frozen** (the Bass's EQ unmasks from the Kick, and the Bass is frozen).
- Today: refused (section 2.6).
- Proposal:
  1. Freeze is allowed. The frozen audio holds the unmasking as it sounded at freeze time.
  2. At freeze, ADI stores one entry for each key into the track: the routing row, the source track, the tap, and a fingerprint of the source **only up to that tap**. A Post FX tap covers the source's clips, devices and their automation, not its fader. A Post Mixer tap also covers the fader, pan and mute.
  3. These *listened sources* are kept **out** of the frozen track's own fingerprint. So **editing the Kick is never refused** (today's `freeze_state.cpp:101-106` would refuse it).
  4. **Stale is worked out, not stored.** The frozen track is stale while any listened source's fingerprint differs from the stored one. Undoing the Kick edit makes it fresh again with no step of its own. That keeps the rule outside the journal (ADR-0269 d10): it only reads.
  5. A stale track **keeps playing its frozen audio**. Nothing is rendered again or applied by itself (ADR-0270 d4, d6). It shows "stale", names what changed ("Kick changed since this freeze"), and offers Refreeze.
  6. **Export with a stale track:** a warning by name before the export starts (ADR-0270 d2), with "Refreeze first" and "Export as it plays". It is not a refusal (choice D).
  7. Deleting the source track or the key routing also makes the track stale. Unfreeze is never refused for staleness.
- Before building: read Live 12's own behaviour, a freeze of a track with a sidechain from another track (open question 2). If Live freezes it, this is Live's way plus the stale mark, an addition. If Live refuses, the whole of case 1 is an addition and needs his yes (choice C).

**Case 2: the source channel is frozen** (the Kick is frozen and the Bass listens live).
- A Post FX or Post Mixer key reads the Kick's frozen audio after its devices, the same sound. Nothing is stale.
- A Pre FX key: serve it from the frozen pre-FX stream (section 5.2). No stale mark is needed, because the frozen Kick cannot change without an unfreeze.

**Case 3: whole-group freeze.** The same rule applies to keys from outside the group into a member. Keys inside the group are part of the group's own fingerprint, as today.

**Case 4: background jobs (ADR-0270 d4).** A job reads one pinned snapshot, so a key source changing during the job makes the result stale or refused by that entry's third stop. Nothing new is needed.

## 7. Listening-only tools, kept out of every render

**Which they are** (to confirm with the seat): Hear Difference (MX-38); the gain match while it is being compared (MX-39; the committed "Match Output Gain" is a real stored gain and is rendered); the Limiter's Audition and Unity; the Clip's Delta and band Solo; the EQ's band and side solo and Loudness Match; Carve's audition; Focus's node solo; Key EQ's audition. Also a candidate, by my inference: the ★ Reference track's playback (ADR-0209, MX-29), which is for judging.

**The rule:**
1. Not saved, not automatable, no step of Undo.
2. Every render session has none: Freeze, Bounce, Export, a background job, and an agent's analysis render.
3. Off when a song opens.
4. While any is on, the window says so where it can be seen from anywhere, because what you hear then differs from the render (where it shows is for the picture).
5. They feed only what is heard: the monitor path for Hear Difference (MX-38's "on the monitor path"). That meters downstream show what is heard is my inference; the picture should say whether they also carry a mark.

## 8. Tests

Each test changes one thing and compares stored state or audio. "Compare" means bit for bit unless a tolerance is named.

**Order and place**
1. A MIDI track with an instrument, plug-ins P1 and P2, then EQ and Limiter added: the realised chain is instrument, input gain, P1, P2, EQ, Limiter, strip.
2. Gate, Compressor and EQ added in that order end in the order Gate, EQ, Compressor (R1). Clip/Limiter is always last.
3. The block moved before P2: P1, block, P2, strip. One Undo restores the stored state as it was; Redo gives it back (ADR-0269's proof: compare before, after Undo and after Redo, with a save and reopen in the middle).
4. A drop at the same place makes no step.
5. Refusals change nothing: a place inside a rack, before the instrument, on another track; a second EQ on the same channel.
6. A device added at the end goes before the block at its default place, and after it when the block has been moved.
7. (S2 only) Deleting the device the block sits before: the block moves to the next one, and one Undo restores both.
8. A Mix Set loaded on a track whose block was moved keeps the place.
9. An old song with split functions opens and plays as saved (its render compares equal to one made before the change); Gather is one step.
10. Node count: a track with the block has exactly one node per function and none besides (R4).

**Renders**

11. Freeze of a track whose block sits in the middle, with automation on an EQ band's gain and a Limiter with lookahead: the frozen post-FX audio matches the live PostFx tap captured in the same session at playing quality, latency compensated.
12. Export matches a real-time capture of Main (the acceptance walk of ADR-0266 d4 and ADR-0270 d5), with the quality bank set by choice B.
13. Moving the block changes no other track's timing, and the track's total latency equals the sum of its devices'.
14. An automation lane on an owner-configuration parameter is refused (already true; keep the test).
15. With the Engine seat's fix: a zero-tail function waking after silence renders as it plays (the held chain's two checks in `tests/test_mix_render_intent.cpp`).

**Listening-only**

16. For each listening-only switch: Export, Freeze and Bounce made with it on equal the same renders made with it off.
17. Turning it on and off makes no step; save and reopen brings it back off.
18. A version 2 Limiter state with Audition on loads with it off, and a lane on Audition is dropped with a notice.
19. A render session given a monitoring mask refuses it (the assert).

**Stale (if choice C)**

20. Freeze Bass keyed from Kick, then edit a Kick clip: the edit is accepted, Bass is stale, its frozen audio is unchanged.
21. Undo that edit: Bass is fresh again, and no step was made for it.
22. A Kick fader move with a Post FX key leaves Bass fresh; with a Post Mixer key it makes Bass stale.
23. Export with a stale track warns by name before starting; "Refreeze first" gives an export equal to one made after a manual unfreeze and freeze.
24. Deleting the Kick, or the key routing, makes Bass stale; Unfreeze still works.
25. A Pre FX key from a frozen Kick sounds the same as from the live Kick.

## 9. What a picture must settle (the card and the Mix View row)

No look is designed here. These are the things the sheet must show.

**The card in the Device View**
1. Its name. Live's EQ Eight is now "EQ" (ADR-0267 d4) and the Mix View's function is also "EQ". The sheet must give the two different names, or say how they are told apart.
2. The functions inside, in the fixed order, each with its name and its own on/off (ADR-0237 d8).
3. The whole block's on/off, if there is one (section 5.3).
4. How the card is dragged to a new place, and where it may be dropped (R3: not in a rack, not before the instrument).
5. The add control that lists the Mix View functions (ADR-0237 d3), and the card when it has no function. My proposal: no card at all until one function is added, since "nothing starts on a track".
6. Each function's opened window, reached from the card (ADR-0212 "a device-like window").
7. The latency on hover, shown in the Info box (ADR-0237 d7).
8. A mark that a function listens to another channel, and to which one.
9. A mark that a listening-only switch is on, and the window-wide sign of it (section 7 item 4).
10. A frozen track's card, greyed as Live greys a frozen track's devices.
11. The stale mark, the name of what changed, and Refreeze: on the card, on the track's header, or both.
12. An old song's split block, and the Gather step.
13. Each card has its meter (ADR-0267 d1): one meter for the block or one per function.

**The channel's row in the Mix View**

14. The track's devices in chain order, folded compact, with the block at its place (ADR-0236 d2, ADR-0237 d8). Whether the block shows as one card or as its functions side by side.
15. Whether the block can be moved from the row, or only from the Device View.
16. The same marks as on the card: listens to another channel, listening-only on, frozen, stale.
17. The rows still show "channels that have Mix View tools" by default (ADR-0240 d4).

## For the director

**A. One card or separate tabs.** Your latest word (d3) says one place for each track and one card. Your earlier wish (ADR-0236 d2) was to put the Limiter before everything, or the EQ after soothe2, each on its own. The code does the earlier thing today.
- A1: one block, one place, fixed order inside (Gate, EQ, Compressor, De-esser, Clip/Limiter). It costs the per-function moves already built. To put an EQ in a special place, you load a plug-in EQ there.
- A2: keep each function movable on its own, and drop "one value" and "one card" from d3.
- Recommendation: **A1**. It is what d3 says, it makes "render up to that place" and the card clear, and it suits the Mix View's job of broad changes across all channels (ADR-0237 d1). Reply "A1" or "A2".

**B. An export at export quality.** Today Export and Bounce render the Clip at 8x and the Limiter at its export setting, while you play at 2x. Freeze renders as you play.
- B1: keep it. The tools' export quality is part of the clones' behaviour (KClip's and Pro-L's), and an export stays clean when it is louder. The exported file then differs slightly from what you heard, and the export page says so.
- B2: every render exactly as it plays, with no export quality.
- Recommendation: **B1**. It costs the literal "exactly as it plays" for those two tools only. B2 costs the clones a feature their sources have. Reply "B1" or "B2".

**C. Freezing a channel that listens to another.** Today ADI refuses it.
- C1: keep refusing.
- C2: allow it and mark it stale when the other channel changes (section 6). Changing the Kick is then never refused.
- Recommendation: **C2**, built after reading what Live 12 does. Cost: a split of the freeze fingerprint and one new field in the song file. Reply "C1" or "C2".

**D. Exporting with a stale frozen channel** (only if C2).
- D1: warn by name, with "Refreeze first" and "Export as it plays".
- D2: refuse until it is refrozen.
- Recommendation: **D1**. It follows ADR-0270 d2 (never a wrong file silently) without blocking you. Reply "D1" or "D2".

Not a choice, but fixes: the listening-only switches leave the saved song and every render (section 7), and the default order follows your ruling of 25 November (Gate first).

## Open questions

1. Old songs with functions split around other devices: is "play as saved, show it, Gather in one step" right? I could not tell from reading whether any of your own songs have them split.
2. What Live 12 does when you freeze a track that has a sidechain from another track: freeze it with the key baked in, or refuse. This must be read in Live before case 1 is built.
3. "Render up to that place": I read it as "the render includes the processing at its place", which Freeze already does through its post-FX tap. If you meant that Freeze should stop at the block and leave the devices after it live, that is a different design and needs your word.
4. Whether the EQ's and the Compressor's Auto Gain count as processing (rendered) or as listening-only. I read them as processing, as in their sources.
5. Whether the ★ Reference track's playback is in the listening-only list.
6. Whether a bounce runs with `exporting = true`. I inferred it from the shared `render::Job` path and did not trace it to the line.
7. Whether the user is told today when a Pre FX key from a frozen track is not connected (`session.cpp:915-917`). I could not see where the empty result goes.
8. Whether any song has automation lanes on the Limiter's Audition, Unity or the Clip's Delta and Solo, which the version 3 state would drop.
