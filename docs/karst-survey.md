# Karst Survey playtest

On the desktop with the Workshop build and its local game data:

```sh
./tests/play-karst.sh
```

The launcher records a first-person demo automatically. Quit normally to
finish it. For another attempt, quit and relaunch to get a separate recording.
The launcher prints the capture directory, with `playthrough.dem`, `console.log`
and `run.txt`. The manifest records the cave seed and hashes of the engine,
map and data packs. The console log includes the generated cave checksum and
mission messages. The demo captures the game state sent to the client,
including terrain edits, and the camera angles. It does not log keystrokes
or re-simulate the game from input.

To watch a run, start the same engine with the playtest game directory as
its base and user directory, then use
`playdemo karst-runs/<run-directory>/playthrough` at the console.

Recipe 4 is the default. It uses a generated ice gallery and winding approach
for the Works, followed by the LibreQuake court and ring. Press F for a flare.
The axe digs. On default desktop binds, 9 equips the Workshop grapple. The
mission prompts explain the targets and extraction. Use `KARST_RECIPE=3` for
the all-slice comparison, 2 for the swept campaign, or 1 for the original survey.

Use the same seed with different settings to compare the same portals and
encounter layout.

```sh
KARST_SEED=20 KARST_WARP=125 KARST_ROUGHNESS=120 KARST_FIT=8 ./tests/play-karst.sh
KARST_SEED=20 KARST_FIT=0 KARST_FRACTURES=0 KARST_ICE=0 ./tests/play-karst.sh
```

| Launch variable | Default | Range | Controls |
|---|---:|---:|---|
| `KARST_WARP` | 100 | 0–150 | Wall and ceiling displacement, in percent |
| `KARST_ROUGHNESS` | 100 | 0–150 | Bottom curvature and initial height variation, in percent |
| `KARST_FIT` | 6 | 0–12 | Local fitting passes on the primary walking runs |
| `KARST_FRACTURES` | 1 | 0–1 | Upper-wall joint cuts |
| `KARST_ICE` | 1 | 0–1 | Stalactites and stalagmites |

The server reads the matching `terrain_relief_*` cvars at map load and sends
the effective values with the seed and checksum. Changes at the console take
effect on the next map load. Compare passes with the same seed, starting with
the defaults, and expect some rough presets to need the grapple or digging.

Tune lighting at the Quake console during the run.

| Console variable | Starting value | Controls |
|---|---:|---|
| `r_terrain_ambient` | `0.045` in the recipe 4 launcher | Light level without a flare or lamp |
| `r_terrain_lamp` | `150` in the recipe 4 launcher | Reach of the eye lamp in Quake units |
| `terrain_flare_burn` | `75` | Bright and fading time in server seconds |
| `r_terrain_flare_radius` | `410` | Fresh flare light radius |
| `r_terrain_flare_strength` | `1` | Fresh flare light intensity |
| `r_terrain_flare_marker` | `0.23` | Minimum visibility of a spent flare |

Up to eight flares light the cave at once. The oldest lit flare becomes a marker
when that budget is full. The oldest marker is recycled after 64 throws. Co-op
desktop players can bind `workshop_flare` to use the shared Workshop flare stock.

The launcher uses its own game directory under the build output. Set `KARST_BUILD_DIR` to point to a different built engine or `KARST_ASSETS` to point to another local Workshop data directory. The assets directory needs `id1/pak0.pak` and `id1/maps/drgbox.bsp` from the existing Workshop setup. Stock Quake game code provides the monsters and pickups. The launcher disables the jetpack and assisted vault so the test exercises the walking routes.

## What to judge

In the generated Works, try entering behind the first ice blocks and taking
either side of the central rib. The east side climbs above the lower pockets.
Check whether you can read the floor without a flare, then revisit after one
burns down and see whether the marker helps distinguish the return route.

The comparison recipe uses a pillared works loop from `lq_e1m1`, a stepped court
from `lq_e1m2`, and a split ring from `lq_e1m3`. Swept rock tunnels cut
into their entrances, with graded approaches where the crop interrupts a
floor route. The recipe has 41 stock Quake monsters at normal skill. Most
spawn with Quake's ambush flag so one alerted enemy does not call the whole
room forward. The two marked targets still gate extraction.

The seed varies tunnel bends and boundary roughness and rotates the whole
layout, preserving the relationships between entrance, cover, and spawns.
The base field uses integer coordinates and the existing terrain checksum.

The included room fields contain world geometry only. No LibreQuake textures,
monsters, pickups, movers, or QuakeC are imported. To regenerate the samples
from an extracted [LibreQuake v0.09-beta Full release](https://github.com/lavenderdotpet/LibreQuake/releases/tag/v0.09-beta):

```sh
uv run --with numpy tests/bake-karst-slices.py /path/to/full Quake/karst_slices.inc
```

The include records the source BSP hashes and uses the
[LibreQuake asset license](librequake-slice-license.txt).

The shared integer sweep builds the base on the existing editable 16-unit field. The server chooses entity positions when it loads the map and owns mission progress. Compatible clients reconstruct the versioned base and verify its checksum before replaying terrain edits. This round uses the listen client. Remote join, cooperative respawn, save/load and encounter balance still need playtests.

## Verification

```sh
cc -O2 -std=c11 -IQuake tests/terrain_karst_fixture.c Quake/terrain.c Quake/terrain_ice.c -lm -o /tmp/terrain_karst_fixture
/tmp/terrain_karst_fixture
cc -O2 -std=c11 -IQuake tests/terrain_karst_campaign_fixture.c Quake/terrain.c Quake/terrain_ice.c -lm -o /tmp/terrain_karst_campaign_fixture
/tmp/terrain_karst_campaign_fixture 1 4 19 20 53 80
/tmp/terrain_karst_campaign_fixture --slices 1 2 3 4 20 53 80
DRG_ARGS='+terrain_karst 1 +terrain_seed 1 +terrain_jetpack 0 +terrain_vault 0' tests/run-headless.sh tests/terrain_karst.gdb
```

The geometry fixture checks the walking grid in both directions between staging, galleries, supplies and extraction. The debugger script moves the player to the extraction point and uses normal QuakeC damage for target deaths. It checks the early visit and both kill orders, and compares the listen client's field with the server's before and after an edit.
