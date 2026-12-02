---
name: verify
description: Run the standing and reachability checks for changes to the Workshop Karst cave recipes.
---

From the repository root, compile the two Karst fixtures into a temporary
directory and run both against the shared terrain generator.

```bash
work="$(mktemp -d)"
trap 'rm -r -- "$work"' EXIT
for fixture in terrain_karst_fixture terrain_karst_campaign_fixture; do
    cc -O2 -std=c11 -IQuake "tests/$fixture.c" Quake/terrain.c Quake/terrain_ice.c Quake/terrain_glacier.c -lm -o "$work/$fixture"
    "$work/$fixture" || exit
done
```

Each fixture must find a standing cell at every anchor and a route between
every pair in both directions. After changes to the seed-dependent campaign
geometry, run the campaign fixture with seeds 1–80 as its arguments.

For entity, objective or wire changes, also exercise a listen client
with the playtest launcher. Check that both targets spawn, extraction waits
for both defeats, and the client matches the server terrain hash before
and after a dig. Starting a map with a different recipe must reset mission
state. The fixture alone does not exercise the launcher or networking.

Pass `--slices` before the campaign fixture's seed arguments to check the
LibreQuake room recipe. Use seeds 1 through 4 to exercise every rotation.

For recipe 4, run the same fixture with `--relief 1 2 3 4 9 20 53 80`.
Check that the server and listen client agree on the flare's remaining burn
while it is lit and that a model remains after the light expires.

For changes to floor removal or monster grounding, run
`tests/terrain_karst_support.gdb` against a dedicated engine with the Workshop
shell and `+terrain_karst 2 +terrain_seed 1 +skill 1 +map drgbox`.
The monster must settle below the removed floor without needing to chase.

For recipe 5, use `--full` and set `KARST_TEST_FEATURES` to compare the default
mask with optional features removed. Check the 41-actor roster, player spawn
clearance, and crawler replacement count on the native server.

For recipe 6, use `--vaults 1 2 3 4 20 42 80`. For the graphical smoke,
launch through Single Player → New Karst Cave and exercise both options pages.
Check that map completion opens the intermission with the server's time and
kill count and freezes the mission until a rebuild or new map. Use
`KARST_MENU=0` for scripted launches.

For recipe 7, the glacier cave, use `--glacier` with seeds 1–80. Each seed
takes about a second, and the generator itself retries up to three times
when its own route check fails. Run the seeds in parallel, for example
`seq 1 80 | xargs -P 4 -I{} "$work/terrain_karst_campaign_fixture" --glacier {}`.
Check that the hash is the same from a `-O0` and an `-O2` build and from gcc
and clang: the generator uses doubles, so a stray fused multiply-add or
fast-math flag shows up here first.
