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
- Mods download from the server when you join, with a progress bar
- Updates from the options menu

## Installation

Download your platform's archive from [Releases](https://github.com/ObeseCatLord/Quakespasm-VR/releases)
Extract it

### Mods

Put a mod's folder beside `id1`, or in a `mods` folder beside it
(`mods/<mod>/pak0.pak`). Both work the same everywhere: in the mods menu, with
`-game <mod>` and on servers. If a mod is in both places, the one beside `id1`
wins. Mods the game downloads go to `mods`.

### Updating

*Options > Game Update* shows whether GitHub has a newer release, installs it
and restarts the game. The download is checked against the SHA-256 GitHub lists.
Settings, saves and mods are kept. It works for a copy unpacked from a release
archive; otherwise the page links to the download. `cl_updatecheck 0` turns off
the check made when the options menu opens.

### Starting in VR

Start your headset's OpenXR runtime first (SteamVR, the Meta Quest/Oculus app,
Virtual Desktop, WiVRn or Monado), then launch the game: it starts in VR when
the runtime is running and a headset is connected, and on the desktop
otherwise. The console shows why if it stays on the desktop.

- `-openxr` always tries VR, even if SteamVR or Monado isn't running yet.
- `-novr` always starts on the desktop.

SteamVR and Meta Link need SteamVR or the Meta app set as the active OpenXR
runtime in their settings.


## Mods from the server

When you join a server, the game compares the server's mod with yours before it
connects. You take no player slot while downloading.

- A mod you don't have is downloaded to `mods` and then joined.
- If your copy differs, the server's version is stored separately and used only
  on that server. Your own files don't change. You can also join with your own.
- Canceling keeps what has arrived, and the next join continues from there.
- A server running a newer version of the game shows a warning first, with the
  choice to update, join anyway or cancel.

Both sides can turn it off, in *Options > Game* or in the console:

| Setting | Default | |
| --- | --- | --- |
| `cl_allowdownload` | `1` | Download mods from servers |
| `sv_allowdownload` | `1` | Offer the running mod to players |
| `sv_downloadrate` | `4096` | Upload limit in KB/s for all downloads together, `0` for none |

Servers never offer Quake or its mission packs, programs, saves, or the
`server.cfg` and `autoexec.cfg` files. Players need UDP access to the server's
normal port only. Older servers and clients still work together with new ones,
without downloads.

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
