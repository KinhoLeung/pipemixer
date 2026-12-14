"""Draft automation editor on real curses; separate definitions/mapping/learn stages."""
import argparse
import errno
import json
import os
import pty
import shutil
import subprocess
import socket
import struct
import time
import tty
from pathlib import Path

import board_graph as graph
from board_terminal import ViewTui
from board_object_labels import manifest
from board_scene_preview import same
from board_external_control import HOST, message, send
from board_interaction import click

ROOT = Path('/tmp/board/automation-editor-config')
NAME = 'test_auto_editor_bus'
TARGET = 'pipemixer.bus.' + NAME + '.output'
F1, F2, F4, ESC = b'\x1bOP', b'\x1bOQ', b'\x1bOS', b'\x1b'


def command(*args, check=True):
    result = subprocess.run([graph.BINARY, *args], env=graph.ENV, text=True, capture_output=True, timeout=40)
    if check and result.returncode: raise AssertionError((args, result.returncode, result.stderr))
    return result


def saved(name):
    command('save-scene', name)
    return json.loads((Path(graph.ENV['XDG_CONFIG_HOME']) / 'pipemixer/scenes' / (name + '.json')).read_text())


def pick(ui, index):
    ui.send(b'g' + b'j' * index + b'\n')


def numeric(ui, index, value):
    pick(ui, index); ui.send(str(value).encode() + b'\n')


def editor(ui):
    ui.send(b'o'); pick(ui, 9)
    assert 'Automation configuration' in ui.screen.text, ui.screen.text


def back(ui, n=1):
    for _ in range(n): ui.send(ESC)


def data():
    return json.loads((Path(graph.ENV['XDG_CONFIG_HOME']) / 'pipemixer/automation.json').read_text())


def status():
    return json.loads(command('--json', 'automation-status').stdout)


def close(ui):
    if ui:
        if ui.process.poll() is None:
            ui.process.terminate()
            try: ui.process.wait(timeout=8)
            except subprocess.TimeoutExpired: ui.process.kill(); ui.process.wait(timeout=5)
        os.close(ui.master); ui.log.close()


def definitions():
    ui = None
    config = Path(graph.ENV['XDG_CONFIG_HOME']) / 'pipemixer/automation.json'
    template = {'format': 'pipemixer.automation', 'version': 1, 'rules': [{
        'name': 'editor_seed', 'enabled': False, 'priority': 40, 'on_start': False,
        'hold_ms': 10, 'release_ms': 20, 'cooldown_ms': 100,
        'when': {'all': [
            {'any': [{'type': 'present', 'target': TARGET, 'value': True},
                     {'not': {'type': 'mute', 'target': TARGET, 'value': True}}]},
            {'type': 'volume', 'target': TARGET, 'above': 90, 'hysteresis': 1}]},
        'actions': [{'type': 'volume', 'target': TARGET, 'value': 80},
                    {'type': 'wait', 'duration_ms': 80},
                    {'type': 'mute', 'target': TARGET, 'value': False}],
        'otherwise': [{'type': 'volume', 'target': TARGET, 'value': 100}]}]}
    source = ROOT / 'definition-source.json'; source.write_text(json.dumps(template))
    command('import-automation', str(source))
    command('create-bus', NAME); command('set-volume', TARGET, '100')
    original = config.read_bytes()
    try:
        ui = ViewTui(); editor(ui); pick(ui, 1); pick(ui, 1)
        assert 'Edit automation rule' in ui.screen.text, ui.screen.text
        ui.send(F1); ui.resize(24, 160)
        assert 'Edits stay in this draft' in ui.screen.text, ui.screen.text
        ui.send(F1); ui.resize(24, 100)
        pick(ui, 0); ui.send(b'edited_seed'); ui.send(F2)
        assert '规则标识' in ui.screen.text and 'edited_seed' in ui.screen.text, ui.screen.text
        ui.send(F2 + b'\n')
        numeric(ui, 2, 120); numeric(ui, 8, 50)
        pick(ui, 2); ui.send(b'999'); ui.send(b'\x1b[<2;2;2M\x1b[<2;2;2m')
        assert 'Edit automation rule' in ui.screen.text and '120' in ui.screen.text,ui.screen.text
        for size in [(8, 30), (24, 40), (30, 160), (24, 100)]: ui.resize(*size)
        assert 'edited_seed' in ui.screen.text and '120' in ui.screen.text, ui.screen.text
        assert config.read_bytes() == original
        ui.send(b'besoMrR'); assert 'Edit automation rule' in ui.screen.text and 'edited_seed' in ui.screen.text,ui.screen.text
        ui.send(b'q'); assert 'Discard changes and quit?' in ui.screen.text,ui.screen.text
        pick(ui,0)
        ui.resize(1,1); ui.send(ESC); ui.resize(24,100)
        assert 'Edit automation rule' in ui.screen.text or 'Automation rules' in ui.screen.text,ui.screen.text
        if 'Automation rules' in ui.screen.text: pick(ui,1)
        print('PASS draft rule ID/priority/timing, contextual help, F2 and narrow resize without saving', flush=True)

        pick(ui, 4)
        pick(ui, 0); pick(ui, 1); pick(ui, 0); pick(ui, 0)  # AND/OR preserves children.
        pick(ui, 1); pick(ui, 2)
        numeric(ui, 3, 149); numeric(ui, 4, 2)
        back(ui); pick(ui, 0)
        pick(ui, 0); pick(ui, 2); pick(ui, 1)  # elapsed -> NOT; confirm reset
        pick(ui, 1); pick(ui, 0); pick(ui, 3); pick(ui, 1)  # child -> present
        pick(ui, 1); pick(ui, 0); ui.send(b'pipemixer.board-test.editor-absent\n')
        back(ui, 4)
        assert 'Edit automation rule' in ui.screen.text, ui.screen.text
        print('PASS nested AND/OR/NOT tree, threshold/hysteresis and stable target editing', flush=True)

        pick(ui, 5); pick(ui, 1)
        numeric(ui, 3, 66)
        pick(ui, 0); pick(ui, 3); pick(ui, 0); pick(ui, 0)  # Volume/fade conversion preserves target/value.
        pick(ui, 5); pick(ui, 6); pick(ui, 7); pick(ui, 1)
        pick(ui, 0); pick(ui, 9); numeric(ui, 1, 40)
        back(ui, 2); pick(ui, 1)  # enable in draft
        back(ui, 2); pick(ui, 0)
        definition = data()['rules'][0]
        assert definition['name'] == 'edited_seed' and definition['enabled'] is True
        assert definition['priority'] == 120 and definition['hold_ms'] == 50 and definition['release_ms'] == 20
        assert definition['when']['all'][1] == {'type': 'volume', 'target': TARGET, 'above': 149, 'hysteresis': 2}
        assert definition['when']['all'][2] == {'not': {'type': 'present', 'target': 'pipemixer.board-test.editor-absent', 'value': True}}
        assert [a['type'] for a in definition['actions']] == ['wait', 'volume', 'mute', 'wait'], definition
        assert definition['actions'][1]['value'] == 66 and definition['actions'][-1]['duration_ms'] == 40
        assert definition['otherwise'] == template['rules'][0]['otherwise']
        assert config.stat().st_mode & 0o777 == 0o600
        print('PASS action values/add/move/copy/delete and atomic save preserve untouched nested definitions', flush=True)

        pick(ui, 1); pick(ui, 1); numeric(ui, 2, 121); back(ui, 2)
        command('enable-automation', 'edited_seed', 'off'); external = config.read_bytes()
        pick(ui, 0)
        assert 'changed outside this editor' in ui.screen.text, ui.screen.text
        assert config.read_bytes() == external
        pick(ui, 4); pick(ui, 1)
        assert data()['rules'][0]['priority'] == 120 and data()['rules'][0]['enabled'] is False
        pick(ui, 1); pick(ui, 1); pick(ui, 1); back(ui, 2); pick(ui, 0)
        print('PASS outside CLI changes fence stale saves; explicit reload keeps the external configuration', flush=True)

        persisted = config.read_bytes()
        pick(ui, 1); pick(ui, 0); pick(ui, 11); pick(ui, 12); pick(ui, 1)
        back(ui)
        pick(ui, 5); assert 'Discard unsaved' in ui.screen.text, ui.screen.text
        pick(ui, 0); assert 'Automation configuration' in ui.screen.text
        pick(ui, 5); pick(ui, 1)
        assert config.read_bytes() == persisted
        back(ui); close(ui); ui = None
        command('start-automation'); graph.wait_for(lambda: status()['running'])
        command('trigger-automation', 'edited_seed')
        graph.wait_for(lambda: abs(json.loads(command('--json', 'get-volume', TARGET).stdout)['channels'][0]['percent'] - 66) < .02)
        graph.wait_for(lambda: status()['queued_batches'] == 0)
        print('PASS disabled new/duplicate rules, discard confirmation and saved multi-step actions execute on the real engine', flush=True)

        fx='test_auto_editor_fx'
        command('create-effect',fx,'empty'); command('add-effect-stage',fx,'gain')
        controls={p['name']:p for p in json.loads(command('--json','effect-params',fx).stdout)}
        ui=ViewTui(); editor(ui); pick(ui,1); pick(ui,0); pick(ui,0); ui.send(b'parameter_rule\n')
        pick(ui,5); pick(ui,1); pick(ui,0); pick(ui,2); pick(ui,1)
        pick(ui,1); choose_existing_target(ui,fx)
        pick(ui,2); choose_existing_target(ui,'gain1:Mult')
        numeric(ui,4,controls['gain1:Mult']['maximum']+1)
        assert 'Allowed range' in ui.screen.text,ui.screen.text
        ui.send(b'\x15.7'); ui.send(F2); assert '编辑数值' in ui.screen.text and '数值' in ui.screen.text,ui.screen.text
        ui.send(F2+b'\n')
        pick(ui,0); pick(ui,4); numeric(ui,5,100)
        back(ui,2); pick(ui,1); back(ui,2); pick(ui,0)
        graph.wait_for(lambda:any(r['name']=='parameter_rule' for r in status().get('rules',[])))
        command('trigger-automation','parameter_rule')
        graph.wait_for(lambda:abs(next(p['value'] for p in json.loads(command('--json','effect-params',fx).stdout) if p['name']=='gain1:Mult')-.7)<1e-5)
        print('PASS effect/parameter pickers, actual bounds, translated numeric drafts and parameter-to-fade conversion drive a real processor',flush=True)
    finally:
        close(ui)
        command('stop-automation', check=False)
        command('delete-effect', 'test_auto_editor_fx', check=False)
        command('delete-bus', NAME, check=False)


def choose_existing_target(ui, name):
    ui.resize(30, 160)
    for y, row in enumerate(ui.screen.cells):
        line = ''.join(row)
        if name in line:
            ui.send(click(line.index(name), y)); ui.send(b'\n'); return
    raise AssertionError((name, ui.screen.text))


def create_mapping(ui, name, kind, low, high):
    pick(ui, 1); pick(ui, 0); pick(ui, 0); ui.send(name.encode()+b'\n')
    pick(ui, 3); pick(ui, 0); pick(ui, kind)
    if kind == 1:
        pick(ui, 1); ui.send(b'/controller/editor\n')
    else:
        pick(ui, 1); numeric(ui, 1, 2); numeric(ui, 2, 14)
        pick(ui, 3); pick(ui, 2); back(ui)
    back(ui)
    pick(ui, 4); pick(ui, 2)  # Remove the default elapsed-time gate.
    pick(ui, 5); pick(ui, 1); pick(ui, 0); pick(ui, 3); pick(ui, 1)  # Wait -> volume fade.
    pick(ui, 1); choose_existing_target(ui, TARGET)
    pick(ui, 2); pick(ui, 1)
    numeric(ui, 3, low); numeric(ui, 4, high); numeric(ui, 5, 100)
    pick(ui, 6); pick(ui, 1)  # smooth
    back(ui, 2); pick(ui, 1); back(ui, 2)


def mappings():
    ui = None; master = slave = client = None
    device = ROOT/'MIDI_qsbr?"\\_控制_ƙ.dev'
    try:
        command('create-bus', NAME); command('set-display-name', 'bus', NAME, '编辑器测试总线')
        master, slave = pty.openpty(); tty.setraw(slave); device.symlink_to(os.ttyname(slave))
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as spare:
            spare.bind((HOST, 0)); port = spare.getsockname()[1]
        ui = ViewTui(); editor(ui)
        pick(ui, 2); pick(ui, 0); ui.send(HOST.encode()+b'\n'); numeric(ui, 1, port); back(ui)
        pick(ui, 3); pick(ui, 0); ui.send(str(device).encode()); ui.send(F2+F2+b'\n'); back(ui)
        assert not (Path(graph.ENV['XDG_CONFIG_HOME'])/'pipemixer/automation.json').exists()
        create_mapping(ui, 'midi_fader', 2, 10, 90)
        create_mapping(ui, 'osc_fader', 1, 0, 100)
        pick(ui, 0)
        config = data()
        assert config['osc']['port'] == port and config['osc'].get('direct', False) is False
        assert config['midi']['device'] == str(device)
        assert config['rules'][0]['trigger']['midi'] == {'type': 'cc', 'channel': 2, 'number': 14, 'edge': 'any'}
        assert config['rules'][1]['trigger']['osc'] == '/controller/editor'
        assert all('when' not in r for r in config['rules'])
        assert config['rules'][0]['actions'][0] == {'type':'fade-volume','target':TARGET,'value':'input','min':10,'max':90,'duration_ms':100,'curve':'smooth'}
        print('PASS TUI-only OSC/MIDI settings, quoted Unicode device path, channel/number/edge, target chooser and input scaling', flush=True)

        command('start-automation')
        graph.wait_for(lambda: status().get('external',{}).get('midi_connected') and status()['external']['osc_listening'])
        volume = lambda: json.loads(command('--json','get-volume',TARGET).stdout)['channels'][0]['percent']
        os.write(master, b'\xb1\x0e\x7f'); graph.wait_for(lambda: abs(volume()-90)<.02)
        client = socket.socket(socket.AF_INET,socket.SOCK_DGRAM); client.bind((HOST,0)); client.settimeout(3)
        assert send(client,port,message('/controller/editor','f',.25))[0] == 0
        graph.wait_for(lambda: abs(volume()-25)<.02)
        assert send(client,port,message('/pipemixer/volume','sf',TARGET,44.))[0] < 0
        assert abs(volume()-25)<.02
        pick(ui,2); pick(ui,2); back(ui); pick(ui,0)
        graph.wait_for(lambda: status()['external']['osc_direct'])
        assert send(client,port,message('/pipemixer/volume','sf',TARGET,44.))[0] == 0
        graph.wait_for(lambda: abs(volume()-44)<.02)
        print('PASS real MIDI CC and OSC address mappings, fade interpolation and explicit direct-control opt-in after hot reload', flush=True)

        pick(ui,1); pick(ui,1); pick(ui,3); pick(ui,1)
        pick(ui,0); pick(ui,1); numeric(ui,1,3); numeric(ui,2,60); pick(ui,3); pick(ui,1)
        back(ui,4); pick(ui,0)
        graph.wait_for(lambda: status()['external']['midi_connected']); time.sleep(.3)
        os.write(master,b'\x92\x3c\x64'); time.sleep(.25); assert abs(volume()-44)<.02
        os.write(master,b'\x82\x3c\x00'); graph.wait_for(lambda: abs(volume()-10)<.02)
        pick(ui,1); pick(ui,1); pick(ui,3); pick(ui,1)
        pick(ui,0); pick(ui,2); numeric(ui,1,2); numeric(ui,2,3)
        back(ui,4); pick(ui,0); time.sleep(.35)
        os.write(master,b'\xc1\x03'); graph.wait_for(lambda: abs(volume()-(10+80*3/127))<.02)
        print('PASS edited Note release edges and Program Change mappings execute after live reload', flush=True)

        pick(ui,1); pick(ui,0); pick(ui,0); ui.send(b'periodic\n')
        pick(ui,3); pick(ui,0); pick(ui,3); numeric(ui,1,200); back(ui)
        pick(ui,4); pick(ui,2); pick(ui,1); back(ui,2); pick(ui,0)
        graph.wait_for(lambda: next((r['fired']>=2 for r in status().get('rules',[]) if r['name']=='periodic'),False))
        pick(ui,3); pick(ui,0); ui.send(b'\x15\n'); back(ui); pick(ui,0)
        assert 'midi' not in data()
        graph.wait_for(lambda: not status()['external']['midi_connected'])
        print('PASS periodic trigger editing and clearing the MIDI device disables only its input', flush=True)
        back(ui); close(ui); ui=None
    finally:
        close(ui); command('stop-automation',check=False)
        command('delete-bus',NAME,check=False)
        if device.exists() or device.is_symlink(): device.unlink()
        if client: client.close()
        if master is not None: os.close(master)
        if slave is not None: os.close(slave)


def midi_page(ui):
    pick(ui, 1); pick(ui, 1); pick(ui, 3); pick(ui, 1)
    assert 'MIDI mapping' in ui.screen.text, ui.screen.text


def wait_screen(ui, text, timeout=8):
    deadline = time.monotonic()+timeout
    while time.monotonic()<deadline:
        ui.drain(.3)
        if text in ui.screen.text: return
    raise AssertionError((text, ui.screen.text))


def learn_rpc(operation, token, device='', duration=1000):
    directory = str(Path(graph.ENV['XDG_CONFIG_HOME'])/'pipemixer/rules')
    scope = 14695981039346656037
    for value in directory.encode(): scope = ((scope ^ value)*1099511628211) & ((1<<64)-1)
    path = '/run/user/0/pipemixer-automation-%016x.sock' % scope
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(2); client.connect(path)
        client.send(struct.pack('<IIIId512s128s',0x504d4132,operation,duration,0,0.,device.encode(),token.encode()))
        reply = client.recv(4096)
    result = struct.unpack_from('<i',reply)[0]
    return result, json.loads(reply[4:].rstrip(b'\0')) if result==0 else reply[4:]


def learn():
    ui = other = None; master = slave = None
    device = ROOT/'learn-midi-device'
    config = Path(graph.ENV['XDG_CONFIG_HOME'])/'pipemixer/automation.json'
    try:
        command('create-bus',NAME); command('set-volume',TARGET,'50')
        master,slave=pty.openpty(); tty.setraw(slave); device.symlink_to(os.ttyname(slave))
        source = ROOT/'learn-source.json'
        source.write_text(json.dumps({'format':'pipemixer.automation','version':1,'midi':{'device':str(device)},'rules':[
            {'name':'learn_rule','trigger':{'midi':{'type':'cc','channel':1,'number':7}},
             'actions':[{'type':'volume','target':TARGET,'value':'input','min':0,'max':100}]}]}))
        command('import-automation',str(source)); command('start-automation')
        graph.wait_for(lambda: status().get('external',{}).get('midi_connected'))
        volume=lambda: json.loads(command('--json','get-volume',TARGET).stdout)['channels'][0]['percent']
        original=config.read_bytes()
        ui=ViewTui(); editor(ui); midi_page(ui); pick(ui,4)
        assert 'MIDI learn' in ui.screen.text and 'Operate a MIDI' in ui.screen.text,ui.screen.text
        os.write(master,b'\xf8\xf0\x01\x02\xf7\xa0\x01\x02')
        ui.drain(.4); assert 'Use learned mapping' not in ui.screen.text
        os.write(master,b'\xb0\x07\x78'); wait_screen(ui,'Use learned mapping')
        os.write(master,b'\x07\x20'); ui.drain(.3)
        assert abs(volume()-50)<.02 and status()['rules'][0]['fired']==0
        assert config.read_bytes()==original
        ui.send(F2); assert 'MIDI 学习' in ui.screen.text and '使用识别结果' in ui.screen.text,ui.screen.text
        ui.send(F1); ui.resize(24,160); assert '学习共用引擎' in ui.screen.text,ui.screen.text
        ui.send(F1); ui.send(F2)
        pick(ui,1); os.write(master,b'\xb3\x15\x64'); wait_screen(ui,'number 21')
        pick(ui,0)
        assert config.read_bytes()==original and 'MIDI mapping' in ui.screen.text
        for size in [(8,30),(24,40),(30,160),(24,100)]: ui.resize(*size)
        back(ui,4); pick(ui,0); time.sleep(.35)
        assert data()['rules'][0]['trigger']['midi']=={'type':'cc','channel':4,'number':21,'edge':'press'}
        os.write(master,b'\xb0\x07\x00'); time.sleep(.2); assert abs(volume()-50)<.02
        os.write(master,b'\xb3\x15\x7f'); graph.wait_for(lambda: abs(volume()-100)<.02)
        print('PASS shared-reader learning suppresses existing MIDI actions, ignores unsupported messages, supports F1/F2/resize and only saves on explicit confirmation',flush=True)

        for packet,kind,channel,number,edge,expected in [
            (b'\x82\x3c\x00','note',3,60,'release',0),
            (b'\xc1\x05','program',2,5,'press',500/127)]:
            midi_page(ui); pick(ui,4); os.write(master,packet); wait_screen(ui,'Use learned mapping')
            pick(ui,0); back(ui,4); pick(ui,0); time.sleep(.35)
            assert data()['rules'][0]['trigger']['midi']==dict(type=kind,channel=channel,number=number,edge=edge)
            os.write(master,packet); graph.wait_for(lambda: abs(volume()-expected)<.02)
        print('PASS learned Note release and Program Change mappings persist and drive real actions',flush=True)

        persisted=config.read_bytes(); midi_page(ui); pick(ui,4); back(ui)
        command('set-volume',TARGET,'20'); os.write(master,b'\xc1\x05'); graph.wait_for(lambda: abs(volume()-500/127)<.02)
        pick(ui,4); wait_screen(ui,'MIDI learning timed out',timeout=18)
        assert config.read_bytes()==persisted
        command('set-volume',TARGET,'20'); os.write(master,b'\xc1\x05'); graph.wait_for(lambda: abs(volume()-500/127)<.02)
        back(ui); pick(ui,4)
        other=ViewTui(); editor(other); midi_page(other); pick(other,4)
        assert 'already in use by another editor' in other.screen.text,other.screen.text
        close(other); other=None
        ui.process.kill(); ui.process.wait(timeout=5); close(ui); ui=None
        time.sleep(.25); command('set-volume',TARGET,'20'); os.write(master,b'\xc1\x05')
        graph.wait_for(lambda: abs(volume()-500/127)<.02)
        assert config.read_bytes()==persisted
        print('PASS cancel/timeout resume MIDI control without writing; a second editor cannot steal learning and a killed owner releases it',flush=True)

        ui=ViewTui(); editor(ui); midi_page(ui); pick(ui,4)
        os.close(master); master=None; wait_screen(ui,'MIDI device disconnected')
        device.unlink(); os.close(slave); slave=None
        master,slave=pty.openpty(); tty.setraw(slave); device.symlink_to(os.ttyname(slave))
        graph.wait_for(lambda: status()['external']['midi_connected'])
        back(ui); pick(ui,4); command('enable-automation','learn_rule','off')
        wait_screen(ui,'MIDI learning cancelled')
        external=config.read_bytes(); back(ui); back(ui,4); pick(ui,0)
        assert 'changed outside this editor' in ui.screen.text and config.read_bytes()==external,ui.screen.text
        pick(ui,4); close(ui); ui=None
        command('enable-automation','learn_rule','on'); time.sleep(.35)
        print('PASS device loss/reconnect and outside configuration changes cancel learning and reject stale draft saves',flush=True)

        result,reply=learn_rpc(7,'owner-token',str(device)); assert result==0 and reply['state']=='waiting',(result,reply)
        assert learn_rpc(7,'other-token',str(device))[0]==-errno.EBUSY
        assert learn_rpc(9,'wrong-token')[0]==-errno.EPERM
        pid=os.fork()
        if pid==0:
            os._exit(0 if learn_rpc(8,'owner-token')[0]==-errno.EPERM else 1)
        assert os.waitpid(pid,0)[1]==0
        time.sleep(1.1); result,reply=learn_rpc(8,'owner-token')
        assert result==0 and reply['state']=='expired',(result,reply)
        assert learn_rpc(7,'short-duration',str(device),duration=1)[0]==-errno.EINVAL
        assert learn_rpc(7,'wrong-device','/dev/missing-midi')[0]==-errno.ENODEV
        print('PASS IPC lease ownership, busy handling, bounded duration, expiration and configured-device checks',flush=True)
    finally:
        close(other); close(ui); command('stop-automation',check=False); command('delete-bus',NAME,check=False)
        if device.exists() or device.is_symlink(): device.unlink()
        if master is not None: os.close(master)
        if slave is not None: os.close(slave)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--stage', choices=['definitions', 'mappings', 'learn'], default='definitions')
    args = parser.parse_args()
    config = ROOT / args.stage
    assert not config.exists(), config
    ROOT.mkdir(exist_ok=True)
    graph.ENV.update(XDG_CONFIG_HOME=str(config), LC_ALL='zh_CN.utf8', PIPEMIXER_LANGUAGE='en')
    original = saved('initial'); original_graph = graph.query()
    original_config = manifest(Path('/root/.config/pipemixer'))
    {'definitions': definitions, 'mappings': mappings, 'learn': learn}[args.stage]()
    same(original, saved('final'))
    assert graph.query() == original_graph
    assert manifest(Path('/root/.config/pipemixer')) == original_config
    graph.reference_check()
    print('AUTOMATION EDITOR ' + args.stage.upper() + ' PASSED; original audio/config preserved', flush=True)


if __name__ == '__main__': main()
