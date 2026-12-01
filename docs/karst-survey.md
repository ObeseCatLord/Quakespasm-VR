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

The default recipe uses sections of three LibreQuake maps as destructible
rooms. Press F for a flare. The axe digs. On default desktop binds, 9 equips
the Workshop grapple. The mission prompts explain the targets and extraction.
Set `KARST_RECIPE=2` for the swept campaign and `KARST_RECIPE=1` for the
original two-gallery survey.

The launcher uses its own game directory under the build output. Set `KARST_BUILD_DIR` to point to a different built engine or `KARST_ASSETS` to point to another local Workshop data directory. The assets directory needs `id1/pak0.pak` and `id1/maps/drgbox.bsp` from the existing Workshop setup. Stock Quake game code provides the monsters and pickups. The launcher disables the jetpack and assisted vault so the test exercises the swept floor.

## What to judge

The map slices are a pillared works loop from `lq_e1m1`, a stepped court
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
