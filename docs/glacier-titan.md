# The Glacier Titan

Finish the Glacier Karst survey and reach its extraction beacon to enter the
Titan arena. You can also go straight to the encounter with `map giant_glacier`.
The map, model, textures, and sounds ship in the embedded engine pack. The
arena uses the normal Quake game data and works with the desktop controls and
Workshop grapple. The original giant spike still runs on `map giant`.

1. Shoot both glowing knee locks. This powers the ground lift near the left
   boot.
2. Step onto the inlaid launch rune. Let the lift carry you to the shin deck.
   Ride the next two lifts past the knuckles to reach the gauntlet.
3. Stand on the gauntlet deck to expose its relay. Break it, then take the lifts up the ribs
   to the chest deck and break the chest relay.
4. Take the shoulder lift and shoot the heart from the deck. The inner edge
   gives you a clear shot down into the chest. Reaching the heart is enough
   to expose it for the whole team.
5. When the boss charges a pulse, move outside the ring of sparks. The pulse
   marks a fixed spot and has a smaller footprint on the upper decks.

The arena supplies a double-barrelled shotgun and keeps a reserve of shells
available to anyone who respawns or runs low. Use **3** for the shotgun and
**9** for the desktop grapple. The deck launch keeps its horizontal momentum
when you release movement during the flight. Teammates can shoot exposed
parts from other positions while a rider occupies the correct deck.

## Model and map

The original 250 m Agarthan colossus (8,000 Quake units) used two approved front/back model sheets
drawn with ImageGen from the supplied references. Tripo Smart Mesh Nexus v2
produced the textured mesh and Tripo's Mixamo-compatible biped rig. The source
GLB includes the skin weights and inverse bind matrices. Quake uses a baked
IDPO alias model, so the Workshop grapple can continue following a point on a
moving triangle. The decks use the existing BSP pusher physics and translate
with nearby rigged vertices. The decks stay level for riders.

To rebuild the data, install NumPy and Pillow, use a local base Quake PAK for
the fallback palette, and point the script at ericw-tools (tested with
2.0.0-alpha11).

```sh
python3 tools/giant/build_glacier_titan.py Misc/titan_assets/agarthan-titan.glb \
    --pak /path/to/pak0.pak --tools /path/to/ericw-tools
```

The script bakes idle, charge, attack, and defeat poses, atlas and emissive
textures, the relay model, the sealed BSP arena, and the two pulse sounds. ImageGen generated the violet relay albedo. The bake
uses the same texture for both shield states and derives the powered glow mask.
The beveled lift sockets use matching ImageGen basalt fascia and sampled
mount points from the colossus's bind pose.
The engine's normal embedded pack target collects the results.

## Design reference

Serious Sam 4's shipped Ugh-Zan model data includes six copies of a jumper
model attached at bone-local placements. Two mount to the hips, two to the
left lower leg, and two to the right lower leg. Its puppet configuration
exposes separate jumper radius, height, speed, elevation, and flight-time
parameters. The shipped battle scripts also advance the encounter as the
remaining body-mounted rods are destroyed. The archive data establishes the
mounts and tuning fields. The native contact checks and trajectory formula
were outside this inspection.

The Glacier Titan uses its own route. Each lift aims at a separate landing
deck with a ballistic launch based on the server's gravity. The relay gates
check for a live player standing on the appropriate deck. The lowest deck is
anchored to the arena and the upper decks follow the Titan's pose. The
implementation uses original models, textures, arena geometry, and sounds.

## Verification

Run the GDB fight check against a debug build on a working desktop display.
Use a disposable base directory containing your Quake PAK.

```sh
gdb -batch -x tests/glacier-titan.gdb --args build-drg/vkquake \
    -novr -window -nosound -basedir /path/to/test-basedir +map giant_glacier
```

The check covers pulse damage, the locked first jump, shotgun damage,
fastload, landing on all six moving decks, phase gates, and victory.
