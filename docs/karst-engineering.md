# Karst Survey engineering report

Start with the [playtest and tuning guide](karst-survey.md). This report records what the generator does, why earlier designs changed, and how to extend or measure it without project notes from outside the repository.

## Current design

The campaign consists of a protected entrance, a hub, three combat galleries, a supply pocket, and extraction. A seed moves galleries and selects one of four connection graphs. Links have their own seed streams for tunnel mouths, bends, pockets, and bypasses. The gallery form and its seed stream are independent of changes to other links. At normal difficulty the server fits 41 enemies to clear floor, including two fixed-species objectives. A configurable share of the ordinary enemies use the engine's wall-crawling fiend behavior. When the two targets die and a living player reaches extraction, the server freezes play and reports elapsed time and the team's monster count through Quake's intermission.

The base cave is an integer signed-distance field on a 16-Quake-unit lattice. Solid samples are negative. The client and server run the same recipe with the same explicit parameters. The client compares the base hash before applying server-authored terrain edits. Keep random draws independent where practical so toggling one feature can be studied without changing unrelated features. Increment the recipe when changing the meaning of an existing seed or its wire format. Retain the old generator for demos and comparisons.

| Area | Entry points |
| --- | --- |
| Layout, carving, fracture, terrain checksum | [terrain.c](../Quake/terrain.c), especially `Terrain_KarstFullLayout` and `Terrain_GenerateKarstVaults` |
| Glacier cave, recipe 7 | [terrain_glacier.c](../Quake/terrain_glacier.c): `Terrain_KarstGlacierLayout` and `Terrain_GenerateKarstGlacier` |
| Spawn clearance, ground and crawler navigation, extraction | [sv_terrain.c](../Quake/sv_terrain.c), [sv_move.c](../Quake/sv_move.c) |
| Reconstruction and result commands | [cl_terrain.c](../Quake/cl_terrain.c) |
| Generation menu and launcher | [menu.c](../Quake/menu.c), [play-karst.sh](../tests/play-karst.sh) |
| Fixture, probes, and playtest guide | [campaign fixture](../tests/terrain_karst_campaign_fixture.c), [audit tools](../tests/karst-audit/), [verify skill](../.agents/skills/verify/SKILL.md), [playtest guide](karst-survey.md) |

The Workshop shell `id1/maps/drgbox.bsp` and local Quake data are runtime inputs. The shell is a surrounding BSP world, while the generated field supplies the playable interior. The source-only terrain fixtures require neither asset. Use the same engine revision and compatible game data for every co-op peer.

## What was tried

| Stage | Approach | Result |
| --- | --- | --- |
| Original editable cave | Seeded intersecting sphere walks with ice formations | Generated memorable silhouettes, pockets, and natural columns. Grounding and floor grades made ordinary movement unreliable. |
| Survey and swept campaign, recipes 1 and 2 | Hand-chosen path graph, arched sweeps, solid ribs, graded floor patches | Gave repeatable objectives and routes. The early survey was too short, and the larger campaign still had repetitive corridors and limited choices on entering a room. |
| LibreQuake slices, recipe 3 | Baked sampled BSP world geometry into the editable field | First satisfying playtest. Authored rooms supplied cover, thresholds, and layered routes. Retained as an encounter and geometry comparison. |
| First generated gallery, recipe 4 | Replaced one room and connector with warped lobes, bounded local height fitting, plane-bounded blocks, and ice | Seeds 20 and 42 changed about 19% of the union of open samples from recipe 3. The remaining slices and fixed layout dominated the playtest. |
| Fully generated campaign, recipe 5 | Generated every gallery, seeded portal placement and graph selection, local tunnel variation, pockets, and rejoining bypasses | Seeds 20 and 42 changed about 78% and 81% of open samples from recipe 4. The owner found recognizable rooms and cover. A static 80-seed audit found a route to the hub from every ordinary enemy placement in the wide-body grid. |
| Vaults and ice joints, recipe 6 | Added taller overlapping void lobes, solid ramped crossings with air below, and a bounded fracture pass | Vault height, arches, bridges, and ice joints can each be reduced to zero. Quake's intermission reports final time and monsters defeated. |
| Glacier cave, recipe 7 | Ported a browser sketch tool: a mission graph laid out by a small force solve, rooms built from archetypes as signed-distance primitives, braided tunnels, and a three-pass field (noisy cavity union, fracture facets, scallops) with formations read off the finished field | All 80 seeds connect every required anchor in the 7×7×4 fixture region; 23 needed one retry and 4 a second. About one second per attempt on one core. |

The current floor adjustment compares neighboring brush heights and penalizes excessive changes. It is a bounded local search on the brush parameters. On one of eight recipe 4 comparison seeds it restored an anchor connection that was lost with fitting disabled. The current ice-joint pass uses two oblique families with offset bedding. It perturbs a narrow band of the existing wall and ceiling field while skipping upward-facing floor surfaces. The large cover blocks and wall cuts use half-space stamps. These are small deterministic uses of the implicit-block idea. The full fracture-disc clustering and hull pipeline in the research implementation remains a candidate.

## Extend and verify

- **Separate route evidence from combat evidence.** The standing-grid fixture checks required anchors in both directions. It allows an optional high shelf that may require a grapple. It does not model enemies blocking one another, animation, or a real player making combat choices. Use `terrain_ents` when a monster stops. Distinguish no standing cell, no route, a valid route with a failed hull step, and an occupied escape.
- **Probe crossings in section.** Check a body can move under an arch, reach both bridge approaches, and cross the deck. A 2D projection of a stacked layout can hide a blocked underpass. Compare a fixed seed with each structural slider at zero and at its default. Check silhouettes from the entry rather than only looking down on the geometry.
- **Try hull-driven repair where the local fit fails.** Solve for a route across existing terrain first. Give failed clearance or support transitions a cost, propose bounded nearby brush edits, and replay the route with the normal collision test. Preserve the smallest patch that fixes the real failure. Track the edited volume and cover lost along the route.
- **Build an offline library of correlated joint clusters.** The reference code samples fracture discs, splits point neighborhoods, extracts convex blocks, and warps their implicit fields. Export a compact set of planes for each cluster, then stamp the few that suit an exposed wall or fractured pillar. Compare with the current analytic pass at the same voxel size. Thin cracks below the lattice need material or lighting detail.
- **Measure encounters at the scale of decisions.** Sample an entrant's reachable cover, move between two firing positions, and compare exposed stretches with actual enemy placements. Isovists and visibility graphs are starting points. A visibility metric by itself cannot tell whether the next foothold is useful.
- **Keep the learned variants behind an offline comparison.** Train a shape or repair proposal on small pairs of raw and repaired terrain patches only after a deterministic collision and visibility evaluator exists. Scene diffusion and flow matching establish feasible 3D representations, rather than a guarantee of playable terrain. WFC or a solver could help assign motifs and entrances. Neither was adopted as the current mission generator.

With recipe 6 at its default sliders, the 80-seed sweep passed all required anchor
connections. The spawn audit found all 41 positions for each of those seeds and
a wide-body route to the hub from all 2,320 sampled ground enemies. In section
probes for seeds 1, 20, and 42, the central arch and bridge samples were solid
and had air above and below. At those same locations the ceiling rose from
272–304 units above the gallery floor reference to 624–672. Setting all four
new sliders to zero reproduced the recipe 5 base hash for those three seeds.

Recipe 7 works in doubles rather than integers. Peers still agree because it
uses only correctly rounded operations (add, subtract, multiply, divide,
square root, floor), polynomial trigonometry, and no fused multiply-add: the
file switches contraction off with a pragma, and the build must not add
fast-math flags. It writes the field into the shared lattice as integers, so
the checksum and edits work as for the other recipes. The lab's
generate-and-test of several candidates per room is not ported; instead the
whole cave is rebuilt with fresh tunnel, gallery, window and shatter seeds,
up to three times, when the standing-grid check finds a required anchor
without floor or a route. Anchors sit on each room's walkways, nearest its
core, so they never land on a landmark or block. In the smallest region the
server allows (6×6×3 chunks) 76 of 80 seeds connect; the four failures keep
an unreachable anchor through every retry.

The starter budget is one recipe, one seed and a paired control, followed by seeds 1–80 once a failure has a repeatable check. Save the launch settings, recipe, map identity, and terrain hash with a demo. Verify a server/client hash before and after a dig. A headless parser round trip is evidence for the wire format. A live two-client playtest is the check for the whole co-op experience. Camera presentation, balance, and how the fractures read under fading flares are owner judgments.

## Bibliography

- Paris, Peytavie, Guérin, Collon, and Galin (2021), *Synthesizing Geologically Coherent Cave Networks*. The gallery, shaft, and fissure model inspired the graph-to-field split. [Paper](https://doi.org/10.1111/cgf.14420)
- Mark, Berechet, Mahlmann, and Togelius (2015), *Procedural Generation of 3D Caves for Games on the GPU*. Warped metaballs and branching structural paths are the closest precedent for the room and corridor carving. [Author manuscript](https://lup.lub.lu.se/record/5464981/file/5464988.pdf)
- Paris, Peytavie, Guérin, Dischler, and Galin (2020), *Modeling Rocky Scenery using Implicit Blocks*. The implementation is a reference for coherent joint families, rounded convex pieces, and wall amplification. [Project and paper](https://aparis69.github.io/public_html/projects/paris2020_Blocks.html) · [Source](https://github.com/aparis69/Rock-fracturing)
- Pittman (2015), *Procedural Level Design in Eldritch*. Room and connection constraints offer a comparison for mixing authored encounter structure with procedural assembly. [Talk](https://www.gdcvault.com/play/1022110/Level-Design-in-a-Day)
- Karth and Smith (2017), *WaveFunctionCollapse is Constraint Solving in the Wild*. A reference for deciding which constraints belong in the layout solver. [Paper](https://escholarship.org/uc/item/1f29235t)
- Cooper and Sarkar (2020), *Pathfinding Agents for Platformer Level Repair*. Search for paths that admit expensive local edits and retest the repaired path with the ordinary controller. [Paper](https://riffsircar.github.io/assets/pdfs/cooper2020pathfinding.pdf)
- Zhang, Fontaine, Hoover, Togelius, Dilkina, and Nikolaidis (2020), *Video Game Level Repair via Mixed Integer Linear Programming*. Defines a minimum-edit formulation for generate-then-repair. [Paper](https://arxiv.org/abs/2010.06627)
- Benedikt (1979), *To Take Hold of Space: Isovists and Isovist Fields*, and Turner, Doxa, O'Sullivan, and Penn (2001), *From Isovists to Visibility Graphs*. Methods for characterizing viewsheds and relationships between positions. [Isovists](https://doi.org/10.1068/b060047) · [Visibility graphs](https://doi.org/10.1068/b2684)
- Meng, Chen, Li, Nießner, and Dai (2026), *Seen2Scene*. Flow matching on sparse truncated signed-distance fields for indoor scan completion. [Paper](https://arxiv.org/abs/2603.28548)
