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
    cc -O2 -std=c11 -IQuake "tests/$fixture.c" Quake/terrain.c Quake/terrain_ice.c -lm -o "$work/$fixture"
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
