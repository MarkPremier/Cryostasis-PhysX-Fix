"""RC10 native GPU trial. Builds and runs in isolation and never starts Cryostasis."""
import csv
import hashlib
import os
from pathlib import Path
import shutil
from statistics import mean, median
import subprocess
import tempfile
from datetime import datetime
from spark_bench import ROOT,save

# GPU trial, planes, bursts, particles, mm, repeats, background fluids, elapsed steps, seed
CASES = {
    'smoke': (1,0,1,64,36,1,0,1,137),
    'floor_256': (1,1,1,256,36,2,0,1,137),
    'floor_512': (1,1,2,512,36,2,1,2,137),
    'floor': (1,1,2,1000,36,3,3,2,137),
    'room': (1,2,2,1000,36,3,3,2,137),
    'dense': (1,2,2,1000,4,3,3,2,137),
    'overlap': (1,2,4,1000,4,3,3,2,137),
    'capped': (1,2,4,1000,4,3,3,3,839),
    'reuse': (1,2,2,1000,4,12,3,1,2026),
    'mixed': (1,1,4,1000,4,10,3,2,4019),
    'cpu_floor': (0,1,2,1000,36,3,3,2,137),
    'cpu_room': (0,2,2,1000,36,3,3,2,137),
    'cpu_dense': (0,2,2,1000,4,3,3,2,137),
    'cpu_overlap': (0,2,4,1000,4,3,3,2,137)
}
FILES=('physxloader_proxy.c','spark_bench.c','gpu_study.c','build.cmd','spark_bench.py','gpu_trials.py')


def run(exe,args):
    env={k:v for k,v in os.environ.items() if not k.upper().startswith('CRYO_PHYSX_')}
    result=subprocess.run([str(exe)],cwd=exe.parent,env=env,timeout=100,capture_output=True,
                          text=True,input=' '.join(map(str,args))+'\n')
    if result.returncode:
        raise RuntimeError(f'Native trial stopped {result.returncode} {result.stderr[-1000:]}')
    if result.stderr:
        print(result.stderr.strip(), flush=True)
    rows=[{k:float(v) if k=='rms_m' else int(v) for k,v in r.items()}
          for r in csv.DictReader(result.stdout.splitlines())]
    trial,geo,bursts,n,spacing,waves,bg,stride,seed=args
    steps=min(stride,2)
    for wave in range(waves):
        a=[r for r in rows if r['wave']==wave]
        if ([r['call'] for r in a]!=list(range(264//steps+65)) or a[-1]['live'] or
            max(r['live'] for r in a)!=n*bursts or max(r['gpu_live'] for r in a)!=trial*n*min(2,bursts)
            or any(r['contacts'] for r in a)!=bool(geo)
            or any(r['gpu_live']+r['cpu_live']!=r['live'] for r in a)):
            raise ValueError('Incomplete lifecycle or route mismatch')
    return rows


def main():
    folder=ROOT/'bench-results'/datetime.now().strftime('gpu-%Y%m%d-%H%M%S')
    folder.mkdir(parents=True,exist_ok=False)
    print(folder,flush=True)
    summary=[]
    with tempfile.TemporaryDirectory(prefix='Cryostasis-GPU-') as tmp:
        work=Path(tmp)
        for f in FILES:
            shutil.copyfile(ROOT/f,work/f)
        subprocess.run(['cmd.exe','/d','/c','build.cmd','gpu-study'],cwd=work,timeout=90,check=True)
        exe=work/'gpu_study.exe'
        with (folder/'sources.txt').open('x') as hashes:
            for f in (*FILES,exe.name):
                print(hashlib.sha256((work/f).read_bytes()).hexdigest(),f,file=hashes)
        for name,args in CASES.items():
            rows=run(exe,args)
            save(folder/(name+'.csv'),rows)
            trial,geo,bursts,n,spacing,waves,bg,stride,seed=args
            a=[r for r in rows if 28<=r['call']*min(stride,2)<168]
            peak=max(r['fetch_us'] for r in rows)
            summary.append(dict(name=name,calls=len(rows),waves=waves,bursts=bursts*waves,
                                gpu_bursts=trial*min(2,bursts)*waves,peak_gpu=max(r['gpu_fluids'] for r in rows),
                                peak_ms=peak/1000,steady_ms=mean(r['fetch_us'] for r in a)/1000,
                                onset_ms=median(r['fetch_us'] for r in rows if not r['call'])/1000,
                                rms_m=mean(r['rms_m'] for r in a),
                                contacts=mean(r['contacts']/r['live'] for r in a),
                                pool_mb=max(r['pool_peak'] for r in rows)/1048576))
            print(name,len(rows),peak,'us max',flush=True)
            if trial and peak>=75000:
                raise RuntimeError('Stopping after a slow GPU fetch')
    save(folder/'summary.csv',summary)


if __name__=='__main__':
    main()
