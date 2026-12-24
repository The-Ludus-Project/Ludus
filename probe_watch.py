"""PROBE ONLY: does a QFileSystemWatcher on the project make the atomic replace fail?"""
import collections, multiprocessing, sys, tempfile, time
from pathlib import Path
ROOT=Path(__file__).resolve().parent; sys.path.insert(0,str(ROOT/'scripts/python'))
from ludus_tools import render_graph_build as build
def worker(a):
    mode,seconds=a
    from PySide6.QtCore import QCoreApplication, QFileSystemWatcher, qVersion
    app=QCoreApplication([]); out=collections.Counter(); first={}; waits=[]
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
        root=Path(d).resolve(); target=root/'ludus.rendering.json'; data=b'{"version":1}'*40; target.write_bytes(data)
        w=None
        if mode!='none':
            w=QFileSystemWatcher([str(root).replace('\\','/')])
            if mode=='file': w.addPath(target.as_posix())
        end=time.monotonic()+seconds
        while time.monotonic()<end:
            target.write_bytes(data+b'\n'*(out['runs']%7)); out['runs']+=1; app.processEvents()
            if out['runs']%2: time.sleep(0.01)
            started=time.perf_counter(); failed=False
            while True:
                try: build.atomic(target,data); break
                except OSError as error:
                    if not failed: failed=True; out['failed']+=1
                    first.setdefault(f'{type(error).__name__} winerror {getattr(error,"winerror",None)}',out['runs']); time.sleep(0.001)
                    if time.perf_counter()-started>5: out['stuck']+=1; break
            if failed: waits.append(round((time.perf_counter()-started)*1000,1))
            app.processEvents()
            if mode=='file' and target.as_posix() not in w.files(): w.addPath(target.as_posix()); out['readded']+=1
    return qVersion(),mode,dict(out),'waits ms',sorted(waits)[-6:],first
if __name__=='__main__':
    with multiprocessing.Pool(6) as pool:
        for row in pool.imap(worker,[(m,float(sys.argv[1])) for m in ('file','file','dir','dir','none','none')]): print('PROBE',row,flush=True)
