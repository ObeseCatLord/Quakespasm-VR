# Use with a debug-symbol build and the launch arguments in docs/karst-seed-audit.md.
set pagination off
set confirm off
set debuginfod enabled off
set print thread-events off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
python
import gdb
import json
import os

dedicated = os.environ.get("KARST_PROBE_MODE") == "dedicated"
count = int(os.environ.get("KARST_SEEDS", "80" if dedicated else "20"))
gdb.execute("break " + ("SV_Physics" if dedicated else "SCR_UpdateScreen"))
gdb.execute("run")

def value(expression):
    return gdb.parse_and_eval(expression)

def frames(duration):
    gdb.execute(f"ignore 1 {duration}", to_string=True)
    gdb.execute("continue", to_string=True)

def command(text):
    value("(void)Cbuf_AddText(" + json.dumps(text + "\n") + ")")

def vector(field):
    return [float(field[i]) for i in range(3)]

def snapshot():
    vm = value("sv.qcvm")
    targets = [int(value(f"karst_targets[{i}]")) for i in range(2)]
    entries = []
    if not dedicated:
        value("(void)PR_SwitchQCVM(&sv.qcvm)")
    try:
        for i in range(1, int(vm["num_edicts"])):
            edict = value(f"(edict_t*)((char*)sv.qcvm.edicts + {i} * sv.qcvm.edict_size)")
            if edict["free"]:
                continue
            fields = edict["v"]
            name = value(f"(const char*)PR_GetString({int(fields['classname'])})").string()
            if (dedicated or i != 1) and not name.startswith(("monster_", "item_", "weapon_", "info_player", "karst_")):
                continue
            entries.append(dict(id=i, name=name, origin=vector(fields["origin"]),
                                mins=vector(fields["mins"]), maxs=vector(fields["maxs"]),
                                flags=int(fields["flags"]), health=float(fields["health"]),
                                solid=int(fields["solid"]), target=i in targets))
    finally:
        if not dedicated:
            value("(void)PR_SwitchQCVM(0)")
    return entries

frames(14 if dedicated else 70)
for seed in range(1, count + 1):
    if seed != 1:
        command(f"terrain_seed {seed}; map drgbox")
        frames(14 if dedicated else 45)
    terrain = value("terrain_active")
    if not terrain or not int(value("karst_beacon")) or int(terrain["seed"]) != seed:
        print("PROBE " + json.dumps(dict(seed=seed, error="Karst mission or seed absent")))
        continue
    match = None
    if not dedicated:
        if not value("terrain_client"):
            print("PROBE " + json.dumps(dict(seed=seed, error="no client field")))
            continue
        match = value("(unsigned long long)Terrain_Hash(terrain_active)") == value("(unsigned long long)Terrain_Hash(terrain_client)")
        command("notarget")
        frames(2)
    print("PROBE " + json.dumps(dict(seed=seed, match=match, entries=snapshot())))
end
quit 0
