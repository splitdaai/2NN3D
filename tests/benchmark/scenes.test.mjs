import assert from 'node:assert/strict';
import test from 'node:test';
import {createScene, scenes} from './scenes.mjs';

test('the city color stream preserves all five pose fields across the full route', () => {
    const city = createScene('city', 16/9);
    const marked = city.batches.filter(b => b.tintOnly);
    assert.equal(marked.length, 1);
    const [windows] = marked;
    const start = windows.data.slice();
    let changed = false;
    for (let frame = 1; frame < 640; ++frame) {
        city.update(frame);
        const current = windows.data;
        for (let i = 0; i < current.length; i += 8) {
            for (let field = 0; field < 5; ++field)
                if (start[i+field] !== current[i+field]) assert.fail('moving pose marked color-only');
            if (current[i+5] !== start[i+5]) changed = true;
        }
    }
    assert.ok(changed);
});

function validateMesh({vertices: v, indices}) {
    assert.equal(v.length % 6, 0);
    assert.equal(indices.length % 3, 0);
    assert.ok(v.every(Number.isFinite));
    assert.ok(indices.every(i => i < v.length / 6));
    // Culling is on. A missing, inside-out or degenerate face can speed
    // up every adapter and escape comparison against the other renderers.
    for (let i = 0; i < indices.length; i += 3) {
        const a = indices[i]*6, b = indices[i+1]*6, c = indices[i+2]*6;
        const x = v[b]-v[a], y = v[b+1]-v[a+1], z = v[b+2]-v[a+2];
        const X = v[c]-v[a], Y = v[c+1]-v[a+1], Z = v[c+2]-v[a+2];
        const dot = (y*Z-z*Y)*v[a+3] + (z*X-x*Z)*v[a+4] + (x*Y-y*X)*v[a+5];
        assert.ok(dot > 0, 'winding disagrees with normal');
    }
}

for (const name of scenes) {
    test(name + ' has valid geometry and repeatable frames in renderer-owned memory', () => {
        const s = createScene(name, 16/9);
        for (const b of s.batches) {
            validateMesh(b);
            assert.equal(b.data.length % 8, 0);
            assert.ok(b.data.every((x,i) => Number.isFinite(x) && (i%8 !== 4 || x > 0)));
            // Simulate a renderer replacing the original buffers with WASM views.
            b.data = b.data.slice();
        }
        const views = s.batches.map(b => b.data);
        s.update(53);
        const clip = s.clip.slice();
        const expected = views.map(a => a.slice());
        s.update(790);
        assert.notDeepEqual(s.clip, clip);
        for (const [i,b] of s.batches.entries()) {
            assert.equal(b.data, views[i]);
            if (b.dynamic) assert.notDeepEqual(b.data, expected[i]);
            else assert.deepEqual(b.data, expected[i]);
        }
        s.update(53);
        assert.deepEqual(s.clip, clip);
        assert.deepEqual(s.batches.map(b => b.data), expected);
    });
}

test('flight uploads every changed row, including across seeks and wraparound', () => {
    const w = createScene('flight', 16/9);
    const mirror = w.batches.map(b => b.data.slice());
    for (const frame of [1, 2, 3, 5, 6, 15, 240, 241, 460, 6, 1200]) {
        w.update(frame);
        for (const [i,b] of w.batches.entries()) {
            if (b.dynamic && b.first < b.end)
                mirror[i].set(b.data.subarray(b.first*8, b.end*8), b.first*8);
            assert.deepEqual(mirror[i], b.data);
        }
    }
});
