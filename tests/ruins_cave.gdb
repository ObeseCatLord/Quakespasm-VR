# Hyperborean ruins in a generated cave (tests/maps/drgbox.map, seed 3, ruins forced on).
# Run: tests/run-headless.sh tests/ruins_cave.gdb with the box map built into <basedir>/id1/maps.
# PHASE placed: "terrain: N hyperborean ruins" with N > 0, and terrain_ents lists each
# "terrain_ruin: <kind> at x y z, solid" (a player-sized move into its middle stops on it); no
# monster or item line shows overlap with a ruin; terrain_clhash is equal on both sides (the room
# dug for the buildings is ordinary terrain ops). PHASE fastload and PHASE fullload: after loading
# a game saved here, the same ruins at the same places, still solid, and the hashes still equal.
# Screenshots: each ruin seen from an open spot (terrain_viewruin).
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 300
continue
call (void)Cbuf_AddText("terrain_ruins 1; terrain_ruins_max 3; terrain_seed 3; map drgbox\n")
condition 1 cls.signon == 4
ignore 1 30
continue
condition 1
call (void)Cbuf_AddText("god; notarget; crosshair 0; r_drawviewmodel 0; viewsize 120; echo PHASE placed; terrain_ents; terrain_clhash\n")
ignore 1 10
continue
call (void)Cbuf_AddText("terrain_viewruin 0\n")
ignore 1 20
continue
call (void)Cbuf_AddText("screenshot\n")
ignore 1 5
continue
call (void)Cbuf_AddText("terrain_viewruin 1\n")
ignore 1 20
continue
call (void)Cbuf_AddText("screenshot; save ruintest\n")
ignore 1 20
continue
call (void)Cbuf_AddText("load ruintest\n")
ignore 1 60
continue
call (void)Cbuf_AddText("echo PHASE fastload; terrain_ents; terrain_clhash\n")
ignore 1 10
continue
call (void)Cbuf_AddText("disconnect; load ruintest\n")
condition 1 cls.signon == 4
ignore 1 60
continue
condition 1
call (void)Cbuf_AddText("echo PHASE fullload; terrain_ents; terrain_clhash\n")
ignore 1 10
continue
call (void)Cbuf_AddText("condump\n")
ignore 1 5
continue
call (void)Cbuf_AddText("quit\n")
ignore 1 5
continue
