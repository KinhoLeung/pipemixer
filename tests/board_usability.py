"""Observe contextual help, focus/status and responsive layouts on a real PTY.

Uses an isolated config and virtual endpoints; preserves existing graph objects.
"""
import argparse
import json
import locale
import os
from pathlib import Path
import shutil
import signal
import subprocess
import time

import board_graph as graph
from board_routing import sorted_ports
from board_terminal import ViewTui

BASE = Path('/tmp/board/usability-fixture')
INI = BASE / 'config/pipemixer/pipemixer.ini'
F1, F2, F3 = b'\x1bOP', b'\x1bOQ', b'\x1bOR'


def command(*args, check=True):
    return graph.run(graph.BINARY, *args, check=check)


def configure(language, extra=''):
    INI.parent.mkdir(parents=True, exist_ok=True)
    INI.write_text('[main]\nlanguage=' + language + '\n' + extra, encoding='utf-8')


def expect(ui, text):
    assert text in ui.screen.text, (text, ui.screen.text)


def wait_screen(ui, text):
    deadline = time.monotonic() + 6
    while text not in ui.screen.text and time.monotonic() < deadline:
        ui.drain(.15)
    expect(ui, text)


def status_checks():
    configure('zh_CN')
    source, destination = graph.PREFIX + 'ui_source', graph.PREFIX + 'ui_destination'
    history, monitor = 'test_ui_history', 'test_ui_monitor'
    ui, daemon, stopped = None, None, None
    try:
        for name, label in [(source, 'UI source'), (destination, 'UI destination')]:
            graph.run('pw-cli', 'create-node', 'adapter',
                      '{ factory.name=support.null-audio-sink node.name=' + name +
                      ' node.description="' + label + '" media.class=Audio/Sink'
                      ' object.linger=true audio.position=[FL FR] priority.session=0 }')
            graph.wait_for(lambda: any(n['name'] == name for n in graph.query()['nodes']))
        daemon = subprocess.Popen([graph.BINARY, 'routing-daemon'], env=graph.ENV,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        graph.wait_for(lambda: json.loads(command('--json', 'list-route-rules').stdout)['engine_running'])
        command('create-monitor', monitor, destination, source)
        command('solo-monitor', monitor, source, 'on')
        command('start-history', history, '1', source)
        command('record-history', history, str(BASE / 'take'))
        command('start-automation')
        ui = ViewTui()
        wait_screen(ui, '录音 1')
        wait_screen(ui, monitor)
        wait_screen(ui, '自动化：运行')
        ui.send(b'3g')
        for _ in range(32):
            if '> UI destination' in ui.screen.text:
                break
            ui.send(b'j')
        expect(ui, '> UI destination')
        command('set-mute', destination, 'on')
        wait_screen(ui, '[静音]')
        command('set-mute', destination, 'off')
        ui.send(b's')
        assert any('>' in line and '将当前配置保存为新场景' in line for line in ui.screen.text.splitlines()), ui.screen.text
        wait_screen(ui, '录音 1')
        ui.send(F1)
        wait_screen(ui, '录音 1')
        ui.send(F1+b'\x1b')
        ui.send(F2)
        wait_screen(ui, 'REC 1')
        wait_screen(ui, 'Automation: running')
        assert 'Routing: running' in ''.join(ui.screen.cells[-2]), ui.screen.text
        assert 'Solo:1' in ''.join(ui.screen.cells[-2]), ui.screen.text
        first = json.loads(command('--json', 'history-status', history).stdout)
        for _ in range(20):
            ui.send(F1)
            ui.send(F1)
        later = json.loads(command('--json', 'history-status', history).stdout)
        assert later['recorded_seconds'] > first['recorded_seconds'] + 3
        assert later['recorded_bytes'] > first['recorded_bytes']
        print('PASS visible focus/mute, global recording/monitor/automation state and continued recording through help', flush=True)
        stopped = later['pid']
        os.kill(stopped, signal.SIGSTOP)
        wait_screen(ui, 'Recording status unavailable')
        start = time.monotonic()
        ui.send(F1)
        expect(ui, 'On this page')
        assert time.monotonic() - start < 1.0
        ui.send(F1)
        os.kill(stopped, signal.SIGCONT)
        stopped = None
        wait_screen(ui, 'REC 1')
        command('stop-recording', history)
        wait_screen(ui, 'REC off')
        command('stop-automation')
        wait_screen(ui, 'Automation: stopped')
        print('PASS stalled capture status stays bounded; stop and recovery states update', flush=True)
    finally:
        if stopped:
            os.kill(stopped, signal.SIGCONT)
        if ui:
            ui.close()
        command('stop-history', history, check=False)
        command('stop-automation', check=False)
        command('delete-monitor', monitor, check=False)
        if daemon:
            graph.wait_for(lambda: not any(n['kind'] == 'monitor' and n['group'] == monitor
                                           for n in graph.query()['nodes']))
            daemon.terminate()
            daemon.wait(timeout=6)
        graph.remove_sink(source)
        graph.remove_sink(destination)


def sidebar_rect(ui, title=None):
    if ui.screen.rows < 7 or ui.screen.columns < 80:
        return None
    row=ui.screen.cells[1]
    lefts=[x for x,value in enumerate(row) if value=='┌' and x>ui.screen.columns//2]
    if not lefts:return None
    left=lefts[-1]
    if title and title not in ''.join(row[left:]):return None
    return 1,left,ui.screen.rows-4,ui.screen.columns-left


def sidebar_text(ui, title=None):
    rect=sidebar_rect(ui,title)
    assert rect,ui.screen.text
    top,left,height,width=rect
    return '\n'.join(''.join(row[left+3:left+width-1]) for row in ui.screen.cells[top+1:top+height-1])


def read_sidebar(ui, title=None):
    seen=sidebar_text(ui,title)
    for _ in range(40):
        previous=sidebar_text(ui,title)
        ui.send(b'\x1b[6~')
        current=sidebar_text(ui,title)
        if current==previous:break
        seen+='\n'+current
    return ''.join(seen.split())


def help_checks():
    for language,label,main_keys in [('zh_CN','当前页面操作','已配置快捷键'),
                                      ('en','On this page','Configured shortcuts')]:
        configure(language)
        ui=ViewTui()
        try:
            language_hint='F2：切换语言' if language=='zh_CN' else 'F2: language'
            for columns in (160,100,80,40,24,20,100):
                ui.resize(24,columns)
                hint=''.join(ui.screen.cells[-1])
                assert 'F1' in hint and 'F2' in hint,hint
                assert 'F2' not in ''.join(ui.screen.cells[0]),ui.screen.text
                if columns>=40:assert 'F3' in hint and 'F4' in hint,hint
                if columns>=80:assert ('静音' if language=='zh_CN' else 'mute') in hint,hint
                assert sidebar_rect(ui) is None,ui.screen.text
            ui.send(b's'+F1)
            title='帮助' if language=='zh_CN' else 'Help'
            assert sidebar_rect(ui,title),ui.screen.text
            expect(ui,label)
            assert ''.join(main_keys.split()) in read_sidebar(ui,title)
            # Help stays docked while j/Enter operate the original scene menu.
            ui.send(b'j\n')
            assert (INI.parent/'startup-scene').read_text().strip()=='off'
            assert not command('list-scenes').stdout.strip()
            assert sidebar_rect(ui,title),ui.screen.text
            assert language_hint in ''.join(ui.screen.cells[-1]),ui.screen.text
            ui.send(F1+b'r'+F1)
            assert 'markoutput' in read_sidebar(ui,title) if language=='en' else '标记输出' in read_sidebar(ui,title)
            ui.send(b'/?');expect(ui,'?_')
            ui.send(b'\x1br')
            assert sidebar_rect(ui,title),ui.screen.text
            ui.send(F2)
            assert sidebar_rect(ui,'Help' if language=='zh_CN' else '帮助'),ui.screen.text
            ui.send(F1)
            assert sidebar_rect(ui) is None,ui.screen.text
            print('PASS docked contextual help follows menu/main/routing and language; main confirmation and search remain available: '+language,flush=True)
        finally:ui.close()
    configure('en','[binds]\nunbind=f1\nunbind=?\nunbind=m\nunbind=f2\nshow-help=f3\nmute-toggle=z\ntoggle-language=f4\n')
    ui=ViewTui()
    try:
        expect(ui,'F3');expect(ui,'z: mute')
        assert 'F4: language' in ''.join(ui.screen.cells[-1]),ui.screen.text
        ui.send(F1);assert sidebar_rect(ui) is None,ui.screen.text
        ui.send(F3)
        seen=read_sidebar(ui,'Help')
        assert 'F3Help' in seen and 'zMutecontrol' in seen,seen
        assert 'F1Help' not in seen and 'mMutecontrol' not in seen,seen
        assert 'F4Switchlanguage' in seen and 'F2Switchlanguage' not in seen,seen
        ui.send(F3+b'\x1bOS')
        assert 'F4：切换语言' in ''.join(ui.screen.cells[-1]),ui.screen.text
        print('PASS help and footer reflect remapped/unbound help, language and main-view keys',flush=True)
    finally:ui.close()
    configure('en','[binds]\nunbind=f3\nunbind=f4\nshow-notices=f7\nshow-details=f8\n')
    ui=ViewTui()
    try:
        for columns in (160,100,80,40):
            ui.resize(24,columns)
            hint=''.join(ui.screen.cells[-1])
            assert 'F7' in hint and 'F8' in hint and 'F3' not in hint and 'F4' not in hint,hint
        ui.resize(24,100)
        for key,title in [(b'\x1b[18~','Notification history'),(b'\x1b[19~','Details'),(F1,'Help'),(b'\x1b[18~','Notification history')]:
            ui.send(key);assert sidebar_rect(ui,title),ui.screen.text
            hint=''.join(ui.screen.cells[-1]);assert 'F7' in hint and 'F8' in hint,hint
        ui.send(b'\x1b[18~');assert sidebar_rect(ui) is None,ui.screen.text
        print('PASS remapped F7/F8 panels switch with F1 in one shared sidebar and footer lists all available tools',flush=True)
    finally:ui.close()
    configure('zh_CN','[binds]\nunbind=f3\nunbind=f4\n')
    ui=ViewTui()
    try:
        hint=''.join(ui.screen.cells[-1])
        assert 'F3' not in hint and 'F4' not in hint and '未绑定' not in hint,hint
        print('PASS unbound history/details actions disappear from footer',flush=True)
    finally:ui.close()


def layout_checks():
    configure('zh_CN')
    ui = ViewTui()
    long_node = graph.PREFIX + 'ui_long_name'
    try:
        startup_path = INI.parent / 'startup-scene'
        startup_before = startup_path.read_bytes() if startup_path.exists() else None
        ui.send(b's')
        corners = [(r, c) for r, row in enumerate(ui.screen.cells) for c, value in enumerate(row) if value == '┌']
        assert len(corners) == 1, ui.screen.text
        top, left = corners[0]
        assert top > 2 and left > 1, ui.screen.text
        ui.send(('\x1b[<0;%d;%dM\x1b[<0;%d;%dm' % (left + 4, top + 3, left + 4, top + 3)).encode())
        assert (startup_path.read_bytes() if startup_path.exists() else None) == startup_before
        ui.send(b'\n')
        assert (INI.parent / 'startup-scene').read_text().strip() == 'off'
        assert not command('list-scenes').stdout.strip()
        ui.send(b's')
        ui.send(F1)
        for rows, columns in [(8,24),(12,40),(24,80),(30,160),(1,1),(4,12),(7,20),(24,100)]:
            ui.resize(rows, columns)
            if rows >= 7 and columns >= 80:
                assert sidebar_rect(ui,'帮助'),ui.screen.text
            elif rows>=7 and columns>=20:
                assert sidebar_rect(ui) is None,ui.screen.text
            else:
                ui.send(b'sbme')
                assert not command('list-scenes').stdout.strip()
        ui.send(F1+b'\x1b')
        ui.resize(12,40)
        ui.drain(.4)
        assert '播放流' in ''.join(ui.screen.cells[0]), ui.screen.text
        ui.send(b'5')
        assert '声卡' in ''.join(ui.screen.cells[0]), ui.screen.text
        expect(ui, '模式：')
        # The visible output-device tab can move horizontally on a narrow terminal.
        row = ui.screen.cells[0]
        position = next(i for i, value in enumerate(row) if value == '输')
        ui.send(('\x1b[<0;%d;1M\x1b[<0;%d;1m' % (position + 1, position + 1)).encode())
        assert '模式：' not in ui.screen.text, ui.screen.text
        expect(ui, 'F1')
        ui.resize(24,100)
        description = '界面长名称 ' + '中文' * 80 + ' TAIL'
        graph.run('pw-cli', 'create-node', 'adapter',
                  '{ factory.name=support.null-audio-sink node.name=' + long_node +
                  ' node.description="' + description + '" media.class=Audio/Sink'
                  ' object.linger=true audio.position=[FL FR] priority.session=0 }')
        graph.wait_for(lambda: any(n['name'] == long_node for n in graph.query()['nodes']))
        ui.send(b'3g')
        for _ in range(40):
            if '> 界面长名称' in ui.screen.text:
                break
            ui.send(b'j')
        expect(ui, '> 界面长名称')
        ui.send(F1)
        seen = ui.screen.text
        for _ in range(6):
            ui.send(b'\x1b[6~')
            seen += '\n' + ui.screen.text
        assert 'TAIL' in ''.join(seen.split()), seen
        ui.send(F1)
        print('PASS centered-menu mouse geometry, narrow visible tabs, tiny-window input isolation, resize recovery and full CJK names', flush=True)
    finally:
        ui.close()
        graph.remove_sink(long_node)


def popup_rect(ui, title):
    expect(ui, title)
    rows = ui.screen.cells
    # A sidebar can repeat the current menu title as body text. Only accept
    # a title between corners on the same row, then find that frame's bottom.
    for top,row in enumerate(rows):
        for label,value in enumerate(row):
            if value!=title[0] or not ''.join(row[label:]).startswith(title):continue
            lefts=[i for i in range(label) if row[i]=='┌']
            rights=[i for i in range(label+1,len(row)) if row[i]=='┐']
            if not lefts or not rights:continue
            left,right=max(lefts),min(rights)
            for bottom in range(top+1,len(rows)):
                if rows[bottom][left]=='└' and rows[bottom][right]=='┘':
                    return top,left,bottom-top+1,right-left+1
    raise AssertionError((title,ui.screen.text))


def anchor_checks():
    configure('zh_CN')
    names = [graph.PREFIX + 'anchor_' + str(i) for i in range(4)]
    extra = graph.PREFIX + 'anchor_extra'
    effect = 'test_anchor_fx'
    ui = None
    assert not any(n['name'] in names + [extra] or n['group'] == effect for n in graph.query()['nodes'])

    def create(name, label):
        graph.run('pw-cli', 'create-node', 'adapter',
                  '{ factory.name=support.null-audio-sink node.name=' + name +
                  ' node.description="' + label + '" media.class=Audio/Sink'
                  ' object.linger=true audio.position=[FL FR] priority.session=0 }')
        graph.wait_for(lambda: any(n['name'] == name for n in graph.query()['nodes']))

    def focus(label, tab=b'3'):
        ui.send(tab + b'g')
        for _ in range(64):
            if '> ' + label in ui.screen.text:
                return
            ui.send(b'j')
        raise AssertionError(ui.screen.text)

    def attached(title, label):
        row = next(i for i, line in enumerate(ui.screen.text.splitlines()) if '> ' + label in line)
        return attached_row(title, row)

    def attached_row(title, row):
        rect = popup_rect(ui, title)
        top, left, height, width = rect
        assert top == row + 1 or top + height == row, (rect, row, ui.screen.text)
        assert left <= 2 and top >= 1 and top + height <= ui.screen.rows - 3, ui.screen.text
        return rect

    def centered(title):
        rect = popup_rect(ui, title)
        assert rect[0] == 1 + (ui.screen.rows - 4 - rect[2]) // 2, ui.screen.text
        return rect

    def matrix_focus(name):
        ports = sorted_ports('output')
        index = next(i for i, port in enumerate(ports) if port['node_name'] == name)
        ui.send(b'g' + b'j' * index)
        port = ports[index]['id']
        return next(i for i, line in enumerate(ui.screen.text.splitlines())
                    if i >= 3 and line.startswith('> '))

    try:
        for i, name in enumerate(names):
            create(name, 'Anchor device ' + str(i))
        ui = ViewTui()
        ui.resize(48, 120)
        focus('Anchor device 3')
        ui.send(b'M')
        top, left, _, _ = attached('独立监听', 'Anchor device 3')
        # An anchored mouse click opens the picker without creating a monitor.
        ui.send(('\x1b[<0;%d;%dM\x1b[<0;%d;%dm' % (left + 4, top + 2, left + 4, top + 2)).encode())
        assert popup_rect(ui, '独立监听') == (top, left, *popup_rect(ui, '独立监听')[2:])
        ui.send(b'\n')
        rect = attached('监听输出', 'Anchor device 3')
        assert not json.loads(command('--json', 'list-monitors').stdout)['monitors']
        ui.send(F1)
        help_rect = popup_rect(ui, '帮助')
        assert help_rect[0]==1 and help_rect[1]>ui.screen.columns//2,ui.screen.text
        ui.send(F1)
        assert popup_rect(ui,'监听输出')==rect,ui.screen.text
        ui.send(b'\x1b')
        ui.send(b'i')
        wait_screen(ui, '专业诊断')
        attached('专业诊断', 'Anchor device 3')
        create(extra, 'Anchor extra')
        ui.drain(.6)
        attached('专业诊断', 'Anchor device 3')  # Dynamic row replacement retains the origin.
        graph.remove_sink(extra)
        ui.drain(.4)
        for rows, columns in ((24,100),(12,40),(8,24),(1,1),(48,120)):
            ui.resize(rows, columns)
        attached('专业诊断', 'Anchor device 3')
        graph.remove_sink(names[3])
        ui.drain(.6)
        rect = popup_rect(ui, '专业诊断')
        assert rect[0] == 1 + (ui.screen.rows - 4 - rect[2]) // 2, ui.screen.text
        ui.send(b'\x1b')
        ui.resize(24,100)
        focus('Anchor device 0')
        ui.send(b'M\n')
        attached('监听输出', 'Anchor device 0')
        ui.send(b'G')
        assert any('> ' in line and '[ ]' in line for line in ui.screen.text.splitlines()), ui.screen.text
        ui.send(b'\x1b')
        ui.send(b's')
        rect = popup_rect(ui, '场景')
        assert rect[0] == 1 + (ui.screen.rows - 4 - rect[2]) // 2, ui.screen.text
        ui.send(b'\x1b')
        ui.send(b'o')
        centered('自动化 / MIDI / OSC')
        ui.send(b'gj\n')
        attached('渐变编辑', 'Anchor device 0')
        ui.send(b'gjjl')
        expect(ui, '105.000')
        ui.send(b'\x1bR')
        centered('音频历史与多轨录音')
        ui.send(b'G\n')
        attached('选择来源（1/8）', 'Anchor device 0')
        ui.send(b'G')
        assert any('> [ ]' in line for line in ui.screen.text.splitlines()), ui.screen.text
        ui.send(b'\x1b')
        command('create-effect', effect, 'empty')
        command('add-effect-stage', effect, 'gain')
        for role, tab in [('input', b'3'), ('output', b'4')]:
            node = 'pipemixer.effect.' + effect + '.' + role
            command('set-mute', node, 'off')
            label = next(n['description'] for n in graph.query()['nodes'] if n['name'] == node)
            focus(label, tab)
            ui.send(b'e')
            attached('效果链 ' + effect, label)
            ui.send(b'\x1b')
            ui.send(b'o')
            centered('自动化 / MIDI / OSC')
            ui.send(b'gjj\n')
            attached('选择渐变参数', label)
            ui.send(b'\n')
            attached('渐变编辑', label)
            ui.send(b'\x1b')
        print('PASS main-view device/monitor/diagnostics/effect/fade/source anchors and centered global panels', flush=True)
        ui.send(b'r')
        row = matrix_focus(names[0])
        ui.send(b'M')
        attached_row('独立监听', row)
        ui.send(b'\n')
        attached_row('监听输出', row)
        ui.send(b'\x1bR')
        centered('音频历史与多轨录音')
        ui.send(b'G\n')
        attached_row('选择来源（1/8）', row)
        ui.send(b'\x1bo')
        centered('自动化 / MIDI / OSC')
        ui.send(b'gj\n')
        attached_row('渐变编辑', row)
        ui.send(b'\x1bi')
        attached_row('专业诊断', row)
        ui.resize(12,40)
        # The selected output port scrolls into view after shrinking.
        port = next(p['id'] for p in sorted_ports('output') if p['node_name'] == names[0])
        row = next(i for i, line in enumerate(ui.screen.text.splitlines())
                   if i >= 3 and line.startswith('> '))
        attached_row('专业诊断', row)
        ui.resize(8,24)
        centered('专业诊断')  # Matrix rows are hidden at this size.
        ui.resize(48,120)
        row = next(i for i, line in enumerate(ui.screen.text.splitlines())
                   if i >= 3 and line.startswith('> '))
        attached_row('专业诊断', row)
        ui.send(b'\x1b')
        row = matrix_focus(names[2])
        ui.send(b'i')
        attached_row('专业诊断', row)
        graph.remove_sink(names[2])
        create(names[2], 'Anchor device 2')
        ui.drain(.6)
        centered('专业诊断')  # Recreated names/IDs cannot steal the old anchor.
        ui.send(b'\x1b')
        # A folded node group still identifies one source; a type group with
        # several nodes has no unique node and retains centered placement.
        ui.send(b'v/anchor_0\ngz')
        expect(ui, '+ (2) M/Anchor device 0')
        ui.send(b'M')
        attached_row('独立监听', 4)
        ui.send(b'\x1bi')
        attached_row('专业诊断', 4)
        ui.send(b'\x1bo')
        centered('自动化 / MIDI / OSC')
        ui.send(b'gj\n')
        attached_row('渐变编辑', 4)
        ui.send(b'\x1b/\x15anchor_\nvgi')
        centered('专业诊断')
        ui.send(b'\x1b')
        print('PASS matrix port/group anchors, responsive scrolling, missing/recreated sources and ambiguous-group fallback', flush=True)
    finally:
        if ui:
            if ui.process.poll() is None:
                ui.send(b'\x1b')
                ui.close()
            else:
                os.close(ui.master)
                ui.log.close()
        for name in [extra] + names:
            graph.remove_sink(name)
        command('delete-effect', effect, check=False)
        graph.wait_for(lambda: not any(n['group'] == effect for n in graph.query()['nodes']))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--stage', choices=['help', 'status', 'layout', 'anchor', 'all'], default='all')
    args = parser.parse_args()
    assert not BASE.exists(), 'Refusing to replace an existing fixture'
    before = graph.query()
    old_environment = dict(graph.ENV)
    original_locale = locale.setlocale(locale.LC_CTYPE)
    utf8 = None
    for candidate in ('C.UTF-8', 'en_US.UTF-8', 'zh_CN.utf8'):
        try:
            locale.setlocale(locale.LC_CTYPE, candidate)
            utf8 = candidate
            break
        except locale.Error:
            pass
    locale.setlocale(locale.LC_CTYPE, original_locale)
    assert utf8, 'A UTF-8 locale is required'
    graph.ENV.update(XDG_CONFIG_HOME=str(BASE / 'config'), XDG_STATE_HOME=str(BASE / 'state'),
                     LC_ALL=utf8)
    graph.ENV.pop('PIPEMIXER_LANGUAGE', None)
    try:
        if args.stage in ('help', 'all'):
            help_checks()
        if args.stage in ('status', 'all'):
            status_checks()
        if args.stage in ('layout', 'all'):
            layout_checks()
        if args.stage in ('anchor', 'all'):
            anchor_checks()
        after = graph.query()
        for field in ('nodes', 'ports', 'links'):
            existing = {item['id']: item for item in after[field]}
            for item in before[field]:
                assert existing.get(item['id']) == item, (field, item, existing.get(item['id']))
        print('PASS original graph nodes, ports and links preserved', flush=True)
    finally:
        graph.ENV.clear()
        graph.ENV.update(old_environment)
        shutil.rmtree(BASE)


if __name__ == '__main__':
    main()
