# The road: the order of the work until ADI is out

ADI is an open-source music application: Ableton Live as the base, plus the best of Cubase, Bitwig, REAPER
and Reason. This page says in which order it gets finished: eight steps, what each one holds, and what
waits for what. The order is the word of ADI's owner, who is called the director in these documents.

**Which page wins:** [`PLAN.md`](PLAN.md) is the full list of the work, row by row; where its order and this page differ, this page wins.

## The eight steps

| Step | What | What it waits for |
|---|---|---|
| 1 | The director's own plug-ins | nothing |
| 2 | The clean repository for ADI | the director's word that he is sure nothing is lost; then it runs beside step 1 |
| 3 | Groundwork | nothing; it runs beside step 1 |
| 4 | The Mix View | every plug-in it uses is finished |
| 5 | The rest of the list, until nothing from Live is missing | step 4 |
| 6 | The director's instruments | step 5; no other step waits for it |
| 7 | Ready for real songs | steps 1 to 5 |
| 8 | ADI is out; then the three servers | step 7 |

Steps 2 and 3 run beside step 1 only where they take nothing away from it.

## What each step holds

1. **The director's own plug-ins.** Eight stand-alone plug-ins, built as VST3 and CLAP in a public
   repository of their own. He tests them, and a final version of each is made.
2. **The clean repository for ADI.** ADI moves to a new public repository of its own, which is read through
   before it is published. The move and every publication wait for the director's word; the preparation
   (lists, inventory, a private trial copy) may go on before it.
3. **Groundwork.** Four things, and each stands on its own:
   - The parts that are built but not switched on. Each waits for its step of the format a song is saved
     in. These steps go on one after the other, and none waits for a window that shows it.
   - Samples copied into their song, with the choice to leave them where they are.
   - An ADI the director can start any day. He tests it beside Live in small pieces, and it is never
     something we know is broken.
   - ADI's effects matched to Live's, Shifter and Redux first.

   None of it waits for step 2: what the groundwork needs from earlier work comes in before ADI moves.
4. **The Mix View.** The view for changes across all channels at once, with the director's plug-ins built
   into it. Nothing more of it is made before its step begins, not even pictures. What is there already
   stays, and it is repaired where it is broken.
5. **The rest of the list, until nothing from Live is missing.** Among it, in this order: the rest of the
   song's audio files (the trash inside a song, and the check of a song packed for somebody else), OneShot
   and Sampler in full, a better export, more of Live's effects, and Session View in a window of its own.
   Racks, macros and modulation, the last round of work on the time stretcher and stem separation inside ADI
   belong to this step too; their place in that order is not set. Locked devices made in Live's patch
   language stay missing; what was ruled out before is not decided anew (ADR-0318).
6. **The director's instruments.** First ADI's own builds of two open-source synthesizers, Surge XT and
   Vital: one fixed copy of each, taken once and then changed and added to as we see fit, with every control
   open, also what the originals hide, so that ADI's agents can use them fully. Then a subtractive
   synthesizer of his own, and perhaps later ADI Prism, his wavetable synthesizer. No AI sits inside a
   plug-in; it comes from ADI. The instruments get a clean place of their own and are not part of ADI's
   repository.
7. **Ready for real songs.** Some months of work on the same songs in ADI and in Live, side by side, for
   sound and for speed. Then a month in which the director makes his own music in ADI, without Live. This
   is the last stage before ADI is out, so nothing earlier on this page is called ready for a song.
8. **ADI is out.** On Windows first; the Mac and Linux versions come right after it, and alongside it wherever
   that is easier. Then come the three servers, in this order: ADI Plugin Server; ADI Server with its web
   application; ADI Tools on another machine, with the agent's work.

## Beside the steps

- **Repairs.** Beside the plug-ins run only the groundwork, the repair of basics that are broken and the
  repair of what is on ADI's main version. Every other new part of ADI waits for its step.
- **ADI-Shaper.** Its new parts and its large editor come in a later phase, after step 5. Today's version
  stays behind when ADI moves, and comes in when it has been built again.
- **Plug-ins in a saved song.** Before the real songs of step 7, a song stores each VST3's own full
  identity, so that a plug-in that was renamed or updated is still found. By then, too, no plug-in of ADI's
  own refuses a song because of one control more or fewer.
- **The reader for Live's patch-based devices.** It has the only dates on this page, so that it is not
  forgotten. Work on it begins on 3 May 2027 at the latest, and the goal is a first version by 30 June 2027.
  It opens simple devices, not locked ones.

What is the director's word and what is the lead's reading of it, the reasons, and what is not decided yet
are in [`DECISIONS.md`](DECISIONS.md) under ADR-0318.
