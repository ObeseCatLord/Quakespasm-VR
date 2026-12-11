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

## Underwater boards on the start map

Breaking the boards while standing on them releases the brush entity during
QuakeC execution. The installed build then rejected the player's remaining
ground reference as stale in the private movement path, disconnected the
local client, and brought up the console.

Entity removal now clears the ground reference and grounded flag for affected
players using private movement before the released slot can be reused. The
movement validator still rejects malformed references.

A desktop test broke the boards while standing on them. The installed build
disconnected with `stale ground entity`. With the fix, the boards were freed,
the client stayed fully signed on, and `mapname` remained `start`. The room
acoustics line is a normal map-load message.
