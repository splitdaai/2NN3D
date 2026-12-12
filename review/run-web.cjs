const {chromium}=require('playwright')
const fs=require('fs'),path=require('path'),http=require('http')
const root=path.resolve(process.argv[2]),name=process.argv[3]||path.basename(root)
const server=http.createServer((req,res)=>{
 const loc=path.resolve(root,'.'+req.url.split('?')[0])
 if(!loc.startsWith(root+path.sep)||!fs.existsSync(loc)||!fs.statSync(loc).isFile()){res.writeHead(404);return res.end()}
 let buf=fs.readFileSync(loc)
 let type=path.extname(loc)
 res.setHeader('Content-Type',({'.html':'text/html; charset=utf-8','.js':'application/javascript','.wasm':'application/wasm'})[type]||'application/octet-stream')
 if(type==='.html'){
 let str=buf.toString().replace('<head>','<head><link rel=icon href="data:,">')
 if(loc.endsWith('rover.html'))str=str.replace(/<script[^>]*src=["']?rover\.js/i, s=>'<script>Module.arguments=["--self-test"]</script>'+s)
 buf=Buffer.from(str)}
 res.end(buf)
})
;(async()=>{
 await new Promise(r=>server.listen(0,'127.0.0.1',r))
 const browser=await chromium.launch({channel:'chrome',headless:true,args:['--enable-webgl']})
 try{
 console.log('Chrome',browser.version())
 const cases=[['gpu','/tests/gpu/nn3d_gpu_test.html?strict=1'],['rover','/examples/rover/rover.html'],['gray','/examples/rover/rover.html?grayscale=1']]
 for(const [key,url] of cases){
 if(!fs.existsSync(root+url.split('?')[0])){console.log('skipped',key);continue}
 let page=await browser.newPage({viewport:{width:1280,height:900}}),logs=[],errors=[]
 let done
 let final=new Promise(r=>{done=r})
 page.on('console',m=>{let t=m.text();logs.push(t);if(/PASS renderer checks|self-test ok/.test(t))done(true);if(/FAIL renderer checks|self-test failed|Aborted|RuntimeError/.test(t))done(false)})
 page.on('pageerror',e=>{errors.push(e.message);done(false)})
 await page.goto('http://127.0.0.1:'+server.address().port+url)
 let timeout
 const ok=await Promise.race([final,new Promise(r=>{timeout=setTimeout(()=>r(false),18000)})]);clearTimeout(timeout)
 const ver=await page.evaluate(()=>({args:window.Module?.arguments,results:document.querySelector('#results')?.innerText,canvas:document.querySelector('canvas')?.width}))
 const report=ver.results||logs.join('\n')
 console.log(key,ok,JSON.stringify(ver.args),report.slice(-1050),errors)
 if(key==='gpu'&&ok)await page.locator('#preview').screenshot({path:name+'-preview.png'})
 fs.writeFileSync(name+'-'+key+'.json',JSON.stringify({ok,logs,errors,...ver},null,2))
 if(!ok||errors.length)process.exitCode=1
 await page.close()
 }
 }finally{await browser.close();server.close()}
})().catch(e=>{console.error(e);server.close();process.exitCode=1})
