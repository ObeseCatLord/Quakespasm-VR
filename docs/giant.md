# Giant spike

For the finished Glacier encounter, see [The Glacier Titan](glacier-titan.md).
A feel test for Shadow of the Colossus-scale bosses: one 200 m death knight on a wide plain, to
grapple onto and shoot at glowing weak points. It has no AI, attacks or health. It plays its
animations slowly on a loop (stand, walk, sword swings, smash, magic, charge) and walks a wide
circle round the middle of the map.

## Run

    tools/giant/build_giant.py      # once: writes run/id1/progs/giant_hknight.mdl and run/id1/maps/giant.bsp
                                    # --pak <your pak0.pak> if run/id1 has none; GIANT_TOOLS=<dir> to use your own ericw-tools
    tests/giant-desktop.sh          # desktop; extra engine arguments go on the end

9 takes out the grapple: hold fire to throw it and hang on, let go to drop. 1-8 are the guns, with
endless ammo, and you are in god mode, so rocket jumps work. Shooting a weak point flashes it and
prints the hit count.

## Knobs (console)

| cvar | default | |
|---|---|---|
| `giant_rate` | 2 | animation frames a second (the stock knight plays 10) |
| `giant_walk` | 1 | 0 walks on the spot |
| `giant_circle` | 4500 | radius of the circle it walks |
| `giant_stride` | 3.5 | stock-knight units per walk frame (ground speed follows rate and size) |
| `giant_hook_lift` | 48 | how far off the body a caught hook holds you |
| `giant_weak_scale` | 12 | weak point sphere size |
| `giant_playact` | 1 | every weapon, endless ammo, god mode |

`giant_info` prints the giant's frame, position and weak points; `giant_aim [n]` turns player 1
toward weak point n (or the chest). The size is baked into the model by
`build_giant.py --height` (default 6400 units, about 200 m), because the network's entity scale
stops near 16x.

## How it works

`Quake/sv_giant.c` spawns the giant on maps named `giant*` as an ordinary networked entity. Each frame
change goes out with its full duration, so clients blend the slow frames smoothly. The server
rebuilds the blended mesh every tick. The grapple (`sv_workshop.c`) traces its flight against those
triangles before anything else. A caught hook keeps its triangle and barycentric spot, follows the
body, and adds the anchor's speed to the pull, so you are carried as the giant moves. Weak points
are `progs/lavaball.mdl` entities riding chosen vertices, with near-endless health that is topped
up and counted each tick.

Check: `tests/giant.gdb` (header has the command line). It hooks the chest, which lifts the player
about 2400 units and carries them as the giant walks, then fires rockets at a calf weak point.

## Known gaps

- You cannot stand or walk on the giant; you hang from the hook or fall. The body does not block
  players or shots, only the hook.
- Hitscan guns reach 2048 units (stock QuakeC), which is short at this scale; rockets and nails reach.
- The hook hitting a weak point damages it and lets go, as it does with any damageable thing.
- Below `giant_rate 1`, frames last over a second and the client's blend is clipped.
- Weak point spots are picked from the stand pose's box and are rough.
