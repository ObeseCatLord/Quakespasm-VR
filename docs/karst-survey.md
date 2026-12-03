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

The launcher opens **Single Player → New Karst Cave**. Choose a seed, difficulty,
and 1–4 players, then select **Start expedition**. A host choosing more than one
player starts a listen co-op game. Peers join that host with the same build and
local Workshop assets. **Cave type** picks Glacier (recipe 7, the default) or
Vaults (recipe 6). Each type has its own pages for cave shape and for ice and
walls (glacier) or ice and floors (vaults). The menu keeps edits local until
Start.

Recipe 6, Vaults, adds **Vault height**, **Rock arches**,
**High bridges**, and **Ice joint strength** controls, each from 0–150%.
Zero disables that addition. Recipes 5 and 6 build all three combat galleries
from cave brushes. Seeds select the gallery connections, shift the tunnel mouths, and
vary the gallery shapes, bends, and side routes. The two marked targets still
gate extraction. Reaching it ends the run and opens the intermission with
elapsed time and monsters defeated. The entry and supply hub have no enemies. At normal skill
there are 41 monsters, including 12 lighter crawling fiends by default.

Press **F** for a flare, **F8** to rebuild the current seed with the current
console settings, and **F9** to go to the next seed. The axe digs. On default
desktop binds, **9** equips the Workshop grapple. `play-karst.sh` starts the
glacier cave described below; use `KARST_RECIPE=6` for vaults, `KARST_RECIPE=5` for the
fully generated baseline or 4 for the
single generated gallery, 3 for the all-slice comparison, 2 for the swept
campaign, or 1 for the original survey.

### Glacier cave, recipe 7

Recipe 7 replaces the brush campaign with a glacier cave: walls, floors and
roofs of ice. The mission has the same parts (entrance, a hub, three
galleries, a supply pocket and extraction), but each room is built from one
of six archetypes (open arena, split hall, stronghold, ring, long rift and
breakdown), and the hub is a two-tier moulin atrium with a helical ramp, a
balcony and windows into the tunnels around it. Tunnels between rooms bend,
change section and sometimes braid into two strands with ambush closets.
Rifts can carry a gallery behind their long wall. Fallen ice blocks are cut
into shards; the walls break into flat fracture facets and carry meltwater
scallops; icefalls, frozen pools, icicle clusters and hourglass columns grow
where the room's floor and roof call for them.

It is a port of an in-browser generator used to sketch the cave quickly; the
two are not seed compatible. Start it with `KARST_RECIPE=7` or
`+terrain_karst 7`; it is also the menu default. The relief settings
apply: warp and roughness scale the noise, **fractures** switches the facets
and **ice** the scallops. The feature mask picks the optional parts: graph
adds loops, drops and hub windows; galleries adds the rift galleries and
terraces; bends shapes the rooms; pockets adds alcoves and spurs; cover adds
blocks, landmarks and formations; bypasses braids some long tunnels on the
main route into two strands (only together with bends). Recipe 7 places pickups and enemies with the
recipe 6 navigation-checked search around each room's anchor.

### Change the next run from the console

```text
karst_features -bypasses -cover
terrain_karst_fiends 6
karst_rebuild
```

`karst_features` by itself lists the settings for the next map. Start from
`karst_features all` or `karst_features none`, then use `+` and `-` to mix
the individual features. For example, `karst_features none +galleries +cover`
keeps the gallery variants and the cover blocks. Use `terrain_seed 42` then
F8 to compare the same seed. Each rebuild logs its seed, graph, feature mask,
and terrain checksum in the console capture.

| Console feature | Bit for `KARST_FEATURES` | Changes |
|---|---:|---|
| `graph` | 1 | Seed selects the main gallery connections |
| `galleries` | 2 | Seed selects bowls, high ledges, and loops |
| `bends` | 4 | Long connectors take different doglegs |
| `pockets` | 8 | Side alcoves and high pockets |
| `cover` | 16 | Embedded fractured blocks inside galleries |
| `bypasses` | 32 | Parallel runs that split off and rejoin a hallway |

All six features are enabled at launch. `KARST_FEATURES=63 KARST_FIENDS=12`
selects the default mix. `KARST_FIENDS` accepts 0–24 and replaces the same
number of ordinary monsters. The marked targets keep their stock types.

For enemy movement, `terrain_karst_fiend_health` and
`terrain_karst_fiend_speed` are read on each map load.
`terrain_karst_ground_climb` defaults to zero for ordinary enemies. Increase
it to allow ledge jumps, or adjust `terrain_karst_ground_normal` to tune how
steep a slope they will step up. `terrain_ents` prints live positions and
ground-route distance to player 1. A distance of -1 means the ground planner
has no route. Crawlers use a separate planner.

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

Use `KARST_MENU=0` to launch scripted runs directly. Launcher settings prefill
the menu when it is open. The console log records the settings actually
used at each start or rebuild.

The server reads the matching `terrain_relief_*` cvars at map load and sends
the effective values with the seed and checksum. Changes at the console take
effect on the next map load. Compare passes with the same seed, starting with
the defaults, and expect some rough presets to need the grapple or digging.

Tune lighting at the Quake console during the run.

| Console variable | Starting value | Controls |
|---|---:|---|
| `r_terrain_ambient` | `0.045` in the recipe 4 or 5 launcher | Light level without a flare or lamp |
| `r_terrain_lamp` | `150` in the recipe 4 or 5 launcher | Reach of the eye lamp in Quake units |
| `terrain_flare_burn` | `75` | Bright and fading time in server seconds |
| `r_terrain_flare_radius` | `410` | Fresh flare light radius |
| `r_terrain_flare_strength` | `1` | Fresh flare light intensity |
| `r_terrain_flare_marker` | `0.23` | Minimum visibility of a spent flare |

Up to eight flares light the cave at once. The oldest lit flare becomes a marker
when that budget is full. The oldest marker is recycled after 64 throws. Co-op
desktop players can bind `workshop_flare` to use the shared Workshop flare stock.

The launcher uses its own game directory under the build output. Set `KARST_BUILD_DIR` to point to a different built engine or `KARST_ASSETS` to point to another local Workshop data directory. The assets directory needs `id1/pak0.pak` and `id1/maps/drgbox.bsp` from the existing Workshop setup. Stock Quake game code provides the monsters and pickups. The launcher disables the jetpack and assisted vault so the test exercises the walking routes.

## What to judge

Try two seeds with noticeably different gallery connections, then turn off
bypasses or gallery variants and rerun one of those seeds.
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
cc -O2 -std=c11 -IQuake tests/terrain_karst_campaign_fixture.c Quake/terrain.c Quake/terrain_ice.c Quake/terrain_glacier.c -lm -o /tmp/terrain_karst_campaign_fixture
/tmp/terrain_karst_campaign_fixture 1 4 19 20 53 80
/tmp/terrain_karst_campaign_fixture --slices 1 2 3 4 20 53 80
/tmp/terrain_karst_campaign_fixture --glacier 1 2 3 4 20 42 80
DRG_ARGS='+terrain_karst 1 +terrain_seed 1 +terrain_jetpack 0 +terrain_vault 0' tests/run-headless.sh tests/terrain_karst.gdb
```

The geometry fixture checks the walking grid in both directions between staging, galleries, supplies and extraction. The debugger script moves the player to the extraction point and uses normal QuakeC damage for target deaths. It checks the early visit and both kill orders, and compares the listen client's field with the server's before and after an edit.

For generator history, code pointers, and the bibliography, see the [engineering report](karst-engineering.md).
