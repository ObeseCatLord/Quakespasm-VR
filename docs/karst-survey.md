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

Take the super shotgun at staging. Left climbs to the upper gallery and right descends into the bedding passage. Defeat the glowing ogre and death knight in either order. Extraction is the beacon beyond the lower gallery. The east passage connects the galleries. A supply spur off the lower gallery holds armor, health and shells. Press F for a flare. The axe still digs. The console command `restart` starts the mission over.

The launcher uses its own game directory under the build output. Set `KARST_BUILD_DIR` to point to a different built engine or `KARST_ASSETS` to point to another local Workshop data directory. The assets directory needs `id1/pak0.pak` and `id1/maps/drgbox.bsp` from the existing Workshop setup. Stock Quake game code provides the monsters and pickups. The launcher disables the jetpack and assisted vault so the test exercises the swept floor.

## What to judge

From eye height, look for a distinct low entrance and reveal on one side, a climb and longer sightline on the other, and enough room to advance around the lower rock ribs. Try both routes out of staging and follow the east link between galleries. Note where the fight or supplies make you want to move, and where you lose track of extraction. The default is seed 1. Launch with `KARST_SEED=20 ./tests/play-karst.sh` to try a different cave profile. Seeds 1–80 vary the bedding spread, rise and walls while using the same graph. The [seed audit](karst-seed-audit.md) has the spawn, route and visibility results.

The shared integer sweep builds the base on the existing editable 16-unit field. The server chooses entity positions when it loads the map and owns mission progress. Compatible clients reconstruct the versioned base and verify its checksum before replaying terrain edits. This round uses the listen client. Remote join, cooperative respawn, save/load and encounter balance still need playtests.

## Verification

```sh
cc -O2 -std=c11 -IQuake tests/terrain_karst_fixture.c Quake/terrain.c Quake/terrain_ice.c -lm -o /tmp/terrain_karst_fixture
/tmp/terrain_karst_fixture
DRG_ARGS='+terrain_karst 1 +terrain_seed 1 +terrain_jetpack 0 +terrain_vault 0' tests/run-headless.sh tests/terrain_karst.gdb
```

The geometry fixture checks the walking grid in both directions between staging, galleries, supplies and extraction. The debugger script moves the player to the extraction point and uses normal QuakeC damage for target deaths. It checks the early visit and both kill orders, and compares the listen client's field with the server's before and after an edit.
