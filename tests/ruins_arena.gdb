# Hyperborean ruins in the debug arena (tests/maps/drgarena.map, flat floor): solid and walkable.
# Run: tests/run-headless.sh tests/ruins_arena.gdb with the arena map built into <basedir>/id1/maps.
# A pyramid, a stupa, a tower and a hall are put down with terrain_spawnruin and photographed.
# Then the player (noclip off) walks north from the foot of the pyramid's stair. gdb prints the
# origin before ($1) and after ($2): it should end on the platform, z about 200 (platform top
# 176 plus the player's 24), stopped by the shrine near y -60, not through the pyramid at z 40.
# Last, a walk into the tower from the south ($3) ends against its wall at about y -508 (the
# tower's side at -492, less the player's half width).
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 150
continue
call (void)Cbuf_AddText("terrain_crawlers 0; terrain_saucers 0; terrain_yetis 0; map drgarena\n")
condition 1 cls.signon == 4
ignore 1 30
continue
condition 1
call (void)Cbuf_AddText("god; notarget; r_drawviewmodel 0; viewsize 120; crosshair 0; terrain_clearmonsters all\n")
ignore 1 5
continue
call (void)Cbuf_AddText("terrain_spawnruin pyramid -380 0 0; terrain_spawnruin stupa 420 420 0; terrain_spawnruin tower 420 -380 0; terrain_spawnruin hall -400 650 0\n")
ignore 1 30
continue
call (void)Cbuf_AddText("setpos -900 -900 500 22 30 0\n")
ignore 1 15
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 5
continue
call (void)Cbuf_AddText("setpos -380 -800 260 15 90 0\n")
ignore 1 15
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 5
continue
call (void)Cbuf_AddText("setpos -380 -520 40 0 90 0; noclip\n")
ignore 1 20
continue
print svs.clients[0].edict->v.origin
call (void)Cbuf_AddText("+forward\n")
ignore 1 400
continue
call (void)Cbuf_AddText("-forward\n")
ignore 1 20
continue
print svs.clients[0].edict->v.origin
call (void)Cbuf_AddText("setpos 420 -700 40 0 90 0; noclip; +forward\n")
ignore 1 300
continue
call (void)Cbuf_AddText("-forward\n")
ignore 1 10
continue
print svs.clients[0].edict->v.origin
call (void)Cbuf_AddText("condump; quit\n")
ignore 1 30
continue
