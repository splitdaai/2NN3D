import assert from 'node:assert/strict';
import test from 'node:test';
import { camera, createScene, scenes } from './scenes.mjs';
import { lightClip } from './full_scene.mjs';

function project(matrix, point) {
    return [0,1,2].map(i => point.reduce((sum,x,j) => sum + x * matrix[4*j+i], matrix[12+i]));
}

test('shadow focus is in front of the camera when looking along negative Z', () => {
    const scene = createScene('arena', 16/9);
    const matrix = new Float32Array(16);
    camera(scene, 1, 9, 40, 1, 9, 4);
    lightClip(matrix, scene);
    assert.ok(project(matrix, [1,9,4]).every(x => Math.abs(x) < 0.00051));
});

test('the light looks down the sun direction and tracks the camera through a flight', () => {
    for (const name of scenes) {
        const scene = createScene(name, 16/9);
        const matrix = new Float32Array(16);
        for (const frame of [0,1,61,240,639]) {
            scene.update(frame);
            lightClip(matrix, scene);
            const center = Array.from(scene.eye, (v,i) => v + 36*scene.clip[4*i+3]);
            const origin = project(matrix, center);
            const behind = project(matrix, center.map((v,i) => v + scene.light[i]));
            assert.ok(origin.every(x => Math.abs(x) < 0.00051));
            assert.ok(behind[2] > origin[2], 'occluders must have lower depth than receivers');
            for (const i of [0,1]) assert.ok(Math.abs(behind[i] - origin[i]) < 1e-6);
        }
    }
});
