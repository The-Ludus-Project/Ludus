"""PROBE ONLY: how often does the bindings save fail on this host, and for how long?"""
import json, os, subprocess, sys, tempfile, time, collections, multiprocessing
from pathlib import Path
ROOT=Path(__file__).resolve().parent; sys.path.insert(0,str(ROOT/'scripts/python'))
from ludus_tools import render_graph_bindings as bindings, render_graph_build as build
def stage(root):
    src=ROOT/'tests/sdk_consumer/rg2/offscreen'
    def put(rel,data): p=root/rel; p.parent.mkdir(parents=True,exist_ok=True); p.write_bytes(data)
    put('ludus.project.json',json.dumps({"version":1,"name":"bindings","provider":"cmake","source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}}).encode())
    for f in ('graphs/Main','graphs/Menu'):
        for n in ('rasterize.lurender.json','main.lurender.json','main_shaders/color.slang','main_shaders/depth.slang','main_shaders/geometry.slang'): put(f'{f}/{n}',(src/n).read_bytes())
        put(f'{f}/main.lushader.json',(src/'main.lushader.json.in').read_bytes().replace(b'@RG2_TEST_PROFILES@',b'["metal", "wgsl"]'))
    w=(ROOT/'tests/fixtures/first_play/first-play.world.json').read_bytes(); put('worlds/title.world.json',w); put('worlds/arena.world.json',w)
def worker(a):
    index,seconds,mode=a; out=collections.Counter(); first={}; waits=[]
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
        root=Path(d).resolve(); stage(root); target=root/bindings.FILE_NAME
        doc=bindings.describe(root); proposal=doc.get('proposal') or doc.get('bindings'); data=json.dumps(proposal).encode()
        end=time.monotonic()+seconds; env=dict(os.environ,PYTHONPATH=str(ROOT/'scripts/python'),PYTHONDONTWRITEBYTECODE='1')
        while time.monotonic()<end:
            target.write_bytes(data+b'\n'*(out['runs']%7)); target.read_bytes(); out['runs']+=1
            if mode=='cli':
                r=subprocess.run([sys.executable,'-m','ludus_tools','--json','render-graph','save-bindings','--project='+str(root)],input=data,capture_output=True,env=env)
                if r.returncode: out['failed']+=1; first.setdefault((r.stdout+r.stderr).decode()[:400],out['runs'])
            else:
                started=time.perf_counter()
                while True:
                    try: build.atomic(target,data); break
                    except OSError as error:
                        if not out[('x',out['runs'])]: out['failed']+=1
                        out[('x',out['runs'])]+=1; first.setdefault(str(error)[:200],out['runs']); time.sleep(0.002)
                        if time.perf_counter()-started>5: out['stuck']+=1; break
                if out[('x',out['runs'])]: waits.append(round((time.perf_counter()-started)*1000,1))
    return mode,out['runs'],out['failed'],out['stuck'],sorted(waits)[-8:],first
if __name__=='__main__':
    with tempfile.TemporaryDirectory() as d:
        r=Path(d).resolve(); stage(r); print('describe keys',list(bindings.describe(r)))
    s=float(sys.argv[1]); 
    with multiprocessing.Pool(6) as pool:
        for row in pool.map(worker,[(i,s,'cli' if i<3 else 'atomic') for i in range(6)]): print('PROBE',row,flush=True)
