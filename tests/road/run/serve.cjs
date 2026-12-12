const fs=require('node:fs'),http=require('node:http')
const server=module.exports=http.createServer((req,res)=>{
 let file=req.url.split('?')[0].slice(1)||'index.html'
 if(!['index.html','lab.js','lab.wasm','lab.data'].includes(file)){res.writeHead(404);return res.end()}
 res.setHeader('Content-Type',({'html':'text/html; charset=utf-8',js:'text/javascript',wasm:'application/wasm'})[file.split('.')[1]]||'application/octet-stream')
 res.end(fs.readFileSync(__dirname+'/web/'+file))
})
if(require.main===module)server.listen(4720,'127.0.0.1',()=>console.log('http://127.0.0.1:4720'))
