# Festive dressing: sources

The festive caves (`Quake/festive.c`, `Quake/sv_enemies.c`; see "Festive dressing" in
`docs/under-the-workshop.md`) use the files below. The built files are in the engine pak:
`Misc/vq_pak/progs/workshop/` and `Misc/vq_pak/sound/workshop/`. The seal statues and the mural
are with the other northern props: `Misc/hyperborea_assets/seals/`.

## Elves (grunt, enforcer, ogre)

Nothing of id's is shipped. The engine makes the elf models when they load, from the player's own
`progs/soldier.mdl`, `enforcer.mdl` and `ogre.mdl` (`Festive_Elf` in `festive.c`). It uses:

| File | What |
| --- | --- |
| `progs/workshop/elf_soldier.lmp`, `elf_enforcer.lmp`, `elf_ogre.lmp` | The costume: width, height, then a palette index per pixel, 255 where the player's own skin shows through. Only the repainted clothes are in it. |
| `progs/workshop/elf_hat_red.lmp`, `elf_hat_green.lmp` | The hat's felt and fur (128 x 32), put under the skin as extra rows. |

How the costumes were made:

1. The stock skin, enlarged, was given to an image model (OpenAI's, through Codex) with a prompt to
   repaint the clothes as an elf costume on exactly the same layout (`codex_prompts/p_soldier.txt`,
   `p_enforcer.txt`, `p_ogre.txt`).
2. `tools/elf.py` maps each skin pixel to a body part through the model's own triangles in its
   standing frame (tunic, trousers, belt, boots; the head, arms and the weapon held in front are
   left alone). It also builds a rough elf model, which was the prototype of the engine's.
3. `tools/overlay.py` keeps the repaint's pixels where the clothes are, or where the repaint
   differs clearly from the stock skin, never over its fullbright pixels, and writes the `.lmp`.

`repaints/elf_*_overlay.png` show what each `.lmp` holds. The full repaints are not kept here,
since they include the stock skins' heads and arms.

The hat texture is `repaints/hat.png`, generated the same way (`codex_prompts/p_hat.txt`). The
green one is the same with the red felt turned green.

## Santa's robots

All three are built by `tools/robo.py <floyd|walker|centurion> <source.mdl> <skin.png> <hat.png>
<palette.lmp> <out.mdl>`:

- **Frames:** each robot's frames are laid out in the enforcer's 102-frame order, so the
  enforcer's animations play on it.
- **Skin and hat:** the new skin goes on, with a Santa hat carried by a rigid fit of the model's
  top. The original's fullbright pixels (lamps, jets, visors) stay.

The skins are repaints of the originals by the same image model (`repaints/*_festive.png`,
`codex_prompts/`).

| Built file | From | Its frames |
| --- | --- | --- |
| `progs/workshop/santabot.mdl` | Floyd: `progs/ad181/mon_floyd.mdl`, Arcane Dimensions 1.8, from Rubicon 2 by John Fitzgibbons | Its own walk, run, attack, pain and death, resampled to the enforcer's counts. |
| `progs/workshop/santawalker.mdl` | `progs/lieutenant/robot.mdl` by The Lieutenant, as included in the Keep (Mjolnir) | It has only stand and walk frames. Attack, pain and death are made from its standing pose: a recoil, a shudder, and toppling over sideways. It is scaled to 0.85. |
| `progs/workshop/elf_centurion.mdl` | The Centurion: `progs/ad171/mon_centurion.mdl`, Arcane Dimensions, from Rubicon 2 with skins by SimonOC | It already uses the enforcer's frame names. It hovers, so walking and running replay its standing frames. |

### Credits and terms

- **Arcane Dimensions (Floyd, the Centurion):** Arcane Dimensions' readme thanks John Fitzgibbons
  for Rubicon 2's art. Its terms: "Please do not use any of these assets in ANY COMMERCIAL
  PROJECT, and remember to give credit if you use any of these assets."
- **The walker mech:** by The Lieutenant (www.geocities.com/lieutenanthollers), from his
  single-player releases, as included in the Keep. His readme lets others use his models and
  sounds in another mod if they credit him and list his website, which this does.
- **The Keep (Mjolnir):** compiled by Qmaster, who asks for credit and no commercial use.

## The seal

- **`progs/workshop/v_seal.mdl`:** made for this mod. Its sources and generator are in
  `Misc/workshop_assets/v_seal` and `Misc/workshop_assets/gen/seal.py`.
  - Frames 0-7 are its wriggle, 8-11 its squirm while firing.
  - The eyes are at (21.37, ±3.04, -7.29) in its own units; `festive.c` starts the beams there.
- **The beam:** made when it loads, from the player's own `progs/bolt2.mdl` in greys, and tinted
  magenta as it is drawn.
- **Sounds:** `sound/workshop/seal_bark1.wav` (a pup's bleat), `seal_bark2.wav` (a double bark),
  `seal_bark3.wav` (a wavering cry) and `seal_squeal.wav` (as it starts firing).
  - They are synthesised by `tools/sealsnd.py`: a voice-like pulse with jitter and vibrato,
    through formant filters.
  - No recordings were used.

## Tools

- **`tools/mdlview.py`:** a small software renderer of MDL frames, used to look at all of the
  above.
- **`tools/hatlib.py`:** the shared reading, writing, rigid fit and hat code.

The tools expect `palette.lmp` from the player's own `id1/pak0.pak`, and `mdltool.py` from
`Misc/workshop_assets`. They are kept as a record, not a polished pipeline.
