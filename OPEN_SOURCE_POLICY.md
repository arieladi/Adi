# Open-Source Policy

**Permanent mandate from Adi, 2026-09-21. Applies to every project in this
repository and to every standalone repository Adi owns.**

Every project is open source. There is no intent to commercialise, sell or close
any of it. This document settles licensing and code-reuse questions in advance,
so that nobody — human or agent — has to stop and ask.

> **For agents:** when a licensing, copyright or third-party-reuse question
> comes up, read this file first. If the action is authorised here, do it
> without asking. Ask only about something this file does not cover.

---

## 1. Default licence: MIT

Original code is released under the **MIT License** wherever that is possible.

## 2. Escalation to GPLv3, and to AGPLv3

A project that copies code from a **GPL** or **LGPL** source is licensed
**GPLv3** instead, so that the copy is lawful. A project that copies code from
an **AGPL** source is licensed **AGPLv3** (§4). Escalation is per project and
automatic: no decision is needed, only a correct `LICENSE` file. The rule in
one line: **a project takes the strictest licence of the code it copies.**

Where each project stands today:

| Project | Licence | Why |
|---|---|---|
| `adi_daw/` | **AGPLv3, all of it** | ruled by Adi on 2026-10-12 (ADR-0203 d25); see §4a |
| `adi-surge/` | GPLv3 | a fork of Surge XT, which is GPLv3 |
| `adi-vital/` | GPLv3 | contains a fork of Vital, which is GPLv3 |
| AdiGuard (own repository) | to be applied — see §6 | was private/proprietary under its ADR-0018; this mandate supersedes that |

**Two legal limits the escalation rule has to respect:**

- **GPL-2.0-only code cannot be copied into a GPLv3 project.** The two licences
  are incompatible. GPL-2.0-*or-later* is fine, and is what Ardour uses; check
  for the words "or (at your option) any later version" before copying anything
  GPLv2.
- **LGPL-3.0 always fits.** LGPLv3 is GPLv3 plus extra permissions, so LGPL code
  can always be carried under GPLv3. Escalating is stricter than LGPL requires,
  but never wrong.

## 3. Pre-authorised reuse

Agents may copy, adapt and reuse code from reference repositories under these
licences **without asking**, provided the original copyright headers and licence
notices are kept and the source is named in the commit message:

| Licence | Authorised | Effect on our project |
|---|---|---|
| MIT, BSD-2/3-Clause | ✅ directly by Adi | none beyond keeping the notice |
| LGPL-2.1+/3.0 | ✅ directly by Adi | escalates to GPLv3 (§2) |
| GPL-2.0-or-later, GPL-3.0 | ✅ directly by Adi | escalates to GPLv3 (§2) |
| ISC, Zlib, Boost, Unlicense | ✅ same legal effect as MIT/BSD | none beyond keeping the notice |
| Apache-2.0 | ✅ same effect as MIT, **GPLv3-compatible only** | fine in GPLv3 or MIT projects; never into a GPLv2-only one |
| MPL-2.0 | ✅ file-level copyleft, GPLv3-compatible | copied files stay MPL; the project need not escalate |
| MS-PL (Microsoft Public License) | ✅ **only under `adi_daw/drivers/`** — ruled by Adi on 2026-09-22 (ADR-0121) for the Windows virtual audio device, derived from Microsoft's `sysvad` sample | **GPL-incompatible**: never into `src/`, never into anything a GPLv3 binary links. A driver is its own program: derived files stay MS-PL with the licence text beside them, our own files there are MIT, and the DAW's GPLv3 is untouched |
| **GPL-2.0-only** | ❌ | incompatible with GPLv3 (§2) |
| AGPL-3.0 | ✅ directly by Adi (2026-09-24) | escalates to AGPLv3 (§4) |
| No licence at all | ❌ | "all rights reserved" by default; read it, copy nothing |

The rows marked "same legal effect" were added when this file was written, so
that licences behaving like the ones Adi named are handled the same way. Strike
them if that was not the intent.

**One licence that is BSD without saying so: FFTPACK's.** PFFFT
(`third_party/pffft`, ADR-0024) carries the FFTPACK v5 licence from NCAR/UCAR,
which names no SPDX identifier and opens with a paragraph about atmospheric
research. Read at the pinned commit, its terms are a three-clause BSD: keep the
notice, reproduce it in binary form, do not use the contributors' names to
endorse. So it falls under the BSD-3-Clause row above and needs nothing of the
project. It is written down here because "FFTPACK licence" is not a phrase
anyone can check against the table, and the next person should not have to read
it again to find that out.

## 4a. ADI (`adi_daw/`) is AGPLv3, all of it — ruled 2026-10-12, final

**Adi's ruling, ADR-0203 d25, closes the subject for the DAW.** `adi_daw/LICENSE`
is the GNU Affero General Public License, version 3 (`AGPL-3.0-or-later`), for
every file the project owns: the core, the engine, the Pure Data tier, the
plug-ins, the tools and the tests alike. There is no "GPLv3 core" any more.

What it means for anyone working on ADI:

- **Any open-source code may go in, under any open-source licence:** MIT, BSD,
  ISC, Zlib, Boost, Unlicense, WTFPL, Apache-2.0, MPL-2.0, LGPL, GPL-2.0-or-later,
  GPL-3.0, AGPL-3.0. Keep the notices, name the source in the commit, add the row
  to `adi_daw/docs/EXTERNAL-CODE.md`. That housekeeping is the agents' job.
- **Only two things are refused, by the agents, without asking Adi:** code that
  forbids commercial use (Creative Commons NC and the like), and anything
  proprietary (Ableton's, Serum's, any closed binary or decompiled code).
  GPL-2.0-only is refused the same way, being incompatible with AGPLv3. Behaviour
  may be cloned; their code never. A refusal is reported as "not usable", nothing
  more. The same two refusals apply to model files: weights ship only under terms
  that allow redistribution and commercial use.
- **Adi is never asked about licensing again.** In his words: he makes things for
  himself and shares them; he pays nothing and intends no profit; he is not
  sensitive about his work; he wants others to be able to improve it and to
  merge what helps. There is no contributor licence agreement: a contribution is
  accepted under the project's licence as submitted.

§2 and §3 still govern the other projects in this repository. For ADI they are
superseded by this section wherever they say less.

## 4. AGPL is allowed

**Ruled by Adi on 2026-09-24; this replaces the earlier ban.** AGPL-3.0 code
may be copied, adapted and reused like GPL code. Today that means
**ZLEqualizer** and **Zrythm** are usable sources, not only design references.
The first direct adaptation was the Dynamic EQ (ADR-0195), which adapted ZL Equalizer 2's DSP; it was retired 2026-10-18 (ADR-0204) and nothing of ZL remains in the tree.
`adi_daw` is AGPLv3 in full since 2026-10-12 (§4a), so an AGPL source changes nothing there.

Why it is safe: AGPL is GPLv3 plus one extra rule — if someone runs the program
as a **network service**, its users must be able to get the source. GPLv3 §13
and AGPLv3 §13 explicitly allow the two to be combined. Our projects are open
source anyway, so the extra rule costs nothing, and every `adi_daw` build that
links JUCE (AGPL-3.0, ADR-0048) already carries it.

What it changes: a project that copies AGPL code becomes **AGPLv3** (§2) — its
`LICENSE` says so and its copied files keep their headers. Nothing escalates
before a copy actually happens. An MIT project that wants to stay MIT does not
copy AGPL (or GPL) code.

One thing AGPL code can bring that is not a licence term: **trademarks.**
Zrythm's licence adds a trademark notice under AGPL §7; copying its code is
fine, using its name is not (§5).

## 5. What "open source" does not cover

This policy governs **our code**. It gives no right to publish things we do not
own, and it changes nothing about keeping them out of every repository:

- **Commercial binaries and installers** — e.g. `Vanguard.dll`, the
  `adi-vital/Reason_*` installers.
- **Presets, banks, samples and wavetables from commercial products** — e.g.
  Vanguard's `.fxb` banks, and the wavetables extracted from NI Massive in
  AdiGuard's `Wavetable/`. These stay local and gitignored.
- **Other companies' names and trademarks.** "Pro-Q 3", "Pro-L 2", "EQ Eight",
  "K-Clip" and the like are working titles at most; a shipped plugin carries our
  own name. We clone behaviour, never branding. One exception, ruled by Adi on
  24 December 2026 (ADR-0318 d7): Live's devices keep Live's names in ADI, except
  the two he named himself, OneShot and EQ.

## 6. Applying this to existing projects

Nothing here is applied retroactively by an agent that does not own the project.
In particular, **AdiGuard is a separate project with its own session and its own
private repository**: making it public and committing its `LICENSE` is
AdiGuard-session work, and changing a repository from private to public is an
outward-facing step for Adi to take or explicitly ask for. §5 applies to it in
full either way.
