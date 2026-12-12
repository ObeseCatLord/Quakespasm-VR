# Quakespasm VR

Quakespasm VR is a stable [vkQuake](https://github.com/Novum/vkQuake) fork focused
on VR play, mod compatibility, and multiplayer.

<p>
  <img src="docs/media/vr-gameplay.gif" width="360" height="360" alt="VR gameplay with tracked weapons">
  <img src="docs/media/vr-coop.gif" width="360" height="360" alt="VR co-op with tracked player models">
</p>

## Features

- OpenXR head and controller tracking with Vulkan single-pass stereo rendering.
- vkQuake graphics and multithreaded rendering/loading, with configurable
  lighting, shadows, ambient occlusion, MSAA, and texture filtering.
- Predictive ntcode
- A weapon wheel for VR, mouse, and gamepad play, with co-op respawn and teleport
  options
- Built-in VR weapon offsets for popular mods
- VRIK and support for custom avatars via .vrm support
- VOIP and spatialized audio
- Windows, Linux, and Steam Frame support
- Mod downloader/browser

## Installation

Download your platform's archive from [Releases](https://github.com/ObeseCatLord/Quakespasm-VR/releases)
Extract it

### Starting in VR

Start your headset's OpenXR runtime first (SteamVR, the Meta Quest/Oculus app,
Virtual Desktop, WiVRn or Monado), then launch the game: it starts in VR when
the runtime is running and a headset is connected, and on the desktop
otherwise. The console shows why if it stays on the desktop.

- `-openxr` always tries VR, even if SteamVR or Monado isn't running yet.
- `-novr` always starts on the desktop.

SteamVR and Meta Link need SteamVR or the Meta app set as the active OpenXR
runtime in their settings.


## Co-op Features

Streamlined co-op is enabled by default, with respawning supplies, friendly fire
disabled, shared keys, and teleporting to other players.

- `sv_coop_supply_respawn` defaults to `1` for ordinary ammo, health, and armor
  pickups. Set it to `0` to turn off supplemental supply respawn.
- `sv_coop_supply_respawn_time` sets the delay in seconds. The default is `30`.
- `sv_coop_classic 1` overrides the supply setting and blocks new supplemental
  respawns. Timers already scheduled can finish.

Mapper-controlled pickups, megahealth, and the mod's own timers follow native
rules. Saves made before this feature gain the new supply behavior on the next
map load.


### VR controllers

| Input | Action |
| --- | --- |
| Left stick | Move |
| Right stick left/right | Snap or smooth turn |
| Right stick click; Index right touchpad touch | Weapon wheel |
| Left trigger | Jump |
| Right trigger | Attack; point and select in menus |
| Left stick click | Run/walk modifier |
| Left application/menu button | Main menu |
| Right application/menu button | Next weapon |
| Left A button; left grip | Show scores |
| Right A button | Previous weapon |
| Right grip; Index right stick click | Use / alternate fire |
