# Hyperborean ruins: sources

The cave's ruins (`Quake/sv_ruins.c`) and Viking statues (`Quake/r_terrain_props.c`) use the files
below. The built files are in the engine pak: `Misc/vq_pak/maps/hyperborea/` and
`Misc/vq_pak/progs/hyperborea/`.

## From Mjolnir (episode 4, `mj4m2` "Illusions Outnumber Changes In Fortune")

| Built file | Source | Here |
| --- | --- | --- |
| `maps/hyperborea/nordic_hall.bsp` | the round hall of the hill fort, scale 0.5 | `mjolnir/nordic_hall.map` + `.wad` |
| `maps/hyperborea/nordic_gate.bsp` | the spired stave gate, scale 0.4 | `mjolnir/nordic_gate.map` + `.wad` |
| `maps/hyperborea/nordic_shrine.bsp` | the spired lantern on its rock, scale 0.6 | `mjolnir/nordic_shrine.map` + `.wad` |
| `progs/hyperborea/statue_axeman.mdl` | `progs/tronyn/statue9.mdl` as shipped in Mjolnir, unmodified | |
| `progs/hyperborea/statue_raven.mdl` | `progs/redfield/ravenstatue.mdl` as shipped in Mjolnir, unmodified | |

### How the buildings were cut

1. Decompile `mj4m2.bsp` with ericw-tools 2.0's `bsputil --decompile`.
2. Read the result in QuakeC Studio's map editor, and in the engine.
3. Find each building's box (`tools/bboxes.py` gives every brush its true corners).
4. Run `tools/asset.py`, which does the cleanup:
   - It keeps the brushes inside the box.
   - It drops the fort's rock, snow and sky brushes, and any loose bits not connected to the building.
   - It renames the few textures that are id's own (`metal1_3`, `wizwood1_*`, `metal4_5`,
     `ground1_6`, `light3_6`) to Mjolnir ones, so no id texture is shipped.
   - It scales the building and puts its base at the origin, with an octagonal stone plinth under
     the hall and the shrine.
   - It writes every plane from the brush's own corners.
5. Compile with `qbsp -bsp2 -nofill` and `light -extra`.

The visible brushes are `func_detail_illusionary` (seen, not solid). Collision is a set of clip
boxes round the larger brushes, which keeps the clipping hulls small.

The `.map` files here are those cleaned, standalone sources. Each sits with a `.wad` of the
textures it uses (taken from the compiled model), so each opens in an editor and compiles on its
own:

    qbsp -bsp2 -nofill nordic_hall.map && light -extra nordic_hall.bsp

### Credits and terms

- **Map geometry and textures:**
  - Mjolnir's episode 4 maps are by the Mjolnir team, built on the Keep mod by QMaster.
  - Mjolnir's README says of its contents: "Free to use any assets, maps or geometry or code inside
    for any purpose, no attribution required."
  - The textures are Mjolnir's, which it gathered from community texture sets. None of them has
    the name of an id texture from `pak0.pak` or `pak1.pak`.
- **`statue_axeman.mdl`:** by Tronyn, from his Drake-based map packs, as included in Mjolnir. No
  separate licence was found.
- **`statue_raven.mdl`:** by Redfield, from Raven Keep, as included in Mjolnir. No separate
  licence was found.

Both statues are shipped unmodified, in their own folder, so they are easy to drop if their terms
turn out to be stricter than Mjolnir's README.

## Modelled for this mod

The concept and textures were generated with an image model, from a painting of a snowy
Hyperborean city:

- `concept/hb_concept.jpg`: the concept.
- `textures/hb_*.png`: the textures (generated at 512 px, kept here at 256), packed to 128 px
  Quake palette in `textures/hyperborea.wad` by `tools/img2wad.py`.

The buildings were modelled in Blender from convex pieces only. `blender/build.py` makes the whole
scene: run it in Blender (`HB_ROOT=Misc/hyperborea_assets blender --python blender/build.py`, or exec it
from a saved file in `blender/`) to build the three buildings, export their OBJs and render
`concept/hb_*_render.png`. Each mesh object is one brush:

- `tools/obj2map.py` turns the exported OBJ into a `.map`, giving the material name as the
  texture.
- Objects named `detail_*` are seen but not solid.
- `hyperborea/hb_*.map` are the converted sources (with two lights each), compiled like the
  Mjolnir ones: `qbsp -bsp2 -nofill hb_pyramid.map && light -extra hb_pyramid.bsp`.

| Built file | Size (units) |
| --- | --- |
| `maps/hyperborea/hb_pyramid.bsp` | 448 x 448 body, stair out to 611 deep, 390 tall with the spire. The stair (16-unit steps) and the platform are walkable. |
| `maps/hyperborea/hb_stupa.bsp` | 310 across, 366 tall |
| `maps/hyperborea/hb_tower.bsp` | 224 x 224, 448 tall |

## Seal statues and the seal mural

Three static models (one frame each) built by a script, for the temple city's seal cult:

| Built file | What | Size (units) | Tris |
| --- | --- | --- | --- |
| `progs/hyperborea/statue_seal.mdl` | a stone seal sitting up on a square plinth, red and gold collar, gold medallion on its chest, Greek key band round the plinth | 92 x 68, 122 tall | 560 |
| `progs/hyperborea/statue_iceseal.mdl` | a glowing ice seal lying on a stone pedestal whose sides are panels of glowing runes | 92 x 60, 78 tall | 428 |
| `progs/hyperborea/mural_seal.mdl` | a freestanding stele, a relief mural on each face (+X and -X) in a recessed frame | 16 x 112, 128 tall | 94 |

All three have their base centred on the origin at z = 0 and face +X.

The sources are in `seals/`:

- `seals/build_seals.py`: the whole build. It models the seals as lofted tubes along a curved
  spine (body, flippers), and the plinths, pedestal and stele as stacked boxes. It paints the
  skins straight in palette colours. Bands and glyph panels are placed by model-space position,
  and eyes, whiskers and collars by position along the seal's body. Then it
  writes `<model>/<model>.obj`, `skin.png`, `fullbright.png` and `spec.json`, and builds the
  `.mdl` with `../workshop_assets/mdltool.py`:

      QUAKE_PALETTE=/path/to/palette.lmp python3 seals/build_seals.py [statue_seal statue_iceseal mural_seal]

- `seals/render.py`: renders a built `.mdl` for review in Blender. It uses the palette skin with
  nearest filtering and backface culling, and draws fullbright colours unlit:

      QUAKE_PALETTE=... blender -b --factory-startup --python seals/render.py -- <out_dir> <model.mdl>[:az,el] ...

- `seals/art/mural_a.png`, `mural_b.png`: the two mural paintings (+X face and -X face). They were
  generated with an image model (OpenAI, through Codex) from the prompt in `seals/art/codex_prompt.txt`
  and are kept here at the skin's size, 184 x 208. The build maps each colour to the nearest of a
  few palette ramps (stone, red, gold). The pale blue eye beams become fullbright ice blue.

Fullbright colours: the ice seal's lit side uses 244, 245, 246 and 254, and its shadow side the
lit blues 41-47. Its runes are 245 and 246, and the mural's eye beams 244 and 245. There is no
fullbright cyan or green in the palette, so these pale blues are the iciest available. The stone
seal has no fullbright pixels.

## Tools

The `tools/` scripts are the ones used above, as written for this work. They expect
`palette.lmp`, `idtex.txt` (the id texture names) and the decompiled maps beside them. They are
kept as a record, not a polished pipeline.
