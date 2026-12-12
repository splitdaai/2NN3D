const fs=require('node:fs'),validator=require(process.env.VALIDATOR_PATH||'gltf-validator')
;(async()=>{
 const results={}
 for(let file of ['Signal.glb','RiggedSimple.glb','joint.gltf','small.gltf','mixed.gltf','first-scene.gltf']){
 const report=await validator.validateBytes(new Uint8Array(fs.readFileSync('engine/tests/assets/road/'+file)),{uri:file})
 results[file]=report.issues
 console.log(file,report.issues.numErrors,'errors',report.issues.numWarnings,'warnings')
 if(report.issues.numErrors)process.exitCode=1
 }
 fs.mkdirSync('evidence',{recursive:true})
 fs.writeFileSync('evidence/validation.json',JSON.stringify(results,null,2))
})()
