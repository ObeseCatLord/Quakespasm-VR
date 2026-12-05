# The giant spike (sv_giant.c) on the giant map from tools/giant/build_giant.py. Run:
#   DRG_ARGS="+gl_farclip 32768 +sv_maxvelocity 8000 +workshop_grapple_range 9000 +workshop_grapple_speed 4000 +workshop_grapple_pull 1100" \
#     tests/run-headless.sh tests/giant.gdb
# PHASE start: the view from the start (screenshot), giant_info. PHASE hook: grapple out, aimed at
# the giant's chest, fire held: viewpos rises far above the floor and follows the body (three
# giant_info / viewpos pairs a few seconds apart). PHASE weak: dropped, the giant stopped and slowed,
# rockets fired at the right calf weak point: giant_info shows hits > 0.
set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 300
continue
call (void)Cbuf_AddText("map giant\n")
ignore 1 120
continue
call (void)Cbuf_AddText("echo PHASE start; crosshair 1; giant_info; viewpos; screenshot\n")
ignore 1 10
continue
call (void)Cbuf_AddText("impulse 71\n")
ignore 1 30
continue
call (void)Cbuf_AddText("giant_aim; echo PHASE hook\n")
ignore 1 5
continue
call (void)Cbuf_AddText("screenshot; +attack\n")
ignore 1 400
continue
call (void)Cbuf_AddText("giant_info; viewpos; screenshot\n")
ignore 1 300
continue
call (void)Cbuf_AddText("giant_info; viewpos; screenshot\n")
ignore 1 300
continue
call (void)Cbuf_AddText("giant_info; viewpos; screenshot; -attack\n")
ignore 1 400
continue
call (void)Cbuf_AddText("echo PHASE weak; giant_walk 0; giant_rate 0.02; impulse 7\n")
ignore 1 30
continue
call (void)Cbuf_AddText("giant_aim 3; +attack\n")
ignore 1 100
continue
call (void)Cbuf_AddText("giant_aim 3\n")
ignore 1 100
continue
call (void)Cbuf_AddText("giant_aim 3\n")
ignore 1 100
continue
call (void)Cbuf_AddText("-attack; giant_aim 3; screenshot\n")
ignore 1 200
continue
call (void)Cbuf_AddText("giant_info; viewpos\n")
ignore 1 5
continue
call (void)Cbuf_AddText("condump\n")
ignore 1 5
continue
call (void)Cbuf_AddText("quit\n")
ignore 1 5
continue
