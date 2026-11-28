# Export and background render safety

Work started on 28 November 2026 on `basics/export-safety-chain`. The baseline includes the export session's pinned-project and named second-load work through `e7623bee3`. The director's new ruling governs the user Export workflow. Background rendering remains under test for proposal jobs.

| Job | What is being checked | State |
|---|---|---|
| A | Stop playback, make Export modal, restore replaced files after cancellation, and name the completed file or any blocking device or track. | In progress |
| B | Pin one input snapshot, require explicit acceptance, reject stale or real-time-dependent results, and measure playback under contention. | In progress |
