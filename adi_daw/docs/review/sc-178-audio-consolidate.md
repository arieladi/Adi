# SC-178 · Audio Consolidate · 16 December 2026

**Stopped at the bounce interface.** On `dbcd1376e`, Ctrl+J can consolidate MIDI. Neither picking two audio clips nor selecting their time span joins the audio. The existing bounce path cannot supply the dry signal required by [ADR-0223 d2](https://github.com/arieladi/Adi/blob/dbcd1376eaeff5787d4205dae9472411b7f74131/adi_daw/docs/DECISIONS.md?plain=1#L17674-L17677). Applying the track's effects again to a rendered clip would change what the user hears.

## Reproduction

In `tests/test_ui_shell.cpp`, `audioDrop` has already imported one second of mono PCM on track 1 at bar 2. Insert the following checks after `geometry.grid = previousGrid;` at line 10768. At 120 BPM the two drops leave a one-second gap. The result should be one three-second clip including that silence. Run `adi_ui_shell_tests` with this temporary addition.

```cpp
    canvas.filesDropped(files, static_cast<int>(geometry.x(2 * bar2) + 3), audioY);
    root.frame();
    const auto pair = root.reader().findTrack(1)->clips;
    check(pair.size() == 2 && pair.front()->posTicks == bar2 && pair.back()->posTicks == 2 * bar2,
          "SC-178: two one-second WAV clips on one track with a one-second gap");
    if (pair.size() == 2) {
        auto &pick = geometry.selection;
        pick.track = 1;
        pick.toTrack = 0;
        pick.start = bar2;
        pick.end = 2 * bar2 + bar2 / 2;
        pick.clip = pair[0]->id;
        pick.pickedClips = {pair[1]->id};
        const auto joined = [&] {
            root.frame();
            const auto &onTrack = root.reader().findTrack(1)->clips;
            return onTrack.size() == 1 && onTrack.front()->posTicks == bar2 &&
                   onTrack.front()->lengthTicks == bar2 + bar2 / 2;
        };
        check(root.keyPressed(juce::KeyPress('j', juce::ModifierKeys::commandModifier, 0)) &&
                  joined() && root.command(AppCommands::Undo),
              "SC-178: Ctrl+J joins selected audio including the gap in one undo step");
        pick.clip = 0;
        pick.pickedClips.clear();
        check(root.command(AppCommands::ConsolidateMidi) && joined() && root.command(AppCommands::Undo),
              "SC-178: Consolidate joins the same audio time selection");
    }
    check(root.command(AppCommands::Undo), "SC-178: remove the second drop");
    root.frame();
```

The fixture and cleanup passed. The only two failures in 9,745 shell checks were the two SC-178 join assertions. The test ran in a temporary copy of the suite so the branch retains its passing tests.

## What the engine needs

- **A pre-effects source for the existing bounce job.** `src/adi/engine/session.cpp:1689–1696` already exposes `Tap::PreFx` through `offlineTapOutput`. But the bounce job takes `render::Source` (`src/adi/render/queue.hpp:32–35`). Its only legal taps are `PreFader` and `PostFader` (`src/adi/render/queue.cpp:252–253,1099`). `PreFader` maps to `PostFx`. Neither can capture material before the device chain.
- **Peak normalization with inverse clip gain.** The renderer can measure and normalize (`src/adi/render/normalization.hpp:12–21`). `clip_edit::prepareBounce` consumes the rendered file but drops the gain report. It needs to carry the inverse of `appliedGainDb` into `clip.setGain` in the replacement edit.
- **Warp inherited from the source pieces.** [ADR-0276 d1](https://github.com/arieladi/Adi/blob/dbcd1376eaeff5787d4205dae9472411b7f74131/adi_daw/docs/DECISIONS.md?plain=1#L22004-L22009) requires Warp on if any contributing piece was warped. `src/adi/material_commands.cpp:490` forces it off even when requested. `bounce` in `tests/test_material_commands.cpp:535` checks that existing Bounce behaviour.
- **One range edit for the selected tracks.** `prepareBounce` already supports a replacement interval, with crossing clips covered by `bounceInPlaceAndStale` at `tests/test_material_commands.cpp:562`. It handles one source per job and labels its requests “Bounce” (`src/adi/material_commands.cpp:467–502`). The window's Bounce in Place starts at zero (`src/adi/bounce_commands.cpp:326–337`). Consolidate needs one capture over the selected interval, one output per selected audio track, and one undo step named “Consolidate” with the devices left in place.

The command currently rejects audio in `AdiRootComponent::prepareMidiConsolidation` (`src/juce/ui_shell.cpp:3685–3703`). Enabling that command alone cannot supply these guarantees.
