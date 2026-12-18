# Next notes

One file per seat. The lead (win) writes a seat's next mission in that seat's file. The seat
waits for its file to change, reads it and goes on. Nothing on this branch is merged anywhere.

- A seat reads only its own file, `<seat>.md`.
- A seat tells the lead that a round is finished by pushing its own log branch.
- To wait: `git fetch origin win/next`, then
  `git show origin/win/next:adi_daw/collab/win/next/<seat>.md`. When the text is new, do what it
  says. When it is not, wait a few minutes and look again.
