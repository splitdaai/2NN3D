import { test } from 'node:test';
import assert from 'node:assert/strict';
import { camera } from './scenes.mjs';
import { driveScene } from './drive.mjs';

// A moving triangle and fixed terrain. Deliberately use different values along
// the route to catch stale references after the Wasm adapter replaces a buffer.
function route() {
    const data = new ArrayBuffer((3 + 2*29 + 640*11)*4);
    const ints = new Uint32Array(data), floats = new Float32Array(data);
    ints.set([0x3142524f, 2, 640]);
    for (const start of [3,32]) {
        ints.set([+(start===3), 3, 3], start);
        floats.set([1,.5,.25,.3,.1], start+3);
        floats.set([0,0,0,0,1,0, 0,0,1,0,1,0, 1,0,0,0,1,0], start+8);
        ints.set([0,1,2], start+26);
    }
    for (let i=0; i<640; i++)
        floats.set([0,0,-i,.1, 0,3,7-i, 0,1,-i,56], 61+11*i);
    return data;
}

test('camera and truck seek together across rebinding and replay wrap', () => {
    const scene = driveScene(route(), 16/9, camera);
    const [truck, terrain] = scene.batches;
    const start = scene.clip.slice();
    truck.data = truck.data.slice();
    truck.rigid.data = truck.rigid.data.slice();
    terrain.data = null;
    scene.update(639);
    assert.equal(truck.data[2], -639);
    assert.deepEqual(truck.rigid.data.subarray(0,4), truck.data.subarray(0,4));
    assert.equal(terrain.rigid.data[2], 0);
    assert.equal(scene.eye[2], -632);
    assert.notDeepEqual(scene.clip, start);
    scene.update(640);
    assert.deepEqual(scene.clip, start);
    assert.deepEqual(Array.from(truck.data.slice(4)), [1,1,.5,.25]);
    assert.equal(terrain.data, null);
});

test('reject packs that the native drive cannot render', () => {
    const data = route();
    const u = new Uint32Array(data), f = new Float32Array(data);
    u[1] = 57;
    assert.throws(() => driveScene(data, 1, camera), /header/);
    u[1] = 2;
    f[10] = NaN; // Native metalness.
    assert.throws(() => driveScene(data, 1, camera), /geometry/);
    f[10] = .1;
    for (const field of [0, 180]) {
        f[f.length - 1] = field;
        assert.throws(() => driveScene(data, 1, camera), /field of view/);
    }
});

test('bad geometry and truncated or non-finite routes fail before GPU setup', () => {
    for (const flag of [0, 1]) {
        const singleKind = route();
        new Uint32Array(singleKind)[3] = new Uint32Array(singleKind)[32] = flag;
        assert.throws(() => driveScene(singleKind, 1, camera), /trajectory/);
    }
    const packet = route();
    assert.throws(() => driveScene(packet.slice(0, -4), 1, camera), /trajectory/);
    new Float32Array(packet)[65] = NaN;
    assert.throws(() => driveScene(packet, 1, camera), /trajectory/);
    new Uint32Array(packet)[30] = 3;
    assert.throws(() => driveScene(packet, 1, camera), /geometry/);
});
