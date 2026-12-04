# Festive dressing in the debug arena (tests/maps/drgarena.map, flat floor).
# Run: tests/run-headless.sh tests/festive_arena.gdb with the arena map built into <basedir>/id1/maps.
# A grunt, an enforcer and an ogre (elves) and Santa's three robots are put down in a row and
# photographed; then the player holds the Thunderbolt (the seal) and fires it at the floor.
# gdb prints: the models the row ended up with ($1..$6: elf_soldier, elf_enforcer, elf_ogre,
# santabot, santawalker, elf_centurion) and the player's weapon model index against the seal's.
# Last, notarget off: the elves and robots fight back (the player is god); terrain_ents' laser
# count shows the robots' bursts.
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 150
continue
call (void)Cbuf_AddText("terrain_crawlers 0; terrain_saucers 0; terrain_yetis 0; terrain_santabots 0; map drgarena\n")
condition 1 cls.signon == 4
ignore 1 30
continue
condition 1
call (void)Cbuf_AddText("god; notarget; viewsize 120; crosshair 0; con_notifytime 0; terrain_clearmonsters all; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 10
continue
call (void)Cbuf_AddText("terrain_spawnenemy monster_army -250 0 40 270; terrain_spawnenemy monster_enforcer -150 0 40 270; terrain_spawnenemy monster_ogre -50 0 40 270\n")
ignore 1 5
continue
call (void)Cbuf_AddText("terrain_spawnenemy robot0 60 0 40 270; terrain_spawnenemy robot1 170 0 40 270; terrain_spawnenemy robot2 280 0 40 270\n")
ignore 1 60
continue
call (void)Cbuf_AddText("r_drawviewmodel 0; screenshot\n")
ignore 1 5
continue
call (void)Cbuf_AddText("setpos -150 -140 40 5 90 0; noclip\n")
ignore 1 15
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 5
continue
call (void)Cbuf_AddText("setpos 170 -170 50 5 90 0; noclip\n")
ignore 1 15
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 5
continue
call (void)Cbuf_AddText("terrain_ents\n")
ignore 1 3
continue
call (void)Cbuf_AddText("setpos 0 -330 60 25 90 0; noclip; impulse 9; r_drawviewmodel 1\n")
ignore 1 10
continue
call (void)Cbuf_AddText("impulse 8\n")
ignore 1 40
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 5
continue
print (int)svs.clients[0].edict->v.weapon
print cl.model_precache[cl.stats[STAT_WEAPON]]->name
call (void)Cbuf_AddText("+attack\n")
ignore 1 12
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 8
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 5
continue
call (void)Cbuf_AddText("-attack\n")
ignore 1 5
continue
call (void)Cbuf_AddText("notarget; setpos 0 -330 60 5 90 0; noclip\n")
ignore 1 400
continue
call (void)Cbuf_AddText("terrain_ents\n")
ignore 1 3
continue
call (void)Cbuf_AddText("condump; quit\n")
ignore 1 30
continue
