// Match the WebGL resident pass in render_faces.c. Compare raw float bits so
// distinct signed zeros cannot accidentally change a corner's position or normal.
function equal3(bits, i, j) {
    return bits[i] === bits[j] && bits[i+1] === bits[j+1] && bits[i+2] === bits[j+2];
}

function flat({vertices, indices}, bits) {
    if (!indices.length || indices.length % 3 || vertices.length % 6) return false;
    for (let i = 0; i < indices.length; ++i) {
        const n = 6 * indices[i] + 3;
        const x = vertices[n], y = vertices[n+1], z = vertices[n+2];
        if (!Number.isFinite(x) || !Number.isFinite(y) || !Number.isFinite(z) ||
            !(x || y || z) || !equal3(bits, n, 6 * indices[i - i%3] + 3)) return false;
    }
    return true;
}

// The last corner supplies the normal. Prefer a matching position already
// needed for such a corner, then the first earlier match, without reordering.
function pick(bits, indices, v) {
    for (let i = 2; i < indices.length; i += 3)
        if (equal3(bits, 6*v, 6*indices[i])) return indices[i];
    for (let i = 0; i < v; ++i)
        if (equal3(bits, 6*v, 6*i)) return i;
    return v;
}

function sharedIndices(batch, bits) {
    const count = batch.vertices.length / 6, {indices} = batch;
    if (batch.data.length <= 8 || count > 256 || indices.length > 1024) return null;
    const map = new Uint32Array(count);
    for (let v = 0; v < count; ++v) map[v] = pick(bits, indices, v);
    let shared = null;
    for (let i = 0; i < indices.length; ++i) {
        const v = indices[i];
        if (i%3 === 2 || map[v] === v) continue;
        shared ??= indices.slice();
        shared[i] = map[v];
    }
    return shared;
}

const shareIndices = typeof BENCH_SHARED_INDICES !== 'undefined' && BENCH_SHARED_INDICES;

export function prepareFaces(batches, faceVertex, share = shareIndices) {
    const original = {batches, faceted:false};
    if (!faceVertex || batches.some(b => b.rigid)) return original;
    let faceted = false, output = batches;
    for (const [i, b] of batches.entries()) {
        const v = b.vertices;
        const bits = new Uint32Array(v.buffer, v.byteOffset, v.length);
        if (!flat(b, bits)) return original;
        const indices = sharedIndices(b, bits);
        if (!indices) continue;
        faceted = true;
        if (share) {
            if (output === batches) output = batches.slice();
            // Refer to the live source for dirty ranges, especially in flight.
            output[i] = {vertices:v, indices, root:b, dynamic:b.dynamic};
        }
    }
    return {batches:output, faceted};
}
