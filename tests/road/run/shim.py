import re, pathlib as p, json,os,shutil
src=p.Path("engine/src")
gl=p.Path(os.environ.get("GL_HEADERS","../toolchain/ziglang/lib/libc/include/any-windows-any"))
files=[f for f in sorted((src/"core").glob("*.c")) if not f.name.startswith(("net","replay"))]+sorted((src/"gfx").glob("*.c"))+[p.Path("engine/tests/road/lab.c")]
names=sorted(set(re.findall(r'\b(gl[A-Z]\w*)\s*\(', "\n".join(x.read_text() for x in files))))
p.Path("shim/GL").mkdir(parents=True,exist_ok=True)
p.Path("shim/KHR").mkdir(parents=True,exist_ok=True)
shutil.copy(gl/"KHR/khrplatform.h","shim/KHR/")
data=(gl/"GL/glcorearb.h").read_text()
names=[n for n in names if 'PFN'+n.upper()+'PROC' in data]
p.Path("shim/GL/glcorearb.h").write_text(data+'\nextern void *gl_table[%d];\n'%len(names)+'\n'.join('#define %s ((PFN%sPROC)gl_table[%d])'%(n,n.upper(),k) for k,n in enumerate(names))+'\n')
p.Path("shim.c").write_text('__declspec(dllexport) void *gl_table[%d];\n'%len(names))
p.Path("names.json").write_text(json.dumps(names))
p.Path("inputs.rsp").write_text(' '.join(str(f) for f in files))
