"""Recording library and synchronized PCM playback. Uses owned virtual sinks only."""
import array
import argparse
import json
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import time
import board_graph as graph
from board_terminal import ViewTui

ROOT = Path('/tmp/board/playback-test')
ENV = dict(graph.ENV, XDG_CONFIG_HOME=str(ROOT/'config'), XDG_STATE_HOME=str(ROOT/'state'), PIPEMIXER_LANGUAGE='en', LC_ALL='zh_CN.utf8')
LIBRARY = ROOT/'state/pipemixer/recordings'

def command(*args, check=True, env=None):
    p = subprocess.run([graph.BINARY, *map(str, args)], env=env or ENV, text=True, capture_output=True, timeout=35)
    if check and p.returncode: raise AssertionError((args, p.returncode, p.stderr))
    return p

def wav(path, samples):
    frames = len(samples)//2
    path.write_bytes(struct.pack('<4sI4s4sIHHIIHH4sII4sI', b'RIFF', frames*8+48, b'WAVE', b'fmt ', 16,
        3, 2, 48000, 384000, 8, 32, b'fact', 4, frames, b'data', frames*8)+samples.tobytes())

def fixture(directory, seconds=8, tracks=2, segment=2):
    directory.mkdir(parents=True)
    frames = seconds*48000; segment_frames = segment*48000; parts = (frames+segment_frames-1)//segment_frames
    meta = dict(version=1, mode='recording', rate=48000, channels_per_track=2, sample_format='float32-le',
        origin_monotonic_ns=1, start_frame=12345, end_frame=12345+frames, frames_per_track=frames, complete=True,
        segment_frames=segment_frames, parts=parts, last_part_frames=frames-(parts-1)*segment_frames,
        bytes_written=frames*8*tracks, error='', tracks=[dict(index=i+1, source='fixture.track%d'%i,
            file_pattern='track%02d-part%%04u.wav'%(i+1), gap_frames=0) for i in range(tracks)])
    for track in range(tracks):
        for part in range(1, parts+1):
            start = (part-1)*segment_frames; end = min(frames, start+segment_frames)
            samples = array.array('f')
            for frame in range(start, end):
                # Channel separation lets PCM assertions distinguish both tracks and their timing.
                sample = .125*math.sin(2*math.pi*(440+440*track)*frame/48000)
                samples.extend((sample if track%2 == 0 else 0, sample if track%2 else 0))
            wav(directory/('track%02d-part%04d.wav'%(track+1,part)), samples)
    (directory/'session.json').write_text(json.dumps(meta))
    return meta

def pick(ui, index): ui.send(b'g'+b'j'*index+b'\n')

def library():
    fixture(LIBRARY/'take-中文-001', seconds=3)
    incomplete = LIBRARY/'take-002'; incomplete.mkdir()
    meta = json.loads((LIBRARY/'take-中文-001/session.json').read_text()); meta['complete'] = False
    (incomplete/'session.json').write_text(json.dumps(meta))
    broken = LIBRARY/'take-003'; broken.mkdir(); (broken/'session.json').write_text('{}')
    # Offline commands must work even without PipeWire.
    offline = dict(ENV, XDG_RUNTIME_DIR=str(ROOT/'no-server'))
    entries = json.loads(command('--json','list-recordings',env=offline).stdout)
    assert len(entries) == 3 and entries[0]['directory'].endswith('take-中文-001'), entries
    assert entries[0]['duration_seconds'] == 3 and len(entries[0]['tracks']) == 2
    assert next(e for e in entries if e['directory'].endswith('002'))['complete'] is False
    assert any(e.get('error') for e in entries)
    info = json.loads(command('--json','recording-info',LIBRARY/'take-中文-001',env=offline).stdout)
    assert info['parts'] == 2 and info['frames_per_track'] == 144000
    assert command('recording-info',broken,env=offline,check=False).returncode == 1
    # Retain the user's original graph; this stage creates no audio objects.
    saved = graph.ENV; graph.ENV = ENV
    ui = None
    try:
        ui = ViewTui(); ui.send(b'R'); pick(ui, 1); ui.drain(.4)
        assert 'Recorded sessions (3)' in ui.screen.text, ui.screen.text
        pick(ui, 4)
        assert 'Duration 3.000 s' in ui.screen.text and 'fixture.track0' in ui.screen.text, ui.screen.text
        ui.resize(8,30); ui.resize(24,100)
        assert 'Recording:' in ui.screen.text, ui.screen.text
        ui.send(b'\x1bOQ')
        assert '录音：' in ui.screen.text, ui.screen.text
        ui.send(b'\x1b'); ui.close(); ui = None
    finally:
        if ui: ui.close()
        graph.ENV = saved
    print('PASS offline session browsing, durations/tracks, unfinished/corrupt metadata, Chinese and resizing', flush=True)

SINK = graph.PREFIX+'playback-output'

def status(): return json.loads(command('--json','playback-status').stdout)

def capture_pcm():
    path = ROOT/'capture.raw'
    p = subprocess.run(['/tmp/board/audio-probe','capture-sink',SINK,str(path)], env=ENV, capture_output=True, timeout=12)
    assert p.returncode == 0, p.stderr
    pcm = array.array('f'); pcm.frombytes(path.read_bytes())
    assert len(pcm) == 192000 and all(math.isfinite(x) for x in pcm)
    return pcm[24000:]

def check_channels(pcm, left=True, right=True):
    for channel, audible, frequency in [(0,left,440),(1,right,880)]:
        samples = pcm[channel::2]
        rms = math.sqrt(sum(x*x for x in samples)/len(samples))
        if audible:
            assert abs(rms-.125/math.sqrt(2)) < .002, (channel,rms)
            crossings = sum(a <= 0 < b for a,b in zip(samples,samples[1:]))
            measured = crossings*48000/len(samples)
            assert abs(measured-frequency) < 2, (frequency,measured)
            assert max(abs(b-a) for a,b in zip(samples,samples[1:])) < .02, 'discontinuity across WAV parts'
        else: assert max(abs(x) for x in samples) < 1e-7, (channel,rms)

def playback():
    take = LIBRARY/'playback'; fixture(take,seconds=12)
    graph.create_sink(SINK)
    try:
        graph.wait_for(lambda:len([p for p in graph.query('ports') if p['node_name']==SINK and p['direction']=='input'])==2)
        command('set-volume',SINK,'100'); command('set-mute',SINK,'off')
        command('play-recording',take,SINK)
        s = status(); assert s['state']=='playing' and s['tracks']==2 and s['output']==SINK,s
        assert command('play-recording',take,SINK,check=False).returncode==3
        time.sleep(.8); check_channels(capture_pcm())
        s = status(); assert s['underruns']==0 and s['invalid_samples']==0 and s['clipped_samples']==0,s
        command('stop-playback')
        graph.wait_for(lambda:command('playback-status',check=False).returncode==3)
        assert command('play-recording',take,'no.such.playback.output',check=False).returncode==1
        assert command('playback-status',check=False).returncode==3
        # Validate broken WAVs without touching hardware or moving defaults.
        header = take/'track01-part0001.wav'; original = header.read_bytes(); header.write_bytes(original[:80])
        assert command('--timeout','1000','play-recording',take,SINK,check=False).returncode==1
        header.write_bytes(original)
        # Non-finite/corrupt PCM must not reach the sink; summed tracks are bounded.
        hot=LIBRARY/'hot';fixture(hot,seconds=2)
        for track in (1,2):
            samples=array.array('f',[.8,.8])*(2*48000)
            if track==1:samples[256:259]=array.array('f',[float('nan'),float('inf'),-float('inf')])
            wav(hot/('track%02d-part0001.wav'%track),samples)
        command('play-recording',hot,SINK);command('loop-playback','0','2');time.sleep(.3)
        pcm=capture_pcm();assert max(pcm)==1 and min(pcm)>=.79 and sum(pcm)/len(pcm)>.999, (min(pcm),max(pcm))
        s=status();assert s['invalid_samples']>0 and s['clipped_samples']>0,s
        command('stop-playback')
        command('play-recording',take,SINK)
        graph.remove_sink(SINK)
        graph.wait_for(lambda:status()['state']=='error')
        assert 'disconnected' in status()['error']
        command('stop-playback')
        print('PASS synchronized stereo PCM, WAV-part continuity, singleton start, bad WAV/output rejection, finite/clamped output and output-loss stop',flush=True)
    finally:
        command('stop-playback',check=False); graph.remove_sink(SINK)

def transport():
    take = LIBRARY/'transport'; fixture(take,seconds=12)
    graph.create_sink(SINK)
    try:
        graph.wait_for(lambda:len([p for p in graph.query('ports') if p['node_name']==SINK and p['direction']=='input'])==2)
        command('set-volume',SINK,'100');command('set-mute',SINK,'off')
        command('play-recording',take,SINK)
        command('pause-playback','on'); p = status()['position_seconds'];time.sleep(.3)
        assert status()['position_seconds']==p,(p,status())
        command('mute-playback','2','on');command('pause-playback','off');check_channels(capture_pcm(),True,False)
        command('mute-playback','1','on');check_channels(capture_pcm(),False,False)
        command('mute-playback','2','off');check_channels(capture_pcm(),False,True)
        command('mute-playback','1','off')
        command('pause-playback','on');command('seek-playback','7.125')
        assert status()['position_seconds']==7.125,status()
        command('loop-playback','1.125','1.375');s=status()
        assert s['position_seconds']==1.125 and s['loop'],s
        assert command('seek-playback','2',check=False).returncode==1
        assert command('loop-playback','1','1.0000001',check=False).returncode==1
        assert command('seek-playback','nan',check=False).returncode==2
        assert command('seek-playback','-1',check=False).returncode==2
        assert command('mute-playback','3','on',check=False).returncode==1
        command('pause-playback','off');time.sleep(.3);check_channels(capture_pcm())
        assert 1.125<=status()['position_seconds']<=1.375,status()
        # Even a single-frame loop must fill an audio quantum, without starving
        # a ring whose capacity is measured in blocks rather than loop cycles.
        command('pause-playback','on');command('loop-playback','1.1255',str(1.1255+1/48000));command('pause-playback','off');time.sleep(.3)
        initial=status();pcm=capture_pcm()
        for channel,hz in ((0,440),(1,880)):
            sample=.125*math.sin(2*math.pi*hz*54024/48000)
            assert max(abs(x-sample) for x in pcm[channel::2])<1e-6,('single-frame loop',channel,min(pcm[channel::2]),max(pcm[channel::2]))
        assert status()['underruns']==initial['underruns'],status()
        command('pause-playback','on');command('loop-playback','1.9995','2.0005');command('pause-playback','off');time.sleep(.3)
        initial=status();pcm=capture_pcm()
        assert max(abs(a-b) for a,b in zip(pcm,pcm[96:]))<1e-6,'short loop across WAV parts'
        assert status()['underruns']==initial['underruns'],status()
        command('pause-playback','on');command('loop-playback','off');command('seek-playback','11.8');command('pause-playback','off')
        graph.wait_for(lambda:status()['state']=='finished')
        assert status()['position_seconds']==12 and not status()['error'],status()
        command('loop-playback','off');time.sleep(.1);assert status()['state']=='finished',status()
        check_channels(capture_pcm(),False,False)
        command('pause-playback','off');assert status()['position_seconds']<1,status()
        # Repeated transport operations must keep the worker and shared timeline stable.
        for n in range(20):
            command('pause-playback','on');command('seek-playback',str((n%10)+.125));command('pause-playback','off')
        s=status();assert s['mute_mask']==0 and s['state']=='playing',s
        command('stop-playback')
        # A lost later part produces a visible error instead of playing another track out of sync.
        (take/'track02-part0004.wav').unlink()
        command('play-recording',take,SINK);command('pause-playback','on');command('seek-playback','6.5')
        graph.wait_for(lambda:status()['state']=='error')
        assert 'Cannot read recording audio' in status()['error']
        command('stop-playback')
        print('PASS pause/resume, exact seek, seamless loop, per-track mute PCM, EOF/replay, repeated transport and missing later parts',flush=True)
    finally:
        command('stop-playback',check=False);graph.remove_sink(SINK)

def ui_controls():
    take=LIBRARY/'ui';fixture(take,seconds=12)
    graph.create_sink(SINK);ui=None
    try:
        graph.wait_for(lambda:len([p for p in graph.query('ports') if p['node_name']==SINK and p['direction']=='input'])==2)
        command('set-volume',SINK,'100');command('set-mute',SINK,'off')
        ui=ViewTui();ui.send(b'R');pick(ui,1);pick(ui,4)
        assert 'Play recording' in ui.screen.text,ui.screen.text
        pick(ui,2)
        # Follow the visible selection instead of assuming PipeWire enumeration order.
        ui.send(b'g')
        for _ in range(20):
            selected=next((line for line in ui.screen.text.splitlines() if '> ' in line), '')
            if SINK in selected:break
            ui.send(b'j')
        else:raise AssertionError(ui.screen.text)
        ui.send(b'\n');pick(ui,0);graph.wait_for(lambda:command('playback-status',check=False).returncode==0)
        ui.drain(.7);assert status()['output']==SINK
        ui.send(b' ');graph.wait_for(lambda:status()['state']=='paused')
        pick(ui,3);ui.send(b'\x1bOS');ui.send(b'\x1bOP');ui.send(b'\x1bOP');ui.send(b'\x1bOS')
        ui.send(b'4.125\n');assert status()['position_seconds']==4.125,status()
        pick(ui,5);ui.send(b'1.125\n');pick(ui,6);ui.send(b'1.375\n');pick(ui,4)
        assert status()['loop'] and status()['loop_start_seconds']==1.125,status()
        pick(ui,13);assert status()['mute_mask']==2,status()
        ui.send(b'm');assert status()['mute_mask']==0,status()
        ui.resize(8,30);ui.resize(1,1);ui.resize(40,150);ui.resize(24,100)
        assert 'Recording: ui' in ui.screen.text,ui.screen.text
        ui.send(b'\x1bOP');ui.drain(.3);assert 'Help' in ui.screen.text,ui.screen.text;ui.send(b'\x1bOP')
        ui.send(b'\x1bOQ');assert '录音：ui' in ui.screen.text,ui.screen.text
        ui.send(b' ');graph.wait_for(lambda:status()['state']=='playing')
        ui.send(b'\x1b');ui.close();ui=None
        assert status()['state']=='playing'
        ini=ROOT/'config/pipemixer/pipemixer.ini';ini.parent.mkdir(parents=True,exist_ok=True)
        ini.write_text('[binds]\nmute-toggle=f9\nmute-enable=f10\nmute-disable=f11\n')
        ui=ViewTui();ui.send(b'R');pick(ui,1);pick(ui,2)
        ui.drain(.3);assert 'Pause playback' in ui.screen.text,ui.screen.text
        pick(ui,13);assert status()['mute_mask']==2
        ui.send(b'\x1b[20~');assert status()['mute_mask']==0 # F9 toggle
        ui.send(b'\x1b[21~');ui.send(b'\x1b[21~');assert status()['mute_mask']==2 # F10 on is idempotent
        ui.send(b'\x1b[23~');assert status()['mute_mask']==0 # F11 off
        ui.send(b'\x1bOP');assert 'F9' in ui.screen.text,ui.screen.text;ui.send(b'\x1bOP')
        pick(ui,1);graph.wait_for(lambda:command('playback-status',check=False).returncode==3)
        ui.drain(.4);ui.send(b'\x1b');ui.close();ui=None
        print('PASS TUI output picker, async start/stop, numeric position/loop, mute shortcuts, help, Chinese, 1x1 resize and reopen',flush=True)
    finally:
        try:
            if ui:ui.close()
        finally:
            command('stop-playback',check=False);graph.remove_sink(SINK)

def check_mix(pcm):
    samples=pcm[0::2];n=len(samples)
    assert max(abs(a-b) for a,b in zip(pcm[0::2],pcm[1::2]))<1e-6
    rms=math.sqrt(sum(x*x for x in samples)/n);assert abs(rms-.125)<.003,rms
    for hz in (440,880):
        real=sum(x*math.cos(2*math.pi*hz*i/48000) for i,x in enumerate(samples))
        imag=sum(x*math.sin(2*math.pi*hz*i/48000) for i,x in enumerate(samples))
        amplitude=2*math.hypot(real,imag)/n;assert abs(amplitude-.125)<.003,(hz,amplitude)

def roundtrip():
    buses=[];tones=[];take=LIBRARY/'actual-recording';export=LIBRARY/'actual-export';LIBRARY.mkdir(parents=True)
    graph.create_sink(SINK)
    try:
        graph.wait_for(lambda:len([p for p in graph.query('ports') if p['node_name']==SINK and p['direction']=='input'])==2)
        command('set-volume',SINK,'100');command('set-mute',SINK,'off')
        for i in range(2):
            name='test_playback_capture_'+str(i);command('create-bus',name);buses.append(name)
            for role in ('input','output'):
                command('set-volume','pipemixer.bus.'+name+'.'+role,'100');command('set-mute','pipemixer.bus.'+name+'.'+role,'off')
            tones.append(subprocess.Popen(['/tmp/board/audio-probe','play',graph.PREFIX+'playback-tone'+str(i),
                'pipemixer.bus.'+name+'.input',str(440+440*i)],env=ENV,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL))
        command('start-history','playback_capture','2',*['pipemixer.bus.'+name+'.output' for name in buses],
            env=dict(ENV,PIPEMIXER_RECORD_SEGMENT_SECONDS='1'))
        command('record-history','playback_capture',take)
        assert command('play-recording',take,SINK,check=False).returncode==1
        time.sleep(4.3);command('stop-recording','playback_capture');command('export-history','playback_capture',export,'2')
        info=json.loads(command('--json','recording-info',take).stdout)
        assert info['parts']>=4 and info['complete'] and len(info['tracks'])==2,info
        command('stop-history','playback_capture')
        for p in tones:p.terminate();p.wait(timeout=3)
        tones=[]
        for name in buses:command('delete-bus',name)
        buses=[]
        # Playback no longer needs the original capture devices/buses.
        command('play-recording',take,SINK);time.sleep(.3);check_mix(capture_pcm());command('stop-playback')
        command('play-recording',export,SINK);command('loop-playback','0','2');time.sleep(.3);check_mix(capture_pcm())
        assert status()['clipped_samples']==0,status()
        command('stop-playback')
        print('PASS actual two-track recording/export → playback, 1-second parts and playback without original sources',flush=True)
    finally:
        command('stop-playback',check=False);command('stop-history','playback_capture',check=False)
        for p in tones:p.terminate();p.wait(timeout=3)
        for name in buses:command('delete-bus',name,check=False)
        graph.remove_sink(SINK)

def resources():
    take=LIBRARY/'eight-track';fixture(take,seconds=2,tracks=8,segment=1)
    graph.create_sink(SINK)
    try:
        graph.wait_for(lambda:len([p for p in graph.query('ports') if p['node_name']==SINK and p['direction']=='input'])==2)
        command('set-volume',SINK,'100');command('set-mute',SINK,'off')
        command('play-recording',take,SINK);command('loop-playback','0','2');time.sleep(.5)
        initial=status();samples=[]
        for i in range(12):
            time.sleep(5);samples.append(status())
            if i%3==2:print('8-track playback: %d/60 s, RSS %d KiB, CPU %.2f%%'%((i+1)*5,samples[-1]['rss_kb'],samples[-1]['cpu_percent_one_core']),flush=True)
        assert all(s['state']=='playing' and s['tracks']==8 for s in samples),samples
        assert max(s['rss_kb'] for s in samples)-min(s['rss_kb'] for s in samples)<1024,samples
        assert all(s['underruns']==initial['underruns'] and s['invalid_samples']==0 and s['clipped_samples']==0 for s in samples),samples
        assert max(s['cpu_percent_one_core'] for s in samples)<80,samples
        evidence=os.environ.get('PIPEMIXER_PLAYBACK_RECORDS')
        if evidence:
            path=Path(evidence);path.mkdir(parents=True,exist_ok=True)
            (path/'eight-track-resources.json').write_text(json.dumps(dict(initial=initial,samples=samples),indent=2))
        print('PASS 60-second 8-track streaming: RSS %d..%d KiB, CPU %.2f..%.2f%% of one core, no additional underruns or clipping'%(
            min(s['rss_kb'] for s in samples),max(s['rss_kb'] for s in samples),min(s['cpu_percent_one_core'] for s in samples),max(s['cpu_percent_one_core'] for s in samples)),flush=True)
        command('stop-playback')
    finally:
        command('stop-playback',check=False);graph.remove_sink(SINK)

def main():
    parser=argparse.ArgumentParser(); parser.add_argument('--stage',choices=['library','playback','transport','ui','roundtrip','resources'],default='library'); args=parser.parse_args()
    shutil.rmtree(ROOT, ignore_errors=True); ROOT.mkdir()
    graph.ENV=ENV
    before=graph.query()
    try: {'library':library,'playback':playback,'transport':transport,'ui':ui_controls,'roundtrip':roundtrip,'resources':resources}[args.stage]()
    finally: shutil.rmtree(ROOT, ignore_errors=True)
    after=graph.query()
    for kind in ['nodes','ports','links']: assert {x['id'] for x in before[kind]}=={x['id'] for x in after[kind]},kind

if __name__ == '__main__': main()
