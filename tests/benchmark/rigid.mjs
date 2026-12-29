// Only combine adjacent parts with one declared pose. Keep raw batches intact
// for the streaming reference, scene updates and independent triangle checks.
export function* draws(batches, stream = false) {
    for (let i = 0; i < batches.length;) {
        const b = batches[i];
        if (stream || !b.rigid) {
            yield b;
            ++i;
            continue;
        }
        const root = b.rigid, pose = root.data;
        if (pose.length !== 8 || !pose.every(Number.isFinite) ||
            !pose.subarray(4).every(value => value === 1))
            throw Error('Invalid rigid pose');
        let end = i;
        while (end < batches.length && batches[end].rigid === root) {
            const {data, dynamic} = batches[end++];
            if (dynamic !== b.dynamic || data.length !== 8 || data[4] !== 1 ||
                !data.every(Number.isFinite) || !data.subarray(0,4).every((v,j) => Object.is(v, pose[j])))
                throw Error('Invalid rigid part');
        }
        yield {root, parts:batches.slice(i,end), dynamic:b.dynamic};
        i = end;
    }
}

// Mirror the C resident upload. Position and normal share a buffer, scale and
// RGB are immutable vertex attributes, and the shared pose stays instanced.
function pack({root, parts, dynamic}) {
    let count = 0, size = 0;
    for (const b of parts) {
        if (!b.vertices.length || b.vertices.length % 6 || !b.indices.length || b.indices.length % 3)
            throw Error('Invalid rigid mesh');
        count += b.vertices.length / 6;
        size += b.indices.length;
    }
    const vertices = new Float32Array(count * 6);
    const tints = new Float32Array(count * 4);
    const indices = new Uint32Array(size);
    let base = 0, at = 0;
    for (const b of parts) {
        const n = b.vertices.length / 6, tint = b.data.subarray(4,8);
        vertices.set(b.vertices, base * 6);
        for (let i = 0; i < n; ++i) tints.set(tint, (base + i) * 4);
        for (const index of b.indices) {
            if (index >= n) throw Error('Invalid rigid index');
            indices[at++] = base + index;
        }
        base += n;
    }
    return {root, vertices, indices, tints, dynamic};
}

export function* renderBatches(batches, separate = typeof BENCH_SEPARATE !== 'undefined' && BENCH_SEPARATE) {
    for (const b of draws(batches, separate)) yield b.parts ? pack(b) : b;
}
