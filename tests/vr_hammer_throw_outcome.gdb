# Exercise the private contact queue and native projectile with released program data.
set pagination off
set confirm off
set debuginfod enabled off
set print thread-events off
set python print-stack full
break SV_Physics
run
python
import gdb, os

def run(s):
    gdb.execute(s, to_string=True)

def val(s):
    return gdb.parse_and_eval(s)

def field(name):
    return 'SV_CoopRespawnGetTypedField($p,"%s",2)->_float' % name

is_drake = os.environ['THROW_TEST_GAME'] == 'Tershibboleth'
profile = 10 if is_drake else 11
model = 'progs/v_hammer.mdl' if is_drake else 'progs/violentrumble/v_hammer.mdl'
assert int(val('SV_VRThrowContactProfile()')) == profile
run('set $p = EDICT_NUM(1)')
run('set $peer = &svs.clients[0]')
run('set $peer->active = 1')
run('set $peer->spawned = 1')
run('set $peer->edict = $p')
run('set $peer->protocol_qsvr = 1')
run('set $peer->offered_contact_profiles = 2')
run('set $peer->weapon_contact_last_mode = 8')
run('set $peer->weapon_contact_last_profile = %d' % profile)
run('set realtime = 10')
run('set $peer->lastmovetime = realtime')
run('set $p->v.health = 100')
run('set $p->v.flags = 8')
run('set $p->v.weapon = %d' % (4096 if is_drake else 262144))
run('set $p->v.ammo_cells = 32')
run('set $p->v.think = %d' % (1431 if is_drake else 2781))
run('set $p->v.weaponmodel = PR_SetEngineString("%s")' % model)
run('set %s = 0' % field('hammer_finished'))
run('set %s = 0' % field('attack_finished'))
if is_drake:
    for name in ('arsenal', 'war'):
        run('set %s = 131072' % field(name))
else:
    run('set %s = 262144' % field('items2'))
    run('set %s = 0' % field('weaponismoditems'))
for i in range(2, int(val('qcvm->num_edicts'))):
    run('set $spawn = EDICT_NUM(%d)' % i)
    if val('PR_GetString($spawn->v.classname)').string() == 'info_player_start':
        break
else:
    raise AssertionError('expected player start')
for axis in range(3):
    run('set $p->v.origin[%d] = $spawn->v.origin[%d]' % (axis, axis))
run('set $p->v.origin[2] += 16')
run('set $p->v.angles[1] = 23')
run('set $p->v.v_angle[1] = 23')
run('set pr_global_struct->trace_fraction = .37')
run('set $cmd = (usercmd_t *)Mem_Alloc(sizeof(usercmd_t))')
run('set $cmd->sequence = 11')
run('set $cmd->msec = 14')
run('set $cmd->vr_active = 1')
run('set $cmd->vr_handpos_relative = 1')
run('set $cmd->vr_contact_received = realtime')
run('set $cmd->vr_contact.flags = 18')
run('set $cmd->vr_contact.weapon = $p->v.weapon')
run('set $cmd->vr_contact.modelindex = SV_ModelIndex("%s")' % model)
run('set $cmd->vr_contact.grip[1][1] = 2')
run('set $cmd->vr_contact.base[1][1] = 2')
run('set $cmd->vr_contact.tip[1][1] = 3')
run('set $wire = (sizebuf_t *)Mem_Alloc(sizeof(sizebuf_t))')
run('set $wire->data = (byte *)Mem_Alloc(1024)')
run('set $wire->maxsize = 1024')
run('call (void)CL_WritePrivateUsercmd($wire,$cmd,0,0)')
run('set net_message = *$wire')
run('call (void)MSG_BeginReading()')
run('set $decoded = (usercmd_t *)Mem_Alloc(sizeof(usercmd_t))')
assert int(val('SV_ReadPrivateUsercmd($decoded,11,0,0)'))
assert int(val('msg_readcount == $wire->cursize')), 'throw changed the command framing'
assert int(val('$decoded->vr_contact.flags == 18 && $decoded->vr_contact.weapon == $p->v.weapon'))
run('set $cmd = $decoded')
run('set $cmd->vr_contact_received = realtime')
run('set $peer->offered_contact_profiles = 0')
assert not int(val('SV_VRContactSampleValid($peer,$p,$cmd)')), 'unnegotiated throw admitted'
run('set $peer->offered_contact_profiles = 2')
assert int(val('SV_VRContactSampleValid($peer,$p,$cmd)')), 'release command rejected'
assert int(val('SV_VRContactProcessCommand($peer,$p,$cmd)')), 'release disrupted owner'
assert abs(float(val('$p->v.ammo_cells')) - (7 if is_drake else 27)) < .01
assert abs(float(val('pr_global_struct->trace_fraction')) - .37) < .01
assert float(val('$p->v.v_angle[1]')) == 23
assert int(val('SV_VRContactProcessCommand($peer,$p,$cmd)')), 'duplicate disrupted owner'
assert abs(float(val('$p->v.ammo_cells')) - (7 if is_drake else 27)) < .01
found = False
for i in range(2, int(val('qcvm->num_edicts'))):
    run('set $shot = EDICT_NUM(%d)' % i)
    if not int(val('$shot->free')) and val('PR_GetString($shot->v.classname)').string().lower() in ('mjolnir','hammer','throwham','missile_hammer') and abs(float(val('$shot->v.velocity[1]'))) > 100:
        assert float(val('$shot->v.velocity[1]')) > 0
        assert abs(float(val('$shot->v.velocity[0]'))) < .01
        assert abs(float(val('$shot->v.origin[1] - $p->v.origin[1]')) - 2) < .01
        found = True
        break
assert found, 'native release did not create a projectile along the release vector'
print('NATIVE_HAMMER_THROW_PASSED',os.environ['THROW_TEST_GAME'])
end
quit
