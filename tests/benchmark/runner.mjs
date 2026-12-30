import { GRIT_SIZE, checkSurface, verifyGrit } from './grit.mjs';
import { camera, createScene } from './scenes.mjs';
import { driveScene } from './drive.mjs';
import { pace } from './pacing.mjs';
import { shadowTest } from './build/shaders.mjs';
import { fullScene } from './full_scene.mjs';

export async function renderer(canvas, gl, scene, engine) {
    const {setup} = await import(new URL(engine + '.js', import.meta.url).href);
    const draw = await setup(canvas, gl, scene, engine === 'stream');
    return BENCH_FULL_SCENE ? fullScene(gl, scene, draw, shadowTest) : draw;
}

export async function workload(name, aspect) {
    if (name !== 'orbit') return createScene(name, aspect);
    const response = await fetch('./orbit.bin');
    if (!response.ok) throw Error('Generate the drive with node orbit.mjs before running');
    const scene = driveScene(await response.arrayBuffer(), aspect, camera);
    if (BENCH_TEXTURED) {
        const tile = await fetch('./grit.rgba');
        if (!tile.ok) throw Error('Missing terrain tile');
        scene.grit = new Uint8Array(await tile.arrayBuffer());
        if (scene.grit.length !== GRIT_SIZE * GRIT_SIZE * 4 ||
            !scene.grit.some((v,i) => i % 4 === 0 && v !== scene.grit[0]))
            throw Error('Expected a nonuniform terrain tile');
    }
    return scene;
}

const canvas = document.querySelector('canvas');
const options = {alpha:false, antialias:false, depth:true, stencil:false, preserveDrawingBuffer:false};

export async function start({name, engine, width, height}) {
    const began = performance.now();
    canvas.width = width;
    canvas.height = height;
    const gl = canvas.getContext('webgl2', options);
    if (!gl) throw Error('WebGL 2 required');
    const w = await workload(name, width/height);
    const geometry = w.batches.reduce((n,b) => n+b.indices.length*b.data.length/24,0);
    const expected = BENCH_FULL_SCENE ? 2*geometry+1 : geometry;
    const draw = await renderer(canvas, gl, w, engine);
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
    window.pacing = count => pace({count, timed, timer, gl, render, drain, check});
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
        const passes = BENCH_FULL_SCENE ? {shadow:0, lit:0, display:0} : null;
        let triangles = 0, uploads = 0, draws = 0;
        const surfaces = BENCH_TEXTURED && frame === 0 ? new Set() : null;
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
            gl[name] = function(...args) {
                const drawing = name.startsWith('draw');
                const pass = drawing && passes ? draw.pass() : null;
                if (surfaces && drawing && (!pass || pass === 'lit')) checkSurface(gl, surfaces, w);
                const before = triangles;
                hook(...args);
                if (pass) passes[pass] += triangles - before;
                return fn.apply(this,args);
            };
        }
        try {
            render(frame);
        } finally {
            for (const name of Object.keys(hooks)) delete gl[name];
        }
        if (surfaces) verifyGrit(gl, surfaces, w.grit);
        const shadowPixels = passes && frame === 0 ? draw.shadowPixels() : 0;
        check();
        if (triangles !== expected) throw Error('Submitted ' + triangles + ' of ' + expected + ' triangles');
        if (passes && (passes.shadow !== geometry || passes.lit !== geometry || passes.display !== 1))
            throw Error('Incomplete scene passes: ' + JSON.stringify(passes));
        return {triangles, draws, uploads, ...(passes && {passes, shadowPixels}), ...(surfaces && {grit:true}), png:canvas.toDataURL()};
    };
    return {gpu, startup, timer:!!timed, expected,
            wasmBytes:window.wasmBytes || 0, isolated:crossOriginIsolated};
}
