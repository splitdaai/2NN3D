// Read the client's own procedural vehicle and suspension. Only run this with a
// trusted Orbit Rush checkout. A VM context isolates globals, not untrusted code.
import {readFileSync} from 'node:fs';
import {join} from 'node:path';
import {createContext, runInContext} from 'node:vm';
import * as T from 'three';

const scripts = ['expeditionTruck', 'truckBodyDetail', 'truckWheels', 'truckFinish',
                 'coachworkData', 'coachwork', 'rangeTerrain', 'truckDrive'];

// The common opaque instance pass supports one tint per draw. Start with the
// largest surface tint, then retain the most distinct remaining accents per finish.
const limits = new Map([
    ['Trim', 3], ['Alloy', 2], ['Glass', 3], ['Lamp', 4],
    ['All-terrain rubber', 2], ['Cyber Wheel • graphite cover', 3], ['Recovery', 4]
]);

function distance(a, b) {
    return (a.r-b.r)**2 + (a.g-b.g)**2 + (a.b-b.b)**2;
}

function palette(material, faces) {
    const choices = [...faces.values()].sort((a,b) => b.area - a.area);
    // The steel panels carry baked vertex gradients in the game. A flat tint per
    // triangle creates sawtooth seams. Use the area-weighted finish on the whole
    // panel so reflections and the varying normals supply the gradient instead.
    if (material.name === 'Paint') {
        const area = choices.reduce((n, face) => n + face.area, 0);
        const color = new T.Color(0,0,0);
        for (const face of choices)
            color.add(face.color.clone().multiplyScalar(face.area / area));
        return [{color, triangles:choices.flatMap(face => face.triangles)}];
    }
    const selected = [];
    const limit = limits.get(material.name);
    if (!limit) throw Error('Unknown Cybertruck finish ' + material.name);
    while (choices.length && selected.length < limit) {
        const next = choices.shift();
        selected.push(next);
        for (const c of choices)
            c.error = Math.min(c.error, distance(c.color, next.color));
        choices.sort((a,b) => b.error-a.error);
    }
    for (const c of choices) {
        const best = selected.reduce((a,b) =>
            distance(c.color, a.color) <= distance(c.color, b.color) ? a : b);
        best.triangles.push(...c.triangles);
    }
    return selected;
}

function extract(car) {
    const groups = new Map();
    const triangle = new T.Triangle();
    car.updateMatrixWorld(true);
    car.traverse(mesh => {
        if (!mesh.isMesh) return;
        const {geometry, material, matrixWorld} = mesh;
        if (mesh.name === 'Expedition • recovery pack') material.name = 'Recovery';
        if (!groups.has(material.name)) groups.set(material.name, {material, faces:new Map()});
        const {faces} = groups.get(material.name);
        const {position, normal, color} = geometry.attributes;
        const matrix = new T.Matrix3().getNormalMatrix(matrixWorld);
        const vertices = Array.from({length:position.count}, (_,i) => {
            const p = new T.Vector3().fromBufferAttribute(position,i).applyMatrix4(matrixWorld);
            const n = new T.Vector3().fromBufferAttribute(normal,i).applyNormalMatrix(matrix);
            return {p, n, tint:new T.Color().fromBufferAttribute(color,i)};
        });
        const reverse = matrixWorld.determinant() < 0; // Left wheels mirror the right wheels.
        const index = geometry.index.array;
        for (let i=0; i<index.length; i+=3) {
            const a = vertices[index[i]], b = vertices[index[i+1]], c = vertices[index[i+2]];
            const tint = a.tint.clone().add(b.tint).add(c.tint).multiplyScalar(1/3);
            const value = tint.multiply(material.color).convertLinearToSRGB();
            const key = value.getHex(T.LinearSRGBColorSpace);
            if (!faces.has(key)) faces.set(key, {color:value, triangles:[], error:Infinity, area:0});
            const face = faces.get(key);
            face.area += triangle.set(a.p,b.p,c.p).getArea();
            face.triangles.push(reverse ? [a,c,b] : [a,b,c]);
        }
    });
    const meshes = [];
    for (const {material, faces} of groups.values()) {
        for (const {color, triangles} of palette(material, faces)) {
            const vertices = [], indices = [];
            for (const side of material.side === T.DoubleSide ? [1,-1] : [1]) {
                const remap = new Map();
                for (const [a,b,c] of triangles) {
                    for (const v of side === 1 ? [a,b,c] : [a,c,b]) {
                        if (!remap.has(v)) {
                            remap.set(v, vertices.length/6);
                            const {p,n} = v;
                            vertices.push(p.x, p.y, p.z, side*n.x, side*n.y, side*n.z);
                        }
                        indices.push(remap.get(v));
                    }
                }
            }
            meshes.push({name:material.name, vertices, indices, color:color.toArray(),
                         roughness:material.roughness ?? 1, metalness:material.metalness ?? 0});
        }
    }
    return meshes;
}

function drive(terrain, site, driver) {
    driver.reset(site);
    const road = terrain.routes.find(path => path.some(p => p.x === site.x && p.z === site.z));
    let index = road.findIndex(p => p.x === site.x && p.z === site.z);
    function step() {
        const z = driver.z - 18;
        while (road[index+1].z > z) ++index;
        const a = road[index], b = road[index+1];
        const x = a.x + (b.x-a.x) * (z-a.z) / (b.z-a.z);
        const aim = Math.atan2(x-driver.x, driver.z-z);
        driver.step(1/120, {throttle:1, turn:(aim-driver.yaw)*1.9});
    }

    // Match the landscape chase view in roam.js. Sweep around the truck for
    // two inspection passes while retaining the same terrain clearance.
    const frames = [];
    let heading = driver.yaw, ride = driver.y, pitch = driver.pitch, turn = 0;
    const follow = (a,b,rate) => b+(a-b)*Math.exp(-rate/60);
    const relative = (x,y,z) => [x-site.x, y-site.y, z-site.z];
    for (let i=0; i<640; ++i) {
        if (i) { step(); step(); }
        const d = driver;
        heading = follow(heading,d.yaw,14);
        ride = follow(ride,d.y,18);
        pitch = follow(pitch,d.pitch,7.5);
        turn = follow(turn,d.yawRate,15);
        const v = Math.min(1,Math.abs(d.speed)/50);
        const start = 1-T.MathUtils.smoothstep(i,20,124);
        const side = 1-T.MathUtils.smoothstep(Math.abs(i-480),10,90);
        const inspect = start+side;
        const spin = heading - .75*start + 1.18*side;
        const arm = 6.96 + 1.05*v - 1.35*side;
        const cx = d.x-Math.sin(spin)*arm, cz = d.z+Math.cos(spin)*arm;
        const cy = ride+2.59+v*.52-arm*Math.sin(pitch)*.74-.35*inspect;
        const eye = relative(cx, Math.max(cy,terrain.height(cx,cz)+1.35,d.y+1.25), cz);
        const lead = (6.2 + 3.3*v) * (1-inspect);
        const aim = spin+T.MathUtils.clamp(turn*.115,-.12,.12);
        const tx = d.x+Math.sin(aim)*lead, tz = d.z-Math.cos(aim)*lead;
        const rise = T.MathUtils.clamp(terrain.height(tx,tz)-d.y,-2.2,2.6);
        const target = relative(tx,ride+.66+rise*.48+Math.sin(pitch)*lead*.28+.25*inspect,tz);
        frames.push({position:relative(d.x,d.y,d.z), yaw:-d.yaw,
                     eye, target, fov:56+6*v-10*inspect});
    }
    return frames;
}

export function truck(sourcePath) {
    const game = createContext({THREE:T, atob});
    game.window = game;
    for (const name of scripts) {
        const filename = join(sourcePath, name+'.js');
        runInContext(readFileSync(filename,'utf8'), game, {filename});
    }
    const terrain = game.RangeTerrain;
    const start = terrain.sites.find(s => s.name === 'Copper Wash');
    const site = {...start, y:terrain.height(start.x,start.z)};
    const meshes = extract(game.buildCybertruck(0xf0f6ff, true)); // Steel, vehicle 28
    const frames = drive(terrain, site, new game.TruckDrive(terrain));
    return {terrain, site, meshes, frames};
}
