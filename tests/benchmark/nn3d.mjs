import createEngine from 'benchmark-wasm';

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
    const buffers = [];
    for (const [index,b] of w.batches.entries()) {
        const mesh = new Float32Array(b.vertices.length * 2);
        for (let i=0; i<b.vertices.length; i+=6)
            mesh.set(b.vertices.subarray(i,i+6), i*2);
        const fixed = !stream && !b.dynamic;
        const counts = copy([mesh.length/12, b.indices.length, b.data.length/8, +b.dynamic], true);
        const vertices = copy(mesh);
        const indices = copy(b.indices, true);
        const instances = copy(b.data);
        if (!m._bench_add(counts, vertices, indices, instances)) throw Error('Invalid batch');
        m._free(counts);
        m._free(vertices);
        m._free(indices);
        if (fixed) {
            m._free(instances);
            if (!b.keepSource) b.data = null;
        }
        else buffers.push({b, instances, index});
    }
    const clip = copy(w.clip), eye = copy(w.eye);
    const ranges = copy(new Uint32Array(w.batches.length*2), true);
    // A growing Wasm heap invalidates old views, so create them after all allocations.
    for (const {b, instances} of buffers)
        b.data = m.HEAPF32.subarray(instances/4, instances/4 + b.data.length);
    window.wasmBytes = m.HEAPF32.buffer.byteLength;
    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LEQUAL);
    gl.clearColor(...w.clear, 1);
    return () => {
        m.HEAPF32.set(w.clip, clip/4);
        m.HEAPF32.set(w.eye, eye/4);
        if (!stream) for (const {b,index} of buffers) {
            m.HEAPU32[ranges/4 + index*2] = b.first;
            m.HEAPU32[ranges/4 + index*2+1] = b.end;
        }
        gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
        if (!m._bench_draw(clip, eye, ranges)) throw Error('Invalid render pass');
    };
}
