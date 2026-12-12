const fs=require('node:fs'),server=require('./serve.cjs'),{chromium}=require(process.env.PLAYWRIGHT_PATH||'playwright')
const cases=require('./cases.json')
const out='evidence/'
function difference(a,b){
 let pixels=0,sum=0,over4=0,max=0
 for(let i=0;i<a.length;i+=4){
 let worst=0;for(let k=0;k<3;k++){const d=Math.abs(a[i+k]-b[i+k]);sum+=d;worst=Math.max(worst,d)}
 if(worst)pixels++;if(worst>4)over4++;max=Math.max(max,worst)
 }
 return {pixels,over4,max,mean:+(sum/(a.length*.75)).toFixed(5)}
}
;(async()=>{
 fs.mkdirSync(out,{recursive:true})
 await new Promise(r=>server.listen(0,'127.0.0.1',r))
 let browser
 try{
 browser=await chromium.launch({channel:'chrome',headless:true,args:['--enable-webgl']})
 const page=await browser.newPage({viewport:{width:1240,height:940}})
 page.on('console',m=>{if(!m.text().includes('ReadPixels'))console.log(m.text().slice(0,300))})
 page.on('pageerror',e=>console.log(e.message))
 await page.goto('http://127.0.0.1:'+server.address().port)
 await page.evaluate(async()=>{await window.ready})
 const res={chrome:browser.version(),device:await page.evaluate(()=>{let gl=document.querySelector('canvas').getContext('webgl2');let x=gl.getExtension('WEBGL_debug_renderer_info');return x?gl.getParameter(x.UNMASKED_RENDERER_WEBGL):gl.getParameter(gl.RENDERER)}),cases:{},variants:{}}
 await page.screenshot({path:out+'preview.png',fullPage:true})
 const raw={}
 for(let [i,v] of cases){
 let key=i+'-'+v
 let {pixels,png,metrics}=await page.evaluate(async([i,v])=>{
 let m=await window.ready;let rc=m._frame(i,v,.9);if(rc)throw Error('frame '+rc)
 let n=800*450*4,p=m._malloc(n);m._readback(p);let s=''
 for(let j=0;j<n;j+=16384)s+=String.fromCharCode(...m.HEAPU8.subarray(p+j,p+Math.min(j+16384,n)))
 m._free(p)
 return {pixels:btoa(s),png:document.querySelector('canvas').toDataURL().split(',')[1],metrics:Array.from({length:6},(_,i)=>m._metric(i))}
 },[i,v])
 fs.writeFileSync(out+'web-'+key+'.png',Buffer.from(png,'base64'))
 let a=raw[key]=Buffer.from(pixels,'base64'),gl=out+'gl-'+key+'.rgba'
 let row=res.cases[key]={metrics}
 if(fs.existsSync(gl)){
 const b=fs.readFileSync(gl);row.desktop=difference(a,b)
 if(i===3){
 const png=await page.evaluate(s=>{const c=document.createElement('canvas');c.width=800;c.height=450;const ctx=c.getContext('2d'),data=ctx.createImageData(800,450),bytes=Uint8Array.from(atob(s),x=>x.charCodeAt(0));for(let y=0;y<450;y++)data.data.set(bytes.subarray(3200*y,3200*(y+1)),3200*(449-y));ctx.putImageData(data,0,0);return c.toDataURL().split(',')[1]},b.toString('base64'))
 fs.writeFileSync(out+'desktop-'+key+'.png',Buffer.from(png,'base64'))
 }}
 if(v)res.variants[key]=difference(raw[i+'-0'],a)
 console.log(key,metrics,row.desktop?.mean,res.variants[key]?.pixels)
 }
 fs.writeFileSync(out+'comparison.json',JSON.stringify(res,null,2))
 console.log(res.device)
 function verify(frames,backend){
  for(const [a,b] of [['1-0','1-1'],['1-3','1-4'],['2-0','2-3'],['5-0','5-1']]){
   if(!frames[a].equals(frames[b]))throw Error(backend+' expected identical '+a+' and '+b)
  }
  if(frames['2-0'].equals(frames['2-2']))throw Error('Wind time had no effect')
  const samples=['4-5','4-6','4-7','4-8'].map(k=>frames[k][(225*800+400)*4])
  console.log(backend,'grey, double, zero, bright white',samples)
  let [grey,brighter,black,white]=samples
  if(Math.abs(grey-128)>1||brighter<=grey||black!==0||white<=grey||white>=255)throw Error('HDR calibration')
  if(frames['4-7'].some((x,i)=>i%4!==3&&x!==0))throw Error('Exposure zero was not black')
  res[backend+'Samples']=samples
 }
 verify(raw,'web')
 if(fs.existsSync(out+'desktop.json'))verify(Object.fromEntries(Object.keys(raw).map(k=>[k,fs.readFileSync(out+'gl-'+k+'.rgba')])),'desktop')
 if(res.cases['2-4'].metrics[2]<20000||res.cases['2-4'].metrics[0]>64)throw Error('Instance budget')
 for(let key of ['1-2','2-1','3-1','3-2','4-1','4-2','4-3','4-4','7-1'])if(!res.variants[key].pixels)throw Error('No visual change '+key)
 if(difference(raw['3-3'],raw['3-4']).pixels)throw Error('Planar receiver self-shadowed')
 if(res.cases['1-0'].metrics[1]>=res.cases['1-2'].metrics[1])throw Error('LOD did not save triangles')
 if(res.cases['4-3'].metrics[5]!==0)throw Error('Fallback was not selected')
 if(fs.existsSync(out+'desktop.json')){
 const desktop=JSON.parse(fs.readFileSync(out+'desktop.json'))
 for(const [key,x] of Object.entries(res.cases)){
 if(x.desktop.mean>.1||x.desktop.over4>360)throw Error('Cross-platform difference '+key)
 if(x.metrics.join()!=desktop[key].join())throw Error('Counter mismatch '+key)
 }}
 await page.evaluate(async()=>{let m=await window.ready;m._stop_lab()})
 fs.writeFileSync(out+'comparison.json',JSON.stringify(res,null,2))
 console.log('PASS',cases.length,'render cases')
 }finally{if(browser)await browser.close();server.close()}
})().catch(e=>{console.error(e);process.exitCode=1})
