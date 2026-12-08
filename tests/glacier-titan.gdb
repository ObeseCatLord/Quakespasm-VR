# Run a desktop debug build with the embedded pak, registered Quake data and
# +map giant_glacier. GDB Python and a working X11 or Wayland display are needed.
# The script uses setpos only to reach each takeoff tile. Actual client input
# fires the shotgun and the normal server physics performs every launch.
set pagination off
set confirm off
set debuginfod enabled off
handle SIGPIPE SIGUSR1 nostop noprint pass
break SV_Giant_Frame
run
ignore 1 75
continue
python
import gdb
import json

def frames(n):
    gdb.execute(f"ignore 1 {n}", to_string=True)
    gdb.execute("continue", to_string=True)

def cmd(text):
    quoted = json.dumps(text + "\n")
    gdb.execute(f"call (void)Cbuf_AddText({quoted})", to_string=True)

def read(expr):
    return gdb.parse_and_eval(expr)

def position(expr):
    return tuple(float(read(f"{expr}[{i}]")) for i in range(3))

player = "svs.clients[0].edict"
body = "giant.ent"

def deck(i):
    return f"giant.decks[{i}].ent"

def lock(i):
    return f"giant.weak[{i}].ent"

def check(condition, message):
    if not condition:
        raise gdb.GdbError(message)

def health(i):
    return float(read(lock(i) + "->v.health"))

def teleport(x, y, z):
    cmd(f"setpos {x:.2f} {y:.2f} {z:.2f}; noclip")

def on_deck(i):
    # QuakeC stores entity references as byte offsets from edicts.
    target = int(read(f"(char *){deck(i)} - (char *)sv.qcvm.edicts"))
    return int(read(player + "->v.groundentity")) == target

def takeoff(i):
    x, y, z = position(deck(i) + "->v.origin")
    teleport(x + 87, y, z + 48)

def ride(i):
    takeoff(i)
    frames(320)
    check(on_deck(i + 1),
          f"Jump from deck {i} did not land on deck {i+1}: {position(player + '->v.origin')}")
    print(f"PASS: jump {i+1} landed on deck {i+1}", flush=True)

def shoot(i):
    for attempt in range(12):
        if health(i) <= 1000000:
            print(f"PASS: lock {i} broke under actual shotgun fire", flush=True)
            return
        cmd(f"giant_aim {i}")
        frames(8)
        cmd("+attack")
        frames(9)
        cmd("-attack")
        frames(43)
    check(False, f"Shotgun did not break lock {i} ({health(i) - 1000000:.1f} HP remaining)")

check(bool(read("svs.clients[0].spawned")), "Listen client failed to spawn")
height = float(read(body + "->v.maxs[2]")) - float(read(body + "->v.mins[2]"))
check(abs(height - 8000) < .1, f"Expected an 8,000-unit Titan, got {height:.2f}")
print(f"PASS: Titan measures {height:.2f} Quake units (250 m)", flush=True)
check(int(read(lock(4) + "->v.takedamage")) == 0, "The heart starts exposed")

# Stand still for the first telegraphed pulse and verify normal QC damage.
frames(725)
check(float(read(player + "->v.health")) < 100, "Titan pulse did not deal damage")
print("PASS: timed pulse damages a player within the warned area", flush=True)
cmd("god; impulse 3")
frames(14)
# Keep further damage/knockback out of the repeatable weapon and trajectory pass.
gdb.execute("set var giant.ent->v.ltime = 0")
gdb.execute("set var giant.ent->v.ideal_yaw = 900")
takeoff(0)
frames(170)
check(on_deck(0), "Ground pad launched with the knee locks intact")
print("PASS: starting pad stays locked", flush=True)

teleport(1250, -1890, 42)
frames(32)
shoot(0)
teleport(1410, 1230, 42)
frames(32)
shoot(1)
check(int(read(lock(2) + "->v.takedamage")) == 0, "Ground crew can skip the gauntlet deck")

cmd("save titan_gdb_test")
frames(18)
gdb.execute("set var giant.weak[0].ent->v.health = 1000032")
cmd("fastload titan_gdb_test")
frames(40)
check(health(0) <= 1000000 and health(1) <= 1000000, "Save lost the two destroyed locks")
print("PASS: destroyed locks survive fastload", flush=True)

ride(0)
ride(1)
ride(2)
shoot(2)
ride(3)
ride(4)
shoot(3)
ride(5)
# Inward edge of the shoulder deck has an unobstructed sight line to the heart.
x, y, z = position(deck(6) + "->v.origin")
teleport(x + 18, y - 185, z + 48)
frames(42)
check(on_deck(6), "Shoulder deck lost its collision support")
shoot(4)
frames(230)
check(int(read("cl.intermission")) == 2, "Victory did not reach the client")
check(float(read(body + "->v.health")) < 0, "Boss did not enter its defeated state")
print("PASS: defeat and finale reached through all phases", flush=True)
end
quit
