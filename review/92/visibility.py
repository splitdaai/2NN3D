import random,ctypes as c,math,statistics as stats,time,csv
from pathlib import Path
random.seed(2213)
def dll(name):
    lib=c.CDLL(str(Path(name+'.dll').resolve()))
    fn=lib.batch
    fn.argtypes=[c.c_void_p,c.c_size_t,c.c_void_p,c.c_size_t]
    fn.restype=c.c_size_t
    return fn
stock,new=dll('original'),dll('engine')
u=random.uniform
# Column-major transforms, perspective followed by an affine pose with independent scales.
def fixture(mode):
    if mode=='arbitrary': return [u(-50,50) for _ in range(16)]+[u(-1,10)]
    angle=u(-math.pi,math.pi)
    s,t=math.sin(angle),math.cos(angle)
    a,b,d=u(.1,4),u(.1,4),u(.1,4)
    w=u(1,60)
    x,y=u(-.9,.9)*w,u(-.9,.9)*w
    r=u(0,2)
    if mode=='outside': x=w*u(2,3)+12
    if mode=='mixed':
        w=u(-20,120)
        x,y=u(-80,80),u(-80,80)
    if mode=='identity':
        return [1,0,0,0,0,1,0,0,0,0,1,0,*[random.choice([-2,-1,0,1,2]) for _ in range(3)],1,random.choice([0,.5,1])]
    return [a*t,0,a*s*1.002,a*s, 0,b,0,0, d*s,0,-d*t*1.002,-d*t, x,y,w*1.002-.2002,w,r]
N=65536
with open('visibility.csv','w',newline='') as fp:
    writer=csv.writer(fp);writer.writerow(['case','round','stock_ns','new_ns'])
    for mode in ['arbitrary','identity','inside','outside','mixed']:
        qs=(c.c_float*(17*N))(*(v for i in range(N) for v in fixture(mode)))
        ref,flags=c.create_string_buffer(N),c.create_string_buffer(N)
        expected=stock(qs,N,ref,1)
        assert expected==new(qs,N,flags,1) and flags.raw==ref.raw
        print(mode,'matched',N,'visible',expected)
        if mode in ['arbitrary','identity']:continue
        times=[[],[]]
        for k in range(24):
            for i in [k%2,1-k%2]:
                start=time.perf_counter_ns()
                count=(stock,new)[i](qs,N,flags,8)
                elapsed=time.perf_counter_ns()-start
                assert count==expected*8
                times[i].append(elapsed/(N*8))
            writer.writerow([mode,k,times[0][-1],times[1][-1]])
        a,b=map(stats.median,times)
        print('medians ns',a,b,'ratio',a/b,'wins',sum(y<x for x,y in zip(*times)))
