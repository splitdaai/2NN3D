import { camera, createScene } from './scenes.mjs';
import { driveScene } from './drive.mjs';

export async function workload(name, aspect) {
    if (name !== 'orbit') return createScene(name, aspect);
    const response = await fetch('./orbit.bin');
    if (!response.ok) throw Error('Generate the drive with node orbit.mjs before running');
    return driveScene(await response.arrayBuffer(), aspect, camera);
}

const canvas = document.querySelector('canvas');
const options = {alpha:false, antialias:false, depth:true, stencil:false, preserveDrawingBuffer:false};
const nextFrame = () => new Promise(resolve => requestAnimationFrame(resolve));

export async function start({name, engine, width, height}) {
    const began = performance.now();
    canvas.width = width;
    canvas.height = height;
    const gl = canvas.getContext('webgl2', options);
    if (!gl) throw Error('WebGL 2 required');
    const {setup} = await import(new URL(engine + '.js', import.meta.url).href);
    const w = await workload(name, width/height);
    const expected = w.batches.reduce((n,b) => n+b.indices.length*b.data.length/24,0);
    const draw = await setup(canvas, gl, w, engine === 'stream');
    const pixel = new Uint8Array(4);
    const drain = () => gl.readPixels(0,0,1,1,gl.RGBA,gl.UNSIGNED_BYTE,pixel);
    const render = frame => { w.update(frame); draw(); };
    render(0);
    drain();
    const startup = performance.now() - began;
    const debug = gl.getExtension('WEBGL_debug_renderer_info');
    const gpu = debug ? gl.getParameter(debug.UNMASKED_RENDERER_WEBGL) : gl.getParameter(gl.RENDERER);
    const timer = gl.getExtension('EXT_disjoint_timer_query_webgl2');
    const timed = timer && gl.getQuery(timer.TIME_ELAPSED_EXT, timer.QUERY_COUNTER_BITS_EXT) > 0;
    function check() {
        const error = gl.getError();
        if (error || gl.isContextLost() || gl.drawingBufferWidth !== width ||
            gl.drawingBufferHeight !== height || gl.getParameter(gl.SAMPLES))
            throw Error('Lost context, wrong target or GL error ' + error);
    }
    check();

    // Measure isolated CPU submission and completion throughput independently. A single
    // blocking pixel read per group bounds queued work, never counted as GPU timer time.
    window.measure = async (groups, size, warmup) => {
        for (let i=0; i<warmup; ++i) render(i);
        drain();
        const submit = [], update = [], wall = [], gpuMs = [];
        const queries = timed ? Array.from({length:groups}, () => gl.createQuery()) : [];
        if (timed) gl.getParameter(timer.GPU_DISJOINT_EXT);
        for (let g=0; g<groups; ++g) {
            const query = queries[g];
            const frame = g*size;
            if (query) gl.beginQuery(timer.TIME_ELAPSED_EXT,query);
            const start = performance.now();
            w.update(frame);
            const ready = performance.now();
            draw();
            const sent = performance.now();
            for (let i=1; i<size; ++i) render(frame+i);
            if (query) gl.endQuery(timer.TIME_ELAPSED_EXT);
            drain();
            wall.push((performance.now()-start)/size);
            update.push(ready-start);
            submit.push(sent-ready);
        }
        check();
        if (timed) {
            // Yield after the entire sequence to avoid idling the GPU between groups.
            const deadline = performance.now()+3000;
            do { await new Promise(r => setTimeout(r, 0)); }
            while (!gl.getQueryParameter(queries.at(-1), gl.QUERY_RESULT_AVAILABLE)
                   && performance.now()<deadline && !gl.isContextLost());
            const disjoint = gl.getParameter(timer.GPU_DISJOINT_EXT);
            for (const query of queries) {
                if (!disjoint && gl.getQueryParameter(query, gl.QUERY_RESULT_AVAILABLE)) {
                    const ns = gl.getQueryParameter(query, gl.QUERY_RESULT);
                    if (ns > 0) gpuMs.push(ns / 1e6 / size);
                }
                gl.deleteQuery(query);
            }
        }
        check();
        return {submit, update, wall, gpuMs};
    };
    // One update and draw per animation callback. Never drain or read query results in
    // the timed loop. The callback gap includes browser scheduling, not just GPU work.
    window.pacing = async count => {
        const raf = [], frameCpu = [], frameGaps = [], frameGpu = [];
        const queries = timed ? Array.from({length:count}, () => gl.createQuery()) : [];
        let hidden = document.hidden;
        const interrupted = () => { hidden = true; };
        document.addEventListener('visibilitychange', interrupted);
        try {
            if (timed) gl.getParameter(timer.GPU_DISJOINT_EXT);
            let stamp = await nextFrame();
            let began = performance.now();
            for (let i=0; i<count; ++i) {
                const q = queries[i];
                if (q) gl.beginQuery(timer.TIME_ELAPSED_EXT, q);
                const start = performance.now();
                render(i);
                frameCpu.push(performance.now() - start);
                if (q) gl.endQuery(timer.TIME_ELAPSED_EXT);
                const next = await nextFrame();
                const now = performance.now();
                raf.push(next - stamp);
                frameGaps.push(now - began);
                stamp = next;
                began = now;
            }
            drain();
            check();
            if (hidden) throw Error('Hidden tab during frame pacing');
            if (timed) {
                const deadline = performance.now()+3000;
                while (!gl.getQueryParameter(queries.at(-1), gl.QUERY_RESULT_AVAILABLE)
                       && performance.now()<deadline && !gl.isContextLost())
                    await new Promise(r => setTimeout(r, 1));
                const disjoint = gl.getParameter(timer.GPU_DISJOINT_EXT);
                for (const q of queries) {
                    const valid = !disjoint && gl.getQueryParameter(q, gl.QUERY_RESULT_AVAILABLE);
                    const ns = valid ? gl.getQueryParameter(q, gl.QUERY_RESULT) : 0;
                    frameGpu.push(ns > 0 ? ns / 1e6 : null);
                }
            }
            check();
            return {raf, frameGaps, frameCpu, frameGpu};
        } finally {
            document.removeEventListener('visibilitychange', interrupted);
            for (const q of queries) gl.deleteQuery(q);
        }
    };
    let inputFrame = 0;
    window.latency = [];
    window.addEventListener('keydown', event => {
        if (event.key === 'ArrowRight') requestAnimationFrame(() => {
            render(inputFrame += 30);
            drain();
            window.latency.push(performance.now()-event.timeStamp);
        });
    });

    // Install instrumentation only after timings to count actual GL work independently.
    window.audit = frame => {
        let triangles = 0, uploads = 0, draws = 0;
        const hooks = {
            drawArrays: (mode,first,n) => { draws++; triangles += n/3; },
            drawArraysInstanced: (mode,first,n,count) => { draws++; triangles += n*count/3; },
            drawElementsInstanced: (mode,n,type,off,count) => { draws++; triangles += n*count/3; },
            drawElements: (mode,n) => { draws++; triangles += n/3; },
            bufferData: (target,data,usage,off,len) => {
                if (target===gl.ARRAY_BUFFER && typeof data!=='number')
                    uploads += len ? len*data.BYTES_PER_ELEMENT : data.byteLength;
            },
            bufferSubData: (target,off,data,src,len) => {
                if (target===gl.ARRAY_BUFFER) uploads += len ? len*data.BYTES_PER_ELEMENT : data.byteLength;
            }
        };
        for (const [name,hook] of Object.entries(hooks)) {
            const fn = gl[name];
            gl[name] = function(...args) { hook(...args); return fn.apply(this,args); };
        }
        render(frame);
        for (const name of Object.keys(hooks)) delete gl[name];
        check();
        if (triangles !== expected) throw Error('Submitted ' + triangles + ' of ' + expected + ' triangles');
        return {triangles, draws, uploads, png:canvas.toDataURL()};
    };
    return {gpu, startup, timer:!!timed, expected,
            wasmBytes:window.wasmBytes || 0, isolated:crossOriginIsolated};
}
