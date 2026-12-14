"""Build and run isolated CPU spark tests on the local 32-bit PhysX runtime."""
import argparse
import csv
from collections import defaultdict
from datetime import datetime
import hashlib
import math
import os
from pathlib import Path
import random
import shutil
import statistics as stats
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent
SOURCES = ('spark_bench.c', 'physxloader_proxy.c', 'build.cmd', 'spark_bench.py')
MODES = ('inline', 'threaded', 'threaded_hw')
GEOMETRY = ('open', 'floor', 'room')
FACTORS = ('mode', 'geometry', 'bursts', 'per_burst', 'spacing_mm', 'steps_per_call')
TICKS = 96
WARMUP = 12


def matrix(quick=False):
    # All contrasts use the same 96 physical ticks, irrespective of grouping.
    cases = set()
    for steps in (1, 2):
        for geometry in range(3):
            for bursts in ((2,) if quick else (1, 2, 4, 6)):
                cases.add((2, geometry, bursts, 1000, 36, steps))
            if not quick:
                for spacing in (4, 18, 50):
                    cases.add((2, geometry, 2, 1000, spacing, steps))
        for mode in (0, 1):
            cases.add((mode, 1, 2, 1000, 36, steps))
        for count in ((0,) if quick else (0, 250, 500)):
            cases.add((2, 0, 2, count, 36, steps))
    return sorted(cases)


def run_batch(exe, cases, seed, start):
    order = cases.copy()
    random.Random(seed).shuffle(order)
    config = dict(enumerate(order, start))
    lines = [' '.join(map(str, (number, *case, TICKS, seed))) for number, case in config.items()]
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith('CRYO_PHYSX_')}
    run = subprocess.run([str(exe)], cwd=exe.parent, input='\n'.join(lines)+'\n',
                         text=True, capture_output=True, timeout=180, env=env)
    if run.returncode:
        raise RuntimeError(f'SDK test failed ({run.returncode})\n{run.stderr[-700:]}')
    records = defaultdict(list)
    for raw in csv.DictReader(run.stdout.splitlines()):
        data = {k: float(v) if k in ('min_y', 'max_y') else int(v) for k, v in raw.items()}
        key = data['case']
        mode, geo, bursts, count, spacing, steps = config[key]
        row = dict(zip(FACTORS, (MODES[mode], GEOMETRY[geo], bursts, count, spacing, steps)))
        row.update(seed=seed, **data)
        row['cost_us'] = row['simulate_us'] + row['gap_us'] + row['fetch_us']
        records[key].append(row)
    if set(records) != set(config):
        raise ValueError('Missing cases')
    for key, (_, geo, bursts, count, _, steps) in config.items():
        rows = records[key]
        if [r['tick'] for r in rows] != list(range(steps, TICKS+1, steps)):
            raise ValueError(f'Case {key} has missing or repeated ticks')
        if any(r['steps'] != steps or r['completed_steps'] != steps or
               r['particles'] != bursts*count or r['flags'] & ~24 or
               not 0 <= r['static_hits'] <= r['particles'] or
               not 0 <= r['cost_us'] < 10_000_000 for r in rows):
            raise ValueError(f'Invalid counts or timings in case {key}')
        if any(r['static_hits'] for r in rows) != bool(geo and count):
            raise ValueError(f'Unexpected contact flags in case {key}')
        if count and not geo and rows[-1]['max_y'] >= 0:
            raise ValueError(f'Open control did not fall in case {key}')
        if count and len({r['max_y'] for r in rows if r['tick'] > WARMUP}) < 8:
            raise ValueError(f'Stationary particle bounds in case {key}')
        if geo and any(r['outside'] > r['particles'] * .01 for r in rows):
            raise ValueError(f'More than 1% of particles escaped the fixture in case {key}')
    return [r for group in records.values() for r in group]


def summarize(rows):
    groups = defaultdict(list)
    for r in rows:
        groups[tuple(r[k] for k in FACTORS)].append(r)
    for key, group in sorted(groups.items()):
        kept = [r for r in group if r['tick'] > WARMUP]
        def avg(field):
            return round(stats.mean(r[field] for r in kept)/1000, 4)
        def quantile(field, fraction):
            times = sorted(r[field] for r in kept)
            return round(times[math.ceil(fraction*len(times))-1]/1000, 4)
        result = dict(zip(FACTORS, key))
        means = [stats.mean(r['cost_us'] for r in kept if r['seed'] == seed)/1000
                 for seed in sorted(set(r['seed'] for r in kept))]
        result.update(repeats=len(means), calls=len(kept),
                      mean_ms=avg('cost_us'), median_ms=quantile('cost_us', .5),
                      p95_ms=quantile('cost_us', .95), max_ms=quantile('cost_us', 1),
                      low_run_ms=round(min(means), 4), high_run_ms=round(max(means), 4),
                      mean_sim_ms=avg('simulate_us'), mean_fetch_ms=avg('fetch_us'),
                      max_fetch_ms=quantile('fetch_us', 1),
                      fetch_ge25=sum(r['fetch_us'] >= 25000 for r in kept),
                      over_budget=sum(r['cost_us']*60 > 1_000_000 for r in kept),
                      observe_ms=avg('observe_us'),
                      mean_static_flags=round(stats.mean(r['static_hits'] for r in kept), 1),
                      max_outside=max(r['outside'] for r in group),
                      early_max_ms=max(r['cost_us'] for r in group if r['tick'] <= WARMUP)/1000,
                      stale_dispatch=sum(r['dispatch_steps'] != r['completed_steps'] for r in group))
        yield result


def save(path, rows):
    with path.open('x', newline='', encoding='ascii') as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--quick', action='store_true', help='one seed, subset of cases')
    parser.add_argument('--out', type=Path, help='new output directory')
    args = parser.parse_args()
    folder = args.out or ROOT / 'bench-results' / datetime.now().strftime('%Y%m%d-%H%M%S')
    folder.mkdir(parents=True, exist_ok=False)
    cases = matrix(args.quick)
    seeds = [137] if args.quick else [137, 839, 2026]
    rows = []
    with tempfile.TemporaryDirectory(prefix='Cryostasis-physx-') as work:
        d = Path(work)
        for name in SOURCES:
            shutil.copyfile(ROOT/name, d/name)
        subprocess.run(['cmd.exe', '/d', '/c', 'build.cmd', 'benchmark'], cwd=d,
                       timeout=90, check=True)
        with (folder/'sources.txt').open('x', encoding='ascii') as file:
            for name in (*SOURCES, 'spark_bench.exe'):
                print(hashlib.sha256((d/name).read_bytes()).hexdigest(), name, file=file)
        for i, seed in enumerate(seeds):
            print(f'Running {len(cases)} scenes with seed {seed}', flush=True)
            batch = run_batch(d/'spark_bench.exe', cases, seed, i*len(cases)+1)
            rows.extend(batch)
            print(f'Validated {len(batch)} completed calls', flush=True)
    summary = list(summarize(rows))
    save(folder/'calls.csv', rows)
    save(folder/'summary.csv', summary)
    print(f'{len(summary)} configurations, {len(seeds)} repeats, {len(rows)} calls\n{folder}')


if __name__ == '__main__':
    main()
