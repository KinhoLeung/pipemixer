"""Mid-load errors, cancellation and deadlines restore the pre-load graph.

No production fault hooks: a retained external path causes late feedback
rejection; replacement workers are destroyed/paused through real PipeWire.
"""
import copy
import json
import os
import shutil
import signal
import subprocess
import time

import board_graph as graph
from board_audio import capture, PROBE
from board_routing import Tui

CONFIG = '/tmp/board/scene-transaction-config'
DIRECTORY = CONFIG + '/pipemixer/scenes'
graph.ENV['XDG_CONFIG_HOME'] = CONFIG
graph.ENV['PIPEMIXER_LANGUAGE'] = 'en'
A, B, GUARD, DEST, NEW = ['test_tx_' + n for n in ['a', 'b', 'guard', 'dest', 'new']]
EFFECT, SEND, SHAPE = ['test_tx_' + n for n in ['effect', 'send', 'shape']]


def command(*args, check=True):
    result = subprocess.run([graph.BINARY, *args], env=graph.ENV,
                            capture_output=True, text=True, timeout=50)
    if check and result.returncode:
        raise AssertionError((args, result.returncode, result.stderr))
    return result


def saved(name):
    command('save-scene', name)
    with open(DIRECTORY + '/' + name + '.json') as file:
        return json.load(file)


def write(name, doc):
    with open(DIRECTORY + '/' + name + '.json', 'w') as file:
        json.dump(doc, file)


def node(kind, name, role):
    return 'pipemixer.%s.%s.%s' % (kind, name, role)


def pair(source, destination, channel='FL'):
    ports = graph.query('ports')
    def endpoint(name, direction):
        p = next(p for p in ports if p['node_name'] == name and
                 p['direction'] == direction and p['channel'] == channel)
        return {'node': name, 'port': p['name']}
    return {'output': endpoint(source, 'output'), 'input': endpoint(destination, 'input')}


def connect(source, destination):
    for channel in ['FL', 'FR']:
        link = pair(source, destination, channel)
        command('connect', source + ':' + link['output']['port'],
                destination + ':' + link['input']['port'])


def restricted(doc, names):
    result = copy.deepcopy(doc)
    result['paths'] = [p for p in result['paths'] if p['name'] in names]
    kept = {node(p['kind'], p['name'], role) for p in result['paths'] for role in ['input', 'output']}
    result['nodes'] = [n for n in result['nodes'] if n['name'] in kept]
    result['links'] = [l for l in result['links'] if l['output']['node'] in kept and l['input']['node'] in kept]
    result['devices'] = []
    result['defaults'] = {'sink': None, 'source': None}
    result.pop('configured_defaults', None)
    return result


def equivalent(expected, actual, path='scene'):
    if isinstance(expected, dict):
        assert expected.keys() == actual.keys(), (path, expected, actual)
        for key in expected:
            equivalent(expected[key], actual[key], path + '.' + key)
    elif isinstance(expected, list):
        assert len(expected) == len(actual), (path, expected, actual)
        for index, (left, right) in enumerate(zip(expected, actual)):
            equivalent(left, right, path + '[%d]' % index)
    elif isinstance(expected, (int, float)) and not isinstance(expected, bool):
        assert abs(expected - actual) <= 1e-3 * max(1, abs(expected)), (path, expected, actual)
    else:
        assert expected == actual, (path, expected, actual)


def ordered(doc):
    result = copy.deepcopy(doc)
    result['links'].sort(key=lambda l: (l['output']['node'], l['output']['port'], l['input']['node'], l['input']['port']))
    return result


def assert_restored(reference, backup_reference=None):
    equivalent(ordered(reference), ordered(saved('observed')))
    assert not any(n['group'] == NEW for n in graph.query()['nodes'])
    with open(CONFIG + '/pipemixer/scene-backup.json') as file:
        backup = json.load(file)
    equivalent(ordered(backup_reference or reference), ordered(backup))
    assert os.stat(CONFIG + '/pipemixer/scene-backup.json').st_mode & 0o777 == 0o600


def effect_workers():
    result = set()
    for entry in os.scandir('/proc'):
        if not entry.name.isdigit():
            continue
        try:
            with open(entry.path + '/cmdline', 'rb') as file:
                args = file.read().split(b'\0')
            if args[1:4] == [b'audio-worker', b'effect', EFFECT.encode()]:
                result.add(int(entry.name))
        except OSError:
            pass
    return result


def replacement_worker(old_pids, process):
    deadline = time.monotonic() + 10
    while process.poll() is None and time.monotonic() < deadline:
        new = effect_workers() - old_pids
        if new:
            assert len(new) == 1, new
            return next(iter(new))
        time.sleep(.003)
    raise AssertionError(('replacement was not observed', process.poll()))


def restore_configured_defaults(doc):
    for kind, value in doc['configured_defaults'].items():
        key = 'default.configured.audio.' + kind
        if value is None:
            graph.run('pw-metadata', '-n', 'default', '-d', '0', key)
        else:
            graph.run('pw-metadata', '-n', 'default', '0', key, json.dumps({'name': value}), 'Spa:String:JSON')


def main():
    tone = process = None
    ui = None
    engine = None
    paused = None
    original = saved('original')
    before_graph = graph.query()
    assert not any(n['group'] in [A, B, GUARD, DEST, NEW, EFFECT, SEND, SHAPE] for n in before_graph['nodes'])
    try:
        for name in [A, B, GUARD, DEST, NEW]:
            command('create-bus', name)
        command('create-effect', EFFECT, 'eq')
        command('create-effect', SHAPE, 'empty')
        for p in graph.query()['nodes']:
            if p['group'] in [A, B, GUARD, DEST, NEW, EFFECT, SHAPE]:
                command('set-volume', p['name'], '100')
                command('set-mute', p['name'], 'off')
        command('set-volume', node('bus', A, 'output'), '31', 'FL')
        command('set-volume', node('bus', A, 'output'), '46', 'FR')
        command('set-effect-param', EFFECT, 'mid:Gain', '6')
        command('set-effect-param', EFFECT, 'wet:Mult', '1')
        command('set-effect-param', EFFECT, 'dry:Mult', '0')
        connect(node('bus', A, 'output'), node('effect', EFFECT, 'input'))
        command('create-send', SEND, node('effect', EFFECT, 'output'), node('bus', DEST, 'input'))
        command('set-volume', node('send', SEND, 'output'), '55')
        command('set-mute', node('send', SEND, 'output'), 'off')
        connect(node('bus', B, 'output'), node('bus', GUARD, 'input'))
        connect(node('bus', GUARD, 'output'), node('bus', A, 'input'))
        connect(node('bus', B, 'output'), node('bus', A, 'input'))
        template = saved('template')
        late = restricted(template, [A, B, EFFECT, NEW])
        late['links'] = [pair(node('bus', A, 'output'), node('bus', NEW, 'input'), c) for c in ['FL', 'FR']]
        late['links'].append(pair(node('bus', A, 'output'), node('bus', B, 'input')))
        late['defaults'] = {'sink': node('bus', B, 'input'), 'source': node('bus', B, 'output')}
        for n in late['nodes']:
            n['mute'] = True
            for c in n['channels']:
                c['volume'] = 12
            for p in n['params']:
                if p['name'] == 'mid:Gain':
                    p['value'] = -9
        write('late', late)
        replace = restricted(template, [A, B, GUARD, DEST, EFFECT, SEND])
        shape = next(p for p in template['paths'] if p['name'] == SHAPE)
        path = next(p for p in replace['paths'] if p['name'] == EFFECT)
        for key in ['preset', 'graph', 'chain']:
            path[key] = shape[key]
        state = next(n for n in replace['nodes'] if n['name'] == node('effect', EFFECT, 'input'))
        state['params'] = next(n for n in template['nodes'] if n['name'] == node('effect', SHAPE, 'input'))['params']
        write('replace', replace)
        command('delete-bus', NEW)
        command('delete-effect', SHAPE)
        tone = subprocess.Popen([PROBE, 'play', graph.PREFIX + 'tx-tone', node('bus', A, 'input'), '1000'],
                                env=graph.ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        graph.wait_for(lambda: any(n['name'] == graph.PREFIX + 'tx-tone' for n in graph.query()['nodes']))
        time.sleep(.5)
        reference = saved('baseline')
        rms = capture(node('bus', DEST, 'output'))[0]
        preview = command('--json', 'preview-scene', 'late', check=False)
        assert preview.returncode == 3 and any(c['blocking'] and 'feedback' in (c['after'] or '')
            for c in json.loads(preview.stdout)['changes']), preview
        result = command('load-scene', 'late', check=False)
        assert result.returncode == 1 and 'previous scene state restored' in result.stderr, result
        assert 'feedback loop' in result.stderr, result.stderr
        assert_restored(reference)
        assert abs(capture(node('bus', DEST, 'output'))[0] - rms) < .003
        print('PASS late feedback failure restores levels, mute, DSP, defaults, obsolete links and PCM; new path removed', flush=True)

        for fault in ['worker', 'cancel', 'timeout']:
            old_pids = effect_workers()
            process = subprocess.Popen([graph.BINARY, '--timeout', '3000' if fault == 'timeout' else '20000',
                                        'load-scene', 'replace'], env=graph.ENV,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            pid = replacement_worker(old_pids, process)
            if fault == 'worker':
                os.kill(pid, signal.SIGTERM)
            else:
                os.kill(pid, signal.SIGSTOP); paused = pid
                if fault == 'cancel':
                    process.terminate()
                    time.sleep(.15)
                else:
                    time.sleep(3.2)
                try:
                    os.kill(pid, signal.SIGCONT)
                except ProcessLookupError:
                    pass
                paused = None
            stdout, stderr = process.communicate(timeout=40)
            assert process.returncode and 'previous scene state restored' in stderr, (fault, process.returncode, stdout, stderr)
            assert_restored(reference)
            assert abs(capture(node('bus', DEST, 'output'))[0] - rms) < .003
            print('PASS %s after chain replacement restores original chain, dependent Send gain, links and PCM' % fault, flush=True)
            process = None

        # Change a real card before failing on nodes absent under its off
        # profile. The rollback must replay the original profile and route,
        # then resolve new IDs before restoring per-channel state/defaults.
        card = next(d for d in reference['devices'] if 'gcodec' in d['name'])
        hardware = {'format': 'pipemixer.scene', 'version': 2,
                    'devices': [{'name': card['name'], 'profile': 'off'}],
                    'nodes': [copy.deepcopy(n) for n in reference['nodes'] if n.get('device') == card['name']],
                    'paths': [], 'links': [], 'defaults': {'sink': None, 'source': None}}
        write('profile_timeout', hardware)
        hardware_names = {n['name'] for n in hardware['nodes']}
        def hardware_generations():
            return {o['info']['props']['object.serial'] for o in graph.dump() if o['type'].endswith(':Node')
                    and o['info']['props'].get('node.name') in hardware_names}
        old_generations = hardware_generations()
        result = command('--timeout', '1200', 'load-scene', 'profile_timeout', check=False)
        assert result.returncode and 'previous scene state restored' in result.stderr, result
        assert_restored(reference)
        new_generations = hardware_generations()
        assert old_generations != new_generations, (old_generations, new_generations)
        print('PASS profile-switch timeout restores real ALSA profile, route, levels and defaults using new node generations', flush=True)

        for fault in ['escape', 'quit']:
            ui = Tui()
            ui.send(b's')
            names = json.loads(command('--json', 'list-scenes').stdout)
            index = 1 + names.index('replace') * 3
            ui.send(b'j' * index)
            old_pids = effect_workers()
            assert b'Scene preview' in ui.send(b'\n')
            os.write(ui.master, b'\n')
            pid = replacement_worker(old_pids, ui.process)
            os.kill(pid, signal.SIGSTOP); paused = pid
            os.write(ui.master, b'\x1b' if fault == 'escape' else b'q')
            time.sleep(.2)
            os.kill(pid, signal.SIGCONT); paused = None
            if fault == 'escape':
                ui.drain(3)
                assert ui.process.poll() is None
                assert_restored(reference)
                ui.close(); ui = None
            else:
                ui.process.wait(timeout=35)
                assert ui.process.returncode == 0
                os.close(ui.master); ui.log.close(); ui = None
                assert_restored(reference)
            print('PASS TUI %s during loading waits for complete rollback' % fault, flush=True)

        command('save-scene', 'active')
        command('load-scene', 'active')
        engine = subprocess.Popen([graph.BINARY, 'routing-daemon'], env=graph.ENV,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        graph.wait_for(lambda: json.loads(command('--json', 'recovery-status').stdout)['engine_running'])
        command('set-volume', node('bus', A, 'output'), '56')
        command('set-effect-param', EFFECT, 'mid:Gain', '9')
        reference = saved('manual')
        rms = capture(node('bus', DEST, 'output'))[0]
        old_pids = effect_workers()
        process = subprocess.Popen([graph.BINARY, 'load-scene', 'replace'], env=graph.ENV,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        pid = replacement_worker(old_pids, process)
        os.kill(pid, signal.SIGTERM)
        stdout, stderr = process.communicate(timeout=40); process = None
        assert 'previous scene state restored' in stderr, stderr
        time.sleep(1.2)
        assert_restored(reference)
        assert json.loads(command('--json', 'recovery-status').stdout)['scene'] == 'active'
        assert abs(capture(node('bus', DEST, 'output'))[0] - rms) < .003
        engine.terminate(); engine.wait(timeout=5); engine = None
        print('PASS rollback retains previous active scene and manual values across rebuilt node generations', flush=True)

        external = graph.PREFIX + 'tx-external'
        graph.create_sink(external)
        with_external = saved('with_external')
        old_pids = effect_workers()
        process = subprocess.Popen([graph.BINARY, 'load-scene', 'replace'], env=graph.ENV,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        pid = replacement_worker(old_pids, process)
        os.kill(pid, signal.SIGSTOP); paused = pid
        graph.remove_sink(external)
        process.terminate(); time.sleep(.1)
        os.kill(pid, signal.SIGCONT); paused = None
        stdout, stderr = process.communicate(timeout=40); process = None
        assert 'rollback incomplete' in stderr and external in stderr and 'snapshot retained' in stderr, stderr
        assert_restored(reference, with_external)
        assert abs(capture(node('bus', DEST, 'output'))[0] - rms) < .003
        print('PASS missing external device reports incomplete rollback, restores all remaining paths and retains full pre-load snapshot', flush=True)
    finally:
        if paused:
            try:
                os.kill(paused, signal.SIGCONT)
            except ProcessLookupError:
                pass
        if process and process.poll() is None:
            process.terminate(); process.communicate(timeout=40)
        if ui:
            ui.process.terminate(); ui.process.wait(timeout=40)
            os.close(ui.master); ui.log.close()
        if engine:
            engine.terminate(); engine.wait(timeout=5)
        if tone:
            tone.terminate(); tone.wait(timeout=3)
        command('clear-recovery', check=False)
        command('delete-send', SEND, check=False)
        for name in [EFFECT, SHAPE]:
            command('delete-effect', name, check=False)
        for name in [NEW, GUARD, B, A, DEST]:
            command('delete-bus', name, check=False)
        graph.remove_sink(graph.PREFIX + 'tx-external')
        restore_configured_defaults(original)
        time.sleep(.4)
        equivalent(ordered(original), ordered(saved('final')))
    graph.reference_check()
    print('SCENE TRANSACTIONS PASSED; original board state preserved', flush=True)


if __name__ == '__main__':
    main()
