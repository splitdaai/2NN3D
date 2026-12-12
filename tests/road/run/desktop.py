import ctypes as c,sys,json,pathlib as p
sys.path.insert(0,'deps')
import glfw
assert glfw.init()
glfw.window_hint(glfw.VISIBLE,0)
glfw.window_hint(glfw.CONTEXT_VERSION_MAJOR,3)
glfw.window_hint(glfw.CONTEXT_VERSION_MINOR,3)
glfw.window_hint(glfw.OPENGL_PROFILE,glfw.OPENGL_CORE_PROFILE)
w=glfw.create_window(800,450,'2NN3D',None,None)
assert w
glfw.make_context_current(w)
dll=c.CDLL(str(p.Path("desktop.dll").resolve()))
names=json.load(open("names.json"))
table=(c.c_void_p*len(names)).in_dll(dll,'gl_table')
for i,n in enumerate(names):
 table[i]=glfw.get_proc_address(n)
 assert table[i],n
assert dll.start_lab()==0
# Match the browser's initial materials page before recording the first case.
assert dll.frame(5,0,c.c_float(.9))==0
out=p.Path("evidence")
out.mkdir(exist_ok=True)
results={}
for i,j in json.load(open("cases.json")):
 assert dll.frame(i,j,c.c_float(.9))==0
 data=(c.c_ubyte*(800*450*4))()
 dll.readback(data)
 key=f"{i}-{j}"
 (out/f"gl-{key}.rgba").write_bytes(bytes(data))
 results[key]=[dll.metric(k) for k in range(6)]
 print(key,results[key])
(out/"desktop.json").write_text(json.dumps(results,indent=2))
dll.stop_lab()
glfw.destroy_window(w)
glfw.terminate()
