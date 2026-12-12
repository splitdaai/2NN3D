from check import left,right,compare,Path,Mesh,byref
import csv
from statistics import median
from time import perf_counter_ns

def timed(lib,data,reps):
    mesh=Mesh()
    start=perf_counter_ns()
    for _ in range(reps):
        status=lib.mesh_cpu_parse_obj_buffer(byref(mesh),data,len(data))
        assert status==0
        lib.mesh_cpu_deinit(byref(mesh))
    return (perf_counter_ns()-start)*1e-6/reps

def grid(n):
    v=['vn 0 1 0']+[f'v {x} 0 {z}' for z in range(n) for x in range(n)]
    for z in range(n-1):
        for x in range(n-1):
            k=1+z*n+x
            v.append(f'f {k}//1 {k+n}//1 {k+n+1}//1 {k+1}//1')
    return ('\n'.join(v)+'\n').encode()

cases=[(f.name,f.read_bytes(),20) for f in Path('engine/examples/rover/assets').rglob('*.obj')]
cases.extend([(str(n)+'x'+str(n),grid(n),reps) for n,reps in [(8,20),(32,5),(72,1)]])
with open('pairs.csv','w',newline='') as file:
    out=csv.writer(file)
    out.writerow(('asset','batch','repetitions','stock_ms','patched_ms'))
    for name,data,reps in cases:
        status,vertices,indices=compare(name,data)
        assert status==0
        if 'x' in name:
            n=int(name.split('x')[0])
            assert len(vertices)==n*n*32 and len(indices)==(n-1)**2*6*4
        for lib in left,right:timed(lib,data,2)
        a,b=[],[]
        for i in range(32):
            order=(left,right) if i%2==0 else (right,left)
            times={lib:timed(lib,data,reps) for lib in order}
            a.append(times[left]); b.append(times[right])
            out.writerow((name,i,reps,a[-1],b[-1]))
        print(name,'stock ms',round(median(a),5),'new ms',round(median(b),5),
              'ratio',round(median(a)/median(b),3),'faster batches',sum(y<x for x,y in zip(a,b)))

