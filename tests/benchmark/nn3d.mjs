import createEngine from 'benchmark-wasm';
import { draws } from './rigid.mjs';
import { gritUV } from './grit.mjs';

export async function setup(canvas, gl, w, stream) {
    const m = await createEngine({canvas});
    const context = m.GL.registerContext(gl, {majorVersion:2, enableExtensionsByDefault:false});
    if (!context || !m.GL.makeContextCurrent(context)) throw Error('WebGL context registration');
    function copy(data, u32=false) {
        const ptr = m._malloc(data.length * 4);
        if (!ptr) throw Error('Benchmark memory exhausted');
        // malloc may replace the heap buffer.
        (u32 ? m.HEAPU32 : m.HEAPF32).set(data, ptr / 4);
        return ptr;
    }
    const settings = copy([...w.clear, ...w.sun, ...w.light, w.ambient, w.fog]);
    if (!m._bench_init(settings)) throw Error('Instance renderer initialization');
    m._free(settings);
    if (BENCH_TEXTURED) {
        const tile = copy(new Uint32Array(w.grit.buffer), true);
        const ok = m._bench_grit(tile);
        m._free(tile);
        if (!ok) throw Error('Terrain texture upload');
    }
    function vertices(b) {
        const mesh = new Float32Array(b.vertices.length * 2);
        for (let i=0; i<b.vertices.length; i+=6)
            mesh.set(b.vertices.subarray(i,i+6), i*2);
        if (BENCH_TEXTURED) {
            const uv = gritUV(b.vertices);
            for (let i=0; i<uv.length; i+=2) {
                mesh[i*6+6] = uv[i];
                mesh[i*6+7] = uv[i+1];
            }
        }
        return copy(mesh);
    }
    function addParts({parts,dynamic}, instances) {
        const nv = parts.reduce((n,b) => n + b.vertices.length/6, 0);
        const ni = parts.reduce((n,b) => n + b.indices.length, 0);
        if (!m._bench_begin(nv,ni)) return false;
        for (const b of parts) {
            const pose = copy(b.data);
            const ok = addBatch(b, pose, m._bench_piece);
            m._free(pose);
            if (!ok) return false;
        }
        return m._bench_end(instances, +dynamic);
    }
    function addBatch(b, instances, upload = m._bench_add) {
        const counts = copy([b.vertices.length/6, b.indices.length, b.data.length/8, +b.dynamic, +!!b.tintOnly], true);
        const v = vertices(b), ix = copy(b.indices, true);
        const ok = upload(counts, v, ix, instances);
        m._free(counts);
        m._free(v);
        m._free(ix);
        return ok;
    }
    const buffers = [], roots = new Map();
    const groups = Array.from(draws(w.batches, stream || BENCH_SEPARATE));
    for (const [index,group] of groups.entries()) {
        const b = group.root || group;
        const instances = roots.get(b) || copy(b.data);
        const ok = group.parts ? addParts(group,instances) : addBatch(b,instances);
        if (!ok) throw Error('Invalid batch');
        if (!stream && !group.dynamic) {
            m._free(instances);
            if (!b.keepSource && !group.root) b.data = null;
        } else {
            if (group.root) roots.set(b, instances);
            buffers.push({b, instances, index});
        }
    }
    const clip = copy(w.clip), eye = copy(w.eye);
    const ranges = copy(new Uint32Array(groups.length*2), true);
    const unchanged = BENCH_FULL_SCENE ? copy(new Uint32Array(groups.length*2), true) : 0;
    // A growing Wasm heap invalidates old views, so create them after all allocations.
    for (const {b, instances} of buffers)
        b.data = m.HEAPF32.subarray(instances/4, instances/4 + b.data.length);
    window.wasmBytes = m.HEAPF32.buffer.byteLength;
    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LEQUAL);
    gl.clearColor(...w.clear, 1);
    return (refresh = true) => {
        m.HEAPF32.set(w.clip, clip/4);
        m.HEAPF32.set(w.eye, eye/4);
        if (refresh && !stream) for (const {b,index} of buffers) {
            m.HEAPU32[ranges/4 + index*2] = b.first;
            m.HEAPU32[ranges/4 + index*2+1] = b.end;
        }
        gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
        if (!m._bench_draw(clip, eye, refresh ? ranges : unchanged)) throw Error('Invalid render pass');
    };
}
