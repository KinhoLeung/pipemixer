"""Numerical editing, fine/coarse steps, scoped fades and captured PCM on the board."""
import json
from pathlib import Path
import shutil
import subprocess

import board_graph as graph
from board_audio import PROBE, capture
from board_terminal import ViewTui
import board_usability as ux

EQ, CUSTOM = 'ux_numbers_eq', 'ux_numbers_custom'
FADE = graph.PREFIX+'ux_numbers_fade'


def command(*args,check=True):
    result=subprocess.run([graph.BINARY,*args],env=graph.ENV,text=True,capture_output=True,timeout=40)
    if check and result.returncode: raise AssertionError((args,result.returncode,result.stderr))
    return result


def params(name):
    return {p['name']:p for p in json.loads(command('--json','effect-params',name).stdout)}


def value(name,param): return params(name)[param]['value']


def expect_value(name,param,wanted):
    graph.wait_for(lambda:abs(value(name,param)-wanted)<1e-4)


def select(ui,text):
    ui.send(b'g')
    for _ in range(64):
        if any(('> '+text) in line for line in ui.screen.text.splitlines()): return
        ui.send(b'j')
    raise AssertionError((text,ui.screen.text))


def open_effect(ui,name,confirm=b'\n'):
    ui.send(b'5e');select(ui,'Edit '+name);ui.send(confirm)
    ux.wait_screen(ui,name)


def numeric(ui,number,confirm=b'\n'):
    ui.send(confirm);ux.expect(ui,'Edit value');ui.send(str(number).encode()+confirm)


def check_eq():
    ui=ViewTui()
    try:
        open_effect(ui,EQ);ui.send(b'\n')
        ux.expect(ui,'Hz');numeric(ui,1000);expect_value(EQ,'bass:Freq',1000)
        ui.send(b'\x7f');expect_value(EQ,'bass:Freq',120)
        select(ui,'Gain =');numeric(ui,1);expect_value(EQ,'bass:Gain',1)
        ux.expect(ui,'dB');ui.send(b'.');expect_value(EQ,'bass:Gain',6)
        ui.send(b']');expect_value(EQ,'bass:Gain',6.05)
        ui.send(b'[');expect_value(EQ,'bass:Gain',6)
        ui.send(b',');expect_value(EQ,'bass:Gain',1)
        ui.send(b'\n')
        for bad,error in [('NaN','Enter a finite number'),('inf','Enter a finite number'),('999','Allowed range'),('   ','Enter a finite number')]:
            ui.send(b'\x15'+bad.encode()+b'\n');ux.expect(ui,error)
            assert value(EQ,'bass:Gain')==1
        ui.send(b'\x15' + b'2e0\n');expect_value(EQ,'bass:Gain',2)
        ui.send(b'\n99\x1b');assert value(EQ,'bass:Gain')==2
        ui.send(b'\n\x7f');ux.expect(ui,'= _');assert value(EQ,'bass:Gain')==2
        ui.send(ux.F1);ux.expect(ui,'On this page');ui.send(ux.F1)
        ui.send(b'\x15' + b'3\n');expect_value(EQ,'bass:Gain',3)
        ui.send(b'\x7f');expect_value(EQ,'bass:Gain',0)
        for rows,columns in [(1,1),(7,20),(30,160),(24,100)]:ui.resize(rows,columns)
        print('PASS direct effect values, Hz/dB units, coarse/fine steps, independent reset, nonfinite/range/empty validation, exponent input, cancel, input isolation and resize',flush=True)
    finally:ui.close()


def check_custom(config):
    ui=ViewTui();tone=None
    clock=graph.PREFIX+'ux_numbers_clock'
    try:
        graph.run('pw-cli','create-node','adapter','{ factory.name=support.null-audio-sink node.name='+clock+' media.class=Audio/Sink node.driver=true priority.driver=1 object.linger=true audio.position=[FL FR] priority.session=0 }')
        output='pipemixer.effect.'+CUSTOM+'.output'
        tone=subprocess.Popen([PROBE,'play',graph.PREFIX+'ux_numbers_tone','pipemixer.effect.'+CUSTOM+'.input','440'],env=graph.ENV,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        graph.wait_for(lambda:any(n['name']==graph.PREFIX+'ux_numbers_tone' for n in graph.query()['nodes']))
        graph.wait_for(lambda:any(n['name']==output for n in graph.query()['nodes']))
        def ready_ports():
            ports=graph.query('ports')
            required={(output,'output','FL'),(output,'output','FR'),(clock,'input','FL'),(clock,'input','FR')}
            actual={(p['node_name'],p['direction'],p['channel']) for p in ports}
            return ports if required.issubset(actual) else None
        ports=graph.wait_for(ready_ports)
        for channel in ['FL','FR']:
            out=next(p['id'] for p in ports if p['node_name']==output and p['channel']==channel and p['direction']=='output')
            inp=next(p['id'] for p in ports if p['node_name']==clock and p['channel']==channel and p['direction']=='input')
            command('connect','id:'+str(out),'id:'+str(inp))
        command('set-volume',graph.PREFIX+'ux_numbers_tone','100');command('set-mute',graph.PREFIX+'ux_numbers_tone','off')
        initial=capture(output)[0]
        open_effect(ui,CUSTOM);select(ui,'gain:Mult')
        numeric(ui,.25);expect_value(CUSTOM,'gain:Mult',.25)
        changed=capture(output)[0]
        assert .45<changed/initial<.55,(initial,changed)
        ui.send(b'\x7f');expect_value(CUSTOM,'gain:Mult',params(CUSTOM)['gain:Mult']['default'])
        tone.terminate();tone.wait(timeout=3);tone=None
        ui.send(b'\n0.75')
        command('delete-effect',CUSTOM);command('create-effect',CUSTOM,'@'+str(config))
        ui.drain(.5);ui.send(b'\n')
        ux.expect(ui,'Selected object changed; reopen the editor')
        assert value(CUSTOM,'gain:Mult')==.5
        ui.send(b'\x1b\x1b')
        print('PASS custom plugin editor/reset and actual PCM gain change; removed/recreated object rejects stale numerical input',flush=True)
    finally:
        if tone:tone.terminate();tone.wait(timeout=3)
        try:ui.close()
        finally:graph.remove_sink(clock)


def check_fade():
    command('start-automation');ui=ViewTui()
    try:
        ui.send(b'3g')
        for _ in range(64):
            if '> Fade edit target' in ui.screen.text:break
            ui.send(b'j')
        ux.expect(ui,'> Fade edit target');ui.send(b'ogj\n')
        ux.expect(ui,'Fade editor')
        before_goal=json.loads(command('--json','get-volume',FADE).stdout)['channels'][0]['percent']
        goal=27.5 if abs(before_goal-27.5)>1 else 37.5
        ui.send(b'gjj');numeric(ui,goal)
        ux.expect(ui,'Value: %.3f %%'%goal)
        original=json.loads(command('--json','get-volume',FADE).stdout)['channels'][0]['percent']
        assert abs(original-before_goal)<.01,(original,before_goal)
        ui.send(b'j\n30.5\n');ux.expect(ui,'Enter a whole number')
        ui.send(b'\x15' + b'1234\n');ux.expect(ui,'1234 ms')
        ui.send(b']');ux.expect(ui,'1259 ms');ui.send(b'.');ux.expect(ui,'3759 ms')
        ui.send(b'\x7f');ux.expect(ui,'1000 ms')
        ui.send(b'\n100\n');ui.send(b'g\n')
        graph.wait_for(lambda:abs(json.loads(command('--json','get-volume',FADE).stdout)['channels'][0]['percent']-goal)<.02)
        print('PASS direct fade goal/duration input, %/ms units, integer validation, fine/coarse duration, independent reset and actual completed volume fade',flush=True)
    finally:ui.close();command('stop-automation',check=False)


def check_remaps():
    ux.configure('en','[binds]\nunbind=enter\nconfirm-selection=x\nunbind=.\nparameter-increase-coarse=Z\nunbind=backspace\nunbind=code:127\nunbind=code:8\nparameter-reset=f8\nunbind=l\nunbind=right\nvolume-up=y\n')
    ui=ViewTui()
    try:
        open_effect(ui,EQ,b'x');ui.send(b'x');select(ui,'Gain =')
        numeric(ui,1,b'x');expect_value(EQ,'bass:Gain',1)
        ui.send(b'.');assert value(EQ,'bass:Gain')==1
        ui.send(b'Z');expect_value(EQ,'bass:Gain',6)
        ui.send(b'y');expect_value(EQ,'bass:Gain',6.5)
        assert 'x: edit' in ''.join(ui.screen.cells[-1]) and 'F8: reset' in ''.join(ui.screen.cells[-1]),ui.screen.text
        ui.send(ux.F1);all_help=ux.read_sidebar(ui,'Help')
        assert 'Z' in all_help and 'Increaseparameter(coarse)' in all_help and 'F8' in all_help,all_help
        ui.send(ux.F1+b'\x1b[19~');expect_value(EQ,'bass:Gain',0)
        print('PASS direct-input confirmation, reset, coarse and normal adjustment honor user remaps and help/footer list the effective keys',flush=True)
    finally:ui.close()


def check_chinese():
    ux.configure('zh_CN')
    ui=ViewTui()
    try:
        ui.send(b'5e');select(ui,'编辑 '+EQ);ui.send(b'\n\n')
        ux.expect(ui,'Hz');ui.send(b'\n');ux.expect(ui,'编辑数值')
        ux.expect(ui,'允许范围');ui.send(b'1e3\n');expect_value(EQ,'bass:Freq',1000)
        ui.send(b'\x7f');expect_value(EQ,'bass:Freq',120)
        select(ui,'增益 =');ui.send(b'\nNaN\n');ux.expect(ui,'请输入有限数值')
        ux.expect(ui,'dB');ui.send(ux.F1);ux.expect(ui,'当前页面操作');ui.send(ux.F1)
        ui.send(b'\x15' + b'2.25\n');expect_value(EQ,'bass:Gain',2.25)
        assert '数值已更新' in ''.join(ui.screen.cells[-3]),ui.screen.text
        assert '录音' in ''.join(ui.screen.cells[-2]),ui.screen.text
        ui.send(b'\x7f');expect_value(EQ,'bass:Gain',0)
        print('PASS Chinese numerical editor, Hz/dB units, translated validation/help, live values, reset and swapped notification/status rows',flush=True)
    finally:ui.close()


def main():
    assert not ux.BASE.exists()
    before=graph.query();old=dict(graph.ENV);ui=None
    graph.ENV.update(XDG_CONFIG_HOME=str(ux.BASE/'config'),XDG_STATE_HOME=str(ux.BASE/'state'),LC_ALL='zh_CN.utf8')
    graph.ENV.pop('PIPEMIXER_LANGUAGE',None)
    ux.configure('en')
    config=ux.BASE/'custom.conf'
    config.write_text('filter.graph = { nodes = [ { type=builtin name=gain label=linear control={ Mult=0.5 Add=0 } } ] inputs=[ "gain:In" ] outputs=[ "gain:Out" ] }\n')
    try:
        command('create-effect',EQ,'eq');command('create-effect',CUSTOM,'@'+str(config))
        graph.run('pw-cli','create-node','adapter','{ factory.name=support.null-audio-sink node.name='+FADE+' node.description="Fade edit target" media.class=Audio/Sink object.linger=true audio.position=[FL FR] priority.session=0 }')
        graph.wait_for(lambda:any(n['name']==FADE for n in graph.query()['nodes']))
        command('set-volume',FADE,'100')
        check_eq();check_custom(config);check_fade();check_remaps();check_chinese()
    finally:
        command('stop-automation',check=False)
        for name in [EQ,CUSTOM]:command('delete-effect',name,check=False)
        graph.remove_sink(FADE)
        after=graph.query()
        for field in ('nodes','ports','links'):
            current={item['id']:item for item in after[field]}
            assert all(current.get(item['id'])==item for item in before[field]),field
        graph.ENV.clear();graph.ENV.update(old);shutil.rmtree(ux.BASE)
    print('PASS original graph node/port/link IDs preserved',flush=True)


if __name__=='__main__':main()
