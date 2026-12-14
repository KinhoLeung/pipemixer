"""Read-only scene diffs, fenced TUI apply, undo snapshot and rule hints."""
import copy
import json
import os
import re
import shutil
import subprocess
import time
from pathlib import Path

import board_graph as graph
from board_terminal import ViewTui
from board_routing import selected_cell
from board_usability import read_sidebar, popup_rect

CONFIG = '/tmp/board/scene-preview-config'
DIRECTORY = Path(CONFIG + '/pipemixer/scenes')
BACKUP = Path(CONFIG + '/pipemixer/scene-backup.json')
graph.ENV.update(XDG_CONFIG_HOME=CONFIG, PIPEMIXER_LANGUAGE='en', LC_ALL='zh_CN.utf8')
A, B, C, NEW = ['test_preview_' + n for n in ['a', 'b', 'c', 'new']]
EFFECT = 'test_preview_fx'


def command(*args, check=True):
    result = subprocess.run([graph.BINARY, *args], env=graph.ENV, capture_output=True, text=True, timeout=45)
    if check and result.returncode:
        raise AssertionError((args, result.returncode, result.stderr))
    return result


def node(kind, name, role):
    return 'pipemixer.%s.%s.%s' % (kind, name, role)


def saved(name):
    command('save-scene', name)
    return json.loads((DIRECTORY / (name + '.json')).read_text())


def write(name, doc):
    (DIRECTORY / (name + '.json')).write_text(json.dumps(doc))


def same(expected, actual):
    if isinstance(expected, dict):
        assert expected.keys() == actual.keys(), (expected, actual)
        for key in expected: same(expected[key], actual[key])
    elif isinstance(expected, list):
        assert len(expected) == len(actual), (expected, actual)
        for a, b in zip(expected, actual): same(a, b)
    elif isinstance(expected, float):
        assert abs(expected - actual) < .015, (expected, actual)
    else:
        assert expected == actual, (expected, actual)


def preview(name, ok=True, backup=False):
    result = command('--json', 'preview-scene-backup', check=False) if backup else command('--json', 'preview-scene', name, check=False)
    assert result.returncode == (0 if ok else 3), (result.returncode, result.stdout, result.stderr)
    plan = json.loads(result.stdout)
    assert plan['ready'] == ok
    return plan


def pair(source, destination):
    ports = graph.query('ports')
    def end(name, direction):
        p = next(p for p in ports if p['node_name'] == name and p['direction'] == direction and p['channel'] == 'FL')
        return {'node': name, 'port': p['name']}
    return {'output': end(source, 'output'), 'input': end(destination, 'input')}


def open_preview(ui, name):
    ui.send(b's')
    names = json.loads(command('--json', 'list-scenes').stdout)
    ui.send(b'j' * (1 + names.index(name) * 3) + b'\n')
    assert 'Scene preview' in ui.screen.text, ui.screen.text


def volume(name):
    return json.loads(command('--json', 'get-volume', name).stdout)['channels'][0]['percent']


def restore_defaults(doc):
    for key, values in [('default.configured.audio.', doc['configured_defaults']), ('default.audio.', doc['defaults'])]:
        for kind, name in values.items():
            if name is None: graph.run('pw-metadata', '-n', 'default', '-d', '0', key + kind)
            else: graph.run('pw-metadata', '-n', 'default', '0', key + kind, json.dumps({'name': name}), 'Spa:String:JSON')
    time.sleep(.5)


def main():
    assert not Path(CONFIG).exists()
    ui = engine = None
    baseline = graph.query()
    initial = saved('initial')
    try:
        for name in [A, B, C, NEW]: command('create-bus', name)
        command('create-effect', EFFECT, 'empty')
        command('add-effect-stage', EFFECT, 'gain')
        command('set-effect-param', EFFECT, 'gain1:Mult', '.4')
        command('set-volume', node('bus', A, 'output'), '73')
        template = saved('template')
        target = copy.deepcopy(template)
        target['links'] = [pair(node('bus', A, 'output'), node('bus', B, 'input'))]
        target['defaults'] = {'sink': node('bus', B, 'input'), 'source': node('bus', B, 'output')}
        for n in target['nodes']:
            if n['name'] == node('bus', A, 'output'):
                for c in n['channels']: c['volume'] = 41
                n['mute'] = True
            if n['name'] == node('effect', EFFECT, 'input'):
                next(p for p in n['params'] if p['name'] == 'gain1:Mult')['value'] = .8
        write('target', target)
        command('delete-bus', NEW)
        before = saved('before')
        assert not BACKUP.exists()
        plan = preview('target')
        kinds = {c['kind'] for c in plan['changes']}
        assert {'Add path', 'Channel volume', 'Mute', 'Effect parameter', 'Default device', 'Add connection'} <= kinds, plan
        for _ in range(4): preview('target')
        same(before, saved('observed'))
        assert not BACKUP.exists() and not any(n['group'] == NEW for n in graph.query()['nodes'])
        print('PASS scene preview lists real diffs without changing graph, parameters, workers or backup', flush=True)

        bad = copy.deepcopy(target)
        absent = copy.deepcopy(bad['nodes'][0]); absent['name'] = 'pipemixer.board-test.preview-missing'
        absent.pop('device', None); absent.pop('route', None); absent['params'] = []
        bad['nodes'].append(absent); write('missing', bad)
        assert any(c['blocking'] and c['after'] == 'required node is absent' for c in preview('missing', False)['changes'])
        bad = copy.deepcopy(target)
        next(p for n in bad['nodes'] if n['name'] == node('effect', EFFECT, 'input') for p in n['params'] if p['name'] == 'gain1:Mult')['value'] = 100
        write('bad_param', bad); assert preview('bad_param', False)['blocking_issues']
        bad = copy.deepcopy(target); bad['links'][0]['input']['port'] = 'missing_port'; write('bad_port', bad)
        assert any(c['after'] == 'required port is absent or ambiguous' for c in preview('bad_port', False)['changes'])
        same(before, saved('observed'))
        print('PASS absent nodes/ports and invalid effect values are shown before any mutation', flush=True)

        ui = ViewTui(); open_preview(ui, 'target')
        top, left, height, width = popup_rect(ui, 'Scene preview')
        position = ''.join(ui.screen.cells[top + height - 1][left:left + width])
        assert re.search(r'1/\d+', position) and '↓' in position, position
        ui.send(b'\x1b[6~')
        position = ''.join(ui.screen.cells[top + height - 1][left:left + width])
        assert '↑' in position and not re.search(r'\b1/\d+', position), position
        ui.send(b'\x1b[5~')
        assert 'Apply scene' in ui.screen.text, ui.screen.text
        same(before, saved('observed'))
        ui.send(b'\x1b'); same(before, saved('observed')); assert not BACKUP.exists()
        open_preview(ui, 'target')
        for rows, columns in [(24, 40), (8, 30), (30, 160), (24, 100)]:
            ui.resize(rows, columns)
            assert 'Apply' in ui.screen.text or columns == 30, ui.screen.text
        ui.send(b'\x1bOQ'); assert '场景预览' in ui.screen.text, ui.screen.text
        ui.send(b'\x1bOQ'); assert 'Scene preview' in ui.screen.text
        command('set-volume', node('bus', A, 'output'), '63')
        ui.send(b'\n')
        assert 'Preview refreshed' in ui.screen.text, ui.screen.text
        assert round(volume(node('bus', A, 'output'))) == 63 and not BACKUP.exists()
        ui.send(b'\n'); graph.wait_for(lambda: round(volume(node('bus', A, 'output'))) == 41)
        ui.drain(1)
        assert json.loads(command('--json', 'get-mute', node('bus', A, 'output')).stdout)['muted']
        snap = json.loads(BACKUP.read_text())
        assert round(next(n for n in snap['nodes'] if n['name'] == node('bus', A, 'output'))['channels'][0]['volume']) == 63
        assert BACKUP.stat().st_mode & 0o777 == 0o600
        print('PASS preview cancel, Chinese/narrow reflow and stale state fencing before explicit apply', flush=True)

        restored = preview(None, backup=True)
        assert any(c['kind'] == 'Remove path' and NEW in c['subject'] for c in restored['changes']), restored
        command('restore-scene-backup')
        same(snap, saved('observed'))
        assert not any(n['group'] == NEW for n in graph.query()['nodes'])
        print('PASS backup preview and restore recover levels, mute, controls, connections and configured/effective defaults; new paths removed', flush=True)

        open_preview(ui, 'target')
        changed = copy.deepcopy(target)
        next(n for n in changed['nodes'] if n['name'] == node('bus', A, 'output'))['mute'] = False
        write('target', changed)
        ui.send(b'\n'); assert 'Preview refreshed' in ui.screen.text, ui.screen.text
        assert round(volume(node('bus', A, 'output'))) == 63
        ui.send(b'\x1b')
        ui.send(b's')
        count = len(json.loads(command('--json', 'list-scenes').stdout))
        ui.send(b'j' * (2 + count * 3) + b'\n'); assert 'Last pre-load snapshot' in ui.screen.text
        ui.send(b'\x1b'); ui.close(); ui = None
        print('PASS changing scene file requires reviewing a fresh preview; snapshot restore is available in Scenes', flush=True)

        route = pair(node('bus', A, 'output'), node('bus', B, 'input'))
        command('connect', route['output']['node'] + ':' + route['output']['port'], route['input']['node'] + ':' + route['input']['port'])
        command('create-route-rule', 'keep', node('bus', A, 'output') + ':*', node('bus', B, 'input') + ':*', '--match', 'glob', '--priority', '10', '--exclusive-group', 'preview')
        command('create-route-rule', 'lower', node('bus', A, 'output') + ':*', node('bus', C, 'input') + ':*', '--match', 'glob', '--priority', '0', '--exclusive-group', 'preview')
        engine = subprocess.Popen([graph.BINARY, 'routing-daemon'], env=graph.ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        graph.wait_for(lambda: all(n['state'] == 'connected' for n in json.loads(command('--json', 'list-route-rules').stdout)['rules'] if n['name'] == 'keep'))
        rules_scene = saved('rules_scene'); rules_scene['links'] = []; write('rules_scene', rules_scene)
        warns = preview('rules_scene')['changes']
        assert any(c['parameter'] == 'keep' and 'may reconnect' in (c['after'] or '') for c in warns), warns
        assert not any(c['parameter'] == 'lower' and 'may reconnect' in (c['after'] or '') for c in warns), warns
        ui = ViewTui(); ui.send(b'r/test_preview\ng')
        ports = graph.query('ports')
        def index(direction, end):
            p = sorted([p for p in ports if p['direction'] == direction and 'test_preview' in p['node_name']], key=lambda p: (p['node_name'], p['name'], p['id']))
            return next(i for i, v in enumerate(p) if v['node_name'] == end['node'] and v['name'] == end['port'])
        ui.send(b'j' * index('output', route['output']) + b'l' * index('input', route['input']))
        assert '[Auto:keep]' in ui.screen.text, ui.screen.text
        ui.send(b'\x1bOS'); ui.drain(.3)
        ui.resize(24, 160)
        detail = read_sidebar(ui, 'Details')
        assert 'priority10' in detail and 'maintainedautomatically' in detail, detail
        ui.send(b'\x1bOS\n'); assert 'may reconnect' in ui.screen.text, ui.screen.text
        ui.close(); ui = None
        engine.terminate(); engine.wait(timeout=6); engine = None
        print('PASS rule hints and preview warnings include manually created glob matches and honor group priority', flush=True)
    finally:
        if ui: ui.close()
        if engine: engine.terminate(); engine.wait(timeout=8)
        command('delete-effect', EFFECT, check=False)
        for name in [NEW, C, B, A]: command('delete-bus', name, check=False)
        restore_defaults(initial)
    same(initial, saved('final'))
    assert graph.query() == baseline
    graph.reference_check()
    print('SCENE PREVIEW AND RESTORE PASSED; original board state preserved', flush=True)


if __name__ == '__main__': main()
