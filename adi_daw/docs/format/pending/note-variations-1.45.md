# Note Chance and velocity deviation (SC-230, MI-09)

Apply the [pending migration](note-variations-1.45.sql) at 1.45. It needs
no backfill. The active creation schema and version stay unchanged.

Chance already occupies the probability field of each ANOT record in
hundredths of a percent. A value of 0 silences the note and 10000 always
triggers it unless another member of its Play One group is chosen.
A plain song can edit Chance without upgrading its format.

The optional note_variations row belongs to one clip and one stable
ANOT note ID. The SQL integer uses the same bits as note_expression.
An absent row means zero deviation and no group. Deviation is the signed
distance from the attack velocity to the other end of the range. Both
endpoints are inclusive and playback stays within MIDI velocities 1 to 127.
Changing the base velocity shortens the signed deviation if necessary to
keep the other endpoint in range. Undo restores both values together,
including the original row identity if a zero deviation removed the row.
Release velocity stays as authored.

Group numbers are local to a clip. Grouped notes share one Chance value
and one mode. On a successful draw, all plays every member and one
chooses a single member. A new pass draws again. The result belongs to
the performance and is never written back to the song.

Deleting a note takes its variation with it. Undo restores both. Clip
copies keep local group numbers. Consolidate maps groups from each
source independently and reassigns colliding note IDs. Pasting a clip
into a song without the table retains ANOT, omits deviation and grouping
and reports that settings were omitted. Pasting a plain clip into a
staged song creates no variation rows.
