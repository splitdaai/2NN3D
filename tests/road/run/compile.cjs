const {execFileSync}=require('node:child_process'),fs=require('node:fs')
fs.mkdirSync('web',{recursive:true})
const root='engine/'
const sources=['core','gfx'].flatMap(d=>fs.readdirSync(root+'src/'+d).filter(f=>f.endsWith('.c')&&!/^(net|replay)/.test(f)).map(f=>root+'src/'+d+'/'+f))
const flags=['-O2','-std=c11','-ffp-contract=off','-DNDEBUG','-DNN3D_PIPELINE=1',...['include','third_party','src/core','src/gfx'].map(d=>'-I'+root+d)]
const files=[...sources,'engine/tests/road/lab.c']
execFileSync(process.env.EMCC||'emcc',[...flags,'-Wall','-Wextra','-Wconversion','-Wshadow','-Werror','-fsyntax-only',...files.slice(-1),root+'src/gfx/pipeline_gpu.c'],{stdio:'inherit',shell:process.platform==='win32'})
execFileSync(process.env.EMCC||'emcc',[...flags,...files,root+'third_party/stb_image.c',root+'third_party/cgltf.c','--no-entry','-sMODULARIZE=1','-sEXPORT_NAME=Engine','-sMIN_WEBGL_VERSION=2','-sMAX_WEBGL_VERSION=2','-sALLOW_MEMORY_GROWTH=1','-sSTACK_SIZE=4194304','-sENVIRONMENT=web','-sEXPORTED_FUNCTIONS=_malloc,_free','-sEXPORTED_RUNTIME_METHODS=HEAPU8',...['Signal','RiggedSimple'].flatMap(x=>['--preload-file',root+'tests/assets/road/'+x+'.glb@/assets/'+x+'.glb']),'-o','web/lab.js'],{stdio:'inherit',shell:process.platform==='win32'})
