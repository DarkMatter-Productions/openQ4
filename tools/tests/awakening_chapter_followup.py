#!/usr/bin/env python3
"""Input-free M03 lock/save/volley and M04 encounter and cinematic probes.

The rescue probe observes the initial fight, then periodically kills attacking
Strogg through the AI event path to substitute for player covering fire. It
qualifies route handoff and evacuation sequencing, not encounter balance.
"""
from __future__ import annotations
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import time
from campaign_runtime import ROOT, task_path, sha256
from savegame_cross_load import CFG_REL, LOG_NAME, launch_command, stage_input, stop_process

SHIP = '''
#include "scripts/openq4/awakening/m03_airassault.script"
void main() {
    sys.wait(0.5);
    sys.killthread("map_m03aa::main");
    sys.firstPerson();
    map_m03aa::INTROCIN = false;
    map_m03aa::DRIVER = true;
    $topgun_driver.exitVehicle(1);
    sys.waitFrame();
    map_m03aa::DRIVER = false;
    $topgun.show(); $topgun.lock(0);
    while (sys.getcvar("oq4_lock_phase") != "target") { sys.waitFrame(); }
    sys.setSpawnArg("name", "oq4_lock_target");
    sys.setSpawnArg("health", "100000");
    sys.setSpawnArg("neverDormant", "1");
    sys.setSpawnArg("origin", $player1.getOrigin() + sys.angToForward($player1.getViewAngles()) * 1800);
    entity target = sys.spawn("monster_q4x_strogg_marine_mgun");
    sys.println("Q4_LOCK_TARGET_READY");
}
'''

# Test-only covering fire after the occupied approach has been observed. Use
# normal AI death/spawner notification; leave defenders and mission actors alone.
RESCUE_COVER = '''
void oq4_probe_cover() {
float pass;
float i;
sys.println("Q4_COVER_READY");
for (pass = 0; pass < 20; pass++) {
    for (i = 0; i < 4096; i++) {
        entity attacker = sys.getEntity("*" + i);
        if (isValidEntity(attacker)) {
            if (attacker.isA("monster_q4x_strogg_marine") && !attacker.isHidden() && attacker.getHealth() > 0) {
                if (sys.vecLength(attacker.getOrigin() - '80 -2740 350') < 500) {
                    sys.println("Q4_COVER " + attacker.getName());
                    attacker.kill();
                }
            }
        }
        if (i % 128 == 0) { sys.waitFrame(); }
    }
    sys.wait(8);
}
}
'''


def fov_queries(phase):
    return [f'echo Q4_FOV_{phase}', 'g_fov', 'listSpawnArgs player1', 'openq4_viewReport',
            'echo Q4_FOV_END']


def prison_scenes():
    # Observe the real bridge relay, then the cell release. Avoid any console
    # script source so the transfer-room checkpoint remains loadable.
    return [
        'noclip', 'set r_skipRender 1', 'wait 235', 'setviewpos 1850 -1410 560 3 155 0',
        'trigger trigger_relay_32', 'wait 72', 'setviewpos 1750 -1326 538 5 165 0',
        'set r_skipRender 0', 'wait 4', 'screenshot screenshots/drag.tga',
        'testMission monster_scientist_8', 'testMission grunt_dragger_1', 'testMission grunt_dragee',
        'wait 140', 'testMission monster_scientist_8', 'testMission grunt_dragger_1', 'testMission grunt_dragee',
        'setviewpos 1310 -1372 550 5 132 0', 'trigger trigger_once_19', 'wait 180',
        'testMission scientist_cell_beam_1', 'testMission monster_scientist_1',
        'testMission func_fx_1', 'testMission func_fx_2', 'testMission func_fx_6',
        'testMission monster_scientist_3', 'setviewpos -777 26 208 0 -90 0',
        'trigger trigger_once_54', 'trigger trigger_once_83', 'wait 60',
        'testMission monster_scientist_3', 'testMission monster_strogg_marine_sgun_15',
        'damage monster_scientist_3 10000', 'wait 4', 'testMission transfer_room_counter',
        'damage monster_strogg_marine_sgun_15 10000', 'damage monster_scientist_2 10000',
        'wait 75', 'testMission transfer_room_counter', 'setviewpos -776 0 208 0 -90 0',
        'wait 115', 'testMission transferRoomMakronMonitorOn', 'set s_showStartSound 1',
        # Isolate the cinematic from the random reinforcement wave.
        'testMission call timeForStraussCinematic', 'set r_skipRender 1', 'wait 480',
        'set r_skipRender 0', 'wait 2', 'testMission strauss', 'testMission cinematic_strauss_dekard',
        'screenshot screenshots/pod.tga', 'set r_skipRender 1', 'wait 1060', 'set r_skipRender 0',
        'wait 4', 'testMission player1', 'testMission transferRoomMakronMonitorOn',
    ]


def prison_lift(save):
    if not save:
        # Let the squad reach both pressure triggers. Cross the armed ledge
        # trigger as the player, then save during the ascent.
        return [
            'noclip', 'set r_skipRender 1', 'wait 235', 'setviewpos -488 1256 30 0 0 0',
            'testMission call unlockExitAccessDoor01', 'testMission call viperSquadIn',
            'testMission call makronWalkThrough', 'wait 140', 'testMission call finalPositions',
            'wait 240', 'setviewpos 96 1856 32 0 90 0', 'wait 36', 'testMission trigger_count_10',
            'setviewpos 112 2064 28 0 90 0', 'wait 70', 'set r_skipRender 0', 'wait 5',
            'testMission monster_q4x_tank_1', 'testMission exit_lift', 'saveGame lift', 'wait 6',
        ]
    return [
        'set g_stopTime 0', 'set r_skipRender 1', 'wait 410', 'set r_skipRender 0', 'wait 7',
        'testMission monster_q4x_tank_1', 'testMission exit_lift', 'screenshot screenshots/tank.tga',
        'damage monster_q4x_tank_1 10000', 'wait 230', 'testMission tolson_RS', 'testMission mitchell_RS',
        'testMission exit_lift', 'setviewpos 178 2614 18 5 28 0', 'wait 14',
        'set g_debugCinematic 1', 'testMission activateGui exit_lift', 'wait 205',
        'testMission cinematic_endLevel_dekard', 'testMission cinematic_endLevel_mitchell',
        'testMission cinematic_endLevel_tolson', 'testMission exit_lift', 'screenshot screenshots/squad.tga',
        'set r_skipRender 1', 'wait 210', 'testMission exit_lift', 'wait 230', 'set r_skipRender 0',
        'wait 10', 'testMission player1',
    ]


def check_prison_scene(case, save, log):
    failures = re.findall(r"(?m)^.*(?:scriptedMove:|WARNING: .*Thread '|Unknown effect .*func_fx_).*$", log)
    if case == 'scenes':
        patterns = [
            r'name=monster_scientist_8 health=\d+ hidden=0 .*origin=\(12\d\d',
            r'name=scientist_cell_beam_1 health=0 hidden=1 contents=0',
            r'name=monster_scientist_1 health=\d+ hidden=0 .*origin=\(1(?:0[78-9]|10)\d.* -12\d\d',
            r'name=monster_scientist_3 health=\d+ hidden=1 .*?\n[\s\S]*?name=monster_scientist_3 health=\d+ hidden=0',
            r'name=monster_strogg_marine_sgun_15 health=\d+ hidden=0',
            r'name=transfer_room_counter health=0', r'missing=transfer_room_counter\b',
            r'name=transferRoomMakronMonitorOn health=0 hidden=0',
            r'name=strauss health=\d+ hidden=0 .*bind=strauss_pod',
            r'name=cinematic_strauss_dekard .*torso=pr_dekard_glass',
            r'StartSound.*vo_dek_taktube[\s\S]*StartSound.*vo_strauss_muff[\s\S]*StartSound.*vo_tak_hangmom',
            r'name=player1 health=\d+ hidden=0 .*origin=\(-784 -256 144',
            r'name=transferRoomMakronMonitorOn health=0 hidden=1',
        ]
        for actor in ('grunt_dragger_1', 'grunt_dragee'):
            patterns += [rf'name={actor} .*torso=pr_drag_marine', f'missing={actor}']
        patterns.append('missing=monster_scientist_8')
        for fx in ('smoke/scorchsmoke_32', 'fire/spot_32', 'sparks/generic'):
            patterns.append(f'effect=effects/{fx} loop=1')
    elif not save:
        patterns = ['missing=trigger_count_10', r'name=monster_q4x_tank_1 health=[1-9]\d* hidden=0',
                    r'name=exit_lift health=0 .*origin=\(232 2640 -1\d{3}', 'name=exit_lift interactive=0']
    else:
        patterns = [r'name=monster_q4x_tank_1 health=[1-9]\d* hidden=0 .* -47\.',
                    'name=exit_lift interactive=0', 'name=exit_lift interactive=1',
                    r'testMissionGuiActivated: exit_lift', "'camera_cine_levelEnd_1' start",
                    r'name=exit_lift health=0 .*origin=\(232 2640 -\d+', 'Map: game/m05_bio']
        for actor in ('tolson_RS', 'mitchell_RS'):
            patterns.append(rf'name={actor} health=\d+ hidden=0 .*origin=\([^ ]+ 2[67]\d\d.* -47\.')
        for actor in ('dekard', 'mitchell', 'tolson'):
            patterns.append(rf'name=cinematic_endLevel_{actor} health=\d+ hidden=0')
        if 'origin=(232 2640 8)' not in log.partition('testMissionGuiActivated: exit_lift')[2]:
            failures.append('lift descended before the squad boarded')
    return failures + [f'{case}: missing {pattern}' for pattern in patterns if not re.search(pattern, log)]


def run(args, leg, save=None):
    home = args.output / leg
    game = home / 'q4xbase'
    game.mkdir(parents=True, exist_ok=False)
    lines = ['set g_autoExecAfterMapLoad ""', 'god', 'notarget']
    if args.case == 'lock':
        script = game/'maps/game/m03_airassault.script'
        script.parent.mkdir(parents=True)
        script.write_text(SHIP, encoding='ascii')
        if not save:
            lines += ['wait 90', 'teleport topgun', 'trigger topgun', 'wait 120',
                      'testVehicle topgun select 1', 'wait 180', 'set ai_disable 1',
                      'set oq4_lock_phase target', 'wait 5', 'echo Q4_ACQUIRING',
                      'testVehicle topgun', 'screenshot screenshots/acquiring.tga',
                      'wait 30', 'echo Q4_LOCKED', 'testVehicle topgun',
                      'screenshot screenshots/locked.tga', *fov_queries('ENTRY'),
                      'set g_stopTime 1', 'saveGame lock', 'wait 3']
        else:
            lines += [*fov_queries('RESTORED'), 'echo Q4_LOCK_RESTORED', 'testVehicle topgun',
                      'screenshot screenshots/restored.tga', 'set g_stopTime 0',
                      'echo Q4_FULL_VOLLEY', 'testVehicle topgun fire', 'testVehicle topgun fire',
                      'wait 27', 'echo Q4_EMPTY_VOLLEY', 'testVehicle topgun fire',
                      'wait 13', 'echo Q4_PARTIAL_VOLLEY',
                      'testVehicle topgun', 'testVehicle topgun fire', 'remove oq4_lock_target',
                      'wait 30', 'echo Q4_LOCK_LOST', 'testVehicle topgun',
                      'screenshot screenshots/lost.tga', 'testVehicle topgun exit',
                      'wait 90', *fov_queries('EXIT')]
    elif args.case == 'scenes':
        lines += prison_scenes()
    elif args.case == 'lift':
        lines = (lines[:1] if save else lines) + prison_lift(save)
    elif args.case == 'scientist':
        # The turret wave arms the one-shot. Isolate its call2 from the
        # separate squad move, whose actors are still at the map entrance.
        # Calling the installed function also keeps the saved program clean.
        if not save:
            lines += ['wait 180', 'noclip', 'setviewpos -490 -1920 563 5 157 0',
                      'trigger turretWaveOverTrig', 'wait 12', 'echo Q4_SCI_ARMED',
                      'testMission monster_scientist_7', 'testMission cellblock2_prisoner_7',
                      'testMission call cellblock2_prisoners', 'wait 42']
        else:
            lines += ['wait 42']
        lines += ['echo Q4_SCI_ACTIVE', 'testMission monster_scientist_7',
                  'testMission monster_scientist_5', 'testMission cellblock2_prisoner_7',
                  'screenshot screenshots/procedure.tga']
        if not save:
            lines += ['saveGame scientist', 'wait 6']
    else:
        cover = game/'scripts/openq4_probe_rescue.inc'
        cover.parent.mkdir(parents=True)
        cover.write_text(RESCUE_COVER, encoding='ascii')
        # Bring the escorts to the approach. The two map triggers must wake
        # the prisoners, start Klauson's entrance and dispatch both medics.
        setup = '''
            aiScriptedStop($tak);
            aiScriptedStop($darnell);
            $tak.setOrigin($tak_topLoop_CB1_1.getOrigin());
            $darnell.setOrigin($darnell_topLoop_CB1_1.getOrigin());
        '''
        # Let the initial gift/squad sequence finish before moving Tak. Keep
        # the observer above the corridor, clear of prisoner escape markers.
        # Four normal simulation tics per rendered frame keep this long AI
        # encounter bounded without changing physics or script time steps.
        lines += ['set r_skipRender 1', 'set s_showStartSound 1', 'set s_logSpeech 1',
                  'wait 450', 'noclip', 'setviewpos 162 -2228 542 7 325 0',
                  'script "'+' '.join(setup.split())+'"', 'wait 5', 'trigger trigger_once_158',
                  'wait 80', 'testMission cellblock1_prisoner_01', 'trigger trigger_once_123',
                  'wait 220', 'testMission marine_climbdown', 'setviewpos 355 -2700 503 13 270 0',
                  'wait 470', 'echo Q4_RESCUE_UPPER', 'aiDumpState',
                  'set r_skipRender 0', 'wait 1', 'screenshot screenshots/upper.tga', 'set r_skipRender 1',
                  # The script compiler requires includes at file scope.
                  # Close the console wrapper and provide its trailing body.
                  'script "} #include <scripts/openq4_probe_rescue.inc> void oq4_probe_tail() {"',
                  'testMission call oq4_probe_cover',
                  'wait 2450', 'echo Q4_RESCUE_END',
                  'aiDumpState', 'aiDumpState CB1_marine_medic_lwr -v',
                  'echo Q4_GRID8', 'script "sys.println($CB1_grid_8.isHidden())"']
        for number in ('01','02','03','05','07','08'):
            # Resolve by name: the script entity number can be reused by a
            # reinforcement after the prisoner has been removed.
            lines += [f'testMission cellblock1_prisoner_{number}']
        lines += ['echo Q4_EXIT', 'script "sys.println($CB1_exit_door_1.isLocked() + $CB1_exit_door_2.isLocked())"',
                  'echo Q4_EVACUATED', 'wait 670', 'set r_skipRender 0', 'wait 1', 'screenshot screenshots/rescue.tga']
    lines += ['echo Q4_FOLLOWUP_DONE', 'quit']
    cfg = game/CFG_REL
    cfg.parent.mkdir(parents=True)
    cfg.write_text('\n'.join(lines)+'\n', encoding='ascii')
    if save:
        stage_input(save, game/'savegames', args.case + '_in')
    options = argparse.Namespace(mode='load' if save else 'write', basepath=args.retail, game='q4xbase',
        tag=args.case, map='game/m03_airassault' if args.case=='lock' else 'game/m04_prison', xvfb=False,
        set=[('fs_awakeningpath',str(args.awakening_root)), ('fs_devpath',str(home)),
             ('fs_cachepath',str(args.cache)), ('com_gameMode','SP'), ('ui_autoJoin','0'),
             ('ui_retained','1'), ('ui_hudLayout','1'), ('g_autoSkipCinematics','0'),
             ('g_debugVehicle','1'), ('sys_consoleWindow','0'), ('r_fullscreenDesktop','0'), ('g_fov','110'),
             ('r_renderApi',args.renderer), ('com_fixedTic','4' if args.case=='rescue' else '1')])
    if args.case in ('scenes', 'lift'):
        options.set.append(('com_fixedTic', '3'))
    if args.case in ('scenes', 'rescue'):
        options.set += [('s_noSound', '0'), ('s_muteUnfocused', '0')]
    if args.case == 'rescue':
        options.set.append(('s_maxSoundsPerShader', '1'))
    exe = ROOT/'.install/openQ4-client_x64.exe'
    command = launch_command(options, exe, home)
    startup = None
    if os.name == 'nt':
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
    (home/'plan.json').write_text(json.dumps({'command':command,'input_control':False},indent=2))
    started = time.monotonic()
    logpath = game/'logs'/LOG_NAME
    with (home/'stdout.log').open('w') as output:
        process = subprocess.Popen(command,cwd=exe.parent,stdin=subprocess.DEVNULL,stdout=output,
                                   env=dict(os.environ, ALSOFT_DRIVERS='null') if args.case in ('scenes', 'rescue') else None,
                                   stderr=subprocess.STDOUT,startupinfo=startup)
        while process.poll() is None and time.monotonic()-started < args.timeout:
            time.sleep(0.5)
            log = logpath.read_text(errors='replace') if logpath.exists() else ''
            if (re.search(r'FATAL:|ERROR:|Compile failed|script runtime error|Assertion failed|could not restore saved state',log) or
                    any((exe.parent/'crashes').glob(f'*_{process.pid}_*.log'))):
                break
        stop_process(process)
    log = logpath.read_text(errors='replace') if logpath.exists() else ''
    log = re.sub(r'\^[0-9]', '', log)
    failures = re.findall(r'(?mi)^.*(?:FATAL:|ERROR:|Compile failed|script runtime error|Assertion failed|could not restore saved state|Unknown command).*$',log)
    if process.returncode != 0 or 'Q4_FOLLOWUP_DONE' not in log:
        failures.append(f'incomplete run / exit {process.returncode}')
    if args.case == 'lock':
        for phase, offset in ((('RESTORED', '-10'), ('EXIT', '0')) if save else (('ENTRY', '-10'),)):
            block = re.search(r'Q4_FOV_'+phase+r'\s*\n(.*?)Q4_FOV_END', log, re.S)
            if not block or not re.search(r'"g_fov" is:"110"', block.group(1)) or not re.search(
                    r'"openq4_scriptFovOffset"\s+"'+offset+r'(?:\.0*)?"', block.group(1)):
                failures.append(f'{phase}: custom FOV or turret offset lost')
        for marker in (('Q4_LOCK_RESTORED','Q4_LOCK_LOST') if save else ('Q4_ACQUIRING','Q4_LOCKED')):
            if marker not in log:
                failures.append('missing '+marker)
        if save:
            if re.findall(r'riVCWMissileTurret: fired (\d+) loaded rockets',log) != ['5','1']:
                failures.append('volley size or empty-magazine rejection does not match the HUD')
            if not re.search(r'testVehicleScreen: name=topgun index=1 .*locked=0',log.split('Q4_LOCK_LOST')[-1]):
                failures.append('lock display did not clear')
            empty = log.split('Q4_EMPTY_VOLLEY')[-1].split('Q4_PARTIAL_VOLLEY')[0]
            if 'action=fire name=topgun success=0' not in empty:
                failures.append('empty magazine fired after the weapon cooldown')
            phases = (('Q4_LOCK_RESTORED', '1', '0', '11111'),
                      ('Q4_EMPTY_VOLLEY', '1', '0', '00000'),
                      ('Q4_PARTIAL_VOLLEY', '1', '0', '10000'),
                      ('Q4_LOCK_LOST', '0', '0', None))
        elif not re.search(r'testVehicleScreen: name=topgun index=1 .*locked=1',log.split('Q4_LOCKED')[-1]):
            failures.append('target never locked')
        if not save:
            phases = (('Q4_ACQUIRING', '0', '1', '11111'), ('Q4_LOCKED', '1', '0', '11111'))
        for marker, locked, acquiring, loaded in phases:
            section = log.split(marker)[-1].split('Q4_',1)[0]
            screen = re.search(r'testVehicleScreen: name=topgun index=1 .*locked=(\d).*acquiring=(\d) loaded=(\d+)',section)
            if not screen or screen.group(1,2) != (locked,acquiring) or (loaded is not None and screen.group(3) != loaded):
                failures.append(f'{marker}: wrong lock/magazine screen state')
    elif args.case in ('scenes', 'lift'):
        failures += check_prison_scene(args.case, save, log)
    elif args.case == 'scientist':
        before, marker, active = log.partition('Q4_SCI_ACTIVE')
        if not save:
            armed = before.partition('Q4_SCI_ARMED')[2]
            for name in ('monster_scientist_7', 'cellblock2_prisoner_7'):
                if not re.search(rf'testMission: name={name} health=\d+ hidden=1 ', armed):
                    failures.append(f'{name} missing or already visible at arming')
        if not marker or not re.search(r'testMission: name=monster_scientist_7 health=[1-9]\d* hidden=0 contents=0 ', active):
            failures.append('scientist missing, hidden, dead or solid during procedure')
        if not re.search(r'testMissionAnim: name=monster_scientist_7 .*torso=work_on_human3_loop .*end=-1', active):
            failures.append('scientist procedure is not looping')
        if not re.search(r'testMission: name=cellblock2_prisoner_7 health=\d+ hidden=0 ', active):
            failures.append('last Cellblock 2 prisoner did not wake')
        if not re.search(r'testMission: name=monster_scientist_5 health=\d+ hidden=1 ', active):
            failures.append('the independent camera scientist changed')
        if re.search(r"Thread 'cellblock2_prisoners':", log):
            failures.append('Cellblock 2 script terminated early')
    else:
        if 'Q4_COVER ' not in log:
            failures.append('covering-fire fixture did not run')
        if re.search(r'scriptedMove:.*(?:made no progress|could not start)',log):
            failures.append('rescue or reinforcement movement failed')
        if not re.search(r'Q4_GRID8\s+1(?:\.0*)?\s',log):
            failures.append('last cell did not open')
        if not re.search(r'Q4_EXIT\s+0(?:\.0*)?\s', log):
            failures.append('rescue exit did not unlock')
        before, marker, after = log.partition('Q4_EVACUATED')
        if not marker or 'oq4_prison_cells1: Playing' not in before or 'oq4_prison_cells1: Playing' in after:
            failures.append('Cellblock 1 cries did not follow the occupied cells')
        if not re.search(r'oq4_prison_(?:cells[023]|hall|transfer|lower): Playing', after):
            failures.append('the rest of the prison went silent after the rescue')
        if set(re.findall(r'Playing sound/openq4/awakening/prisoners/prisoner_step(\d)', before)) != set('123'):
            failures.append('missing barefoot steps on the escape runs')
        if not re.search(r'SOUND_SPEECH .*shader=oq4_prisoner\d_(escape|free) ', before):
            failures.append('no escape dialogue')
        for cue in ('fox4_heywithlt', 'tak_opencells', 'fox4_openfire', 'fox1_extractcomp'):
            if not re.search(rf'SOUND_SPEECH .*shader=(?:oq4_)?vo_{cue} ', before):
                failures.append(f'missing rescue cue {cue}')
        for number in ('01','02','03','05','07','08'):
            if f'testMission: missing=cellblock1_prisoner_{number}' not in log:
                failures.append(f'prisoner {number} did not escape')
        fighters = re.findall(r'name=rvMonster\S+ def=monster_q4x_\S+.*?(?=\n  #|AI dump complete)', log, re.S)
        if not any('idAI.aifl.scripted = false' in actor and
                   re.search(r'idAI.lastAttackTime = [1-9]\d*', actor) for actor in fighters):
            failures.append('reinforcements did not leave scripted movement and attack')
    result = dict(passed=not failures,failures=failures,leg=leg,seconds=round(time.monotonic()-started,2))
    (home/'result.json').write_text(json.dumps(result,indent=2))
    print(json.dumps(result),flush=True)
    return result,game/'savegames'/f'{args.case}.save'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--retail',type=Path,required=True)
    parser.add_argument('--awakening-root',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--case',choices=('lock','rescue','scientist','scenes','lift'),required=True)
    parser.add_argument('--renderer',choices=('gl','vulkan'),default='gl')
    parser.add_argument('--timeout',type=float,default=420)
    args = parser.parse_args()
    args.retail=args.retail.resolve(strict=True)
    args.awakening_root=args.awakening_root.resolve(strict=True)
    args.output=task_path(args.output)
    args.cache=task_path(ROOT/'.tmp/awakening-m03-m04/gl/cache')
    args.output.mkdir(parents=True,exist_ok=True)
    runtime=ROOT/'.install'
    identity={name:sha256(runtime/name) for name in ('openQ4-client_x64.exe','baseoq4/game_x64.dll','baseoq4/pak0.pk4')}
    for name in ('openQ4-client_x64.exe','baseoq4/game_x64.dll'):
        assert identity[name]==sha256(ROOT/'builddir'/name), 'stage the current build first'
    first,save=run(args,'write')
    results=[first]
    if args.case in ('lock', 'scientist', 'lift') and first['passed']:
        second,_=run(args,'load',save)
        results.append(second)
    passed=all(r['passed'] for r in results) and all(sha256(runtime/name)==value for name,value in identity.items())
    (args.output/'report.json').write_text(json.dumps(dict(passed=passed,results=results,identity=identity),indent=2))
    return 0 if passed else 1


if __name__=='__main__':
    raise SystemExit(main())
