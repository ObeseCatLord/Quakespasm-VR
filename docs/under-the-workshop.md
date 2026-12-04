# Under the Workshop: diggable cave prototype

Branch `drg-terrain`. A Deep Rock Galactic style cave inside the engine: a generated, fully
diggable ice cave that Quake's weapons, monsters and physics work in. Working title for the
total conversion: "Under the Workshop" (a tunnel is found under Santa's workshop).

This is a prototype. The cave is networked (seed plus op log, see below), but nothing has been
run in a headset or tested with a remote client yet.

## New to try (all merged here, each first pass and untuned)

From a `nix develop` build in `build-drg` with `run/` as the basedir:

- `tests/drg-worm.sh`: one ice worm and no other monsters. G forces a hunt, X toggles an x-ray of
  the worm inside the rock. Fight it and follow its tunnels.
- `tests/drg-ice.sh`: falling ice. P builds an icicle on the ceiling where you aim, C cuts its root
  (rockets on the root work too); the piece falls as a rigid body, crushes monsters and freezes
  back into the cave. Any dig that cuts a piece of ice loose does the same.
- `tests/drg-lava.sh`: take out the lava sprayer (`-`, or scroll past the platform gun) and hold fire to
  hose particle lava that runs downhill, pools and melts the ice; F8 cycles the lava look.

Sections below: "Ice worm", "Falling ice", "Particle lava".

## Run it

1. Compile `tests/maps/drgbox.map` with `qbsp` from ericw-tools and put `drgbox.bsp` in
   `<basedir>/id1/maps/`. The map is only a sealed box with a player start, weapons, ammo and
   25 vanilla monsters.
2. `vkquake -basedir <basedir> -novr +map drgbox +bind f terrain_flare`

Any map whose name starts with `drg` gets a cave: the server generates it over the whole map
before the entities spawn, then moves the player start, items and monsters onto the cave floor.

- Axe: digs, with a hit sound and a puff of chips.
- Rocket and grenade explosions (anyone's): dig.
- Hold jump in the air: jetpack (a stopgap for traversal).
- Hold jump against a ledge: vault onto it.
- `terrain_flare`: throws a bouncing light.
- Four fiends crawl on floors, walls and ceilings, hunt by a flow field along the surfaces, and jump the last gap.
- Vanilla monsters walk a route through the cave to the player they are chasing.

`tests/drg-desktop.sh` does step 2 from a `nix develop` build in `build-drg` with `run/` as the
basedir, and binds the keys below.

### Looks

Four looks for the cave, switched live. They are variants to choose between, not a final design.

- F7 (`terrain_style next`, or `r_terrain_style 0`-`3`): 0 the original untextured ice,
  1 workshop (snow, trees, presents, strings of lights), 2 glacier (veined blue ice, fog),
  3 Agartha (dark masonry, glowing glyphs, plinths and statues).
- F8 (`toggle r_terrain_props`): props and their lights on or off.
- F6: flare.
- `terrain_ice 0` then a map restart: the cave without ice pillars, icicles and floor stubs.

The textures are generated in code (`Quake/r_terrain_tex.c`). The prop models are not in the
repository: they come from the Twisted Christmas Jam 2022 pack (which includes Arcane
Dimensions). With your own copy of it,
`uv run --no-project python -I tests/link-tcj-props.py <tcj dir> <basedir>/id1` puts the models
the styles use where the engine finds them. Without them the looks still work, with no props.

### Ice worm (first pass)

On by default in every cave (`terrain_worm 0` turns it off); `tests/drg-worm.sh` runs it alone with
the x-ray on. `terrain_worm_scale` (2) sets its thickness. A segmented worm (shambler head, greybox
body) burrows through the rock, digging a tunnel, and every few seconds hunts: it bursts out near a
player, arcs through the cave and dives back in. `terrain_worm_hunt` forces a hunt,
`r_terrain_worm_xray 1` draws its chain as lines through the rock (X in the runner, which also
starts with no other monsters), `terrain_worm_info` prints its state, `terrain_worm_hurt <segment> <damage> [qc]` damages a segment.
Tuning cvars start with `terrain_worm_` (`aim_height`, `hunt_speed`, `launch`, `telegraph`,
`dig_radius`, `dig_step`). Code: `Quake/sv_terrain_worm.c`. Before it bursts, the spot flashes
faster and faster, a thunder boom marks the onset and a stone-grinding rumble builds, dust and
pebbles spill from the spot and trickle from the ceiling over the player, and the surface cracks
about half a second before the burst. The warning is placed where the worm will actually break
through the surface, with the timing predicted from the worm's own steering, not at the spot it
planned; `terrain_worm_warnfx 0`
gives the old warning (light and repeating thunder, at the planned spot). Unproven so far: hits from real weapons, whether a player fits through its tunnels
everywhere, and it rarely touches the player at the default aim height.

### Falling ice

Cutting an icicle or pillar off its root (any dig, including a rocket) floods the solid samples
around the cut. A piece that is not joined to the rest of the cave within a bounded search becomes
a rigid body: it is removed from the field (a `detach` op in the op log), meshed once, and simulated
at a fixed 144 Hz as a 64-point shell against `Terrain_SampleWorld` with restitution, friction,
sleep and a cap of 16 bodies. When it sleeps it is stamped back into the field as solid at a
quantized pose (a `stamp` op), so replaying the log reproduces the same field. Both ops go to
clients in the op stream like digs (a stamp's packed orientation rides in the four bytes a disk
uses for its normal and thickness), so the client's copy loses the piece and gets it back at the
same pose; the moving body itself is drawn from server memory (listen server only). A moving body hurts
monsters through `T_Damage`. Commands: `terrain_ice_pillar [length]` (build an icicle where you
aim), `terrain_ice_cut`, `terrain_ice_dummy`, `terrain_ice_ramp`, `terrain_ice_toss`,
`terrain_ice_cam`, `terrain_ice_info`, `terrain_ice_verify`, `terrain_ice_bench`. Cvars
`terrain_ice_*` (`bodies`, `restitution`, `friction`, `damage`, `max`, `shell`, `sleep`).
Test: `tests/terrain_ice.gdb`. Code: `Quake/sv_terrain_ice.c`, `Quake/terrain_ice.c`.

### Particle lava (first pass)

`tests/drg-lava.sh`: hold L to spray. A pool of up to 4096 particles (`terrain_lava_cap`) simulated
on the server, one fixed 1/72 s step per frame at most: pairwise viscosity, double-density
relaxation (Clavet et al. 2005) on a hash grid, collision with the terrain field, friction and a
short cling so lava hangs on walls and then drips. Each particle has heat: it cools (faster on
terrain), thickens as it cools and freezes when cold. Heat spent on contact fills a counter per
terrain cell; a full counter digs ONE sphere through `SV_Terrain_Edit`, at most
`terrain_lava_ops_rate` (4) per second per emitter stream. Frozen particles piling up in a cell
leave a fill (dark rock). Hot particles are drawn as fullbright blobs coloured by heat, and up to 8
dynamic lights follow the hottest clusters.

Commands: `+terrain_lava` / `-terrain_lava`, `terrain_lava_emit x y z vx vy vz rate seconds [spread]`,
`terrain_lava_clear`, `terrain_lava_stop`, `terrain_lava_info` (counts, max speed, mean neighbours,
step cost split into neighbour search, relaxation and terrain), and test helpers
`terrain_lava_block n x y z` and `terrain_lava_trench x y z dirx diry length radius`. Cvars start
with `terrain_lava_` (`cap`, `density`, `stiffness`, `near_stiffness`, `cohesion`, `viscosity`,
`friction`, `stick`, `cooling`, `contact_cooling`, `melt`, `ops_rate`, `damage`). Code:
`Quake/sv_terrain_lava.c` (simulation, compiles alone with `-DLAVA_STANDALONE`),
`Quake/r_terrain_lava.c` (drawing and lights). Offline check:
`gcc -O2 -std=c11 -IQuake tests/terrain_lava_fixture.c Quake/terrain.c Quake/terrain_ice.c -lm && ./a.out` prints
`TERRAIN_LAVA_FIXTURE_PASSED`; in the engine, `tests/terrain_lava.gdb` and `tests/terrain_lava_melt.gdb`.

#### Look, lights, steam, sleeping (second pass)

Styles: `r_terrain_lava_style 0..3` or `terrain_lava_style next` (prints the name; `terrain_lava_style info`
prints quad counts and the frame GPU time): blobs (shaded spheres), goo (big merged bodies, dithered
edge), chunky (pixel-art discs, six palette steps, world-locked texels), crust (cooling plates with glowing
cracks). Hot glow sprites are additive, steam is a soft premultiplied puff; both skip depth writes.
Lights: at most 8, orange-red, scale with heat and particle count, smoothed over time; brightness is
`r_terrain_lava_light` (0 = off). Steam: `r_terrain_lava_steam` (0 = off, 1 = default) where lava melts or
digs ice; puffs are big and soft, rise 60 to 120 units and fade over about 2 s, capped at 900
(`r_terrain_lava_steam 2` doubles the amount). The default style is chunky (`r_terrain_lava_style 2`). Sleeping: `terrain_lava_sleep 1` lets settled
particles stop being simulated (they wake when an awake neighbour moves fast or the terrain changes
nearby); `terrain_lava_crust` sets surface cooling. Look test: `tests/terrain_lava_look.gdb`.
Not done: collision with map brushes and entities, a fluid surface, netsync (draws from server
memory, listen server only).

### Spider crawlers

The crawler code drives any walking monster the loaded `progs.dat` has. With the same jam pack
as a mod directory (`<basedir>/tcj`):

    vkquake -basedir <basedir> -novr -game tcj +terrain_crawlers 10 \
      +terrain_crawler_types monster_spider:0.6:15:1.3,monster_spider:1:40,monster_spider:1.8:150:0.8,monster_spider:3:500:0.6 \
      +map drgbox +bind f terrain_flare

Each entry is `classname:scale:health:speed multiplier`; the list is cycled over the crawlers.
Put these arguments before `+map`: the crawlers are made while the map loads.

## The workshop tools

Engine-side, so they work with a stock `progs.dat`: a tool takes the weapon's place on screen
while it is out and holds the progs' own weapon back; ordinary weapon impulses put it away (and
the progs switch weapon in the same command). The mouse wheel (Quake's next and previous weapon,
impulses 10 and 12) runs on past Quake's last usable weapon to the grapple, then the platform
gun, then the lava sprayer, then back round to the axe, and the reverse going the other way. The tools and their order
are one table in `Quake/sv_workshop.c` (`ws_tools`); `workshop_info` prints each player's tool
and weapon.

- **Platform gun** (`impulse 70`, key `0`), after the Engineer's in Deep Rock Galactic. Its numbers come
  from the game's own weapon and projectile assets (`WPN_PlatformGun`, `PRJ_PlatformMaker`),
  scaled to Quake: 4 a magazine, 16 carried, one shot a second, 2 second automatic reload, the
  shot flying at 4000 cm/s (1250 units/s) under half gravity, the platform forming a quarter
  second after it lands. Here the shot is a blob of gingerbread dough: on the cave or the map it
  spreads into a flat gingerbread disk (`TERRAIN_OP_DISK`, a networked terrain op, so it is
  ground like any other and the monsters' routes use it); on a monster or player it shatters
  and hurts them. Anyone a growing platform would bury is lifted onto it. Reserve comes back
  slowly (`workshop_platgun_regen`).
- **Festive grapple** (`impulse 71`, key `9`): hold fire to throw a gold star hook on a string of
  Christmas lights; once it bites, it pulls you in, letting go reels it back. Its behaviour
  follows the grapple in Dissolution of Eternity; the models are new.
- **Lava sprayer** ("molten candy", `impulse 72`, key `-`): a candy-striped hose gun with a glass tank
  of glowing lava. Hold fire to spray the particle lava (see "Particle lava") from the view, or from
  the weapon hand in VR (the hand pose in the usercmd; not tried in a headset). It uses the lava
  file's own emitter, one per player (`SV_Terrain_LavaSpray`), so any client's sprayer works on the
  server; drawing the lava is still listen-server only. The tank shows as the ammo count in percent: it
  drains at `workshop_lava_drain` (12) a second while the nozzle is open (about 8 s from full),
  starts refilling at `workshop_lava_refill` (5) a second after `workshop_lava_delay` (1 s) shut, and
  after running dry will not spray again until it is back to `workshop_lava_restart` (20) percent.
  The nozzle backs off when its eye is against rock. The stock `+terrain_lava` debug bind still
  works and needs no tool or tank. The HUD's ammo icon is whichever ammo type you hold, as for the other
  tools. Its view model (`v_lavagun.mdl`) is built by `Misc/workshop_assets/gen` like the others.
- **Desktop keys**: `9` the grapple, `0` the platform gun and `-` the lava sprayer (`-` was Quake's
  screen-size-down key; `sizedown` is still a console command) (weapon slots after Quake's 1-8; press
  again or pick any weapon to put the tool away), `F` throws a flare (`workshop_flare`, from the
  same flares a VR wrist carries, four that come back over time). New configs get these from the
  engine's `default.cfg`; on the first workshop map the client also binds whichever of the four
  keys are free (or hold Quake's no-op `impulse 0`, or for `-` the stock `sizedown`) and says so in the console;
  `cl_workshop_binds 0` leaves keys alone.
- **VR**: flares ride on the weapon hand's wrist and are taken with the other hand's grip and
  thrown by letting go, at the hand's own speed (as the VRG mod for Deep Rock does); the grapple
  sits in a holster on the right hip, drawn by gripping there with the weapon hand and put back
  by letting go. 

Assets: `Misc/workshop_assets/` holds the concept sheets, the Blender sources and
`mdltool.py`, which builds the Quake models into `Misc/vq_pak/progs/workshop/` (the engine's
own pak). Without them the tools fall back to stock models.

## The cave's own enemies

Made in the engine from the running progs' own monsters (no QuakeC); `terrain_saucers` and
`terrain_yetis` of them are added to a drg* map, well away from the start.

![The yeti and the saucer in the debug arena](images/enemies/yeti.png)

- **Saucer** (an Agarthan Hyperborean flying saucer; model and skin from a generated concept,
  `Misc/workshop_assets/saucer`): the progs' scrag in a saucer's body, flying and fighting like
  Arcane Dimensions' sentinel drone. It fires laser bolts from its belly turret at the sentinel's
  speeds (575 + 75 a skill level, a quarter faster), aimed at the target's body and leading it;
  each does `terrain_saucer_laser` damage. It has `terrain_saucer_health` health and chases a
  scrag's chase `terrain_saucer_speed` times quicker; out of sight it flies the cave's air routes
  (the crawlers' flow field) `terrain_saucer_hunt` times quicker, so it keeps up with whoever it
  chases. Shot down, it blows apart into hull plates. Its sounds are AD's sentinel's (shipped
  unmodified in the engine's pak under `sound/sentinel/`, with AD's readme beside them, as its
  licence asks; they are Arcane Dimensions' assets, by its authors, free to share at no charge with
  credit, not for commercial use), and the enforcer's laser.
- **Yeti**: the progs' shambler in a white and ice-blue fur coat (a skin painted for the
  shambler's UV layout, `Misc/workshop_assets/yeti`, applied to the player's own shambler model
  when it loads: no id data is shipped), fighting like Dawn of the Machine's blood shambler:
  `terrain_yeti_health` (2000) health, half damage from explosions, and each smash throws a fan of
  11 snowballs, each claw a 3 x 3 block of 9 (9 damage each). It never casts lightning: its ranged
  attack is the smash, which from afar hurls one big snowball (30 damage). Snowballs that land on
  the cave or the map leave snow there as terrain fill ops (`terrain_yeti_snow`, radius 10, more for
  a big one), so drifts build up where a yeti fights; they are networked and walkable like any
  other ground. A volley landing in a heap makes one drift, snow never lands on a player or
  monster, and a map takes at most `terrain_yeti_snow_max` (400) drifts, since every one is
  replayed to joining clients.

Debug: `terrain_spawnenemy <saucer|yeti> [distance]` or `<saucer|yeti> x y z [yaw]`,
`terrain_clearmonsters [all]`; `terrain_ents` ends with what the enemies have fired.

The debug arena `tests/maps/drgarena.map`: maps named drgarena* get a flat terrain arena (floor at
height 0, terrain walls 1024 units out, ceiling at 768) instead of a cave, and nothing is placed at
random, so tests do not depend on the cave's layout.

## Hyperborean ruins

Now and then a generated cave holds a building of the far north (`Quake/sv_ruins.c`):

- **From Mjolnir's fourth episode:** a round hall under a conical, snow-capped roof, a stave gate
  crowned with spires, and a spired lantern shrine. They are cut out of the Nordic hill fort of
  `mj4m2`, decompiled, cleaned of the fort's rock and scaled to fit a chamber.
- **Modelled for this mod:** after a painting of a Hyperborean city of pale stone: a stepped
  pyramid with a walkable stair and a shrine on top, a snow-domed stupa, and a tiered tower under
  an onion dome.

Each is a small brush model (`maps/hyperborea/*.bsp` in the engine pak) on a server entity, so it
collides, is networked with the map, and is saved like any entity:

- **Placement:** while a drg* map loads, from its own stream of the seed, after the map's own
  monsters and items are placed, so those land where they always did. The crawlers, saucers, yetis
  and props placed after it see the room dug for a building and keep out of it, so in a seed that
  gets ruins they move. With `terrain_ruins 0` nothing changes. The spot is the floor spot whose
  box the cave fills least, with floor under most of its footprint, well clear of the start and
  the map's things.
- **Room:** the cave is dug back where it still fills the box, with ordinary logged dig ops, so
  every client sees the same room. The digs stay inside the region and away from the map's brushes,
  and never reach below a building's foundation. Props are never drawn inside a building.
- **Saved games:** after a load, the list of buildings (for routes and spawns) is made again from
  the saved entities.
- **Routes:** walking routes and the crawlers' air routes treat the buildings as solid, and
  monster and item spots stay out of them. This holds on both the generator's and Karst's maps.
- **Heading:** buildings keep the one they had in their map, because rotated brush models collide
  only with the extension code path.

Viking statues come with them, as props like the Christmas trees (`r_terrain_props.c`, any styled
cave, client side): a kneeling horned warrior on his great axe and a stone raven, larger than life.
There are none to two a cave, and one to three in the glacier, each with a cold light there.

How the pieces were made, and who made what they came from: `Misc/hyperborea_assets/README.md`.

Debug: `terrain_spawnruin <hall|gate|shrine|pyramid|stupa|tower> [distance] | <kind> x y z` puts one down (no
digging); `terrain_viewruin <n> [variant]` moves the player to where ruin n is seen whole;
`terrain_ents` ends with each ruin and whether a player-sized move into it stops on it.

## Festive dressing

With `terrain_festive 1` (the default) a drg* map is dressed for Christmas, in the colours of the
red-and-green Hyperborean city it was drawn after (`Quake/festive.c`, the robots in
`sv_enemies.c`, the seals' props in `r_terrain_props.c`). `terrain_festive 0` leaves the cave as it
was: no robots, so nothing placed later moves.

![Elves and Santa's robots in the debug arena](images/festive/lineup.png)

- **Elves:** the progs' grunts, enforcers and ogres wear elf costumes and pointed hats. The models
  are made when they load, from the player's own `soldier.mdl`, `enforcer.mdl` and `ogre.mdl`, so
  nothing of id's is shipped:
  - **Costume:** a repaint of the clothes only, generated with an image model on each model's own
    skin layout. Only the repainted pixels ship (`progs/workshop/elf_*.lmp`, 255 where the player's
    own skin shows through). A mod's grunt with another skin keeps its clothes.
  - **Hat:** new geometry, a felt cone with a fur band and a pompom (`elf_hat_red.lmp`,
    `elf_hat_green.lmp`). It sits on the head of the standing frame and is carried through every
    frame by a best rigid fit of the head's vertices, so it stays on through running, pain and
    death.
  - The progs' own animations and AI are untouched.
- **Santa's robots:** `terrain_santabots` (2) of them are added to a drg* map with the saucers and
  yetis, each the progs' enforcer in one of three bodies, chosen from the seed. Each body is
  repainted with Christmas colours and a hat, and its frames are laid out in the enforcer's order
  so the enforcer's animations play on it:
  - **Floyd**, Arcane Dimensions' walking robot (from Rubicon 2): 400 health.
  - **A two-armed walker mech** from the Keep's models. It only had walk frames, so recoil, a
    shudder for pain and toppling over for death were made for it. 700 health, a 64-unit box.
  - **An elf on Arcane Dimensions' Centurion hover disc**: 160 health; it keeps the enforcer's
    voice.

  They fire a burst of three bolts where the enforcer fires one; the machines beep and clank
  instead of shouting. `terrain_santabot_health` (400) scales them all.
- **The seal:** the Thunderbolt becomes a glowing Baikal seal pup held in both hands
  (`progs/workshop/v_seal.mdl`, made in this repository). It wriggles while held, squirms while it
  fires, and fires the lightning from its eyes as two magenta beams. The beam is the player's own
  `bolt2.mdl` in greys, tinted as it is drawn, since the Quake palette has no strong magenta. It
  squeals when it starts firing and barks now and then. Other players see their lightning in
  magenta from their bodies, as before.

  ![The seal firing](images/festive/seal_firing.png)

- **Seals in the caves:** props, like the Viking statues: a carved stone seal on a plinth, a
  glowing ice seal on a pedestal of runes, and a stele carved with a mural of seals firing beams
  from their eyes. There are one or two a cave, and two or three in the glacier.

  ![The mural](images/festive/mural_front.png)

How the pieces were made, and who made what they came from: `Misc/festive_assets/README.md` and
`Misc/hyperborea_assets/README.md` (the seal props).

Debug: `terrain_spawnenemy robot0|robot1|robot2` puts down Floyd, the walker or the hover-disc elf;
`terrain_spawnenemy monster_<name>` puts down any progs monster as it is (an elf, for the grunts).
With `developer 1` the seal props print where they stand.

## Where things are

| File | What |
| --- | --- |
| `Quake/terrain.c`, `terrain.h` | Sparse signed-distance field (16-unit cells, 32^3 chunks), cave generator, surface-nets mesher, swept-box collision against triangles made on the fly, and the walking navigation grid (32-unit cells a body can stand in, joined where the climb is at most 45 degrees, plus drops of up to four cells off a ledge and, when allowed, jumps of a few cells up onto one; a weighted flood, so routes keep to the floor where they can). No engine dependencies; `tests/terrain_fixture.c` builds it alone. |
| `Quake/sv_ruins.c` | Hyperborean ruins: the buildings, their placement, the room dug for them, and their part in walking routes. |
| `Quake/festive.c` | Festive dressing: the elves (made as their models load), the seal Thunderbolt, its eye beams and barks. |
| `Quake/sv_workshop.c`, `cl_workshop.c` | The workshop tools: server side (tool table, wheel and keys, platform gun, grapple, flares) and client side (key binds, light strings, VR wrist and holster). |
| `Quake/sv_terrain.c` | Server side: owns the region and the op log, entity placement, axe, jetpack, vault, explosion digging, flares, crawlers and their flow field, and walking routes for ordinary monsters. The grid follows the op log and marks cells inside the map's brushes closed. Each chased player has a near field (about 1900 units of walking around them, flooded again the same frame they move or the cave changes) and a whole-cave far field refreshed every second or two, one such flood a frame; the most chased player gets the larger near area and the faster refresh, so the pack keeps after whoever it is chasing. |
| `Quake/cl_terrain.c` | Client side: the client's own copy of the cave, generated from the seed the server sends and kept up to date by replaying its op stream. |
| `Quake/r_terrain.c` | Client side: meshes the client's copy on worker threads and draws it (CPU vertex lighting plus the client's dynamic lights, cached per chunk). |
| `Quake/r_terrain_tex.c`, `r_terrain_props.c`, `r_terrain_style.h`, `Shaders/terrain.*` | The looks: generated texture atlas, box-projected nearest-sampled shading, props and light strings placed from the seed. |
| `Quake/world.c`, `pmove.c`, `sv_move.c`, `sv_phys.c`, `pr_cmds.c` | Small hooks: traces, point contents, player movement, monster steps and `movetogoal` routes, explosion sniffing. |

## Design rules so far

- **The server owns the terrain.** State is seed + size + origin + an ordered list of ops
  (`SV_Terrain_OpLog`): dig and fill spheres, gingerbread disks, and the falling ice's detach and
  stamp. Every change goes through `SV_Terrain_PushOp` (`SV_Terrain_Edit` for spheres,
  `SV_Terrain_Disk` for disks). The generator and the
  ops are integer and deterministic: the seed-1 hash in the fixture is the same under gcc and
  clang at any optimisation level. A client that has the seed and the op log has the cave.
- **The client has its own copy.** A spawned client of this engine (the pinned QSVR protocol) is
  sent `//terrain_init` (seed, origin, size, ice, walk slope) and then every op in order as
  `//terrain_ops <first index> <bytes per op> <hex>`, hidden stuffed commands on the reliable
  channel. It generates the same cave and replays the ops (`cl_terrain.c`); drawing, props and
  the client's player prediction use that copy (`terrain_client`), the server's traces and player
  move use `terrain_active`. A listen server's own client takes the same path. `terrain_clhash`
  prints both hashes when one process runs both.
- **No QuakeC changes.** Everything works with a stock `progs.dat`: abilities read buttons and
  weapon fields, explosion digging watches the `TE_EXPLOSION` broadcasts, crawlers are spawned
  through the progs' own `monster_demon1` function.

## Cvars and commands

| Name | Default | |
| --- | --- | --- |
| `terrain_seed` | 1 | cave seed for drg* maps |
| `terrain_axedig`, `terrain_jetpack`, `terrain_vault` | 1 | abilities |
| `terrain_axefx` | 1 | axe bites play a hit sound and throw chips; 0 is off |
| `terrain_blast` | 64 | radius an explosion digs; 0 is off |
| `terrain_slope` | 0.55 | least walkable floor normal z on terrain |
| `terrain_monsterstep` | 1 | slope-tolerant monster steps |
| `terrain_pathfind` | 1 | walking monsters chasing a player follow a route through the cave; 0 is the stock chase |
| `terrain_monsterclimb` | 3 | 32-unit levels a walking monster may jump up onto a ledge on its route; 0 is none |
| `terrain_crawlers` | 4 | crawlers added at map load |
| `terrain_crawler_sense`, `terrain_crawler_speed` | 900, 210 | |
| `terrain_crawler_nav` | 2 | 0 straight at the enemy, 1 flow field through open air, 2 along surfaces |
| `terrain_crawler_pounce` | 360 | a stalled crawler jumps at a visible enemy within this range; 0 is off |
| `terrain_crawler_types` | `monster_demon1:1:60:0.5` | comma list of `classname[:scale[:health[:speed]]]`, cycled over the crawlers. With a mod that has one, e.g. `-game <mod> +terrain_crawler_types monster_spider:0.6:15:1.3,monster_spider:3:500:0.6` |
| `terrain_ice` | 1 | ice pillars, icicles and floor stubs in new caves |
| `r_terrain_style`, `r_terrain_props` | 1, 1 | look 0-3 and its props |
| `terrain_saucers`, `terrain_yetis` | 2, 1 | the cave's own enemies added to a drg* map |
| `terrain_saucer_health`, `terrain_saucer_speed`, `terrain_saucer_hunt`, `terrain_saucer_laser` | 150, 1.7, 2.6, 15 | |
| `terrain_yeti_health`, `terrain_yeti_snow`, `terrain_yeti_snow_max` | 2000, 10, 400 | |
| `terrain_ruins`, `terrain_ruins_max` | 0.4, 2 | chance a generated cave holds ruins, and the most buildings in one |
| `terrain_festive` | 1 | elves, the seal Thunderbolt, seal props and Santa's robots on drg* maps |
| `terrain_santabots`, `terrain_santabot_health` | 2, 400 | Santa's robots added to a drg* map (with `terrain_festive`), and their health (Floyd's; the walker has 1.75 times it, the hover-disc elf 0.4) |
| `workshop_tools` | 1 | the platform gun, grapple and lava sprayer on drg* maps |
| `workshop_platform_radius`, `workshop_platform_thickness` | 60, 20 | platform size |
| `workshop_platgun_speed`, `workshop_platgun_damage`, `workshop_platgun_regen` | 1250, 40, 10 | |
| `workshop_grapple_speed`, `workshop_grapple_pull`, `workshop_grapple_range` | 1100, 620, 1600 | |
| `workshop_lava_drain`, `workshop_lava_refill`, `workshop_lava_delay`, `workshop_lava_restart` | 12, 5, 1, 20 | lava sprayer tank: percent per second used and refilled, seconds shut before refilling, percent needed to restart after running dry |
| `workshop_flares`, `workshop_flare_regen` | 4, 15 | flares a VR wrist carries, seconds per flare back |
| `vr_workshop_holsters`, `vr_workshop_throw_scale`, `cl_workshop_lights`, `cl_workshop_binds` | 1, 2.5, 1, 1 | client side |
| `r_terrain_ambient`, `r_terrain_lamp`, `r_terrain_dlights`, `r_terrain_biome` | | look |

Debug commands: `terrain_probe`, `terrain_ents`, `terrain_wake`, `terrain_dig`, `terrain_fill`,
`terrain_spawn`, `terrain_bench`, `terrain_clhash`.

## Tests

- `gcc -O2 -std=c11 -IQuake tests/terrain_fixture.c Quake/terrain.c Quake/terrain_ice.c -lm && ./a.out`
  prints `TERRAIN_FIXTURE_PASSED`; the same with `tests/ice_fixture.c` prints
  `ICE_FIXTURE_PASSED` (a cut, a detach and two stamps replay to the same hash, directly and
  through the netsync wire form).
- `tests/run-headless.sh tests/terrain_<name>.gdb [basedir]` drives the engine with gdb inside a
  headless sway session (Linux, real GPU, no window) and leaves `id1/condump.txt`. Each script's
  header says what to expect. `terrain_pathfind.gdb` compares monsters' route costs to the player
  with routes on and off (`terrain_ents` prints `route N`: about 2 per 32 units walked).
  `terrain_netsync.gdb` checks that the client's copy matches the server's region after edits.
  `workshop_tools.gdb` fires the platform gun and the grapple, then walks the mouse wheel through
  the weapons and tools; `workshop_lava_tool.gdb` runs the lava sprayer (tank drain and refill, running dry, melting
  a wall, the stock weapon held back). `terrain_combined.gdb` runs the worm, crawlers, a falling pillar, lava and
  a platform in one map and compares the client's copy with the server's at the end.
  `enemies_arena.gdb` runs in the debug arena (`drgarena`): the saucer alone, then the yeti alone,
  with the lasers, snowballs and snow drifts they produced and the client's copy compared.
  `ruins_cave.gdb` forces ruins into a cave (`drgbox`, seed 3): each is listed as solid, stays put
  through a fast and a full load of a game saved there, and the client's copy matches throughout.
  `festive_arena.gdb` puts a grunt, an enforcer, an ogre and the three robots down in the arena
  and photographs them, then fires the seal (the weapon model printed is `v_seal.mdl`) and lets
  them fight (the laser count shows the robots' bursts).

## Known gaps

- No headset pass (the wrist flares, the hip holster and the seal's grip and eye beams are untested
  in VR), no remote-client pass
  of the netsync, no VR-hand digging.
- A remote client gets every terrain op, ice included, so its cave matches; but the lava
  particles, the falling ice bodies and the worm's debug view are drawn from server memory and
  are missing there (not tried with a remote client). The stamp op uses float maths to place the brick; the same binary
  replays it exactly, a client built by another compiler might differ by a sample.
- The region covers the map up to 12 chunks (6144 units) a side; a larger map keeps a flat
  undiggable wall where the region ends.
- Walking routes are for ground monsters chasing a player. Flyers, swimmers, monsters fighting each
  other and `path_corner` patrols still use the stock chase. A monster drops off ledges up to 128
  units high and jumps up to `terrain_monsterclimb` levels, but cannot jump a gap or follow a
  player jetpacking high up a wall. A monster stuck for three seconds gets a second of the stock
  chase to shake loose; a wedged one is pushed out of the terrain.
- Crawler surface pathing is new: the field (about 39k surface cells at 32 units) is rebuilt whole
  four times a second, about 3 ms each time on one core; it should be time-sliced. In seed 1 one
  spawn spot still traps a crawler that hops in place.
- Crawlers keep out of the map's brushes and do not walk into other monsters or players, but
  they test bodies as spheres, not boxes.
- Terrain lighting is still computed on the CPU (cached per chunk, redone only when its inputs
  change); each frame copies the visible chunks' lit vertices into the frame's vertex memory.
  Moving the lamp and dynamic lights into the shader would remove that copy. Falling ice bodies
  are relit every frame they move.
