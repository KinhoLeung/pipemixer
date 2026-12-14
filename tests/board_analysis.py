"""Reference tones through an owned PipeWire sink; LUFS/true-peak TUI and CPU/RSS."""
import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import time
import board_graph as graph
from board_terminal import ViewTui
from board_routing import sorted_ports

ROOT=Path('/tmp/board/analysis-test');SINK=graph.PREFIX+'analysis-output';TONE=graph.PREFIX+'analysis-tone'
ENV=dict(graph.ENV,XDG_CONFIG_HOME=str(ROOT/'config'),XDG_STATE_HOME=str(ROOT/'state'),LC_ALL='zh_CN.utf8',PIPEMIXER_LANGUAGE='en')
PROBE='/tmp/board/audio-probe'

def command(*args,check=True):
    p=subprocess.run([graph.BINARY,*map(str,args)],env=ENV,capture_output=True,text=True,timeout=75)
    if check and p.returncode:raise AssertionError((args,p.returncode,p.stderr))
    return p
def tone(frequency=1000,amplitude=10**(-23/20),phase=0):
    p=subprocess.Popen([PROBE,'play',TONE,SINK,str(frequency),str(amplitude),str(phase)],env=ENV,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    graph.wait_for(lambda:any(n['name']==TONE for n in graph.query()['nodes']));time.sleep(.3);return p
def analyze(ms=3200,spectrum=False):return json.loads(command('--json','analyze',SINK,str(ms),*(['--spectrum'] if spectrum else [])).stdout)
def stop(p):
    if p:p.terminate();p.wait(timeout=4)
def meters():
    p=None
    try:
        p=tone();result=analyze();s=result['analysis']
        assert s['supported'] and s['rate']==48000 and s['channels']==2 and s['frames']>=144000,s
        for key in ('momentary_lufs','short_term_lufs','integrated_lufs'):assert abs(s[key]+23)<.12,s
        assert all(abs(tp+23)<.2 for tp in s['true_peak_dbtp']),s
        spectrum=analyze(500,True)['analysis']['spectrum'];assert spectrum['ready']
        strongest=max(spectrum['bands'],key=lambda b:b['dbfs_rms']);assert strongest['hz']==1000 and abs(strongest['dbfs_rms']+26.01)<.15,strongest
        ordinary=json.loads(command('--json','meter',SINK,'500').stdout)
        assert 'analysis' not in ordinary and all(abs(c['peak']-10**(-23/20))<.001 for c in ordinary['channels'])
        stop(p);p=tone(12000,.5,45);result=analyze(700);s=result['analysis']
        assert all(c['peak']<.36 for c in result['channels']),result
        assert all(-6.4<=tp<=-5.8 for tp in s['true_peak_dbtp']),s
        assert s['short_term_lufs'] is None
        stop(p);p=tone(12000,1.41,45);result=analyze(700)
        assert all(c['peak']<1 and c['clipped_samples']==0 for c in result['channels']),result
        assert all(2.6<=tp<=3.2 for tp in result['analysis']['true_peak_dbtp']),result
        assert command('analyze',SINK,'0',check=False).returncode==2
        assert command('--timeout','300','analyze','no.such.analysis.source','100',check=False).returncode==3
        print('PASS real stereo -23 LUFS M/S/I, 4x intersample true peak, +3 dBTP without sample clipping, warmup and ordinary-meter isolation',flush=True)
    finally:stop(p)

def ui_checks():
    p=tone();ui=None
    try:
        ui=ViewTui();ui.send(b'r')
        index=next(i for i,n in enumerate(sorted_ports('output')) if n['node_name']==SINK)
        ui.send(b'g'+b'j'*index+b'i');ui.drain(3.5)
        assert 'LUFS M' in ui.screen.text and 'true peak' in ui.screen.text,ui.screen.text
        assert 'Collecting complete' not in ui.screen.text,ui.screen.text
        ui.send(b'f');ui.send(b'j'*11);ui.drain(.4);assert '2048-point Hann' in ui.screen.text,ui.screen.text
        ui.send(b'g')
        ui.send(b'f');ui.send(b' ');ui.drain(.3)
        text=ui.screen.text;assert 'Integrated measurement: paused' in text,text
        duration=re.search(r'Integrated measurement: paused \| ([\d.]+) s',text).group(1)
        ui.drain(.5);assert 'paused | '+duration+' s' in ui.screen.text,ui.screen.text
        ui.send(b'\x1bOQ');assert '综合计量：已暂停' in ui.screen.text,ui.screen.text
        assert '正在收集完整' not in ui.screen.text,ui.screen.text
        ui.send(b'\x1bOP');ui.send(b'\x1bOP');ui.send(b'\x1bOS');ui.send(b'\x1bOS')
        ui.resize(1,1);ui.resize(8,30);ui.resize(40,150)
        assert 'LUFS' in ui.screen.text and '真峰值' in ui.screen.text,ui.screen.text
        ui.send(b' ');ui.drain(.4);assert '综合计量：运行' in ui.screen.text,ui.screen.text
        ui.send(b'g\n');ui.drain(.2);assert '正在收集完整' in ui.screen.text,ui.screen.text
        ui.send(b'\x1b');ui.close();ui=None
        print('PASS 10 Hz diagnostic display, integrated pause/continue/reset, Chinese without resetting measurement, sidebars and 1x1 recovery',flush=True)
    finally:
        try:
            if ui:ui.close()
        finally:stop(p)

def resources(spectrum=False):
    p=tone();process=None;samples=[]
    try:
        process=subprocess.Popen([graph.BINARY,'--json','analyze',SINK,'60000']+(['--spectrum'] if spectrum else []),env=ENV,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        graph.wait_for(lambda:Path('/proc/%d/status'%process.pid).exists())
        previous_ticks=None;previous_time=None
        for i in range(12):
            time.sleep(5);assert process.poll() is None
            stat=Path('/proc/%d/stat'%process.pid).read_text().rsplit(')',1)[1].split();ticks=int(stat[11])+int(stat[12]);now=time.monotonic()
            status=Path('/proc/%d/status'%process.pid).read_text();rss=int(re.search(r'VmRSS:\s+(\d+)',status).group(1))
            cpu=0 if previous_ticks is None else 100*(ticks-previous_ticks)/os.sysconf('SC_CLK_TCK')/(now-previous_time)
            samples.append(dict(rss_kb=rss,cpu_percent_one_core=cpu));previous_ticks=ticks;previous_time=now
            if i%3==2:print('Analysis %d/60 s: RSS %d KiB, CPU %.2f%%'%((i+1)*5,rss,cpu),flush=True)
        out,error=process.communicate(timeout=8);assert process.returncode==0,error
        result=json.loads(out)['analysis'];assert abs(result['integrated_lufs']+23)<.12,result
        assert max(s['rss_kb'] for s in samples)-min(s['rss_kb'] for s in samples)<1024,samples
        evidence=os.environ.get('PIPEMIXER_ANALYSIS_RECORDS')
        if evidence:
            path=Path(evidence);path.mkdir(parents=True,exist_ok=True);(path/('spectrum-resources.json' if spectrum else 'analysis-resources.json')).write_text(json.dumps(dict(samples=samples,result=result),indent=2))
        print('PASS 60 s LUFS/4x true-peak: RSS %d..%d KiB, CPU %.2f..%.2f%% of one core'%(min(s['rss_kb'] for s in samples),max(s['rss_kb'] for s in samples),min(s['cpu_percent_one_core'] for s in samples[1:]),max(s['cpu_percent_one_core'] for s in samples)),flush=True)
    finally:
        if process and process.poll() is None:process.terminate();process.wait(timeout=4)
        stop(p)

def main():
    parser=argparse.ArgumentParser();parser.add_argument('--stage',choices=['meters','ui','resources','spectrum-resources'],default='meters');args=parser.parse_args()
    graph.ENV=ENV;before=graph.query();shutil.rmtree(ROOT,ignore_errors=True);ROOT.mkdir()
    graph.create_sink(SINK)
    try:
        graph.wait_for(lambda:len([p for p in graph.query('ports') if p['node_name']==SINK and p['direction']=='input'])==2)
        command('set-volume',SINK,'100');command('set-mute',SINK,'off')
        {'meters':meters,'ui':ui_checks,'resources':resources,'spectrum-resources':lambda:resources(True)}[args.stage]()
    finally:graph.remove_sink(SINK);shutil.rmtree(ROOT,ignore_errors=True)
    after=graph.query()
    for kind in ('nodes','ports','links'):assert {o['id'] for o in before[kind]}=={o['id'] for o in after[kind]},kind
    print('PASS original graph preserved',flush=True)
if __name__=='__main__':main()
