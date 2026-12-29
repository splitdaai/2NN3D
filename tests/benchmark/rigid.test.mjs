import { test } from 'node:test';
import assert from 'node:assert/strict';
import { draws, renderBatches } from './rigid.mjs';

function pose() {
    return {data:new Float32Array([1,2,3,.4,1,1,1,1]), first:0, end:1};
}

function part(rigid, color, x) {
    const data = rigid.data.slice();
    data.set(color, 5);
    return {
        rigid, data, dynamic:true,
        vertices:new Float32Array([x,0,0,0,0,1, x+1,0,0,0,0,1, x,1,0,0,0,1]),
        indices:new Uint32Array([2,0,1])
    };
}

test('packed draws preserve ordered triangles, per-vertex tints and live pose ranges', () => {
    const root = pose(), a = part(root, [.7,.6,.9], 0), b = part(root, [.1,.2,.3], 5);
    const [mesh] = renderBatches([a,b]);
    assert.deepEqual(mesh.vertices, new Float32Array([...a.vertices,...b.vertices]));
    assert.deepEqual(mesh.indices, new Uint32Array([2,0,1,5,3,4]));
    for (let i = 0; i < 6; ++i)
        assert.deepEqual(mesh.tints.slice(i*4,i*4+4), (i<3 ? a : b).data.slice(4));
    root.data[0] = 42;
    root.end = 0;
    assert.equal(mesh.root.data[0], 42);
    assert.equal(mesh.root.end, 0);
    assert.equal(a.data[0], 1);
    assert.deepEqual(b.indices, new Uint32Array([2,0,1]));
});

test('separate mode keeps all sources and grouping never crosses another draw', () => {
    const root = pose(), a = part(root,[1,0,0],0), b = part(pose(),[0,1,0],2);
    const normal = {dynamic:true, data:new Float32Array(16)};
    const scene = [a,a,b,a,normal,a];
    const groups = Array.from(draws(scene));
    assert.deepEqual(groups.map(b => b.parts?.length), [2,1,1,undefined,1]);
    assert.equal(groups[3], normal);
    Array.from(renderBatches(scene,true)).forEach((batch,i) => assert.equal(batch, scene[i]));
    assert.equal(Array.from(renderBatches([normal]))[0], normal);
});

test('a part cannot move independently or index another mesh after packing', () => {
    const root = pose(), a = part(root,[1,0,0],0), b = part(root,[0,1,0],2);
    const pack = () => Array.from(renderBatches([a,b]));
    b.data[3] = 0;
    assert.throws(pack, /rigid part/);
    b.data[3] = root.data[3];
    b.dynamic = false;
    assert.throws(pack, /rigid part/);
    b.dynamic = true;
    a.indices[2] = 3;
    assert.throws(pack, /rigid index/);
    root.data[4] = 2;
    assert.throws(pack, /rigid pose/);
});
