"""Puts each rule of NakedStart LE back to nothing, one at a time, and requires the
offline bench to go red. A bench that has never failed has tested nothing.

    set SKSE_SDK=<sdk root>      set VCVARS32=<vcvars32.bat>
    py -3.11 prove_both_ways.py

Each mutant is a text replacement in one source file. The mutated copy is built
into the bench in place of the real file; the real files are never touched.
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
TESTS = os.path.join(SRC, 'tests')
WORK = os.path.join(TESTS, 'build', 'mutants')
os.makedirs(WORK, exist_ok=True)

# (file, name, old, new)
MUTANTS = [
    ('Core.cpp', 'sleeps one tick late', 'if(++m_settle >= needed)', 'if(++m_settle > needed)'),
    ('Core.cpp', 'a paused tick no longer resets the quiet count',
     'if(!in.have3D || in.paused) { m_settle = 0; return false; }', 'if(!in.have3D || in.paused) { return false; }'),
    ('Core.cpp', 'quiet counts without control',
     'if(!movementEnabled) { m_settle = 0; return; }', ''),
    ('Core.cpp', 'a new cell no longer wakes it', 'if(in.cell != m_lastCell || dist > cfg.teleportDistance) teleported = true;',
     'if(dist > cfg.teleportDistance) teleported = true;'),
    ('Core.cpp', 'distance no longer counts', 'if(in.cell != m_lastCell || dist > cfg.teleportDistance) teleported = true;',
     'if(in.cell != m_lastCell) teleported = true;'),
    ('Core.cpp', 'rearm setting ignored', 'if(teleported && cfg.rearmOnTeleport)', 'if(teleported)'),
    ('Core.cpp', 'asleep still strips', 'return !m_dormant;\n\t}', 'return true;\n\t}'),
    ('Core.cpp', 'loot window before a pass puts it to sleep (the 1.2.1 bug)', 'if(!m_controlSeen)\n\t\t\t\tSay("loot menu ignored',
     'if(false)\n\t\t\t\tSay("loot menu ignored'),
    ('Core.cpp', 'ceiling removed', 'if((unsigned)(in.nowMs - m_startMs) > capMs) { Finish("time ceiling"); return false; }', ''),
    ('Core.cpp', 'loading a save no longer ends it', 'if(m_running) Finish("save loaded");', ''),
    ('Core.cpp', 'item menu no longer ends it', 'Finish("the player opened an item menu");', ';'),
    ('Core.cpp', 'GiftMenu forgotten', '"BarterMenu", "GiftMenu"', '"BarterMenu", "GiftMenux"'),
    ('Core.cpp', 'quest armor is removed', 'if(item.isQuest) return (cfg.unequipQuestArmor && item.isWorn) ? kUnequipOnly : kKeep;',
     'if(item.isQuest && false) return kKeep;'),
    ('Core.cpp', 'jewelry setting ignored', 'if(cfg.keepJewelry && item.isJewelry) return kKeep;', ''),
    ('Core.cpp', 'comma decimals refused', "if(*text == '.' || *text == ',')", "if(*text == '.')"),
    ('Core.cpp', 'values not clamped', 'c.settleSeconds    = Limit(c.settleSeconds,    1.0f, 600.0f,  45.0f);', ''),
    ('Core.cpp', 'NaN not caught', 'if(!(v == v)) return fallback;', ''),
    ('Core.cpp', 'tick counter wrap', '(unsigned)(in.nowMs - m_startMs) > capMs', 'in.nowMs > m_startMs + capMs'),
    ('Core.cpp', 'a new game does not clear state', 'm_settle = 0; m_dormant = false; m_haveAnchor = false; m_lastCell = 0;\n\t\tm_total = 0;',
     'm_settle = 0; m_haveAnchor = false; m_lastCell = 0;\n\t\tm_total = 0;'),

    ('Engine.cpp', 'fault count never disables', 'bool Disabled() { return s_faults >= kMaxFaults; }', 'bool Disabled() { return false; }'),
    ('Engine.cpp', 'wrong removal reason', 'const UInt32 kReason_Remove        = 4;', 'const UInt32 kReason_Remove        = 1;'),
    ('Engine.cpp', 'base container ignored for the count', 'const int total = (int)e->countDelta + BaseCount(base, e->type);',
     'const int total = (int)e->countDelta;'),
    ('Engine.cpp', 'quest alias ignored', 'if(HasExtra(x, kExtraData_AliasInstanceArray)) s.quest = true;', ''),
    ('Engine.cpp', 'quest flag ignored', 's.quest = (e->type->flags & kFlag_QuestItem) != 0;', 's.quest = false;'),
    ('Engine.cpp', 'worn not seen', 'if(HasExtra(x, kExtraData_Worn) || HasExtra(x, kExtraData_WornLeft))', 'if(false)'),
    ('Engine.cpp', 'wrong pause offset', 'const UInt32 kOff_NumPauseGame     = 0xC8;', 'const UInt32 kOff_NumPauseGame     = 0xCC;'),
    ('Engine.cpp', 'wrong movement bit', 'const UInt32 kControl_Movement     = 0x00000001;', 'const UInt32 kControl_Movement     = 0x00000400;'),
    ('Engine.cpp', 'extra chain not walked', 'guard++, d = d->next)', 'guard++, d = NULL)'),
    ('Engine.cpp', 'base-only armor never seen', 'if(Ok(base) && base->formType == kFormType_NPC)\n\t\t{\n\t\t\tTESContainer & c', 'if(false)\n\t\t{\n\t\t\tTESContainer & c'),
    ('Engine.cpp', 'wrong remove slot', 'const UInt32 kSlot_RemoveItem      = 0x56;', 'const UInt32 kSlot_RemoveItem      = 0x57;'),
    ('Engine.cpp', 'pointer check lets an odd pointer through', 'return v != 0 && (v & 3) == 0 && v < 0xFFFF0000;', 'return v != 0 && v < 0xFFFF0000;'),
    ('Engine.cpp', 'wrong player vtable slot for 3D', 'player->GetNiNode() != NULL', 'true'),
    ('Engine.cpp', 'a worn quest item is unequipped with no list', 'fn(equip, player, snaps[i].form, snaps[i].worn, 1,', 'fn(equip, player, snaps[i].form, NULL, 1,'),
    ('Engine.cpp', 'only armor stays armor', 'e->type->formType != kFormType_Armor) continue;\n\n\t\t\t\tconst int total', 'false) continue;\n\n\t\t\t\tconst int total'),
    ('Engine.cpp', 'an entry that stays worn is left on', 'if(!again[i].isWorn || Core::Decide(v, cfg) != Core::kRemove) continue;',
     'continue;'),
    ('Engine.cpp', 'the fallback also unequips what was already unequipped', 'Core::Decide(v, cfg) != Core::kRemove) continue;',
     'Core::Decide(v, cfg) == Core::kKeep) continue;'),
    ('Verify.cpp', 'a different game is accepted', 'if(tolerated < 1) tolerated = 1;', 'tolerated = 99;'),
]


def build_and_run(core, eng, ver):
    env = dict(os.environ)
    r = subprocess.run(['cmd', '/c', os.path.join(TESTS, 'build.bat'), core, eng, ver], capture_output=True, text=True, env=env, cwd=TESTS)
    exe = os.path.join(TESTS, 'build', 'harness.exe')
    if r.returncode != 0 or not os.path.isfile(exe):
        return None, r.stdout[-400:]
    p = subprocess.run([exe], capture_output=True, text=True, cwd=TESTS)
    return p.returncode, p.stdout


def main():
    for key in ('SKSE_SDK', 'VCVARS32'):
        if not os.environ.get(key):
            sys.exit('set %s first' % key)
    real = {n: os.path.join(SRC, n) for n in ('Core.cpp', 'Engine.cpp', 'Verify.cpp')}
    exe = os.path.join(TESTS, 'build', 'harness.exe')
    if os.path.isfile(exe):
        os.remove(exe)
    code, out = build_and_run(real['Core.cpp'], real['Engine.cpp'], real['Verify.cpp'])
    if code != 0:
        print(out[-1500:])
        sys.exit('the real sources do not pass: nothing to prove')
    print('real sources: green')

    caught = 0
    escaped = []
    for fname, name, old, new in MUTANTS:
        text = open(real[fname], encoding='utf-8').read()
        if text.count(old) != 1:
            print('  INVALID  %s: pattern found %d times' % (name, text.count(old)))
            escaped.append(name + ' (invalid pattern)')
            continue
        mutated = os.path.join(WORK, fname)
        open(mutated, 'w', encoding='utf-8').write(text.replace(old, new))
        args = {n: real[n] for n in real}
        args[fname] = mutated
        if os.path.isfile(exe):
            os.remove(exe)
        code, out = build_and_run(args['Core.cpp'], args['Engine.cpp'], args['Verify.cpp'])
        if code is None:
            print('  NOBUILD  %s\n%s' % (name, out))
            escaped.append(name + ' (did not build)')
        elif code == 0:
            print('  ESCAPED  %s' % name)
            escaped.append(name)
        else:
            caught += 1
            print('  caught   %s' % name)
    print('\n%d of %d mutants caught' % (caught, len(MUTANTS)))
    if escaped:
        print('NOT caught: %s' % ', '.join(escaped))
        sys.exit(1)


main()
