# Production co-op touch, native timer dispatch, and save entity round trip.
set pagination off
set confirm off
set debuginfod enabled off
set print thread-events off
break SV_Physics
ignore 1 8
run
python
import json
import os
from pathlib import Path
import gdb

def run(command):
    return gdb.execute(command, to_string=True)

def value(expr):
    return gdb.parse_and_eval(expr)

def integer(expr):
    return int(value(expr))

def number(expr):
    return float(value(expr))

def string(expr):
    return value('(char *)PR_GetString(' + expr + ')').string()

def function(expr):
    return string('qcvm->functions[' + expr + '].s_name') if integer(expr) else '-'

def vec(expr, data):
    for i, coord in enumerate(data):
        run('set %s[%d] = %.9g' % (expr, i, coord))

def initialize(num):
    run('set $p%d = EDICT_NUM(%d)' % (num, num))
    run('set $client = &svs.clients[%d]' % (num - 1))
    for field in ('active', 'spawned', 'knowntoqc'):
        run('set $client->%s = 1' % field)
    run('set $client->edict = $p%d' % num)
    run('set $client->message.data = $client->msgbuf')
    run('set $client->message.maxsize = sizeof($client->msgbuf)')
    run('set $client->datagram.data = $client->datagram_buf')
    run('set $client->datagram.maxsize = sizeof($client->datagram_buf)')
    run('set $p = $p%d' % num)
    run('set $p->v.classname = PR_SetEngineString("player")')
    run('set $p->v.flags = 8')
    run('set $p->v.health = 20')
    run('set $p->v.max_health = 100')
    run('set $p->v.movetype = 3')
    run('set $p->v.solid = 3')
    vec('$p->v.mins', (-1, -1, -1))
    vec('$p->v.maxs', (1, 1, 1))
    if integer('ED_FindFieldOffset("mega_health")') >= 0:
        run('set ((eval_t *)GetEdictFieldValueByName($p,"mega_health"))->_float = 250')
    maxarmor = integer('ED_FindFieldOffset("max_armor")')
    if maxarmor >= 0:
        run('set ((eval_t *)GetEdictFieldValueByName($p,"max_armor"))->_float = 500')
    return '$p%d' % num

def place(player, center):
    vec(player + '->v.origin', center)
    run('call (void)SV_LinkEdict(%s,1)' % player)

mod = os.environ['SUPPLY_TEST_MOD']
kind = os.environ.get('SUPPLY_TEST_CLASS', 'item_health')
expected = os.environ.get('SUPPLY_TEST_THINK', 'SUB_regen')
required_flag = int(os.environ.get('SUPPLY_TEST_REQUIRED_FLAG', '0'))
run('set $pickup = 0')
for i in range(3, integer('qcvm->num_edicts')):
    run('set $item = EDICT_NUM(%d)' % i)
    if integer('$item->free || $item->v.solid != 1') or string('$item->v.classname') != kind:
        continue
    if required_flag and not (integer('$item->v.spawnflags') & required_flag):
        continue
    if not integer('$item->coop_plain_supply'):
        continue
    run('set $pickup = $item')
    break
assert integer('$pickup != 0'), 'no admitted supply'
original_touch = integer('$pickup->v.touch')
center = [0.5 * (number('$pickup->v.absmin[%d]' % i) + number('$pickup->v.absmax[%d]' % i)) for i in range(3)]
first, second = initialize(1), initialize(2)
run('set $cvar = &sv_coop_supply_respawn')
assert number('$cvar->value') == 1 and number('sv_coop_supply_respawn_time.value') == 30
place(first, center)
assert integer('$pickup->v.solid == 0')
native = function('$pickup->v.think')
assert native == expected, native
assert abs(number('$pickup->v.nextthink - qcvm->time') - 30) < .01
assert integer('$pickup->v.touch') == original_touch
if kind.startswith('item_armor'):
    stat = 'armorvalue'
else:
    stat = {'item_shells': 'ammo_shells', 'item_spikes': 'ammo_nails'}.get(kind, 'health')
assert number(first + '->v.' + stat) > (20 if stat == 'health' else 0)
before = number(second + '->v.' + stat)
place(second, center)
assert number(second + '->v.' + stat) == before
assert abs(number('$pickup->v.nextthink - qcvm->time') - 30) < .01
saved = os.environ.get('SUPPLY_TEST_SAVE')
if saved:
    path = json.dumps(saved)
    run('set $file = (FILE *)fopen(%s,"w")' % path)
    run('call (void)ED_Write($file,$pickup)')
    run('call (int)fclose($file)')
    data = Path(saved).read_text()
    assert '"_coop_plain_supply" "1"' in data
    run('set $restored = ED_AllocFresh()')
    run('call (const char *)ED_ParseSavedEdict(%s,$restored)' % json.dumps(data[data.index('{')+1:]))
    assert integer('$restored->coop_plain_supply && !$restored->free')
    assert integer('$restored->v.think == $pickup->v.think && $restored->v.touch == $pickup->v.touch')
    assert abs(number('$restored->v.nextthink - $pickup->v.nextthink')) < .001
    run('call (void)ED_Free($restored)')
    run('set $restored = ED_AllocFresh()')
    old = data.replace('"_coop_plain_supply" "1"\n', '')
    run('call (const char *)ED_ParseSavedEdict(%s,$restored)' % json.dumps(old[old.index('{')+1:]))
    assert not integer('$restored->coop_plain_supply')
    run('call (void)ED_Free($restored)')
    print('SUPPLY_SAVE_ROUND_TRIP_PASSED', mod)
run('set qcvm->time = $pickup->v.nextthink')
run('call (void)SV_RunThink($pickup)')
assert integer('$pickup->v.solid == 1 && $pickup->v.model')
run('call (void)Cvar_SetQuick(&sv_coop_supply_respawn_time,"11")')
place(second, center)
assert number(second + '->v.' + stat) > before
assert integer('$pickup->v.solid == 0')
assert function('$pickup->v.think') == expected
assert abs(number('$pickup->v.nextthink - qcvm->time') - 11) < .01
run('set qcvm->time = $pickup->v.nextthink')
run('call (void)SV_RunThink($pickup)')
assert integer('$pickup->v.solid == 1 && $pickup->v.model')
# Even explicit enable value 1 does not replace native handling in classic.
run('call (void)Cvar_SetQuick(&sv_coop_classic,"1")')
run('set ' + first + '->v.' + stat + (' = 20' if stat == 'health' else ' = 0'))
place(first, center)
assert integer('$pickup->v.solid == 0')
assert abs(number('$pickup->v.nextthink - qcvm->time') - 11) > 1
if mod == 'qbj3' and kind == 'item_health':
    # The map's own counted health reaches its final permitted pickup.
    run('call (void)Cvar_SetQuick(&sv_coop_classic,"0")')
    run('set $counted = 0')
    for i in range(3, integer('qcvm->num_edicts')):
        run('set $item = EDICT_NUM(%d)' % i)
        if integer('$item->free || $item->v.solid != 1 || $item->v.target || $item->v.targetname'):
            continue
        if string('$item->v.classname') != 'item_health':
            continue
        run('set $count = GetEdictFieldValueByName($item,"count")')
        if number('$count->_float') > 0:
            run('set $counted = $item')
            break
    assert integer('$counted != 0 && !$counted->coop_plain_supply')
    run('set $count->_float = 1')
    run('set ' + second + '->v.health = 20')
    place(second, [0.5 * (number('$counted->v.absmin[%d]' % i) +
                         number('$counted->v.absmax[%d]' % i)) for i in range(3)])
    assert integer('$counted->v.solid == 0')
    assert function('$counted->v.think') == 'SUB_Remove'
    assert abs(number('$counted->v.nextthink - qcvm->time')) < .001
    print('SUPPLY_AUTHORED_COUNT_PASSED', mod)

print('SUPPLY_RUNTIME_PASSED', mod, kind)
end
quit
