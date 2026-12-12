const fs=require('node:fs')
process.chdir(__dirname)
const bytes=Buffer.alloc(36)
bytes.writeFloatLE(1,12);bytes.writeFloatLE(1,28)
const source={asset:{version:"2.0"},scenes:[{nodes:[1]}],scene:0,nodes:[{mesh:0,translation:[0,1,-3]},{children:[0],translation:[2,0,0]}],meshes:[{primitives:[{attributes:{POSITION:0}}]}],buffers:[{uri:"data:application/octet-stream;base64,"+bytes.toString("base64"),byteLength:36}],bufferViews:[{buffer:0,byteLength:36}],accessors:[{bufferView:0,type:"VEC3",componentType:5126,count:3,min:[0,0,0],max:[1,1,0]}]}
function save(name){fs.writeFileSync(name+'.gltf',JSON.stringify(source))}
save('small')
source.buffers[0].uri="small.bin"
fs.writeFileSync("small.bin",bytes);save('external')
source.accessors[0].count=4;save('overflow')
source.accessors[0].count=3;source.buffers[0].uri='absent.bin';save('missing')
source.nodes[0].children=[1];save('cycle')
const buf=Buffer.alloc(128)
bytes.copy(buf)
for(let i=0;i<3;i++)buf.writeFloatLE(1,48+16*i)
buf.writeFloatLE(1,100);buf.writeFloatLE(2,116)
source.buffers=[{uri:'data:application/octet-stream;base64,'+buf.toString('base64'),byteLength:128}]
source.nodes=[{mesh:0,skin:0},{name:'joint'}]
source.scenes=[{nodes:[0,1]}]
source.skins=[{joints:[1]}]
source.meshes[0].primitives[0].attributes={POSITION:0,JOINTS_0:1,WEIGHTS_0:2}
for(let [off,len,type,componentType,count] of [[36,12,'VEC4',5121,3],[48,48,'VEC4',5126,3],[96,8,'SCALAR',5126,2],[104,24,'VEC3',5126,2]]){
 source.accessors.push({bufferView:source.bufferViews.length,type,componentType,count})
 source.bufferViews.push({buffer:0,byteOffset:off,byteLength:len})
}
source.accessors[3].min=[0];source.accessors[3].max=[1]
source.animations=['LINEAR','STEP'].map(interpolation=>({channels:[{sampler:0,target:{node:1,path:'translation'}}],samplers:[{input:3,output:4,interpolation}]}))
save('joint')
