"""Real PTY checks for sticky feedback, selection-only clicks and complete details."""
import json
import locale
from pathlib import Path
import shutil

import board_graph as graph
from board_terminal import ViewTui
import board_usability as ux

F3, F4 = b'\x1bOR', b'\x1bOS'


def click(x, y):
    return ('\x1b[<0;%d;%dM\x1b[<0;%d;%dm' % (x+1, y+1, x+1, y+1)).encode()

def side_rect(ui):
    row=''.join(ui.screen.cells[1])
    return ux.popup_rect(ui,'Details | PgUp/PgDn') if 'Details | PgUp/PgDn' in row else None

def side_text(ui):
    rect=side_rect(ui)
    assert rect,ui.screen.text
    top,left,height,width=rect
    return '\n'.join(''.join(row[left+1:left+width-1]) for row in ui.screen.cells[top+1:top+height-1])

def focus(ui,label):
    ui.send(b'3g')
    for _ in range(64):
        if '> '+label in ui.screen.text:return
        ui.send(b'j')
    raise AssertionError(ui.screen.text)

def menu_choice(ui,title):
    top,left,height,width=ux.popup_rect(ui,title)
    for row in ui.screen.cells[top+1:top+height-1]:
        text=''.join(row[left+1:left+width-1]).strip()
        if text.startswith('> '):return text[2:]
    raise AssertionError(ui.screen.text)


def checks():
    ux.configure('en')
    ui = ViewTui()
    try:
        # Card focus cannot be used as the target of a volume fade.
        ui.send(b'5o')
        ui.send(b'gj\n')
        ux.expect(ui, 'Select an audio node first')
        for _ in range(10):
            ui.drain(.65)
        assert 'Error [F3]' in ''.join(ui.screen.cells[-3]), ui.screen.text
        assert 'REC off' in ''.join(ui.screen.cells[-2]), ui.screen.text
        ui.send(ux.F2)
        ux.expect(ui, 'Select an audio node first')
        ui.send(F3)
        assert ux.sidebar_rect(ui,'通知历史'),ui.screen.text
        assert 'Selectanaudionodefirst' in ux.read_sidebar(ui,'通知历史')
        ui.send(F3)
        ux.expect(ui, 'Select an audio node first')
        ui.send(F3+b'\n')
        assert '错误 [F3]' in ''.join(ui.screen.cells[-3]),ui.screen.text
        ui.send(b'\x1b[3~')
        assert 'Select an audio node first' not in ''.join(ui.screen.cells[-3])
        assert 'Selectanaudionodefirst' in ux.read_sidebar(ui,'通知历史')
        ui.send(F3)
        ui.send(ux.F2)
        assert 'Success [F3]' in ''.join(ui.screen.cells[-3]), ui.screen.text
        ui.drain(3)
        assert not ''.join(ui.screen.cells[-3]).strip(), ui.screen.text
        ui.send(F3)
        assert ux.sidebar_rect(ui,'Notification history'),ui.screen.text
        assert 'Selectanaudionodefirst' in ux.read_sidebar(ui,'Notification history')
        ui.send(F3)
        ui.send(b'5ogj\n\x1b'+F3+b'r/abc\x1b[3~')
        assert 'Error [F3]' in ''.join(ui.screen.cells[-3]),ui.screen.text
        assert '[Del] Acknowledge' not in ux.sidebar_text(ui,'Notification history'),ui.screen.text
        ui.send(b'\x1br')
        top,left,_,_=ux.sidebar_rect(ui,'Notification history')
        ui.send(click(left+5,top+2))
        assert 'Error [F3]' in ''.join(ui.screen.cells[-3]),ui.screen.text
        ui.send(click(left+5,top+1))
        assert not ''.join(ui.screen.cells[-3]).strip(),ui.screen.text
        assert 'Selectanaudionodefirst' in ux.read_sidebar(ui,'Notification history')
        ui.send(F3)
        print('PASS swapped notice/status rows, sticky errors, short success, notification history and explicit acknowledgement', flush=True)
        ui.send(b's')
        top,left,height,width=ux.popup_rect(ui,'Scenes')
        assert 'Enter' not in ''.join(ui.screen.cells[top][left:left+width])
        ui.send(click(left+4,top+2))
        assert not (ux.INI.parent/'startup-scene').exists()
        ui.send(b'\n')
        assert (ux.INI.parent/'startup-scene').read_text().strip()=='off'
        ui.send(b's')
        top,left,height,width=ux.popup_rect(ui,'Scenes')
        # A double click executes exactly one selected action.
        ui.send(click(left+4,top+1)*2)
        assert ux.command('list-scenes').stdout.strip()=='scene1'
        ux.expect(ui,'Saved scene scene1')
        print('PASS titles contain only names; one click selects, Enter or double click executes',flush=True)
    finally:
        ui.close()

    name=graph.PREFIX+'ux_details'
    label='Details device '+('长名称完整显示测试'*64)+'完整名称终点'
    peer=name+'_peer'
    ui=None
    try:
        graph.run('pw-cli','create-node','adapter','{ factory.name=support.null-audio-sink node.name='+name+' node.description="'+label+'" media.class=Audio/Sink object.linger=true audio.position=[FL FR] priority.session=0 }')
        graph.wait_for(lambda:any(n['name']==name for n in graph.query()['nodes']))
        graph.run('pw-cli','create-node','adapter','{ factory.name=support.null-audio-sink node.name='+peer+' node.description="Details peer" media.class=Audio/Sink object.linger=true audio.position=[FL FR] priority.session=0 }')
        graph.wait_for(lambda:any(n['name']==peer for n in graph.query()['nodes']))
        ux.command('set-volume',name,'75');ux.command('set-mute',name,'off')
        ui=ViewTui()
        focus(ui,'Details device')
        ui.resize(30,160)
        assert side_rect(ui) is None,ui.screen.text
        ui.resize(24,100)
        ui.send(F4)
        top,left,height,width=side_rect(ui)
        assert top==1 and left==67 and width==33,ui.screen.text
        first=side_text(ui)
        # A wheel event over the side panel scrolls immediately, leaving focus intact.
        ui.send(('\x1b[<65;%d;4M\x1b[<65;%d;4m'%(left+5,left+5)).encode())
        assert side_text(ui)!=first,ui.screen.text
        ux.expect(ui,'> Details device')
        collected=first+'\n'+side_text(ui)
        for _ in range(8):
            ui.send(b'\x1b[6~')
            collected+='\n'+side_text(ui)
        assert '完整名称终点' in ''.join(collected.split()),collected
        assert name in ''.join(collected.split()),collected
        focus(ui,'Details peer')
        assert peer in ''.join(side_text(ui).split()),ui.screen.text
        focus(ui,'Details device')
        assert 'Details device' in side_text(ui),ui.screen.text
        original=json.loads(ux.command('--json','get-volume',name).stdout)['channels'][0]['percent']
        ui.send(b'l')
        graph.wait_for(lambda:json.loads(ux.command('--json','get-volume',name).stdout)['channels'][0]['percent']>original)
        ui.send(b'm');assert json.loads(ux.command('--json','get-mute',name).stdout)['muted']
        ui.send(b'm');ux.command('set-volume',name,str(original))
        ui.send(click(left+5,3));ux.expect(ui,'> Details device')
        print('PASS F4 opens a docked sidebar, wheel/PageDown reveal complete CJK names and metadata, selection tracks live and main volume/mute remain usable',flush=True)
        for key,title in [(ux.F1,'Help'),(F3,'Notification history'),(F4,'Details')]:
            ui.send(key);assert ux.sidebar_rect(ui,title),ui.screen.text
            focus(ui,'Details peer');focus(ui,'Details device')
            original=json.loads(ux.command('--json','get-volume',name).stdout)['channels'][0]['percent']
            ui.send(b'l')
            graph.wait_for(lambda:json.loads(ux.command('--json','get-volume',name).stdout)['channels'][0]['percent']>original)
            ui.send(b'm');assert json.loads(ux.command('--json','get-mute',name).stdout)['muted']
            ui.send(b'm');ux.command('set-volume',name,str(original))
            ui.send(click(left+5,3));ux.expect(ui,'> Details device')
        ui.send(b'sj')
        selected=menu_choice(ui,'Scenes')
        for key,title in [(ux.F1,'Help'),(F3,'Notification history'),(F4,'Details')]:
            ui.send(key);assert ux.sidebar_rect(ui,title),ui.screen.text
            assert menu_choice(ui,'Scenes')==selected,ui.screen.text
        ui.send(b'\x1b')
        ui.send(F4)
        assert side_rect(ui) is None,ui.screen.text
        ui.resize(30,160)
        assert side_rect(ui) is None,ui.screen.text
        ui.send(F4)
        for rows,columns in [(24,80),(24,79),(12,40),(7,20),(1,1),(24,100),(30,160),(24,100)]:
            ui.resize(rows,columns)
            if columns>=80 and rows>=7:assert side_rect(ui),ui.screen.text
            elif rows>=7:assert side_rect(ui) is None,ui.screen.text
        ui.resize(12,40);ui.send(F4);ui.resize(30,160)
        assert side_rect(ui) is None,ui.screen.text
        ui.resize(12,40);ui.send(F4);ux.expect(ui,'Sidebar enabled')
        ui.resize(30,160);assert side_rect(ui),ui.screen.text
        ui.send(F4)
        assert side_rect(ui) is None,ui.screen.text
        for key,title in [(ux.F1,'Help'),(F3,'Notification history')]:
            ui.send(key);assert ux.sidebar_rect(ui,title),ui.screen.text
            for rows,columns in [(24,80),(24,79),(12,40),(1,1),(24,100)]:
                ui.resize(rows,columns)
                assert bool(ux.sidebar_rect(ui,title))==(rows>=7 and columns>=80),ui.screen.text
            ui.resize(12,40);ui.send(key);ui.resize(30,160)
            assert ux.sidebar_rect(ui) is None,ui.screen.text
        print('PASS F1/F3/F4 share a dock, leave main selection/volume/mute and menus usable, preserve narrow toggle choices and recover through tiny-window resizes',flush=True)
    finally:
        if ui: ui.close()
        graph.remove_sink(name)
        graph.remove_sink(peer)


def main():
    assert not ux.BASE.exists(), 'Refusing to replace an existing fixture'
    before=graph.query()
    old=dict(graph.ENV)
    locale.setlocale(locale.LC_CTYPE,'zh_CN.utf8')
    graph.ENV.update(XDG_CONFIG_HOME=str(ux.BASE/'config'),XDG_STATE_HOME=str(ux.BASE/'state'),LC_ALL='zh_CN.utf8')
    graph.ENV.pop('PIPEMIXER_LANGUAGE',None)
    try:
        checks()
        after=graph.query()
        for field in ('nodes','ports','links'):
            current={item['id']:item for item in after[field]}
            assert all(current.get(item['id'])==item for item in before[field]),field
        print('PASS original graph IDs, ports and links preserved',flush=True)
    finally:
        graph.ENV.clear();graph.ENV.update(old)
        shutil.rmtree(ux.BASE)


if __name__=='__main__': main()
