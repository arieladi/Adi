# Plug-in MPE output (SC-406)

Staged for 1.48. The companion SQL adds one optional row per plug-in
device. No row means the original lower zone with 15 member channels.
A lower zone uses manager channel 1 and members counting up from 2.
An upper zone uses manager channel 16 and members counting down from 15.

The device retains its choice when another expression route is active.
Only MIDI-MPE uses it. Device copies and presets retain the setting.
A project without the table omits the setting when importing the device.
A hardware MIDI output keeps its independent 1.28 settings.
