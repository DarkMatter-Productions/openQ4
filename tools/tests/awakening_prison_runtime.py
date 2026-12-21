#!/usr/bin/env python3
"""M04 cellblocks, ambience, console and camera sequences, without device input.

The camera controls use real map triggers, normal damage and the authored death
counter. Source maps/scripts stay untouched; save legs use no console scripts.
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
from awakening_content_repairs import check_prisoner_cast
from savegame_cross_load import CFG_REL, LOG_NAME, launch_command, stage_input, stop_process


AMBIENCE = ('cells0', 'cells1', 'cells2', 'cells3', 'hall', 'transfer', 'lower')
TALK_GRIDS = {1: 'CB1_grid_1', 2: 'CB2_grid_2', 3: 'CB2_grid_14'}
CELLS = (
    # Encounter order, map trigger, squad mark, view outside the field, occupant.
    (0, 'trigger_once_2', 'tactpos_2', '1742 -1513 525 5 270 0', None),
    (3, 'trigger_once_155', None, '-1670 -1544 417 6 180 0', '2'),
    (2, 'turretWaveOverTrig', 'toploop_8', '-552 -2768 478 6 270 0', '2'),
    (1, 'trigger_once_158', 'topLoop_CB1_1', '552 -2768 478 6 270 0', '01'),
)


def cell_commands(cast):
    lines = ['set s_showStartSound 1', 'set s_logSpeech 1', 'wait 180']
    for name in cast:
        lines += [f'echo CAST_BEGIN_{name}', f'listSpawnArgs {name}', 'echo CAST_END']
    for block, trigger, mark, view, occupant in CELLS:
        # Skip unrelated fights. Bring the escorts along so the movement
        # callback sharing the prisoners' trigger has a reachable destination.
        if mark:
            lines += [f'script "aiScriptedStop($tak); aiScriptedStop($darnell); '
                      f'$tak.setOrigin($tak_{mark}.getOrigin()); $darnell.setOrigin($darnell_{mark}.getOrigin());"']
        checks = [f'testMission {name}' for name in cast if name.startswith(f'cellblock{block}_')]
        lines += [f'setviewpos {view}', 'wait 4']
        if block == 2:
            lines += ['trigger turretWaveOverTrig', 'wait 5']  # first activation arms it
        lines += [f'echo PRISON_BEFORE{block}', *checks, 'echo PRISON_SAMPLE_END',
                  f'trigger {trigger}', 'wait 25', f'echo PRISON_AFTER{block}', *checks]
        if block == 2:
            lines += ['testMission monster_scientist_7']
        if occupant:
            target = f'cellblock{block}_prisoner_{occupant}'
            # Exercise the player's focus and talk button with the grid up.
            # Calling openq4_testSpeak here would bypass both.
            lines += [f'testMission {TALK_GRIDS[block]}', f'openq4_testInput 450 aim {target}', 'wait 9',
                      f'openq4_testInput 90 attack aim {target}', 'wait 80']
            if block == 1:
                lines += [f'damage {target} 2 damage_machinegun', 'wait 60',
                          f'damage {target} 2 damage_machinegun', 'wait 60', f'testMission {target}']
        lines += ['echo PRISON_SAMPLE_END']
    return lines


def check_cells(log, cast, samples, failures):
    # A missing model causes a deliberate fallback at spawn. An actor
    # can still wake and pose correctly while using the wrong body.
    spawned = dict(re.findall(r'CAST_BEGIN_(\w+)\s+(.*?)CAST_END', log, re.S))
    for name, variant in cast.items():
        args = dict(re.findall(r'^"([^"]+)"\s+"([^"]*)"', spawned.get(name, ''), re.M))
        kind, skin = ('char', 'live') if name.startswith('cellblock') else ('env', 'dead')
        if (args.get('classname') != f'{kind}_oq4_prisoner_{variant}' or not args.get('def_head')
                or args.get('skin') != f'skins/openq4/prisoner/{skin}{variant}'
                or args.get('model') != 'model_oq4_prisoner'):
            failures.append(f'{name} did not spawn with its assigned body, head and skin')
    for block, _, _, _, occupant in CELLS:
        before = samples.get(f'BEFORE{block}', '')
        after = samples.get(f'AFTER{block}', '')
        actor = rf'name=(cellblock{block}_prisoner_\d+) health=[1-9]\d* hidden='
        hidden = set(re.findall(actor + '1', before))
        awake = set(re.findall(actor + '0', after))
        posed = set(re.findall(rf'testMissionAnim: name=(cellblock{block}_prisoner_\d+) .*torso=\w+ .*end=-1', after))
        if len(hidden) != (5, 6, 7, 7)[block] or hidden != awake or awake != posed:
            failures.append(f'block {block} did not wake every prisoner in a loop')
        if block == 2 and 'work_on_human3_loop' not in after:
            failures.append('turret corridor trigger did not start the procedure')
        if occupant:
            voice = 2 if block == 2 else 1
            if not re.search(rf'name={TALK_GRIDS[block]} health=0 hidden=0 contents=1 ', after):
                failures.append(f'block {block} talk test requires a closed, solid grid')
            if not re.search(rf'SOUND_SPEECH .*shader=oq4_prisoner{voice}_reply[123] ', after):
                failures.append(f'no reply through the closed field in block {block}')
    pains = set(re.findall(r'SOUND_SPEECH .*shader=oq4_prisoner1_pain([12]) ', samples.get('AFTER1', '')))
    if pains != {'1', '2'}:
        failures.append('the scripted prisoner did not use both pain reactions')


def check_ambience(log, failures):
    # Each speaker starts once at spawn, before the test config can turn
    # on logging. Include that first draw when checking the six-take sets.
    expected = {f'{bank}_{i}' for bank in (*AMBIENCE, 'procedure') for i in range(1, 7)}
    loaded = set(re.findall(r'(?:OGG|WAV) sound/openq4/awakening/prison/(\w+)', log))
    if '"s_maxSoundsPerShader" is:"1"' not in log or loaded != expected:
        failures.append('minimum sound preset did not load all 48 cries')
    if re.search(r'StartSound.*(?:prison_screamloop|ambient_1shot_scream)', log):
        failures.append('original scream loop or one-shot still active')
    before, marker, after = log.partition('PRISON_DOOR')
    shot = re.compile(r'StartSound.*oq4_prison_procedure: .*Playing sound/openq4/awakening/prison/procedure_[1-6]')
    if not marker or shot.search(before) or len(shot.findall(after)) != 1:
        failures.append('expected one procedure cry on trigger_once_19')
    initial = dict(re.findall(r'PRISON_FIRST_(\w+)\s+(.*?)PRISON_FIRST_END', log, re.S))
    for bank in AMBIENCE:
        first = re.search(r'"oq4_lastCry"\s+"([0-5])"', initial.get(bank, ''))
        played = re.findall(rf'StartSound.*oq4_prison_{bank}: .*Playing sound/openq4/awakening/prison/{bank}_(\d)', log)
        if not first or len(played) < 6:
            failures.append(f'{bank} did not reach a second set of cries')
            continue
        order = [str(int(first[1]) + 1), *played]
        groups = (order[i:i+6] for i in range(0, len(order), 6))
        if any(a == b for a, b in zip(order, order[1:])) or any(len(set(g)) != len(g) for g in groups):
            failures.append(f'{bank} repeated a cry early ({"".join(order)})')


def inspect_camera(label):
    return [f'echo PRISON_{label}', 'testMission prison_camera_8', 'testMission monster_grunt_2',
            'testMission monster_gunner_1', 'listThreads', 'echo PRISON_SAMPLE_END']


def commands(args):
    lines = ['set g_autoExecAfterMapLoad ""', 'set g_stopTime 0', 'set r_skipRender 1']
    if not args.source:
        lines += ['god', 'notarget', 'wait 60', 'noclip']
    if args.case == 'cells':
        return lines + cell_commands(args.cast)
    if args.case == 'ambience':
        lines += ['s_maxSoundsPerShader', 'listSamples', 'set s_showStartSound 1']
        speakers = ('speaker_7', 'speaker_8', 'speaker_14', 'speaker_10', 'hallofhorrors1', 'speaker_11', 'speaker_12')
        for bank, speaker in zip(AMBIENCE, speakers):
            lines += [f'echo PRISON_FIRST_{bank}', f'listSpawnArgs {speaker}', 'echo PRISON_FIRST_END']
        # Let Tak finish the opening gift before leaving the entrance.
        return lines + ['wait 180', 'setviewpos 1310 -1372 550 5 132 0', 'wait 40', 'echo PRISON_DOOR',
                        'trigger trigger_once_19', 'wait 3020', 'set s_showStartSound 0']
    if args.case == 'console':
        lines += ['setviewpos 1416 -3104 528 0 0 0']
        if not args.source:
            lines += ['trigger security_alarm_1', 'wait 5', 'trigger trigger_relay_15', 'wait 90']
        for label in ('FIRST', 'REPEAT'):
            if label == 'REPEAT':
                lines += ['trigger trigger_relay_15', 'wait 90']
            lines += [f'echo PRISON_{label}', 'testMission sec_windowShield_01',
                      'testMission sec_windowShield_02', 'listSpawnArgs func_static_54011',
                      's_soundDistances sound/ambience/alarms_buzzers/1shot_alarm01_q4xdm7',
                      'echo PRISON_SAMPLE_END']
        lines += ['set g_stopTime 1', 'saveGame prison', 'wait 3']
    else:
        # Stay by the preceding camera, clear of trigger_once_155's volume.
        lines += ['setviewpos -480 -1590 550 0 180 0']
        if not args.source:
            lines += ['trigger prison_camera_8', 'wait 30', 'echo PRISON_CAMERA_AWAKE',
                      'testMission prison_camera_8', 'aiDumpState prison_camera_8 -v', 'echo PRISON_SAMPLE_END']
            if args.case == 'camera-early':
                lines += ['damage prison_camera_8 10000', 'wait 10']
            lines += [('testMission call gruntAndGunnerAttack' if args.baseline else 'trigger trigger_once_155'), 'wait 10']
            if args.case == 'camera-late':
                lines += ['damage prison_camera_8 10000', 'wait 5']
            if args.save_pending:
                return lines + inspect_camera('PENDING') + ['set g_stopTime 1', 'saveGame prison', 'wait 3']
        # The bypass's initial four-second wait identifies the relay-owned hack
        # before its thread enters shared AI movement helpers.
        lines += [('wait 30' if args.case == 'camera-early' else 'wait 240'), *inspect_camera('BEFORE_DEATHS'),
                  'set r_skipRender 0', 'wait 1', 'screenshot screenshots/camera.tga', 'set r_skipRender 1']
        if args.case != 'camera-early':
            lines += ['damage monster_grunt_2 10000', 'damage monster_gunner_1 10000',
                      'wait 5', *inspect_camera('AFTER_DEATHS')]
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--retail', type=Path, required=True)
    parser.add_argument('--awakening-root', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--case', choices=('cells', 'ambience', 'console', 'camera-early', 'camera-late', 'camera-alive'), required=True)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--save-pending', action='store_true')
    parser.add_argument('--baseline', action='store_true', help='Expect the demonstrated original defect')
    parser.add_argument('--renderer', choices=('gl', 'vulkan'), default='gl')
    parser.add_argument('--timeout', type=float, default=300)
    args = parser.parse_args()
    if args.case in ('cells', 'ambience') and (args.source or args.baseline or args.save_pending):
        parser.error(f'{args.case} checks a fresh map')
    runtime = ROOT/'.install'
    exe = runtime/'openQ4-client_x64.exe'
    identity = {name: sha256(runtime/name) for name in
                ('openQ4-client_x64.exe', 'baseoq4/game_x64.dll', 'baseoq4/pak0.pk4')}
    if args.case in ('cells', 'ambience'):
        identity['baseoq4/pak3.pk4'] = sha256(runtime/'baseoq4/pak3.pk4')
    if args.case == 'cells':
        args.cast = check_prisoner_cast((ROOT/'src/game/awakening/CampaignRepairs.inl').read_text(encoding='utf-8'))
        identity['baseoq4/zpak_english_awakening.pk4'] = sha256(runtime/'baseoq4/zpak_english_awakening.pk4')
    if not args.baseline:
        for name in ('openQ4-client_x64.exe', 'baseoq4/game_x64.dll'):
            assert identity[name] == sha256(ROOT/'builddir'/name), 'Stage the current build first'
    home = task_path(args.output)
    game = home/'q4xbase'
    game.mkdir(parents=True, exist_ok=False)
    if args.source:
        stage_input(args.source.resolve(strict=True), game/'savegames', 'prison_in')
    cfg = game/CFG_REL
    cfg.parent.mkdir(parents=True)
    cfg.write_text('\n'.join(commands(args) + ['echo PRISON_DONE', 'quit'])+'\n', encoding='ascii')
    settings = [('fs_awakeningpath', str(args.awakening_root.resolve(strict=True))),
                ('fs_devpath', str(home)), ('fs_cachepath', str(task_path(ROOT/'.tmp/awakening-m03-m04/gl/cache'))),
                ('com_gameMode', 'SP'), ('ui_autoJoin', '0'), ('ui_retained', '1'),
                ('r_renderApi', args.renderer), ('sys_consoleWindow', '0'),
                ('r_fullscreenDesktop', '0'), ('com_fixedTic', '4'), ('g_autoSkipCinematics', '0')]
    if args.case in ('console', 'ambience', 'cells'):
        settings += [('s_noSound', '0'), ('s_muteUnfocused', '0')]
    if args.case == 'ambience':
        settings.append(('s_maxSoundsPerShader', '1'))
    options = argparse.Namespace(mode='load' if args.source else 'write', basepath=args.retail.resolve(strict=True),
        game='q4xbase', tag='prison', map='game/m04_prison', xvfb=False, set=settings)
    command = launch_command(options, exe, home)
    (home/'plan.json').write_text(json.dumps(dict(command=command, identity=identity, input_control=False,
        source=None if not args.source else dict(path=str(args.source), sha256=sha256(args.source))), indent=2))
    startup = None
    if os.name == 'nt':
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
    logpath = game/'logs'/LOG_NAME
    started = time.monotonic()
    with (home/'stdout.log').open('w') as output:
        process = subprocess.Popen(command, cwd=runtime, stdin=subprocess.DEVNULL, stdout=output,
            stderr=subprocess.STDOUT, startupinfo=startup, env={**os.environ, 'ALSOFT_DRIVERS': 'null'})
        while process.poll() is None and time.monotonic()-started < args.timeout:
            time.sleep(.5)
            log = logpath.read_text(errors='replace') if logpath.exists() else ''
            if re.search(r'ERROR:|Compile failed|script runtime error|Assertion failed', log):
                break
        stop_process(process)
    log = re.sub(r'\^[0-9]', '', logpath.read_text(errors='replace') if logpath.exists() else '')
    failures = re.findall(r'(?mi)^.*(?:ERROR:|Compile failed|script runtime error|Assertion failed|Unknown command|^entity not found).*$', log)
    if process.returncode != 0 or 'PRISON_DONE' not in log:
        failures.append(f'incomplete run / exit {process.returncode}')
    if args.case in ('cells', 'ambience') and 'scriptedMove:' in log:
        failures.append('scripted movement failed during the prison probe')
    samples = dict(re.findall(r'(?m)^PRISON_(\w+)\s*\n(.*?)^PRISON_SAMPLE_END', log, re.S))
    if args.case.startswith('camera-') and not args.source:
        awake = samples.get('CAMERA_AWAKE', '')
        if not re.search(r'name=prison_camera_8 health=100 hidden=0', awake) or 'idAI.aifl.awake = true' not in awake:
            failures.append('camera failed to wake')
        if 'name=prison_camera_8 anim=scan' not in awake:
            failures.append('camera failed to scan')
    if args.case == 'cells':
        check_cells(log, args.cast, samples, failures)
    elif args.case == 'ambience':
        check_ambience(log, failures)
    elif args.case == 'console':
        positions = [re.findall(r'testMission: name=sec_windowShield_0[12].*origin=\(([^)]+)\)',
                               samples.get(label, '')) for label in ('FIRST', 'REPEAT')]
        moved_again = positions[0] != positions[1]
        if len(positions[0]) != 2 or moved_again != args.baseline:
            failures.append('unexpected shutter movement on repeated console activation')
        if not args.baseline and '"gui_noninteractive"  "1"' not in samples.get('REPEAT', ''):
            failures.append('completed console still interactive')
        if 'SOUND_DISTANCE_END channels=0' not in samples.get('FIRST', ''):
            failures.append('first console use did not silence the alarm')
        if not args.baseline and 'SOUND_DISTANCE_END channels=0' not in samples.get('REPEAT', ''):
            failures.append('repeated console use restarted the alarm')
        if args.baseline and 'playing=1' not in samples.get('REPEAT', ''):
            failures.append('baseline did not reproduce the alarm restart')
    elif args.save_pending:
        if "Saved 'prison'" not in log or 'PENDING' not in samples:
            failures.append('pending encounter did not save')
        if 'testMission: missing=prison_camera_8' not in samples.get('PENDING', ''):
            failures.append('camera was not destroyed before saving the pending ambush')
        pending = samples.get('PENDING', '')
        if not re.search(r'm04_prison_v3.script\(\d+\)', pending) or any(not re.search(
                rf'name={name} health=[1-9]\d* hidden=1', pending)
                for name in ('monster_grunt_2', 'monster_gunner_1')):
            failures.append('checkpoint was not inside the ambush startup delay')
    else:
        before = samples.get('BEFORE_DEATHS', '')
        if args.case != 'camera-alive' and 'testMission: missing=prison_camera_8' not in before:
            failures.append('camera was not destroyed')
        if args.case == 'camera-alive' and not re.search(r'name=prison_camera_8 health=100 hidden=0', before):
            failures.append('live camera did not remain active')
        def hacks(block):
            return sum('squadTopLoop7Pos' in line or bool(re.search(
                r': maps[\\/]game[\\/]m04_prison.script\(13(?:[56]\d|7\d|8[0-5])\)', line))
                for line in block.splitlines() if re.match(r'^\s*\d+: ', line))
        hack_before = hacks(before)
        if args.case == 'camera-early':
            if hack_before != 1 or not re.search(r'name=monster_gunner_1 health=[1-9]\d* hidden=1', before):
                failures.append('destroying the camera early did not bypass the ambush')
        else:
            if hack_before != (1 if args.baseline else 0):
                failures.append('door hack starts before the ambush death counter')
            if not re.search(r'name=monster_gunner_1 health=[1-9]\d* hidden=0', before):
                failures.append('ambush gunner never activated')
            after = samples.get('AFTER_DEATHS', '')
            expected = 2 if args.baseline else 1
            if hacks(after) != expected:
                failures.append('ambush deaths did not start exactly one hack')
    if any(sha256(runtime/name) != value for name, value in identity.items()):
        failures.append('runtime changed during probe')
    result = dict(passed=not failures, failures=failures, case=args.case, baseline=args.baseline,
                  seconds=round(time.monotonic()-started, 2), identity=identity, samples=samples)
    (home/'result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps({key: result[key] for key in ('passed', 'failures', 'case', 'baseline', 'seconds')}))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
