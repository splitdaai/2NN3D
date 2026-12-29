import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createScene } from './scenes.mjs';
import { prepareFaces } from './faces.mjs';

function pair() {
    return {
        // Two triangles on different planes. The last vertex of the second
        // triangle can supply a position in the first despite its other normal.
        vertices:new Float32Array([
            0,0,0, 0,0,1,   1,0,0, 0,0,1,   0,1,0, 0,0,1,
            1,0,0, 0,1,0,   0,0,1, 0,1,0,   0,0,0, 0,1,0
        ]),
        indices:new Uint32Array([0,1,2,3,4,5]),
        data:new Float32Array(16)
    };
}

test('sharing preserves ordered positions and the last normal without changing inputs', () => {
    const batches = [pair()], before = structuredClone(batches);
    const stock = prepareFaces(batches, true);
    assert.equal(stock.faceted, true);
    assert.equal(stock.batches, batches);
    const {batches:[mesh], faceted} = prepareFaces(batches, true, true);
    assert.equal(faceted, true);
    assert.deepEqual(mesh.indices, new Uint32Array([5,1,2,1,4,5]));
    for (const [i, v] of mesh.indices.entries()) {
        const corner = 6*batches[0].indices[i];
        const normal = 6*mesh.indices[i - i%3 + 2] + 3;
        assert.deepEqual(mesh.vertices.slice(6*v,6*v+3), before[0].vertices.slice(corner,corner+3));
        assert.deepEqual(mesh.vertices.slice(normal,normal+3), before[0].vertices.slice(corner+3,corner+6));
    }
    assert.deepEqual(batches, before);
});

test('smooth, non-finite, zero or bit-distinct normals disable the entire flat pass', () => {
    for (const normal of [[1,0,1], [NaN,0,1], [0,0,Infinity], [0,0,0], [-0,0,1]]) {
        const batches = [pair(), pair()];
        batches[1].vertices.set(normal, 3);
        const out = prepareFaces(batches, true, true);
        assert.equal(out.faceted, false);
        assert.equal(out.batches, batches);
    }
    const scene = createScene('physics', 16/9);
    assert.equal(prepareFaces(scene.batches, true, true).faceted, false);
});

test('original shaders, rigid parts and singly drawn meshes retain their indices', () => {
    const batches = [pair()];
    assert.equal(prepareFaces(batches, null, true).batches, batches);
    const fixed = {...pair(), rigid:{}};
    assert.equal(prepareFaces([...batches,fixed], true, true).faceted, false);
    batches[0].data = new Float32Array(8);
    assert.equal(prepareFaces(batches, true, true).faceted, false);
});

test('shared flight meshes track moving dirty ranges through wraparound', () => {
    const scene = createScene('flight', 16/9);
    const out = prepareFaces(scene.batches, true, true);
    const moving = out.batches.find(b => b.root && b.dynamic);
    assert.ok(moving);
    const source = scene.batches[out.batches.indexOf(moving)];
    let changes = 0;
    for (const frame of [1,2,71,203,639,0]) {
        const previous = moving.root.first;
        scene.update(frame);
        if (previous !== moving.root.first) ++changes;
        assert.equal(moving.root.first, source.first);
        assert.equal(moving.root.end, source.end);
        assert.equal(moving.root.data, source.data);
    }
    assert.ok(changes);
});
