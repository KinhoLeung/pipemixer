"""Chinese object labels/notes and shared configured help against real curses."""
import argparse
import hashlib
import json
import os
import subprocess
import time
from pathlib import Path

import board_graph as graph
from board_terminal import ViewTui
from board_usability import read_sidebar
from board_scene_preview import same
from board_interaction import click
from board_audio import capture, PROBE

F1, F2, F4 = b'\x1bOP', b'\x1bOQ', b'\x1bOS'
F5, F6 = b'\x1b[15~', b'\x1b[17~'
ESC, LEFT, END = b'\x1b', b'\x1bOD', b'\x1bOF'
ROOT = Path('/tmp/board/object-label-config')


def command(*args, check=True):
    result = subprocess.run([graph.BINARY, *args], env=graph.ENV, capture_output=True, text=True, timeout=45)
    if check and result.returncode:
        raise AssertionError((args, result.returncode, result.stderr))
    return result


def info(kind, name):
    return json.loads(command('--json', 'get-object-info', kind, name).stdout)


def saved(name):
    command('save-scene', name)
    return json.loads((Path(graph.ENV['XDG_CONFIG_HOME'])/'pipemixer/scenes'/ (name+'.json')).read_text())


def manifest(root):
    return {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in sorted(root.rglob('*')) if p.is_file()}


def close(ui):
    if ui:
        if ui.process.poll() is None:
            os.write(ui.master, ESC+b'q')
            ui.process.wait(timeout=5)
        assert ui.process.returncode == 0, ui.process.returncode
        os.close(ui.master); ui.log.close()


def select_scene(ui, name):
    ui.send(b's')
    names = json.loads(command('--json', 'list-scenes').stdout)
    ui.send(b'j' * (1 + 3 * names.index(name)))


def scenes():
    command('save-scene', 'scene1')
    command('set-display-name', 'scene', 'scene1', '会议场景')
    command('set-note', 'scene', 'scene1', '原备注')
    label_file = Path(graph.ENV['XDG_CONFIG_HOME'])/'pipemixer/labels/scene.scene1.json'
    assert label_file.stat().st_mode & 0o777 == 0o600
    before = saved('before')
    ui = ViewTui()
    try:
        select_scene(ui, 'scene1')
        assert '会议场景 (scene1)' in ui.screen.text, ui.screen.text
        assert 'F5' in ui.screen.text and 'F6' in ui.screen.text, ui.screen.text
        ui.send(F1); ui.resize(24, 160)
        help_text = read_sidebar(ui, '帮助')
        assert 'F5' in help_text and 'F6' in help_text and '编辑显示名' in help_text and '编辑备注' in help_text, help_text
        ui.send(F1); ui.resize(24, 100)
        ui.send(F5); assert '编辑显示名' in ui.screen.text, ui.screen.text
        name = '会议 qsbr? / "人声"\\备用 ƙą'
        ui.send(name.encode()+b'\n')
        assert info('scene', 'scene1')['display_name'] == name
        assert info('scene', 'scene1')['note'] == '原备注'
        ui.send(F6)
        ui.send(b'\x15'+'左中右'.encode()+LEFT+b'\x7f'+'声'.encode()+END+' – 会议备用'.encode()+b'\n')
        note = '左声右 – 会议备用'
        assert info('scene', 'scene1')['note'] == note, info('scene', 'scene1')
        print('PASS scene names/notes accept Chinese, quotes and literal tool keys; cursor/delete edit characters', flush=True)

        previous = label_file.read_bytes()
        ui.send(F5); ui.send('尚未保存的中文草稿'.encode())
        ui.send(F1)
        for rows, cols in [(8, 30), (24, 40), (30, 160), (24, 100)]:
            ui.resize(rows, cols)
        ui.send(F1); ui.send(F2)
        assert 'Edit display name' in ui.screen.text and '尚未保存的中文草稿' in ui.screen.text, ui.screen.text
        ui.send(F2); assert '编辑显示名' in ui.screen.text, ui.screen.text
        ui.send(ESC)
        assert label_file.read_bytes() == previous
        same(before, saved('observed'))
        assert not (label_file.parent.parent/'scene-backup.json').exists()
        print('PASS cancel/locale/resize keep the draft and parent selection; no audio or backup changes', flush=True)

        ui.send(b'\n')
        assert name in ui.screen.text and '场景预览' in ui.screen.text, ui.screen.text
        ui.send(F4); ui.resize(24, 160)
        detail = read_sidebar(ui, '详情')
        assert ''.join(note.split()) in detail and 'scene1' in detail, detail
        ui.send(F4); ui.send(ESC)
        ui.close(); ui = ViewTui()
        select_scene(ui, 'scene1')
        assert name in ui.screen.text, ui.screen.text
        ui.send(ESC)
        command('save-scene', 'stale')
        select_scene(ui, 'stale'); ui.send(F5); ui.send('不得保存'.encode())
        command('delete-scene', 'stale')
        ui.send(b'\n'); assert '选中对象已变化' in ui.screen.text or 'Selected object changed' in ui.screen.text, ui.screen.text
        assert not info('scene', 'stale')['display_name']
        ui.send(ESC); ui.send(ESC)
        print('PASS names survive reopening; preview details show notes; deleted objects reject draft saves', flush=True)

        for bad in ['x\ny', '\x1b[2J', '名'*86]:
            assert command('set-display-name', 'scene', 'scene1', bad, check=False).returncode == 2
        assert command('set-note', 'scene', '../scene1', 'x', check=False).returncode == 2
        assert label_file.read_bytes() == previous

        config = Path(graph.ENV['XDG_CONFIG_HOME'])/'pipemixer/pipemixer.ini'
        config.write_text('[binds]\nunbind=f5\nunbind=f6\nedit-display-name=f9\nedit-note=f10\n')
        ui.close(); ui = ViewTui(); select_scene(ui, 'scene1')
        ui.send(F1); ui.resize(24, 160)
        help_text = read_sidebar(ui, '帮助')
        assert 'F9' in help_text and 'F10' in help_text and 'F5' not in help_text and 'F6' not in help_text, help_text
        ui.send(F1); ui.send(b'\x1b[20~'); assert '编辑显示名' in ui.screen.text, ui.screen.text
        ui.send(ESC); ui.send(b'\x1b[21~'); assert '编辑备注' in ui.screen.text, ui.screen.text
        ui.send(ESC)
        print('PASS invalid text/IDs rejected; menus and unified help follow actual F9/F10 bindings', flush=True)
    finally:
        close(ui)
    same(before, saved('final'))


def pick_text(ui, first, second=''):
    for y, row in enumerate(ui.screen.cells):
        text = ''.join(row)
        if first in text and second in text:
            x = next(i for i, c in enumerate(row) if c == first[0])
            ui.send(click(x, y)); return
    raise AssertionError((first, second, ui.screen.text))


def buses():
    a, b = 'test_label_bus_a', 'test_label_bus_b'
    ui = tone = None
    created = None
    assert not any(n['group'] in [a, b] for n in graph.query()['nodes'])
    try:
        command('create-bus', a); command('create-bus', b)
        tone = subprocess.Popen([PROBE, 'play', graph.PREFIX+'labels-tone', 'pipemixer.bus.'+a+'.input', '440'],
                                env=graph.ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        graph.wait_for(lambda: any(n['name'] == graph.PREFIX+'labels-tone' for n in graph.query()['nodes']))
        time.sleep(.3)
        pcm = capture('pipemixer.bus.'+a+'.output')[0]
        before = saved('before')
        before_graph = graph.query()
        ui = ViewTui(); ui.send(b'b'); pick_text(ui, '删除', a)
        ui.send(F5+'会议总线'.encode()+b'\n')
        ui.send(F6+'麦克风备用说明'.encode()+b'\n')
        assert info('bus', a)['display_name'] == '会议总线' and info('bus', a)['note'] == '麦克风备用说明'
        assert '会议总线 ('+a+')' in ui.screen.text, ui.screen.text
        ui.send(ESC+b'3'); assert '会议总线 ('+a+')' in ui.screen.text, ui.screen.text
        pick_text(ui, '会议总线', a); ui.send(F4); ui.resize(24, 160)
        detail = read_sidebar(ui, '详情'); assert '麦克风备用说明' in detail and a in detail, detail
        ui.send(F4+F5+'不得保存'.encode()+ESC)
        command('set-display-name', 'bus', a, '新会议总线')
        deadline = time.monotonic()+5
        while '新会议总线' not in ui.screen.text and time.monotonic() < deadline: ui.drain(.2)
        assert '新会议总线' in ui.screen.text, ui.screen.text
        assert graph.query() == before_graph
        same(before, saved('observed'))
        after_pcm = capture('pipemixer.bus.'+a+'.output')[0]
        assert .99 < after_pcm/pcm < 1.01, (pcm, after_pcm)
        print('PASS bus labels show in menus/devices/details and refresh from CLI; graph, parameters and actual PCM unchanged', flush=True)

        ui.send('r/麦克风备用说明'.encode()+b'\ng')
        assert '新会议总线' in ui.screen.text, ui.screen.text
        ui.send(F4); assert a in read_sidebar(ui, '详情'); ui.send(F4)
        ui.send(F5+'接线台总线'.encode()+b'\n'); assert info('bus', a)['display_name'] == '接线台总线'
        ui.send(b'/'+b'\x15'+a.encode()+b'\ng')
        assert '接线台总线' in ui.screen.text, ui.screen.text
        ui.send(F1); ui.resize(24, 160)
        assert '编辑显示名' in read_sidebar(ui, '帮助')
        ui.send(F1)
        for rows, columns in [(24, 40), (8, 30), (30, 160), (24, 100)]: ui.resize(rows, columns)
        assert '接线台总线' in ui.screen.text, ui.screen.text
        ui.send(b'r'); ui.close(); ui = None
        tone.terminate(); tone.wait(timeout=5); tone = None
        command('delete-bus', a); command('create-bus', a)
        assert info('bus', a)['display_name'] == '接线台总线' and info('bus', a)['note'] == '麦克风备用说明'
        ui = ViewTui(); ui.send(b'b'); pick_text(ui, '删除', a)
        ui.send(F5+'不得写到重建对象'.encode())
        command('delete-bus', a); command('create-bus', a)
        ui.send(b'\n'); assert '选中对象已变化' in ui.screen.text, ui.screen.text
        assert info('bus', a)['display_name'] == '接线台总线'
        ui.send(ESC); ui.send(ESC)
        print('PASS matrix note/ID search, direct edit, shared help and resize; same-ID recreation retains labels and stale editors reject writes', flush=True)

        existing = {n['group'] for n in graph.query()['nodes'] if n['kind'] == 'bus'}
        reserved = next('bus%d'%n for n in range(1, 10000) if 'bus%d'%n not in existing)
        command('set-display-name', 'bus', reserved, '保留给旧场景')
        ui.send(b'b\n')
        created = graph.wait_for(lambda: next((n['group'] for n in graph.query()['nodes'] if n['kind'] == 'bus' and n['group'] not in existing), None))
        assert created != reserved, (created, reserved)
        print('PASS automatic bus naming skips preserved labeled IDs instead of inheriting an old scene label', flush=True)
    finally:
        try:
            close(ui)
        finally:
            if tone: tone.terminate(); tone.wait(timeout=5)
            for name in [created, b, a]:
                if name: command('delete-bus', name, check=False)


def rules():
    a, b = 'test_label_rules_a', 'test_label_rules_b'
    source, target = 'pipemixer.bus.'+a+'.output', 'pipemixer.bus.'+b+'.input'
    ui = engine = None
    assert not any(n['group'] in [a, b] for n in graph.query()['nodes'])
    try:
        command('create-bus', a); command('create-bus', b)
        command('create-route-rule', 'route1', source+':*', target+':*', '--match', 'glob', '--priority', '10')
        engine = subprocess.Popen([graph.BINARY, 'routing-daemon'], env=graph.ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        def state(): return next(r for r in json.loads(command('--json', 'list-route-rules').stdout)['rules'] if r['name'] == 'route1')
        graph.wait_for(lambda: state()['state'] == 'connected')
        rule_file = Path(graph.ENV['XDG_CONFIG_HOME'])/'pipemixer/rules/route1.json'
        original_rule = rule_file.read_bytes()
        before_graph = graph.query(); before = saved('before')
        ui = ViewTui(); ui.send(b'a'+F5+'会议路由'.encode()+b'\n'+F6+'只连接会议输入，优先级十'.encode()+b'\n')
        assert '会议路由 (route1)' in ui.screen.text, ui.screen.text
        ui.send(F4); ui.resize(24, 160)
        detail = read_sidebar(ui, '详情')
        assert '只连接会议输入，优先级十' in detail and 'route1' in detail, detail
        ui.send(F4+F1); help_text = read_sidebar(ui, '帮助')
        assert 'F5' in help_text and 'F6' in help_text and '编辑显示名' in help_text, help_text
        ui.send(F1)
        assert rule_file.read_bytes() == original_rule
        assert graph.query() == before_graph; same(before, saved('observed'))
        print('PASS rule menu/details/help show Chinese labels and notes without changing definitions or live links', flush=True)

        ui.send(b'l'); assert state()['priority'] == 20
        ui.send(b'\n'); graph.wait_for(lambda: state()['state'] == 'disabled')
        ui.send(b'a\n'); graph.wait_for(lambda: state()['state'] == 'connected')
        assert info('rule', 'route1')['display_name'] == '会议路由'
        command('set-display-name', 'rule', 'route1', '更新路由')
        ui.send(b'r/test_label_rules\ng')
        ports = graph.query('ports')
        def index(direction, name):
            axis = sorted([p for p in ports if p['direction'] == direction and 'test_label_rules' in p['node_name']],
                          key=lambda p:(p['node_name'],p['name'],p['id']))
            return next(i for i,p in enumerate(axis) if p['node_name'] == name and p['channel'] == 'FL')
        ui.send(b'j'*index('output',source)+b'l'*index('input',target))
        ui.drain(1)
        assert '[自动:更新路由]' in ui.screen.text, ui.screen.text
        ui.send(F4); detail = read_sidebar(ui, '详情')
        assert '更新路由(route1)' in detail and '只连接会议输入，优先级十' in detail, detail
        ui.send(F4+b'\n'); assert '更新路由' in ui.screen.text and '可能重新连接' in ui.screen.text, ui.screen.text
        graph.wait_for(lambda: state()['state'] == 'connected')
        ui.send(b'r')
        doc = saved('warning'); doc['links'] = []
        (Path(graph.ENV['XDG_CONFIG_HOME'])/'pipemixer/scenes/warning.json').write_text(json.dumps(doc))
        select_scene(ui, 'warning'); ui.send(b'\nG')
        ui.send(F4); assert '更新路由(route1)' in read_sidebar(ui, '详情'); ui.send(F4)
        ui.send(ESC)
        print('PASS renamed rules retain stable IDs for priority/toggle; matrix badges/details/disconnect and scene warnings use the display name', flush=True)

        engine.terminate(); engine.wait(timeout=8); engine = None
        command('create-route-rule', 'route2', source+':*', target+':*', '--match', 'glob')
        command('enable-route-rule', 'route2', 'off'); command('set-display-name', 'rule', 'route2', '更新路由')
        ui.send(b'a'); assert '更新路由 (route1)' in ui.screen.text and '更新路由 (route2)' in ui.screen.text, ui.screen.text
        ui.send(ESC); ui.close(); ui = None
        command('delete-route-rule', 'route1'); assert not info('rule', 'route1')['display_name'] and not info('rule', 'route1')['note']
        assert info('rule', 'route2')['display_name'] == '更新路由'
        print('PASS duplicate display names remain distinguishable; deleting one rule clears only its own metadata', flush=True)
    finally:
        try:
            close(ui)
        finally:
            if engine: engine.terminate(); engine.wait(timeout=8)
            for name in ['route2','route1']: command('delete-route-rule', name, check=False)
            for name in [b,a]: command('delete-bus', name, check=False)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--stage', choices=['scenes', 'buses', 'rules'], default='scenes')
    args = parser.parse_args()
    config = ROOT/args.stage
    assert not config.exists(), config
    graph.ENV.update(XDG_CONFIG_HOME=str(config), PIPEMIXER_LANGUAGE='zh_CN', LC_ALL='zh_CN.utf8')
    original_config = manifest(Path('/root/.config/pipemixer'))
    original_graph = graph.query()
    original = saved('initial')
    {'scenes': scenes, 'buses': buses, 'rules': rules}[args.stage]()
    same(original, saved('original_final'))
    assert graph.query() == original_graph
    assert manifest(Path('/root/.config/pipemixer')) == original_config
    graph.reference_check()
    print('OBJECT LABELS '+args.stage.upper()+' PASSED; original board state preserved', flush=True)


if __name__ == '__main__': main()
