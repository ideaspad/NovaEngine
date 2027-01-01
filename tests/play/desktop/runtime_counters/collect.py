"""Sample System.Runtime on a dedicated, already running Nova player (Windows x64)."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import math
from pathlib import Path
import subprocess
import time


def require(test, why):
    if not test:
        raise ValueError(why)


def pin(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write(path, data):
    with path.open('x', encoding='utf8') as stream:
        json.dump(data, stream, indent=2, allow_nan=False)


def decode(data):
    def unique(pairs):
        require(len(dict(pairs)) == len(pairs), 'duplicate JSON key')
        return dict(pairs)
    return json.loads(data, object_pairs_hook=unique)


def parse(path):
    return decode(path.read_bytes())


def summary(folder):
    stream = folder / 'counters.jsonl'
    observations = folder / 'interval.json'
    window = parse(observations)
    header, *samples, footer = [decode(row) for row in stream.read_bytes().splitlines()]
    require(header['pid'] == window['pid'] and Path(header['exe']) == Path(window['exe']), 'process mismatch')
    require(footer['lost'] == 0 and len(samples) >= 2, 'missing CLR samples')
    hz = header['frequency']
    require(type(hz) is int and hz > 0, 'clock frequency')
    require(type(header['pid']) is int and header['pid'] > 0, 'invalid PID')
    start = window['beginNs'] * hz // 1_000_000_000
    finish = window['endNs'] * hz // 1_000_000_000
    require(header['opened'] < start < finish <= footer['boundary'] <= footer['closed'], 'session timing')
    previous = header['opened']
    for sample in samples:
        require(previous < sample['begin'] <= sample['end'] <= footer['closed'], 'sample timing')
        previous = sample['end']
    first = max((i for i, row in enumerate(samples) if row['end'] <= start), default=None)
    last = next((i for i, row in enumerate(samples) if row['begin'] >= finish), None)
    require(first is not None and last is not None, 'incomplete workload coverage')
    rows = samples[first:last+1]

    def values(key):
        numbers = [r['values']['dotnet.gc.' + key] for r in rows]
        require(all(type(n) in (int, float) and math.isfinite(n) and n >= 0 for n in numbers), key)
        return numbers

    def delta(key):
        data = values(key)
        require(data == sorted(data), 'regressing ' + key)
        return data[-1] - data[0]

    generations = ['gen0', 'gen1', 'gen2']
    tags = '/gc.heap.generation='
    heap = [values('last_collection.heap.size' + tags + g) for g in generations + ['loh', 'poh']]
    tick_ms = 1000 / hz
    return dict(process=header, workload=window, streamPin=pin(stream), intervalPin=pin(observations),
                first=first, last=last, samples=len(rows),
                leadMs=(start - rows[0]['begin']) * tick_ms, tailMs=(rows[-1]['end'] - finish) * tick_ms,
                largestIntervalMs=max(b['begin'] - a['begin'] for a, b in zip(rows, rows[1:])) * tick_ms,
                allocatedBytes=delta('heap.total_allocated'), pauseMs=1000 * delta('pause.time'),
                collections={g: delta('collections' + tags + g) for g in generations},
                maxObservedLastGcHeapBytes=max(map(sum, zip(*heap))),
                maxObservedLastGcCommitBytes=max(values('last_collection.memory.committed_size')))


def verify(folder, expected_pin, capture=None, capture_pin=None, *, profile='pack'):
    schemas = {'pack': 'nova.play.player.v1', 'preview': 'nova.play.realtime-preview.v1'}
    require(profile in schemas, 'unknown profile')
    file = folder / 'report.json'
    require(pin(file) == expected_pin, 'changed report')
    result = summary(folder)
    require(result == parse(file), 'changed evidence')
    if capture is None:
        require(capture_pin is None and profile == 'pack', 'missing capture')
        return result
    require(pin(capture) == capture_pin, 'changed capture')
    recording = parse(capture)
    require(recording['schema'] == schemas[profile] and recording['profile'] == profile
            and recording['ok'] is True and recording['exitCode'] == 0, 'bad player run')
    health = capture.parent / 'health.json'
    require(recording['healthFile'] == health.name and recording['healthPin'] == pin(health)
            and recording['health'] == parse(health), 'changed health')
    process, observation = result['process'], result['workload']
    require(recording['health'].get('profile') == profile
            and recording['health']['pid'] == recording['pid'] == process['pid']
            and recording['health']['startUtc'] == process['startUtc']
            and recording['exePin'] == observation['exePin']
            and recording['argv'] == [process['exe']], 'wrong player')
    begin, end = observation['beginNs'] / 1e9, observation['endNs'] / 1e9
    require(recording['start'] <= begin < end <= recording['closeTime'], 'wrong player lifetime')
    require(recording['steps'] and all(begin <= step['start'] <= step['time'] <= end
                                       for step in recording['steps']), 'unmeasured input or frame')
    return result


@contextmanager
def attach(pid, exe, out, *, dotnet, tool):
    """Call only for the test player's own pid/exe. Finish this scope before closing its window."""
    folder, exe = Path(out).resolve(), Path(exe).resolve(strict=True)
    dotnet, tool = Path(dotnet).resolve(strict=True), Path(tool).resolve(strict=True)
    require(type(pid) is int and pid > 0 and exe.is_file(), 'target')
    require(not folder.is_relative_to(exe.parent) and not folder.is_relative_to(tool.parent)
            and not any((d / '.git').exists() for d in folder.parents), 'use a separate evidence folder')
    folder.mkdir(parents=True)
    stream = folder / 'counters.jsonl'
    window = dict(exe=str(exe), exePin=pin(exe), pid=pid, readerPin=pin(tool), dotnetPin=pin(dotnet))
    with stream.open('xb') as raw, (folder / 'reader.log').open('xb') as err:
        proc = subprocess.Popen([dotnet, tool, str(pid), exe], cwd=folder, stdin=subprocess.PIPE, stdout=raw,
                                stderr=err, creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            until = time.monotonic() + 10
            while stream.read_bytes().count(b'\n') < 2:
                require(proc.poll() is None and time.monotonic() < until, f'no counter data, see {folder}')
                time.sleep(.025)
            window['beginNs'] = time.perf_counter_ns()
            yield
            window['endNs'] = time.perf_counter_ns()
            proc.communicate(b'end\n', timeout=12)
            require(proc.returncode == 0, f'counter collection failed, see {folder}')
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            proc.stdin.close()
    write(folder / 'interval.json', window)
    write(folder / 'report.json', summary(folder))
    (folder / 'report.sha256').write_text(pin(folder / 'report.json') + '\n', encoding='ascii')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--verify', type=Path, required=True)
    parser.add_argument('--pin', required=True)
    parser.add_argument('--capture', type=Path)
    parser.add_argument('--capture-pin')
    args = parser.parse_args()
    verify(args.verify, args.pin, args.capture, args.capture_pin)
    print(args.pin)
