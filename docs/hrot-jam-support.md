# HROT Jam VR support

HROT Jam is a Copper-derived Quake mod with shipped server and client QuakeC.
The engine uses its normal game search path, configuration chain and bindings
menu. The support uses three of the same integration points as the existing
mod families:

- Identify the HROT arsenal by its QuakeC functions and weapon model string.
  Supply the eight native impulses, pickup previews, inventory bits and ammo
  pools through the weapon-wheel profile. This also works under a renamed game
  directory. The gold sickle still shares the regular sickle's slot.
- Match the held meshes by geometry. The 15 calibration rows use the equipped
  frame's grip, scale and barrel or action point, including alternate centered
  meshes. User calibration remains available through the normal overrides.
- Keep the mod's CSQC HUD and its standard and modern layouts. Give the modern
  layout at least 640 logical pixels of width on the VR hand panel so its
  separated sections and wider scoreboard layout fit. Desktop keeps its
  existing canvas. The shipped binding list supplies the weapon names to the
  controls menu. Jump, attack and the wheel use the usual OpenXR controls.

## Start map investigation

The installed release stayed on `start` (Kiss Me Gilbert) in isolated desktop
and simulated OpenXR runs using the local global configuration. Both logged
`Room acoustics: 9897 world triangles, building CPU scene off-thread` before
continuing play. The reported exit was not reproduced, so no level transition
or acoustics workaround was added. A log from the failing run would show whether
the process stops or an authored map transition takes place.
