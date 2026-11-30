# Karst Survey seed audit

The tested recipe keeps the mission graph and roster. Its rise repeats every 4 seeds, bedding spread every 20, and wall displacement every 16. Seeds 1–80 cover the resulting geometry period. Material variation can still depend on seed outside that range.

## Spawn and route results

- Loaded all 80 seeds in the dedicated engine at normal skill. Checked 80 nominal solo starts, 240 nominal co-op starts, 640 settled monsters including 160 marked targets, and 800 supply pickups. Each nominal solo start and every monster supported a 16-unit local move in each of 16 sampled directions. Every monster was in clear terrain, had an attached reachable player navigation cell and had at least 196 supported, reachable viewing samples within 96–768 units.
- Repeated the check after loading seeds 1–20 in a listen client. All 20 base hashes matched. Each actual player start had a clear hull and supported moves. The three nominal co-op starts per seed also passed clearance and connectivity checks. A real second player did not join.
- All pickups had a reachable supported position where the player hull overlapped the expanded Quake pickup trigger. The supply-spur health pickup box intersected terrain in 30 dedicated cases. Every pickup had 48 or more sampled contact positions. The trigger geometry is checked here. The probe does not consume resources or infer whether the player will notice a pickup.
- Tested 240 route cases. All five anchors were connected in both directions without nav jumps. Masking the west fork or masking the east cross-link left a bidirectional route between the two galleries in all cases. These are graph cuts, not simulated digs.

## Authored-map comparisons

| Measure | Karst range over 80 seeds | Karst median | Stock Quake median |
|---|---:|---:|---:|
| Potential standing area | 0.99–1.08 million units² | 1.02 million units² | 4.65 million units² |
| Median horizontal eye ray | 198–208 units | 202 | 181 |
| Eye rays clear to 768 units | 3.1–4.3% | 3.7% | 2.5% |
| Corridor width | 143–149 units | 146 | 128 |
| Gallery width | 355–392 units | 372 | 349 |
| Gallery share of standing samples | 49–54% | 52% | 43% |
| Gallery directional shelter within 128 units | 5.7–9.4% | 7.8% | 20% |

Karst is roughly a fifth of the stock map floor area and has comparable local dimensions. It has longer views and less nearby shelter. Across this seed family the differences are modest. To vary gallery combat meaningfully, vary rib and pillar placement, the route by which a player enters, and the enclosed floor layout. The current seed only varies the shape of a fixed mission graph.
The roster contributes eight normal-skill monster placements per seed, or about 7.9 per million units² at the median area. Stock Quake’s map-level median is 9.1 per million units². The placement density is close given the large difference in total map area.

The floor estimates sample 48-unit columns. Each map contributes up to 256 standing viewpoints and 16 horizontal rays per viewpoint. The authored measurements use BSP hulls and a geometry-only cover probe. The Karst measurements use the surface-net collision mesh and an 18-unit step approximation. The chord and cover definitions are aligned, with a small difference in sampling density and floor identification. The comparison is descriptive. Monster visibility counts actual normal-skill spawn locations as targets and uses static clear rays. Sound, lighting, moving actors, combat tempo and navigation under fire are outside the probe.

## Reproduce

Compile the offline probe on a little-endian Linux build host:

```sh
cc -O2 -std=c11 -IQuake tests/karst-audit/metrics.c Quake/terrain.c Quake/terrain_ice.c -lm -o /tmp/karst-metrics
/tmp/karst-metrics metrics $(seq 1 80)
/tmp/karst-metrics routes $(seq 1 80)
```

Run the GDB probe against a debug-symbol engine build and an existing local Workshop shell. For the server pass, use a loopback address and an available port.

```sh
KARST_PROBE_MODE=dedicated gdb -q -batch -x tests/karst-audit/seed-probe.gdb --args \
  ./build-drg/vkquake -basedir "$PWD/run" -userdir /tmp/karst-probe -dedicated 2 -ip 127.0.0.1 -port 27764 \
  +sys_ticrate .008 +host_framerate .05 +deathmatch 0 +coop 1 +terrain_karst 1 \
  +terrain_seed 1 +terrain_jetpack 0 +terrain_vault 0 +skill 1 +map drgbox > /tmp/karst-engine.log
uv run --no-project python tests/karst-audit/analyze-spawns.py /tmp/karst-engine.log /tmp/karst-metrics
uv run --no-project python tests/karst-audit/summarize.py tests/karst-audit/data
```

For the listen pass, omit the dedicated mode environment variable, dedicated arguments and the server timing settings. Use an active display or headless Wayland, and pass `-novr -window -nosound`. Set `KARST_SEEDS` to override the two default counts.
