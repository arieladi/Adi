# Draft rulings, 14 December 2026

**A draft, not a decision.** Nothing here is an ADR or a line of `docs/DECISIONS.md` or `docs/DECIDED.md`.
Win reads it, numbers what it adopts and records it there. The rule applied is "Live's behaviour unless
Live lacks it". The readings cited are in `docs/LIVE-READINGS-14-December-2026.md`. The three proposals
were checked on main at `6dfd156ab`; each was "accept with changes". All three claim ADR-0286, so win
must give them their numbers.

## 1. SC-562: Record Quantization with triplets

**Question.** Which nine choices does Rec-Q offer, what are they called, and where does a "with triplets"
choice put a note?

**What the reading shows (section SC-562).** Live's Edit menu has nine choices, from No Quantization to
Thirty-Second Note Quantization, in the order the row gives. A "with triplets" choice moves each note to
the nearest line of the straight and triplet lines taken together. Exact ties go either way in Live, with
no fixed rule.

**Ruling.**
- The nine choices and the nearest-line rule: **settled by the reading.**
- The menu uses Live's words. The track header keeps its existing short labels. This answers the
  proposal's open question 2, which the research index had already answered the same way.
- One shared helper is used by both Rec-Q paths, linear takes and loop passes. A note goes to the nearest
  line the take's bounds allow. A tie goes to the later line, which Live allows. If no line is allowed,
  the note is left alone. A test covers the case where the nearest line is out of bounds.
- The proposal's "Rec-Q adopts the note_transforms rule" is replaced by that helper: Rec-Q does not use
  note_transforms.
- Format (win's call, not a Live question): stage under 1.32 now, and take the lowest free minor after
  1.25 when the code is ready. Do not ask him for 1.25 for a menu addition. An older build degrades to the
  straight grid with no marker.
- Limits: add "an older build can never make a triplet track straight; only deleting the track clears
  it". Drop limit 2 (off then on keeps 1/8T): it is the documented retain rule, not a degrade.

## 2. SC-607: Utility's Channel Mode order

**Question.** Does Utility's Channel Mode run Left, Stereo, Right, Swap as Live's does, and how do songs
saved with ADI's old order keep their sound?

**What the reading shows (section SC-607).** The order is Left, Stereo, Right, Swap. Under a macro the
changes fall at 1/6, 1/2 and 5/6 of the sweep, which are ADI's points already. Automation drawn on
Channel Mode itself holds whole modes. In Left and Right the greyed Width and Mid/Side keep showing
their values. Mono, Bass Mono and the unused side's phase button are greyed too; the Bass Mono frequency
is not.

**Ruling.**
- The order Left, Stereo, Right, Swap, with the switch points unchanged: **settled by the reading.**
- The greyed controls keep their values on show, and Mono, Bass Mono and the unused phase button grey
  with them: **settled by the reading.** The "disabled" half on main (ef6d3322f, b88d41d7b) is checked
  against this; any of these controls not greyed on main is a fix.
- Format (win's call, not a Live question):
  - D1: the marker, so an older build refuses a song with a v2 Utility rather than play Right.
  - D2: older songs keep the old order for new Utilities for now, with re-versioning an unused v1 ref as
    a DEFERRED row.
  - D3: the marker lasts as long as the ref.
- The entry cites ADR-0278 d16 as the precedent and says the refusal is deliberate. It does not say
  ADR-0012 is "applied as written": ADR-0012 and SPEC 9.1 rule 2 say a reader must not refuse because
  of an unknown extension. Amending rule 2 is a separate note.
- Owed with it: one rule for all built-in parameter versions, the same marker key per device
  (`org.adidaw.builtin.<slug>/parameter_version`), added to Auto Filter and Reverb in a follow-up. Both
  have played wrong in older builds since 12 December.

## 3. SC-628: a track sent to Ext. Out

**Question.** How does a track routed to Ext. Out behave and get stored? (The No Output half is ruled:
removed, ADR-0283 d11.)

**What the reading shows (section SC-628).**
- A stored channel the device lacks is kept and shown greyed. The track is silent at the hardware and is
  not sent elsewhere. Its meter still moves, in blue.
- When Output Config splits or joins a pair, the stored choice is kept greyed, not remapped, with a warning.
- Sends still feed the returns at full level.
- An export of Main leaves the track out but keeps what its sends put into the returns. Live renders
  faster than real time and does not refuse.
- Configure... opens Settings on the Audio page.
- Grouping keeps Ext. Out and Sends Only.
- A mono out takes (left + right) x 0.5 to the chosen channel only.

**Ruling.**
- Keep the stored route, greyed, silent and unmapped when its channels are missing: **settled by the
  reading.** The meter keeps moving, in Live's blue.
- Sends stay live under Ext. Out: **settled by the reading.**
- Offline export is not refused; the track is left out of Main and its sends stay in: **settled by the
  reading.** The proposal's refusal is dropped. The old refusal stays only for the old track to hw_out rows.
- Configure... opens Settings > Audio: **settled by the reading.** Reusing the Audio page's handler is fine;
  name it for what it opens.
- Grouping keeps the route, and the mono sum is x 0.5 to one channel: **settled by the reading.**
- The channel Ext. Out takes when first picked was not read. Live puts the channel in a second chooser
  under Audio To; follow that, starting on the first enabled stereo pair until a reading says otherwise.
- Format (win's call, not a Live question):
  - Fold into 1.31; no 1.31 file exists, so it costs no song anything.
  - Rename the marker, so that today's main cannot open a real 1.31 file and play an Ext. Out track to Main.
  - Mono refs go in the grammar now, refused by the op until SC-615.
- The engine scope adds mute, solo and Cue for an Ext. Out track, and delay compensation
  for it (the checked page's list is cut short after that).

## 4. The place of the red automation mark (SC-557 against SC-554, 558, 656, 663)

**Question.** Is the automation mark drawn where the agreed design sheet puts it (upper right, SC-557)
or where Live puts it (upper left, SC-554, 558, 656, 663)?

**What the reading shows (section (a)).**
- Live draws one mark everywhere: a red dot of 4 x 4 px with its corners missing (255, 77, 71), with a
  dark rim of 1 px, so 6 x 6 px in all.
- On a knob it sits at the top left of the square around the ring, touching the ring at about half past ten.
- On buttons, number and slider boxes, choosers and plain numbers it sits at the top left corner, 1 px in.
- On the Session mixer's volume fader it sits on the right tip of the triangle handle and moves with it.
- Not read on 14 December: an upright slider inside a device, and the overridden look; that look is
  carried by the earlier measurements in SC-557, 656 and 663.

**Ruling.**
- Live's place: **settled by the reading** as to where Live draws it. Choosing Live over the sheet is the
  lead's reading under ADR-0281 d4 ("Live's automation look is the target") and ADR-0203 d1, his to
  strike, as ADR-0281 d2 was.
- SC-557's "(the dot's place at the upper right is the agreed design sheet's and stays)" is struck when
  this is recorded.
- SC-554 (the dot), 557, 558, 656 and 663 then become one batch.
- Nothing in this item is an ADI addition, so nothing here needs the director. The agreed sheet (ADR-0243
  d1, ADR-0244 d1) is the reason the lead's reading is his to strike.
