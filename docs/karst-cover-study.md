# Karst gallery cover and raised floors

The smallest useful change was one solid 64 × 64 × 52 unit rock block. It brought the upper gallery from 1.4% to 18.8% full shelter on the paired probe, close to the earlier 20% stock Quake gallery median. Three blocks nearly doubled that reference. Raising the same three footprints from 52 to 104 units added less than one percentage point at standing height. In this space, obstacle placement and count produced a larger difference than doubling height.

![Paired cover results and cross-sections through the terrace and mezzanine](cover-comparison.png)

| Upper gallery variant | Full shelter within 128 | Previously visible directions screened at the starting position |
|---|---:|---:|
| Open | 1.4% | 0% |
| One low block | 18.8% | 8.0% |
| Two low blocks | 26.3% | 15.7% |
| Three low blocks | 39.8% | 23.9% |
| Three tall blocks | 40.7% | 24.5% |
| Solid terrace | 7.0% | 16.8% |
| Walk-under mezzanine | 16.6% | 16.5% |
| Terrace with three mixed-height blocks | 35.6% | 35.4% |

Paired terrain-collision probes over seeds 1, 4, 20 and 53 use shared standing points at unchanged floor elevation. At each point, sources are 256 units away at the original eye height. Full shelter hides both head and torso after a supported walk of up to 128 units from a source visible on both layouts. The screening column measures the separate effect of blocking the source at the original position. As a cost measure, the combined variant retained only 659 paired floor samples versus 1023 in the open baseline. It removes or raises about a third of the sampled floor positions. The sheet also retains torso-only shelter. The earlier stock median pools entire galleries, so the comparison is approximate.

These are solid terrain stamps on the existing 16-unit lattice. The current visual clutter system is client-side decoration without collision. For playable rock cover, use terrain stamps and let the existing edit stream handle digging. Use server-owned solid props if a later design calls for movable crates or explosive barrels. [Current prop implementation](../Quake/r_terrain_props.c)

## What is a mezzanine in this test?

A terrace raises part of the floor. The upper platform in this experiment is 80 units above the lower one. It passed the two ascent traces and the cross-level sight check, and had zero columns with two standing layers. The 112-unit raised deck passed both ramps and a supported walk from the floor into the underpass. It gave 20 columns with two genuinely standable levels. Both raised variants passed the 32-unit nav grid checks for the original mission and both route cuts. The first terrace layout only had one traceable ramp. It took moving the west ramp onto usable floor to pass both.

All four baseline upper enemy positions fit in the boulder-only layouts. One intersected the reworked terrain in each raised variant. All four could be projected onto a floor with clearance from a fresh trace. A future playable version must recompute placement and validate enemy and pickup access after grading.

For authored BSPs, cluster roughly flat, line-connected standing samples, then look for pairs of substantial patches 64–192 units apart in elevation with cross-level sight at short range. Record shared projected area separately. E1M2's most visible patch pair had a 144-unit height separation and about 0.36–0.37 million units² of shared projection at 32- and 48-unit pitches. The strongest Tango pair had zero shared projection at both pitches, despite many cross-level sight witnesses. These are whole-map geometric candidates. The experiment does not establish that those pairs sit in the same encounter or have independent paths between them.

For generation, require the **overlook and a usable approach** for a terrace. For a mezzanine, additionally require a **walkable footprint under the deck**, plus two ascents if it is meant to offer a route choice. Measure lower and upper usable area, head clearance under the deck, visibility into the encounter, and whether either ascent can serve as a flank. A single height or global stacked-floor percentage cannot distinguish a usable ledge from an inaccessible shelf or unrelated floors.

Ghost Ship describes authoring room volumes from simple primitives, varying their templates internally and applying a separate debris pass. That is a precedent for treating the ledge and approaches as part of a room template and using the clutter pass for smaller objects. [Ghost Ship cave generation](https://steamcommunity.com/games/DeepRockGalactic/announcements/detail/4593196713081471259)

## Reproduce

From the engine checkout:

```sh
cc -O2 -std=c11 -IQuake tests/karst-audit/cover-study.c Quake/terrain.c Quake/terrain_ice.c -lm -o /tmp/karst-cover
/tmp/karst-cover 1 4 20 53
/tmp/karst-cover actors 1 4 20 53
/tmp/karst-cover routes 1 4 20 53
```

Use `node tests/karst-audit/authored-tiers.mjs MAP.bsp DENSE.csv PITCH BSP_PARSER.mjs` against the layout analysis dense samples and its BSP parser. Use the authored pairs as candidates for checking in the viewer. The paired data and test geometry are offline. Actual combat, visual readability in engine and destruction of the new shapes remain open.
