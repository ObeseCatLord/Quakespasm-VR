# Headless Dwell native swing against the installed pinned QuakeC.
# Exercises paired pose with mesh damage disabled, including delayed aim and reach.
set pagination off
set confirm off
set debuginfod enabled off
set print thread-events off
break SV_Physics
run
python
import gdb

def run(command):
    gdb.execute(command, to_string=True)

def integer(expr):
    return int(gdb.parse_and_eval(expr))

def number(expr):
    return float(gdb.parse_and_eval(expr))

def vector(expr, values):
    for axis, value in enumerate(values):
        run('set %s[%d] = %.9g' % (expr, axis, value))

run('set $client = &svs.clients[0]')
run('set $p = EDICT_NUM(1)')
run('call (void)Cvar_SetQuick(&sv_immersive_melee, "0")')
for field, value in (('active', 1), ('spawned', 1), ('knowntoqc', 1),
                     ('protocol_qsvr', 1)):
    run('set $client->%s = %d' % (field, value))
run('set $client->edict = $p')
run('set pr_global_struct->self = (int)((char *)$p - (char *)qcvm->edicts)')
run('set $put = ED_FindFunction("PutClientInServer")')
run('call (void)PR_ExecuteProgram($put - qcvm->functions)')
run('set $p->v.weapon = 4096')
run('set $p->v.weaponmodel = PR_SetEngineString("progs/v_axeb.mdl")')
run('set $p->v.think = 549')
run('set $p->v.nextthink = qcvm->time + 1')
run('set $p->v.health = 100')
run('set $p->v.deadflag = 0')
vector('$p->v.view_ofs', (0, 0, 22))
run('set $berserk = GetEdictFieldValueByName($p,"berserk_finished")')
run('set $berserk->_float = qcvm->time + 20')
run('set $customflags = GetEdictFieldValueByName($p,"customflags")')
run('set $customflags->_float = 0')
run('set $cooldown = GetEdictFieldValueByName($p,"attack_finished")')
run('set $cooldown->_float = qcvm->time')
if number('realtime') <= 0:
    run('set realtime = 1')
run('set $client->lastmovetime = realtime')
run('set $client->message.data = $client->msgbuf')
run('set $client->message.maxsize = sizeof($client->msgbuf)')
run('set $client->message.cursize = 0')
run('set $client->cmd.msec = 50')
run('set $client->cmd.seconds = 0.05')
run('set $client->cmd.buttons = 1')
for field in ('vr_active', 'vr_handpos_relative', 'vr_akimbo_active',
              'vr_akimbo_berserk'):
    run('set $client->cmd.%s = 1' % field)
run('set $client->cmd.vr_contact_received = realtime')
run('set $client->cmd.vr_contact.flags = 7')
run('set $client->cmd.vr_contact.weapon = 4096')
run('set $client->cmd.vr_contact.modelindex = SV_ModelIndex("progs/v_axeb.mdl")')

origin = [number('$p->v.origin[%d]' % i) for i in range(3)]
run('set $noop = ED_FindFunction("SUB_Null")')
for hand, y in enumerate((8, -8)):
    name = '$target%d' % hand
    run('set %s = ED_Alloc()' % name)
    run('set %s->v.health = 1000' % name)
    run('set %s->v.takedamage = 1' % name)
    run('set %s->v.solid = 2' % name)
    run('set %s->v.classname = PR_SetEngineString("monster_ogre")' % name)
    for field in ('th_pain', 'th_die'):
        run('set $callback = GetEdictFieldValueByName(%s,"%s")' % (name, field))
        run('set $callback->function = $noop - qcvm->functions')
    vector(name + '->v.origin', (origin[0] + 36, origin[1] + y, origin[2] + 22))
    vector(name + '->v.mins', (-4, -4, -4))
    vector(name + '->v.maxs', (4, 4, 4))
    vector(name + '->v.size', (8, 8, 8))
    run('call (void)SV_LinkEdict(%s, 0)' % name)
    vector('$client->cmd.vr_akimbo_muzzle[%d]' % hand, (8, y, 22))
    vector('$client->cmd.vr_akimbo_angles[%d]' % hand, (0, 0, 0))
    vector('$client->cmd.vr_contact.grip[%d]' % hand, (8, y, 22))
    run('set $client->cmd.vr_contact.speed[%d] = 2' % hand)

run('set $client->cmd.sequence = 2')
run('set $client->lastmovemessage = 2')
assert not integer('SV_VRContactCommandValid($client,$p,&$client->cmd)'), 'legacy damage contact still accepted'
run('set $client->cmd.vr_contact.flags = 0')
run('set $scope = (sv_vr_weapon_pose_scope_t *)Mem_Alloc(sizeof(sv_vr_weapon_pose_scope_t))')
run('set $client->cmd.buttons = 1')
run('call (void)SV_BeginPrivateVRWeaponPose($p,$client,&$client->cmd,$scope)')
assert integer('$scope->swing_model')
run('call (void)PR_ExecuteProgram(437)')
assert number('$cooldown->_float') > number('$scope->swing_previous_recovery')
run('call (void)SV_EndPrivateVRWeaponPoseGuarded($p,$scope,1)')
assert number('$client->private_vr_swing_until') > number('qcvm->time')
# Later camera and a second attack press during recovery must not redirect it.
vector('$client->cmd.vr_handrot', (0,90,0))
vector('$client->cmd.vr_akimbo_angles[0]', (0,90,0))
vector('$client->cmd.vr_akimbo_angles[1]', (0,90,0))
run('set $p->v.weaponframe = 10')
run('set $p->v.think = 438')
run('set $p->v.nextthink = qcvm->time')
for hand, distance in enumerate((88, 100)):
    name = '$target%d' % hand
    y = 8 if hand == 0 else -8
    vector(name + '->v.origin', (origin[0] + 8 + distance, origin[1] + y, origin[2] + 22))
    run('call (void)SV_LinkEdict(%s, 0)' % name)
class Probe(gdb.Breakpoint):
    def __init__(self):
        super().__init__('PF_traceline', internal=True)
        self.rays = []

    def stop(self):
        if integer('qcvm->xstatement == 12923'):
            start = [number('qcvm->globals[%d]' % i) for i in (4, 5, 6)]
            end = [number('qcvm->globals[%d]' % i) for i in (7, 8, 9)]
            self.rays.append([b - a for a, b in zip(start, end)])
        return False

probe = Probe()
assert integer('SV_RunPrivateVRWeaponThink($p,$client,&$client->cmd)')
assert any(abs(x - 96) < .01 and abs(y) < .01 and abs(z) < .01
           for x, y, z in probe.rays), 'delayed swing lost its aim or native reach'
assert number('$target0->v.health') < 1000, 'native berserk missed target 88 units away'
assert number('$target1->v.health') == 1000
assert [number('$p->v.origin[%d]' % i) for i in range(3)] == origin
print('DWELL_NATIVE_BERSERK_88_UNIT_HIT_AND_CONTACT_REJECTION_PASSED')
end
quit
