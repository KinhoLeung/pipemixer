"""Whole-config tar portability, transactional import and bounded support reports."""
import argparse
import fcntl
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import time
import board_graph as graph
from board_terminal import ViewTui

ROOT=Path('/tmp/board/maintenance-test')
ENV=dict(graph.ENV,XDG_CONFIG_HOME=str(ROOT/'config-home'),XDG_STATE_HOME=str(ROOT/'state'),LC_ALL='zh_CN.utf8',PIPEMIXER_LANGUAGE='en')
CONFIG=Path(ENV['XDG_CONFIG_HOME'])/'pipemixer'
PACKAGE=ROOT/'configuration.tar'

def command(*args,check=True,env=None):
    p=subprocess.run([graph.BINARY,*map(str,args)],env=env or ENV,capture_output=True,text=True,timeout=45)
    if check and p.returncode:raise AssertionError((args,p.returncode,p.stdout,p.stderr))
    return p
def result(*args,**kwargs):return json.loads(command('--json',*args,**kwargs).stdout)
def files(directory=CONFIG):
    return {str(p.relative_to(directory)):p.read_bytes() for p in directory.rglob('*') if p.is_file() and not p.name.endswith('.lock') and p.name!='.lock' and '.tmp-' not in p.name and not p.name.startswith('.label-')}
def fixture():
    CONFIG.mkdir(parents=True)
    (CONFIG/'pipemixer.ini').write_text('[main]\nlanguage=en\n[binds]\nmanage-maintenance=O\n')
    command('save-scene','scene1');command('set-startup-scene','scene1')
    command('set-display-name','scene','scene1','会议室场景');command('set-note','scene','scene1','保留所有配置与中文备注')
    command('create-route-rule','route1','missing.source:output_FL','missing.sink:input_FL')
    command('set-display-name','rule','route1','会议室路由')
    command('create-monitor','maint_test_monitor','missing.destination','missing.source')
    (CONFIG/'automation.json').write_text(json.dumps(dict(format='pipemixer.automation',version=1,rules=[])))
    (CONFIG/'automation-enabled').write_text('off\n');(CONFIG/'extra.bin').write_bytes(b'\x00\xff\x01')
    state=Path(ENV['XDG_STATE_HOME']);state.mkdir(parents=True);(state/'audio-not-configuration.wav').write_bytes(b'RIFF private recording')
def unpack(path,expected):
    with tarfile.open(path,'r:') as tar:
        manifest=json.load(tar.extractfile('manifest.json'));assert manifest['format']==expected and manifest['version']==1
        contents={m.name:tar.extractfile(m).read() for m in tar.getmembers() if m.name!='manifest.json'}
        assert len(contents)==len(manifest['files'])
        for f in manifest['files']:assert len(contents[f['path']])==f['bytes'] and hashlib.sha256(contents[f['path']]).hexdigest()==f['sha256']
    assert path.stat().st_mode&0o777==0o600
    return contents
def repack(path,contents,kind='pipemixer.config'):
    manifest=dict(format=kind,version=1,files=[dict(path=p,bytes=len(v),sha256=hashlib.sha256(v).hexdigest()) for p,v in sorted(contents.items())])
    with tarfile.open(path,'w',format=tarfile.USTAR_FORMAT) as tar:
        for name,data in [('manifest.json',json.dumps(manifest).encode()),*sorted(contents.items())]:
            item=tarfile.TarInfo(name);item.size=len(data);item.mode=0o600;tar.addfile(item,io.BytesIO(data))
def exports():
    fixture();before=files();r=result('export-config',PACKAGE);assert Path(r['path'])==PACKAGE
    contents=unpack(PACKAGE,'pipemixer.config');assert contents=={'config/'+p:v for p,v in before.items()}
    assert command('export-config',PACKAGE,check=False).returncode==3;assert files()==before
    assert command('export-config',CONFIG/'recursive.tar',check=False).returncode==3
    auto=Path(result('export-config')['path']);assert auto.parent==Path(ENV['XDG_STATE_HOME'])/'pipemixer/backups';unpack(auto,'pipemixer.config')
    assert not any('wav' in n or n.endswith('.lock') for n in contents)
    print('PASS standard tar export, SHA-256 manifest, whole-config/UTF-8/binary round-trip, private permissions, default location and no overwrite/recursive export',flush=True)

def imports():
    fixture();original=files();command('export-config',PACKAGE)
    (CONFIG/'pipemixer.ini').write_text('[main]\nlanguage=zh_CN\n');(CONFIG/'old-only.txt').write_text('keep in backup');(CONFIG/'extra.bin').unlink()
    before=files();preview=result('preview-config-import',PACKAGE);assert (preview['added'],preview['replaced'],preview['removed'])==(1,1,1),preview;assert files()==before
    (CONFIG/'old-only.txt').write_text('concurrent edit');changed=files()
    assert command('import-config',PACKAGE,'--replace','--expect',preview['token'],check=False).returncode==4;assert files()==changed
    preview=result('preview-config-import',PACKAGE);reply=result('import-config',PACKAGE,'--replace','--expect',preview['token'])
    assert files()==original and files(Path(reply['backup']))==changed
    assert (CONFIG.stat().st_mode&0o777)==0o700
    no_op=result('import-config',PACKAGE,'--replace');assert no_op['backup'] is None and files()==original
    # Reject modified package contents against the original preview as well.
    contents=unpack(PACKAGE,'pipemixer.config');bad=dict(contents);bad['config/pipemixer.ini']=b'[main]\nlanguage=zh_CN\n';other=ROOT/'other.tar';repack(other,bad)
    assert command('import-config',other,'--replace','--expect',preview['token'],check=False).returncode==4
    # Validation happens before the directory exchange, for each subsystem.
    for name,value in [('config/pipemixer.ini',b'[main]\nunknown-option=true\n'),('config/automation.json',b'{}'),('config/scenes/scene1.json',b'{}'),('config/rules/route1.json',b'{}'),('config/monitors/maint_test_monitor.json',b'{}'),('config/labels/scene.scene1.json',b'{}'),('config/startup-scene',b'absent\n')]:
        bad=dict(contents);bad[name]=value;target=ROOT/'bad.tar';repack(target,bad)
        assert command('preview-config-import',target,check=False).returncode==3,name
        assert command('import-config',target,'--replace',check=False).returncode==3,name
        assert files()==original,name
    corrupt=ROOT/'corrupt.tar';shutil.copyfile(PACKAGE,corrupt)
    with tarfile.open(corrupt) as tar:offset=tar.getmembers()[1].offset_data
    with corrupt.open('r+b') as stream:stream.seek(offset);x=stream.read(1);stream.seek(offset);stream.write(bytes([x[0]^1]))
    assert command('import-config',corrupt,'--replace',check=False).returncode==3 and files()==original
    for unsafe in ('../escape','config/../../escape','/absolute'):
        bad=dict(contents);bad[unsafe]=b'outside';target=ROOT/'unsafe.tar';repack(target,bad)
        assert command('import-config',target,'--replace',check=False).returncode==3
    for entry_type in (tarfile.SYMTYPE,tarfile.LNKTYPE):
        target=ROOT/'link.tar';manifest=dict(format='pipemixer.config',version=1,files=[dict(path='config/link',bytes=0,sha256=hashlib.sha256(b'').hexdigest())])
        with tarfile.open(target,'w',format=tarfile.USTAR_FORMAT) as tar:
            data=json.dumps(manifest).encode();item=tarfile.TarInfo('manifest.json');item.size=len(data);tar.addfile(item,io.BytesIO(data))
            item=tarfile.TarInfo('config/link');item.type=entry_type;item.linkname='/etc/passwd';tar.addfile(item)
        assert command('import-config',target,'--replace',check=False).returncode==3 and files()==original
    for shadow in ('config/scenes','config/labels','config/automation.json/child','config/startup-scene/child'):
        bad={p:v for p,v in contents.items() if not p.startswith(shadow+'/') and p!=shadow.rsplit('/',1)[0]};bad[shadow]=b'invalid entry type';target=ROOT/'entry-type.tar';repack(target,bad)
        assert command('import-config',target,'--replace',check=False).returncode==3 and files()==original,shadow
    bad=dict(contents);rule=json.loads(bad['config/rules/route1.json']);rule['name']='monitor_maint_test_monitor_0';bad['config/rules/monitor_maint_test_monitor_0.json']=json.dumps(rule).encode();target=ROOT/'collision.tar';repack(target,bad)
    assert command('import-config',target,'--replace',check=False).returncode==3 and files()==original
    with (Path(ENV['XDG_CONFIG_HOME'])/'.pipemixer-config.lock').open('r+') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        assert command('import-config',PACKAGE,'--replace',check=False).returncode==4
        assert command('set-note','scene','scene1','blocked',check=False).returncode!=0
        assert files()==original
    assert command('import-config',PACKAGE,check=False).returncode==2
    assert not list(Path(ENV['XDG_CONFIG_HOME']).glob('.pipemixer-import-*'))
    print('PASS read-only per-file preview, stale config/package fences, atomic replacement with complete backup, no-op, all subsystem validation, corrupt/traversal rejection and writer exclusion',flush=True)

def diagnostics():
    fixture();before=files();assert command('diagnostic-package',CONFIG/'recursive.tar',check=False).returncode==3 and files()==before
    target=Path(result('diagnostic-package')['path']);contents=unpack(target,'pipemixer.diagnostics')
    assert {k[7:]:v for k,v in contents.items() if k.startswith('config/')}==before
    for name in ('version','graph','diagnostics','routing-rules','monitors','automation','history','playback','recovery','default-sink','default-source'):
        report=json.loads(contents['reports/'+name+'.json']);assert not report['timed_out'] and not report['truncated'],(name,report)
        if name in ('graph','diagnostics'):assert report['exit_status']==0,(name,report)
    assert not any('audio-not-configuration' in k or '/environ' in k or '.ssh' in k for k in contents)
    assert files()==before and command('import-config',target,'--replace',check=False).returncode==3
    with (Path(ENV['XDG_CONFIG_HOME'])/'.pipemixer-config.lock').open('r+') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB);locked=Path(result('diagnostic-package',ROOT/'locked.tar')['path'])
        partial=unpack(locked,'pipemixer.diagnostics');assert 'reports/configuration-error.txt' in partial and 'reports/graph.json' in partial
    # Missing PipeWire must still yield a usable support package with failed reports.
    offline=dict(ENV,PIPEWIRE_REMOTE='pipemixer.no-such-support-remote');start=time.monotonic();target=Path(result('diagnostic-package',ROOT/'offline.tar',env=offline)['path'])
    contents=unpack(target,'pipemixer.diagnostics');assert json.loads(contents['reports/graph.json'])['exit_status']!=0 and time.monotonic()-start<30
    print('PASS one-command support tar, complete configuration and bounded read-only graph/profiler/engine/system/log reports, missing-server tolerance and no recordings/environment/SSH files',flush=True)

def failure_rollback():
    fixture();original=files();command('export-config',PACKAGE)
    (CONFIG/'old-only.txt').write_text('must survive every failed import');before=files()
    for mode in ('backup-rename','directory-sync'):
        env=dict(ENV,LD_PRELOAD='/tmp/board/maintenance-fault.so',PIPEMIXER_FAULT=mode)
        p=command('import-config',PACKAGE,'--replace',check=False,env=env)
        assert p.returncode==3,(mode,p.returncode,p.stdout,p.stderr)
        assert files()==before,(mode,files().keys())
        assert not list(Path(ENV['XDG_CONFIG_HOME']).glob('.pipemixer-import-*'))
    backup=list(Path(ENV['XDG_CONFIG_HOME']).glob('pipemixer.before-import-*'));assert backup and files(backup[-1])==original
    print('PASS real post-exchange backup-rename/fsync failures restore original configuration and retain the candidate when final sync fails',flush=True)

def running_engines():
    fixture();command('delete-monitor','maint_test_monitor');router=None
    try:
        router=subprocess.Popen([graph.BINARY,'routing-daemon'],env=ENV,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        graph.wait_for(lambda:result('list-route-rules')['engine_running'])
        command('start-automation');initial=result('automation-status');assert initial['running'],initial
        command('export-config',PACKAGE);contents=unpack(PACKAGE,'pipemixer.config')
        rule=json.loads(contents['config/rules/route1.json']);rule['enabled']=False;contents['config/rules/route1.json']=json.dumps(rule).encode()
        configuration=json.loads(contents['config/automation.json']);configuration['rules']=[dict(name='imported_wait',enabled=True,trigger={'interval_ms':1000},actions=[dict(type='wait',duration_ms=20)])]
        contents['config/automation.json']=json.dumps(configuration).encode();target=ROOT/'reload.tar';repack(target,contents)
        preview=result('preview-config-import',target);result('import-config',target,'--replace','--expect',preview['token'])
        graph.wait_for(lambda:any(r['name']=='imported_wait' for r in result('automation-status')['rules']))
        graph.wait_for(lambda:not result('list-route-rules')['rules'][0]['enabled'])
        assert result('list-route-rules')['engine_running'] and result('automation-status')['running']
        print('PASS configuration exchange with running scoped routing/automation engines, automatic reload and stable IPC scope',flush=True)
    finally:
        command('stop-automation',check=False)
        if router:router.terminate();router.wait(timeout=5)

def aliased_scope():
    fixture();command('delete-monitor','maint_test_monitor');alias=ROOT/'alias';alias.symlink_to(Path(ENV['XDG_CONFIG_HOME']),target_is_directory=True)
    env=dict(ENV,XDG_CONFIG_HOME=str(alias));router=None
    try:
        router=subprocess.Popen([graph.BINARY,'routing-daemon'],env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        graph.wait_for(lambda:result('list-route-rules',env=env)['engine_running'])
        command('start-automation',env=env);command('export-config',PACKAGE,env=env);contents=unpack(PACKAGE,'pipemixer.config')
        del contents['config/rules/route1.json'];target=ROOT/'no-rules.tar';repack(target,contents)
        p=result('preview-config-import',target,env=env);result('import-config',target,'--replace','--expect',p['token'],env=env)
        assert not (CONFIG/'rules').exists()
        assert result('list-route-rules',env=env)['engine_running'] and result('automation-status',env=env)['running']
        print('PASS aliased XDG configuration parent, removal of the last rule directory and stable routing/automation IPC scope',flush=True)
    finally:
        command('stop-automation',check=False)
        if router:router.terminate();router.wait(timeout=5)

def ui_checks():
    fixture();before=files();graph.ENV=ENV;ui=ViewTui()
    try:
        ui.resize(40,150);ui.send(b'O');assert 'Configuration and maintenance' in ui.screen.text,ui.screen.text
        ui.send(b'\n');ui.drain(1);exports=list((Path(ENV['XDG_STATE_HOME'])/'pipemixer/backups').glob('*.tar'));assert len(exports)==1
        (CONFIG/'old-only.txt').write_text('prior to UI import')
        ui.send(b'gj\n');ui.send(str(exports[0]).encode()+b'\n');ui.drain(1)
        assert 'Configuration import preview' in ui.screen.text and 'old-only.txt' in ui.screen.text,ui.screen.text
        assert 'Object information saved' not in ui.screen.text
        ui.send(b'\x1bOQ');assert '配置导入预览' in ui.screen.text,ui.screen.text
        ui.send(b'\x1bOP');ui.send(b'\x1bOP');ui.send(b'\x1bOS');ui.send(b'\x1bOS')
        ui.resize(1,1);ui.resize(8,30);ui.resize(40,150);assert '配置导入预览' in ui.screen.text,ui.screen.text
        ui.send(b'g\n');ui.drain(1);assert files()==before and '配置已导入' in ui.screen.text,ui.screen.text
        ui.send(b'gjj\n');ui.close();assert ui.process.returncode==0
        packages=list((Path(ENV['XDG_STATE_HOME'])/'pipemixer/support').glob('*.tar'));assert len(packages)==1;unpack(packages[0],'pipemixer.diagnostics')
        print('PASS TUI export/import preview/backup, Chinese, sidebars/1x1 recovery and graceful exit while a diagnostic package completes',flush=True)
    finally:
        if ui.process.poll() is None:ui.close()

def main():
    parser=argparse.ArgumentParser();parser.add_argument('--stage',choices=['export','import','diagnostics','rollback','engines','aliases','ui'],default='export');args=parser.parse_args()
    graph.ENV=ENV;before=graph.query();shutil.rmtree(ROOT,ignore_errors=True);ROOT.mkdir()
    {'export':exports,'import':imports,'diagnostics':diagnostics,'rollback':failure_rollback,'engines':running_engines,'aliases':aliased_scope,'ui':ui_checks}[args.stage]()
    after=graph.query()
    for kind in ('nodes','ports','links'):assert {o['id'] for o in before[kind]}=={o['id'] for o in after[kind]},kind
    print('PASS original graph preserved',flush=True)
if __name__=='__main__':main()
