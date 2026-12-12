// Run from the repository root. Keep build products outside the source files.
const fs=require('node:fs'),path=require('node:path')
if(!fs.existsSync('src/core/asset.c'))throw Error('Run from the repository root')
const dst=process.argv[2]||'road-run'
fs.mkdirSync(dst)
for(const dir of ['include','src','third_party','tests/assets/road']){
 fs.cpSync(dir,path.join(dst,'engine',dir),{recursive:true})
}
fs.mkdirSync(path.join(dst,'engine/tests/road'),{recursive:true})
fs.copyFileSync('tests/road/lab.c',path.join(dst,'engine/tests/road/lab.c'))
fs.cpSync(__dirname,dst,{recursive:true})
console.log('Ready in '+dst)
