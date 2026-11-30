set pagination off
set confirm off
set debuginfod enabled off
handle SIG32 SIG33 SIG34 SIG35 SIGPIPE SIGUSR1 nostop noprint pass
break SCR_UpdateScreen
run
ignore 1 120
continue
define verify_world
  if karst_targets[0] == 0 || karst_targets[1] == 0 || karst_beacon == 0 || terrain_client == 0
    echo KARST SETUP FAILED\n
    quit 2
  end
  set $serverhash = (unsigned long long)Terrain_Hash(terrain_active)
  set $clienthash = (unsigned long long)Terrain_Hash(terrain_client)
  if $serverhash != $clienthash
    echo KARST HASH MISMATCH\n
    quit 3
  end
  printf "KARST BASE MATCH %llx\n", $serverhash
  set $pl = (edict_t*)((char*)sv.qcvm.edicts + sv.qcvm.edict_size)
  set $beacon = (edict_t*)((char*)sv.qcvm.edicts + karst_beacon * sv.qcvm.edict_size)
end
define visit_exit
  set $pl->v.origin[0] = $beacon->v.origin[0]
  set $pl->v.origin[1] = $beacon->v.origin[1]
  set $pl->v.origin[2] = $beacon->v.origin[2]
  ignore 1 6
  continue
end
define defeat
  set $target = (edict_t*)((char*)sv.qcvm.edicts + karst_targets[$arg0] * sv.qcvm.edict_size)
  call (void)PR_SwitchQCVM(&sv.qcvm)
  set $td = (dfunction_t*)ED_FindFunction("T_Damage")
  set {int}(&sv.qcvm.globals[4]) = karst_targets[$arg0] * sv.qcvm.edict_size
  set {int}(&sv.qcvm.globals[7]) = sv.qcvm.edict_size
  set {int}(&sv.qcvm.globals[10]) = sv.qcvm.edict_size
  set sv.qcvm.globals[13] = 999
  call (void)PR_ExecuteProgram($td - sv.qcvm.functions)
  call (void)PR_SwitchQCVM(0)
  ignore 1 6
  continue
end
verify_world
visit_exit
if karst_finished || karst_dead
  quit 4
end
echo KARST EARLY EXTRACTION BLOCKED\n
set $before = (unsigned long long)Terrain_Hash(terrain_active)
set $sx = $pl->v.origin[0]
set $sy = $pl->v.origin[1]
set $sz = $pl->v.origin[2]
set $pl->v.origin[0] = -1060
set $pl->v.origin[1] = 0
set $pl->v.origin[2] = -92
call (int)SV_Terrain_Edit(0, &$pl->v.origin[0], 76)
set $pl->v.origin[0] = $sx
set $pl->v.origin[1] = $sy
set $pl->v.origin[2] = $sz
ignore 1 45
continue
verify_world
if $serverhash == $before
  quit 10
end
echo KARST EDIT MATCH

defeat 0
if karst_finished || karst_dead != 1
  quit 5
end
defeat 1
if !karst_finished || karst_dead != 3
  quit 6
end
echo KARST LOWER FIRST PASSED\n
call (void)Cbuf_AddText("map drgbox\n")
ignore 1 120
continue
verify_world
defeat 1
if karst_finished || karst_dead != 2
  quit 7
end
defeat 0
if karst_finished || karst_dead != 3
  quit 8
end
visit_exit
if !karst_finished
  quit 9
end
echo KARST UPPER FIRST PASSED\n
call (void)Cbuf_AddText("condump; screenshot\n")
ignore 1 6
continue
quit 0
