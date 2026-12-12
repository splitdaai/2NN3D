from ctypes import CDLL, Structure, c_void_p, c_size_t, c_int, POINTER, byref, string_at, c_char_p
from pathlib import Path
from random import Random
from collections import Counter

class Mesh(Structure):
    _fields_=[('vertices',c_void_p),('indices',c_void_p),('vertex_count',c_size_t),('index_count',c_size_t)]

def library(name):
    lib=CDLL(str(Path(name+'.dll').resolve()))
    lib.mesh_cpu_parse_obj_buffer.argtypes=[POINTER(Mesh),c_char_p,c_size_t]
    lib.mesh_cpu_parse_obj_buffer.restype=c_int
    lib.mesh_cpu_deinit.argtypes=[POINTER(Mesh)]
    lib.mesh_cpu_deinit.restype=None
    return lib

def parse(lib,data):
    m=Mesh()
    status=lib.mesh_cpu_parse_obj_buffer(byref(m),data,len(data))
    try:
        if status:
            assert not (m.vertices or m.indices or m.vertex_count or m.index_count)
            return status,b'',b''
        return status,string_at(m.vertices,m.vertex_count*32),string_at(m.indices,m.index_count*4)
    finally:
        lib.mesh_cpu_deinit(byref(m))

left,right=library('original'),library('patched')
counts=Counter()
def compare(name,data):
    a,b=parse(left,data),parse(right,data)
    assert a==b,name
    counts[a[0]]+=1
    return a

for f in Path('engine/include').rglob('*.h'):
    assert f.read_bytes()==(Path('../original')/f.relative_to('engine')).read_bytes()
print('Unchanged public headers:',len(list(Path('engine/include').rglob('*.h'))))
for f in [*Path('engine/tests/fuzz/corpus/obj').glob('*.obj'),*Path('engine/examples/rover/assets').rglob('*.obj')]:
    compare(f,f.read_bytes())

rng=Random(42)
prefix=['v 0 0 0','v 1 0 0','v 1 0 1','v 0 0 1','vt 0 0','vt 1 1','vn 0 1 0','vn 0 -1 0']
for case in range(1000):
    lines=prefix.copy()
    for _ in range(rng.randint(1,25)):
        face=['f']
        for p in rng.sample(range(1,5),rng.choice((3,4))):
            tex,normal=rng.randint(1,2),rng.randint(1,2)
            face.append(str(p)+rng.choice(('',f'/{tex}',f'//{normal}',f'/{tex}/{normal}')))
        lines.append(' '.join(face))
    if case%7==0: lines.append(rng.choice(['f 1//3 2 3','f 5 2 1','f 1/3 2 3','f 0 1 2']))
    compare(case,'\n'.join(lines).encode())

# Fill the table, reuse variants after reaching capacity, then request one more.
base=b'v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 0 1\n'+b'vt 0 0\n'*8192
lines=[f'f 1/{i}/1 2//1 3//1\n'.encode() for i in range(1,8192)]
full=base+b''.join(lines[:8190])+lines[0]+lines[8189]
r=compare('full with reuse',full)
assert r[0]==0 and len(r[1])==8192*32
assert compare('over capacity',full+lines[8190])[0]==-4
compare('max position',b'v 0 0 0\n'*8192+b'vn 0 1 0\nf 8192//1 2//1 1//1\n')
compare('max normal',b'v 0 0 0\n'*3+b'vn 0 1 0\n'*8192+b'f 1//8192 2//1 3//1\n')
compare('flat capacity',b'v 0 0 0\nv 1 0 0\nv 0 1 0\n'+b'f 1 2 3\n'*2731)
print('Matching statuses and raw vertex/index buffers:',sum(counts.values()),dict(counts))

