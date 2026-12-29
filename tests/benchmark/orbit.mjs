// Run offline against a trusted local Orbit Rush checkout. The game stays outside this repo.
import {writeFileSync} from 'node:fs';
import {createHash} from 'node:crypto';
import {truck} from './truck.mjs';
import {wash} from './wash.mjs';
import {ORBIT_MESH_LIMIT} from './drive.mjs';

const [, , source, output] = process.argv;
if (!source || !output) throw Error('Usage: node orbit.mjs ORBIT_RUSH_DIRECTORY OUTPUT.bin');
const {terrain, site, meshes, frames} = truck(source);
const scenery = wash(terrain, site, frames, source);
if (!meshes.length || !scenery.length || meshes.length + scenery.length > ORBIT_MESH_LIMIT ||
    frames.length !== 640)
    throw Error('Unsupported mesh or frame count');
const parts = [Buffer.from('ORB1')];
function integers(values) {
    if (values.some(v => !Number.isInteger(v) || v < 0 || v > 0xffffffff))
        throw Error('Invalid unsigned integer');
    const data = Buffer.alloc(values.length * 4);
    values.forEach((v,i) => data.writeUInt32LE(v, 4*i));
    parts.push(data);
}
function floats(values) {
    if (values.some(v => !Number.isFinite(Math.fround(v)))) throw Error('Nonfinite scene value');
    const data = Buffer.alloc(values.length * 4);
    values.forEach((v,i) => data.writeFloatLE(v, 4*i));
    parts.push(data);
}
integers([meshes.length + scenery.length, frames.length]);
function write(mesh, moving) {
    const {vertices, indices, color, roughness, metalness} = mesh;
    if (vertices.length % 6 || !vertices.length || indices.length % 3 || !indices.length ||
        indices.some(i => i >= vertices.length / 6) || color.length !== 3)
        throw Error('Invalid mesh: ' + mesh.name);
    integers([moving, vertices.length / 6, indices.length]);
    floats([...color, roughness, metalness]);
    floats(vertices);
    integers(indices);
}
for (const mesh of meshes) write(mesh, 1);
for (const mesh of scenery) write(mesh, 0);
for (const {position, yaw, eye, target, fov} of frames) {
    if (!(Math.fround(fov) > 0 && Math.fround(fov) < 180)) throw Error('Invalid field of view');
    floats([...position, yaw, ...eye, ...target, fov]);
}
const pack = Buffer.concat(parts);
writeFileSync(output, pack, {flag:'wx'});
const triangles = rows => rows.reduce((n,m) => n + m.indices.length/3, 0);
console.log(JSON.stringify({site:site.name, frames:frames.length, meshes:meshes.length+scenery.length,
    vehicleTriangles:triangles(meshes), sceneryTriangles:triangles(scenery), bytes:pack.length,
    sha256:createHash('sha256').update(pack).digest('hex')}, null, 2));
