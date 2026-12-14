"""Observe effect rebuilds and wide/narrow frames on a real isolated board PTY."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import time

import board_graph as graph
from board_terminal import Screen, ViewTui
from board_routing import Tui
import board_usability as ux

BASE = Path('/tmp/board/ui-transition-fixture')
NAME, GUARD = 'ui_transition_chain', 'pmcheck_ui_transition_guard'
SEND = 'ui_transition_send'
DESTINATION = graph.PREFIX + 'ui_transition_destination'
RECORDS = Path(os.environ.get('PIPEMIXER_UI_RECORDS', '/tmp/board/ui-transition-records'))
observe = False


class DamagedViewTui(ViewTui):
    def resize(self, rows, columns):
        # Terminal clients may discard/reflow previous cells when panes resize.
        self.screen = Screen(rows, columns)
        return Tui.resize(self, rows, columns)


def check(condition, message, ui):
    if condition:
        return
    if observe:
        print('OBSERVED ' + message, flush=True)
    else:
        raise AssertionError(message + '\n' + ui.screen.text)


def focused_chain(text,role):
    # State labels may precede the actual effect name in a focused row.
    return bool(re.search(r'> (?:\[[^\]]+\] )*'+re.escape(NAME+' effect '+role),text))


def focus(ui, tab, role):
    ui.send(tab + b'g')
    history=[]
    for _ in range(64):
        if focused_chain(ui.screen.text,role):
            return
        if len(history)<8:history.append(ui.screen.text)
        ui.send(b'j')
    (RECORDS/('focus-'+role+'-failure.json')).write_text(json.dumps(history,indent=2))
    raise AssertionError(ui.screen.text)


def create_send():
    source = 'pipemixer.effect.' + NAME + '.output'
    def ready():
        ports = graph.query('ports')
        return all(any(port['node_name'] == name and port['direction'] == direction for port in ports)
                   for name, direction in [(source, 'output'), (DESTINATION, 'input')])
    graph.wait_for(ready)
    ux.command('create-send', SEND, source, DESTINATION)
    ux.command('set-volume', 'pipemixer.send.' + SEND + '.output', '35')


def send_state():
    name = 'pipemixer.send.' + SEND + '.output'
    links = sorted((link['output']['node_name'], link['output']['port_name'],
                    link['input']['node_name'], link['input']['port_name'])
                   for link in graph.query()['links']
                   if any(endpoint['node_name'].startswith('pipemixer.send.' + SEND + '.')
                          for endpoint in (link['input'], link['output'])))
    volumes = json.loads(ux.command('--json', 'get-volume', name).stdout)['channels']
    return links, volumes


def rebuild(ui, action, wanted, label):
    role = 'input' if label.startswith('input') else 'output'
    row = next(i for i, line in enumerate(ui.screen.text.splitlines())
               if focused_chain(line,role))
    previous_send = send_state()
    title_before = NAME + ' / bass' if 'preset-bypass' in label else None
    os.write(ui.master, action)
    frames, errors = [], set()
    end = time.monotonic() + 25
    completed = False
    while time.monotonic() < end:
        data = ui.drain(.025)
        if not data:
            continue
        text = ui.screen.text
        frames.append(text)
        # Match private job names, not a truncated repeat of the normal guard name.
        if re.search(r'pmcheck_\d', text) or 'pipemixer.internal.' in text:
            errors.add('private validation chain became visible')
        title = 'Chain ' + NAME if 'Chain ' + NAME in text else title_before
        if not title or title not in text:
            errors.add('chain menu disappeared during rebuild')
        else:
            top, left, height, _ = ux.popup_rect(ui, title)
            if left != 2 or (top != row + 1 and top + height != row):
                errors.add('chain menu lost the original row anchor')
        if not focused_chain(text,role):
            errors.add('main-view focus left the edited chain')
        elif not focused_chain(text.splitlines()[row],role):
            errors.add('edited chain moved to a different row')
        if 'Chain updated; connections restored' in ''.join(ui.screen.cells[-3]):
            completed = True
            ui.drain(.3)
            break
    (RECORDS / (label + '-frames.json')).write_text(json.dumps(frames, ensure_ascii=False, indent=2))
    for error in sorted(errors):
        check(False, label + ': ' + error, ui)
    check(completed, label + ': chain job did not complete', ui)
    actual = json.loads(ux.command('--json', 'effect-chain', NAME).stdout)
    check([stage['id'] for stage in actual] == wanted, label + ': wrong processor list', ui)
    check('Chain ' + NAME in ui.screen.text, label + ': menu not retained after completion', ui)
    for stage in wanted:
        check(stage + ':' in ui.screen.text, label + ': completed processor missing', ui)
    check(send_state() == previous_send, label + ': dependent Send lost connections or gain', ui)


def effect_checks():
    ui = ViewTui()
    try:
        focus(ui, b'3', 'input'); ui.send(b'\x1bOS'); ui.send(b'e'); ux.expect(ui, 'Chain ' + NAME)
        ui.send(b'a' + b'j' * 5)
        rebuild(ui, b'\n', ['gain1'], 'input-add')
        ui.send(b'\x1b'); focus(ui, b'4', 'output'); ui.send(b'e')
        ui.send(b'a' + b'j' * 5)
        rebuild(ui, b'\n', ['gain1', 'gain2'], 'output-add')
        rebuild(ui, b'K', ['gain2', 'gain1'], 'output-move')
        ui.send(b'dj')
        rebuild(ui, b'\n', ['gain1'], 'output-remove')
        ui.send(b'\x1b')
        check(focused_chain(ui.screen.text,'output'), 'closing menu lost the rebuilt target', ui)
        print(('OBSERVATION COMPLETE' if observe else 'PASS') + ' effect add/move/remove frames on input and output', flush=True)
    finally:
        ui.close()


def preset_bypass_checks():
    ux.command('delete-send', SEND)
    ux.command('delete-effect', NAME); ux.command('create-effect', NAME, 'eq')
    create_send()
    ui = ViewTui()
    try:
        focus(ui, b'3', 'input'); ui.send(b'e\n')
        ux.expect(ui, 'Hz')
        rebuild(ui, b' ', ['bass', 'mid', 'treble'], 'input-preset-bypass')
        stages = json.loads(ux.command('--json', 'effect-chain', NAME).stdout)
        assert stages[0]['bypass']
        ui.send(b'\n ')
        graph.wait_for(lambda: not json.loads(ux.command('--json', 'effect-chain', NAME).stdout)[0]['bypass'])
        print('PASS first preset bypass rebuild from parameter page and subsequent live bypass', flush=True)
    finally:
        ui.close()
    ui = ViewTui()
    try:
        ui.send(b'5e'); ux.expect(ui, 'Edit ' + GUARD)
        print('PASS ordinary user chain with pmcheck_ name remains editable', flush=True)
    finally:
        ui.close()


def layout_checks():
    ui = ViewTui()
    try:
        focus(ui, b'3', 'input')
        ui.send(b'\x1bOS')
        for key, title in [(None, NAME + ' effect input'), (b'e', 'Chain ' + NAME),
                           (ux.F1, 'Help'), (ux.F3, 'Notification history')]:
            if key:
                ui.send(key)
            for rows, columns in [(30, 160), (24, 100), (24, 132), (24, 131), (24, 40),
                                  (24, 20), (30, 160), (24, 100), (24, 100)]:
                ui.resize(rows, columns)
                expected = title[:8] if columns < 40 else title
                if key in (ux.F1,ux.F3):
                    check(bool(ux.sidebar_rect(ui,title))==(columns>=80),'resize lost sidebar choice '+title,ui)
                else:check(expected in ui.screen.text, 'resize lost ' + title + ' at ' + str((rows, columns)), ui)
                check('REC off' in ''.join(ui.screen.cells[-2]), 'resize lost recording status', ui)
                (RECORDS / ('resize-' + title.split()[0] + '-' + str(columns) + '.txt')).write_text(ui.screen.text)
            if key:
                ui.send(key if key in (ux.F1,ux.F3) else b'\x1b')
            check(focused_chain(ui.screen.text,'input'), 'overlay close left main content blank', ui)
        ui.send(b'e\n\n')
        ux.expect(ui, 'Edit value')
        ui.send(b'12.3')
        for key in (ux.F1,ux.F3,b'\x1bOS'):
            ui.send(key);ux.expect(ui,'Edit value');ux.expect(ui,'12.3')
            ui.send(b'\x1b[<2;75;4M\x1b[<2;75;4m')
            ux.expect(ui,'Edit value');ux.expect(ui,'12.3')
        # Clicking the read-only sidebar must not cancel the editor in the main pane.
        ui.send(b'\x1b[<2;75;4M\x1b[<2;75;4m')
        ux.expect(ui,'Edit value');ux.expect(ui,'12.3')
        for rows, columns in [(30, 160), (24, 100), (24, 40), (30, 160), (24, 100)]:
            ui.resize(rows, columns)
            check('Edit value' in ui.screen.text, 'resize lost numerical input', ui)
        ui.send(b'\x1b\x1b\x1b')
        ux.configure('zh_CN')
        ui.send(ux.F2)
        for rows, columns in [(30,160), (24,100), (24,40), (30,160), (24,100)]:
            ui.resize(rows, columns)
            check('输出设备' in ui.screen.text, 'resize lost Chinese tab name', ui)
            check(focused_chain(ui.screen.text,'input'), 'resize lost Chinese main selection', ui)
        print(('OBSERVATION COMPLETE' if observe else 'PASS') + ' repeated wide/narrow and same-size resize, overlays, numeric editor, Chinese and footer', flush=True)
    finally:
        ui.close()


def lost_cell_checks():
    ux.configure('en')
    ui = DamagedViewTui()
    try:
        focus(ui, b'3', 'input')
        for key,title,label in [(None,None,'off'),(b'\x1bOS','Details','details'),(ux.F1,'Help','help'),(ux.F3,'Notification history','notices')]:
            if key:ui.send(key)
            for rows, columns in [(30,160), (24,100), (24,100), (24,80), (24,79), (24,40), (30,160), (24,100)]:
                ui.resize(rows, columns)
                check('Output Devices' in ''.join(ui.screen.cells[0]), 'client resize lost tab bar', ui)
                check(NAME in ui.screen.text, 'client resize lost device name', ui)
                check('Pk [' in ui.screen.text, 'client resize lost peak meters', ui)
                check('FL' in ui.screen.text and 'FR' in ui.screen.text, 'client resize lost channels', ui)
                check('┌' in ui.screen.text and '└' in ui.screen.text, 'client resize lost device borders', ui)
                check('REC off' in ''.join(ui.screen.cells[-2]), 'client resize lost status', ui)
                sidebar=bool(ux.sidebar_rect(ui,title))
                check(sidebar==(bool(key) and columns>=80),'client resize lost sidebar toggle state',ui)
                (RECORDS / ('lost-cells-' + str(columns) + '-'+label+'.txt')).write_text(ui.screen.text)
        print(('OBSERVATION COMPLETE' if observe else 'PASS') + ' terminal resize with discarded cells repaints tabs, names, meters, channels, borders and status', flush=True)
    finally:
        ui.close()


def main():
    global observe
    parser = argparse.ArgumentParser()
    parser.add_argument('--observe', action='store_true')
    parser.add_argument('--stage', choices=['effects', 'layout', 'cells', 'all'], default='all')
    args = parser.parse_args(); observe = args.observe
    assert not BASE.exists(), 'Refusing to replace an existing fixture'
    RECORDS.mkdir(parents=True, exist_ok=True)
    before = graph.query()
    assert not any(n['group'] in (NAME, GUARD) for n in before['nodes'])
    old = dict(graph.ENV)
    ux.BASE, ux.INI = BASE, BASE / 'config/pipemixer/pipemixer.ini'
    graph.ENV.update(XDG_CONFIG_HOME=str(BASE / 'config'), XDG_STATE_HOME=str(BASE / 'state'), LC_ALL='zh_CN.utf8')
    graph.ENV.pop('PIPEMIXER_LANGUAGE', None)
    ux.configure('en')
    created = []; destination_created = send_created = False
    try:
        for name, preset in [(NAME, 'gain' if args.stage in ('layout','cells') else 'empty'), (GUARD, 'empty')]:
            # Create a built-in editable empty chain, then add gain through CLI for layout-only checks.
            ux.command('create-effect', name, 'empty'); created.append(name)
            if preset == 'gain': ux.command('add-effect-stage', name, 'gain')
        graph.run('pw-cli', 'create-node', 'adapter',
                  '{ factory.name=support.null-audio-sink node.name=' + DESTINATION +
                  ' media.class=Audio/Sink node.driver=true priority.driver=1 object.linger=true'
                  ' audio.position=[FL FR] priority.session=0 }')
        destination_created = True
        graph.wait_for(lambda: any(n['name'] == DESTINATION for n in graph.query()['nodes']))
        create_send(); send_created = True
        if args.stage in ('effects', 'all'): effect_checks(); preset_bypass_checks()
        if args.stage in ('layout', 'all'): layout_checks()
        if args.stage in ('layout', 'cells', 'all'): lost_cell_checks()
    finally:
        if send_created: ux.command('delete-send', SEND)
        for name in reversed(created): ux.command('delete-effect', name)
        if destination_created: graph.remove_sink(DESTINATION)
        graph.ENV.clear(); graph.ENV.update(old)
        shutil.rmtree(BASE)
    after = graph.query()
    for field in ('nodes', 'ports', 'links'):
        current = {item['id']: item for item in after[field]}
        assert all(current.get(item['id']) == item for item in before[field]), field
    print('PASS original graph node/port/link IDs preserved', flush=True)


if __name__ == '__main__': main()
