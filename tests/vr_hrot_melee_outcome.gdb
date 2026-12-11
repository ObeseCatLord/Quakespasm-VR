# Exercise the audited HROT hit leaf via live server outcomes.
set pagination off
set confirm off
set debuginfod enabled off
set print thread-events off
set python print-stack full
break SV_Physics
run
python
import gdb

def run(command):
    gdb.execute(command, to_string=True)

def number(expression):
    return float(gdb.parse_and_eval(expression))

def integer(expression):
    return int(gdb.parse_and_eval(expression))

def outcome(first=True, trace='$trace'):
    return integer('SV_VRDirectMeleeOutcome($client,$p,&$client->cmd,1,%s,%d,$subtype,%s)' %
                   (trace, first, '$deadline' if first else '0'))

assert integer('SV_HrotSickleProgramLoaded()'), 'installed HROT QC pin rejected'
run('set $client = &svs.clients[0]')
run('set $p = EDICT_NUM(1)')
run('set $client->active = 1')
run('set $client->spawned = 1')
run('set $client->edict = $p')
run('set $client->protocol_qsvr = 1')
run('set $client->cmd.vr_active = 1')
run('set $client->cmd.vr_handpos_relative = 1')
run('set $client->cmd.vr_handrot[1] = 90')
run('set $p->v.health = 100')
run('set $p->v.view_ofs[2] = 22')
run('set $p->v.weapon = 4096')
run('set $p->v.weaponmodel = PR_SetEngineString("progs/v_sickle.mdl")')
run('set $p->v.think = 639')
run('set $p->v.nextthink = qcvm->time + 1')
run('set $p->v.v_angle[1] = 17')
run('set $cooldown = GetEdictFieldValueByName($p,"attack_finished")')
run('set $hostile = GetEdictFieldValueByName($p,"show_hostile")')
run('set $custom = GetEdictFieldValueByName($p,"customflags")')
run('set $subtype = (int *)Mem_Alloc(sizeof(int))')
run('set $deadline = (float *)Mem_Alloc(sizeof(float))')

assert outcome(trace='0'), 'sickle whiff rejected'
assert abs(number('$cooldown->_float - (float)qcvm->time') - .2) < .0001
assert number('$hostile->_float') == 0
assert integer('$p->v.think') == 639, 'physical swing scheduled desktop attack'
assert not outcome(trace='0'), 'cooldown ignored'

run('set $cooldown->_float = qcvm->time')
run('set $p->v.think = 526')
assert not outcome(trace='0'), 'scheduled native hit lost ownership'
run('set $p->v.think = 639')
run('set $custom->_float = 2048')
assert not outcome(trace='0'), 'limbo admitted a physical swing'
run('set $custom->_float = 0')

run('set $trace = (trace_t *)Mem_Alloc(sizeof(trace_t))')
run('set $trace->fraction = 0.5')
run('set $trace->endpos[0] = 16')
run('set $trace->endpos[2] = 22')
run('set $trace->plane.normal[0] = 1')
for target in ('$target', '$second', '$bystander'):
    run('set %s = ED_Alloc()' % target)
    run('set %s->v.health = 1000' % target)
    run('set %s->v.takedamage = 1' % target)
    run('set %s->v.solid = 2' % target)
    run('set %s->v.movetype = 4' % target)
    run('set %s->v.flags = 32' % target)
    run('set %s->v.classname = PR_SetEngineString("monster_ogre")' % target)

class NestedTrace(gdb.Breakpoint):
    def __init__(self):
        super().__init__('SV_VRAxeTraceLeaveFunction', internal=True)
        self.witnessed = False

    def stop(self):
        if integer('qcvm->xfunction == ED_FindFunction("T_Damage")') and integer(
                'qcvm->depth > 0 && qcvm->stack[qcvm->depth-1].f == &qcvm->functions[530]'):
            self.witnessed = True
            run('set pr_global_struct->trace_ent = (byte *)$bystander - (byte *)qcvm->edicts')
        return False

run('set $trace->ent = $target')
nested = NestedTrace()
try:
    assert outcome(), 'first sickle hit rejected'
    assert nested.witnessed, 'damage did not reach the nested trace test'
finally:
    nested.delete()
assert number('$target->v.health') == 990
assert number('$target->v.velocity[2]') == 50, 'native knockback missed struck entity'
assert number('$bystander->v.velocity[2]') == 0, 'nested trace redirected native knockback'
assert number('$p->v.v_angle[1]') == 17, 'native leaf leaked VR aim'
deadline = number('*$deadline')
run('set $trace->ent = $second')
assert outcome(first=False), 'second distinct sickle hit rejected'
assert number('$second->v.health') == 990
assert number('$second->v.velocity[2]') == 50
assert number('$cooldown->_float') == deadline, 'second hit restarted the cooldown'

run('set $p->v.weaponmodel = PR_SetEngineString("progs/v_goldsickle.mdl")')
run('set GetEdictFieldValueByName($p,"goldsickle_finished")->_float = qcvm->time + 30')
run('set $cooldown->_float = qcvm->time')
assert outcome(), 'golden sickle hit rejected'
assert number('$second->v.health') == 970, 'golden sickle lost native double damage'
run('set $client->cmd.vr_active = 0')
assert not outcome(first=False), 'desktop bypassed native weapon routing'
print('HROT_MELEE_NATIVE_OUTCOME_PASSED')
end
quit
