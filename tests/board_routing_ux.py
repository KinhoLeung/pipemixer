"""Exercise routing labels, rendered focus attributes and deliberate mouse actions."""
import shutil

import board_graph as graph
from board_routing import selected_cell
from board_terminal import ViewTui
import board_usability as ux
from board_interaction import click


def main():
    assert not ux.BASE.exists()
    before = graph.query()
    old = dict(graph.ENV)
    graph.ENV.update(XDG_CONFIG_HOME=str(ux.BASE/'config'), XDG_STATE_HOME=str(ux.BASE/'state'), LC_ALL='zh_CN.utf8')
    graph.ENV.pop('PIPEMIXER_LANGUAGE',None)
    ux.configure('en')
    names = [graph.PREFIX+'ux_patch_'+n for n in ['a_source','b_target','c_target']]
    ui = None
    try:
        for name,label in zip(names,['ADC source','DAC B target','DAC C target']):
            graph.run('pw-cli','create-node','adapter','{ factory.name=support.null-audio-sink node.name='+name+' node.description="'+label+'" media.class=Audio/Sink object.linger=true audio.position=[FL FR] priority.session=0 }')
            graph.wait_for(lambda:any(n['name']==name for n in graph.query()['nodes']))
        ports=graph.query('ports')
        output=next(p['id'] for p in ports if p['node_name']==names[0] and p['direction']=='output' and p['channel']=='FL')
        target=next(p['id'] for p in ports if p['node_name']==names[1] and p['direction']=='input' and p['channel']=='FL')
        linked=lambda:any(l['output']['port_id']==output and l['input']['port_id']==target for l in graph.query('links'))
        ui=ViewTui();ui.send(b'r/ux_patch\ngll')
        ux.expect(ui,'M/ADC source:FL')
        heads=''.join(ui.screen.cells[2][40:])
        assert ':FL' in heads and ':FR' in heads and '#' not in heads,heads
        assert 'DAC B target:FL' in heads,heads
        assert 'Source 1/6' in ui.screen.text and 'Target 3/6' in ui.screen.text,ui.screen.text
        pair=''.join(ui.screen.cells[17])
        assert 'ADC source:FL' in pair and 'DAC B target:FL' in pair and '→' in pair and '[Disconnected]' in pair,pair
        center,row=selected_cell(ui)
        assert row==4 and ui.screen.cells[row][center]=='.',ui.screen.text
        assert ui.screen.cells[3][39]=='┼' and all(ch=='─' for x,ch in enumerate(ui.screen.cells[3]) if x!=39),ui.screen.text
        assert ui.screen.attrs[row][center]&3==3, ui.screen.attrs[row]
        assert all(ui.screen.attrs[row][x]&2 for x in [0,5,40,center,90]),ui.screen.text
        assert all(ui.screen.attrs[y][center]&2 for y in range(2,10)),ui.screen.text
        assert all(not ui.screen.attrs[y][center]&2 and ui.screen.cells[y][39]==' ' for y in range(10,16)),ui.screen.text
        assert not ui.screen.attrs[row+1][40]&2
        assert '#%d Links:0'%output in ui.screen.text and '#%d Links:0'%target in ui.screen.text,ui.screen.text
        # Trailing grid padding and the blank row above details are not cells.
        selected=ui.screen.cells[19][:]
        ui.send(click(99,row));assert selected==ui.screen.cells[19] and not linked(),ui.screen.text
        ui.send(click(center,16));assert selected_cell(ui)==(center,row) and not linked(),ui.screen.text
        ui.send(click(center,3)*2);assert selected_cell(ui)==(center,row) and not linked(),ui.screen.text
        # One click selects a cell. Enter commits the connection.
        ui.send(click(center,row));assert not linked()
        ui.send(b'\n');graph.wait_for(linked)
        ui.drain(.3);assert '[Connected]' in ''.join(ui.screen.cells[17]),ui.screen.text
        assert ui.screen.cells[row][center]=='+' and '#%d Links:1'%output in ui.screen.text and '#%d Links:1'%target in ui.screen.text,ui.screen.text
        ui.send(click(center,row)*2);graph.wait_for(lambda:not linked())
        ui.send(b'\x1bOS')
        ux.expect(ui,'Details | PgUp/PgDn')
        full=ux.read_sidebar(ui,'Details')
        assert names[0] in full and names[1] in full,full
        ui.send(b'\x1bOS')
        # Keep the selected channel, status and counts through sidebar resizing.
        for key,title in [(ux.F1,'Help'),(ux.F3,'Notification history'),(b'\x1bOS','Details')]:
            ui.send(key)
            for columns in (160,100,80,79,40,30,100):
                ui.resize(24,columns)
                assert bool(ux.sidebar_rect(ui,title))==(columns>=80),ui.screen.text
                body=ux.sidebar_rect(ui,title)[1]-1 if columns>=80 else columns
                assert ui.screen.cells[3][:body].count('┼')==1 and all(ch in '─┼' for ch in ui.screen.cells[3][:body]),ui.screen.text
                assert ':FL' in ''.join(ui.screen.cells[2]),ui.screen.text
                assert '[Disconnected]' in ''.join(ui.screen.cells[17]),ui.screen.text
                assert 'Links:0' in ''.join(ui.screen.cells[18]) and 'Links:0' in ''.join(ui.screen.cells[19]),ui.screen.text
                selected_cell(ui)
            ui.send(key)
        print('PASS readable target headers, monitor labels, cursor/count information, bracket focus, state badges, adaptive-width mouse hitboxes, sidebar resizing and single/double click connections',flush=True)
        # A fold header also requires confirmation; a single click preserves links.
        ui.send(b'vg')
        original=graph.query('links')
        ui.send(click(3,4));assert 'folded' not in ui.screen.text
        ui.send(b' ');ux.expect(ui,'folded');assert graph.query('links')==original
        for rows,columns in [(8,30),(30,160),(24,100)]:ui.resize(rows,columns)
        ui.send(ux.F2)
        ux.expect(ui,'接线台');ux.expect(ui,'折叠')
        ui.send(ux.F1);ux.expect(ui,'当前页面操作');ui.send(ux.F1)
        print('PASS grouped selection, deliberate folding, Chinese translation and resize recovery',flush=True)
        # Identical Chinese labels remain distinguishable in real terminal cells.
        duplicates=[graph.PREFIX+'ux_patch_dup_'+n for n in ('d','e')]
        for name in duplicates:
            names.append(name)
            graph.run('pw-cli','create-node','adapter','{ factory.name=support.null-audio-sink node.name='+name+' node.description="重复的中文播放设备名称" media.class=Audio/Sink object.linger=true audio.position=[FL FR] priority.session=0 }')
            graph.wait_for(lambda:any(n['name']==name for n in graph.query()['nodes']))
        ports=graph.query('ports')
        duplicate_targets=[p['id'] for p in sorted(ports,key=lambda p:(p['node_name'],p['name']))
                           if p['node_name'] in duplicates and p['direction']=='input' and p['channel']=='FL']
        ui.send(b'vv/\x15ux_patch_dup\ng')
        for columns in (160,100,80,40,30,100):
            ui.resize(24,columns)
            for target in duplicate_targets:
                ui.send(b'g' if target==duplicate_targets[0] else b'll')
                heads=''.join(ui.screen.cells[2])
                assert '#%d:FL'%target in heads,ui.screen.text
                assert '[已断开]' in ''.join(ui.screen.cells[17]),ui.screen.text
                center,row=selected_cell(ui)
                assert ui.screen.cells[row][center]=='.',ui.screen.text
                assert '连接:0' in ''.join(ui.screen.cells[19]),ui.screen.text
        node_id=next(n['id'] for n in graph.query()['nodes'] if n['name']==duplicates[0])
        ui.send(b'vg')
        assert '#%d M/重复'%node_id in ''.join(ui.screen.cells[4]),ui.screen.text
        assert '来源 1/6' in ui.screen.text and '目标 1/6' in ui.screen.text,ui.screen.text
        print('PASS duplicate Chinese port/node labels retain distinct IDs, monitor markers and channel suffixes across 30–160 columns',flush=True)
        for rows,columns in [(1,1),(8,30),(30,160),(24,100),(1,1),(24,100)]:
            ui.resize(rows,columns)
            if rows>=9:
                assert '接线台' in ui.screen.text and '#%d M/重复'%node_id in ui.screen.text,ui.screen.text
                assert '来源 1/6' in ui.screen.text and '目标 1/6' in ui.screen.text,ui.screen.text
        print('PASS matrix window recreates after 1x1 resize with grouping/filter/cursor preserved',flush=True)
    finally:
        if ui:ui.close()
        for name in reversed(names):graph.remove_sink(name)
        after=graph.query()
        for field in ('nodes','ports','links'):
            current={item['id']:item for item in after[field]}
            assert all(current.get(item['id'])==item for item in before[field]),field
        graph.ENV.clear();graph.ENV.update(old)
        shutil.rmtree(ux.BASE)
    print('PASS original graph nodes, ports and links preserved',flush=True)


if __name__=='__main__':main()
