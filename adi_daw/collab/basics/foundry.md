# The Foundry

29 November 2026. Foundry D1 started. Source is ADR-0257 d7–10, ADR-0270, ADR-0271 and `docs/DREAM-INTAKE.md` §4 D1 and §7.

| Item | Branch and head | What changed | How it was proved | State |
|---|---|---|---|---|
| D1.1 session | `basics/foundry-chain` `d440fe98e` | One start consent for a uniquely owned folder, a stopped-transport heavy job, background cancellation, time and disk limits, and whole-folder Trash. The Window seat’s existing backup Trash adapter supplies the recycle-only native operation. | The headless strict build passed consent, admission, Stop, limits and Trash tests. Removing the post-consent directory check reproduced the folder-replacement failure. | PR requested. Native MSVC verification is tracked below. |

## Reservations

Reserve: the Foundry D1 plan row under DF-R2 and stable command IDs for Start Foundry, Cancel Foundry and Discard Foundry when the window work starts.

## For the director

A. The opening picture needs to show where the user starts a session and sees its destination, disk and time limits, and the single consent. I recommend showing the scope beside Start.

B. The job picture needs to place stopped transport, progress, Cancel and a budget stop. I recommend the shared background-job surface wherever that picture places it.

C. The Browser picture needs to place completed and partial sessions, playable sounds, each recipe, the kit, and Discard Session. I recommend a Foundry source with one group per session and a discard command on the group.
