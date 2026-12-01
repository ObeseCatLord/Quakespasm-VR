set pagination off
set confirm off
set debuginfod enabled off
set print thread-events off
break SV_Physics
run
ignore 1 42
continue
set $ent = (edict_t*)((char*)sv.qcvm.edicts + karst_targets[0] * sv.qcvm.edict_size)
if (((int)$ent->v.flags) & 512) == 0
  echo Target did not settle before edit\n
  quit 2
end
set $before = $ent->v.origin[2]
set $x = $ent->v.origin[0]
set $y = $ent->v.origin[1]
set $z = $before + $ent->v.mins[2] - 53
set $point = (float*)malloc(12)
set $point[0] = $x
set $point[1] = $y
set $point[2] = $z
set $changed = (int)SV_Terrain_Edit(0, &$point[0], 98)
if $changed <= 0
  echo No floor cut\n
  quit 3
end
if (((int)$ent->v.flags) & 512) != 0
  echo Removed floor left monster grounded\n
  quit 4
end
ignore 1 75
continue
if $ent->v.origin[2] >= $before - 20 || (((int)$ent->v.flags) & 512) == 0
  printf "Monster did not settle below prior floor: %f -> %f\n", $before, $ent->v.origin[2]
  quit 5
end
printf "REMOVED SUPPORT: monster settled from %.1f to %.1f\n", $before, $ent->v.origin[2]
quit 0
