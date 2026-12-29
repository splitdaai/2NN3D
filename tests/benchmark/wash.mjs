// Sample the actual Free Roam surface and its generated scenery at build time.
// Only run against trusted game sources. No game data ships in the benchmark.
import {readFileSync} from 'node:fs';
import {join} from 'node:path';
import {createContext, runInContext} from 'node:vm';
import * as THREE from 'three';

const {sin, cos} = Math;
const rgb = hex => [(hex >> 16) / 255, ((hex >> 8) & 255) / 255, (hex & 255) / 255];

// One constant albedo per batch. Retain distinct wheel marks, sandstone beds,
// dark crevices and foliage without a per-triangle draw or a texture dependency.
const sand = [0x995138, 0xa96040, 0xbf7650, 0xd78c59, 0xe29f6c, 0xe8ac79];
const gravel = [0x9c6247, 0xab7051, 0xc18760, 0xc88f66, 0xd89d70];
const stone = [0x492d28, 0x60372a, 0x814433, 0x9d5136, 0xb26642, 0xc57b4c, 0xde9863, 0xefba80];
const scrub = [0x243628, 0x385137, 0x536944, 0x708850, 0x95945a, 0xba9f60, 0xd6ad66, 0xf4d599];
const props = [...stone, ...scrub].map(hex => ({hex, values:rgb(hex)}));

function nearest(r, g, b) {
    let nearest, error = Infinity;
    for (const {hex, values:[x, y, z]} of props) {
        const d = (r-x)**2 + (g-y)**2 + (b-z)**2;
        if (d < error) { nearest = hex; error = d; }
    }
    return nearest;
}

function landColor(x, y, z, d, up) {
    const ripple = sin(.19*z + .42*x) + .6*sin(.63*z - .26*x);
    if (d < 4.55 + .28*ripple) {
        const wheel = Math.min(Math.abs(d-1.05), Math.abs(d-2.86));
        if (wheel < .18) return gravel[ripple > 0 ? 1 : 0];
        return gravel[3 + Math.round(.55*ripple)];
    }
    const vein = cos(.64*y + .035*x + .25*ripple);
    const slope = Math.min(1, 6*(1-up));
    const shade = 3.75 + .75*cos(.05*x+.028*z) + .42*ripple + slope*(1.15*vein-2.38);
    return sand[Math.min(5, Math.max(0, Math.floor(shade)))];
}

// A continuous strip follows the original road spline. Densify the tire tracks
// and shoulders and let spacing increase towards the distant shelves.
function ground(terrain, site, end, emit) {
    const route = terrain.routes[0];
    const widths = [.72, .91, 1.21, 2.65, 2.78, 3.08, 3.81, 4.3, 4.8, 5.35, 5.95,
        6.6, 7.65, 9, 11, 14, 17, 21, 26, 32, 40, 50, 62, 78, 98, 122, 152, 196,
        254, 336, 440, 568, 744, 956];
    const offsets = [...widths.map(x => -x).reverse(), 0, ...widths];
    let previous, segment = 1;
    for (let z = site.z + 750; z >= site.z - end - 980;) {
        while (route[segment].z > z) ++segment;
        const a = route[segment-1], b = route[segment];
        const center = a.x + (b.x-a.x)*(z-a.z)/(b.z-a.z);
        const row = offsets.map(offset => {
            const x = center + offset;
            const {height:y, d} = terrain.sample(x, z);
            const h = terrain.height;
            const nx = h(x-.4, z)-h(x+.4, z), nz = h(x, z-.4)-h(x, z+.4);
            const len = Math.hypot(nx, .8, nz);
            return [x-site.x, y-site.y, z-site.z, nx/len, .8/len, nz/len, d];
        });
        if (previous) {
            for (let i=1; i<row.length; ++i) {
                const a = previous[i-1], b = previous[i], c = row[i], d = row[i-1];
                const color = landColor((a[0]+c[0])/2, (a[1]+c[1])/2, (a[2]+c[2])/2,
                                        (a[6]+c[6])/2, (a[4]+c[4])/2);
                emit(color, a, b, c);
                emit(color, a, c, d);
            }
        }
        previous = row;
        z -= Math.max(1.15, .085*Math.max(z-site.z-30, site.z-z-end-32));
    }
}

function scenery(sourcePath, terrain) {
    // The game builds canvas textures for foliage cards and shadows at startup.
    // Ignore their paint commands: the opaque pass only uses real mesh geometry.
    const pen = new Proxy({}, {get:() => () => ({addColorStop(){}})});
    const ctx = createContext({THREE, atob, matchMedia:()=>({matches:true}),
        performance:{now:()=>0}, document:{createElement:()=>({getContext:()=>pen})}});
    ctx.window = ctx;
    for (const name of ['coachworkData','regionData','coachwork','rangeKit','rangeScenery']) {
        const filename = join(sourcePath, name + '.js');
        runInContext(readFileSync(filename, 'utf8'), ctx, {filename});
    }
    const scene = new THREE.Scene();
    const stream = ctx.createRangeScenery(scene, terrain, null, true);
    return {scene, stream};
}

function geometry(mesh, world, tint, site, emit) {
    const {attributes, index} = mesh.geometry;
    const {position, normal, color} = attributes;
    const normalMatrix = new THREE.Matrix3().getNormalMatrix(world);
    const p = new THREE.Vector3(), n = new THREE.Vector3(), c = new THREE.Color();
    const verts = [];
    for (let i=0; i<position.count; i++) {
        p.fromBufferAttribute(position,i).applyMatrix4(world);
        n.fromBufferAttribute(normal,i).applyNormalMatrix(normalMatrix);
        if (color) c.fromBufferAttribute(color,i);
        else c.setRGB(1,1,1);
        c.multiply(tint).convertLinearToSRGB();
        verts.push([p.x-site.x, p.y-site.y, p.z-site.z, n.x, n.y, n.z, c.r, c.g, c.b]);
    }
    const vertex = i => verts[index ? index.getX(i) : i];
    const q = new THREE.Vector3(), r = new THREE.Vector3(), face = new THREE.Vector3();
    for (let i=0; i<(index || position).count; i+=3) {
        const a = vertex(i), b = vertex(i+1), c = vertex(i+2);
        const value = k => (a[k]+b[k]+c[k])/3;
        // The original renderer uses double-sided material and closes cactus
        // poles with zero-width rings. The comparison uses back-face culling.
        p.fromArray(a);
        face.crossVectors(q.fromArray(b).sub(p), r.fromArray(c).sub(p));
        if (face.lengthSq() < 1e-16) continue;
        for (const v of [a,b,c]) {
            if (n.fromArray(v, 3).lengthSq() < .5) face.clone().normalize().toArray(v, 3);
        }
        const tint = nearest(value(6), value(7), value(8));
        if (face.dot(n.set(value(3), value(4), value(5))) < 0) emit(tint, a, c, b);
        else emit(tint, a, b, c);
    }
}

function landmarks(terrain, site, frames, sourcePath, emit) {
    const {scene, stream} = scenery(sourcePath, terrain);
    const tint = new THREE.Color(), world = new THREE.Matrix4();
    // Snapshot successive road sections. Only take each instance from the
    // nearest section, so a changing streamer LOD never doubles the workload.
    const step = 74;
    const end = -frames.at(-1).position[2];
    for (let z=site.z; z>=site.z-end-step; z-=step) {
        stream.update(site.x, z);
        scene.updateMatrixWorld(true);
        scene.traverseVisible(mesh => {
            if (!mesh.isMesh || mesh.material.transparent || mesh.material.map ||
                !mesh.geometry.attributes.normal) return;
            const base = mesh.material.color;
            if (!mesh.isInstancedMesh) {
                if (z === site.z && mesh.parent.name === 'Sunstone Arch')
                    geometry(mesh, mesh.matrixWorld, base, site, emit);
                return;
            }
            for (let j=0; j<mesh.count; ++j) {
                mesh.getMatrixAt(j, world);
                world.premultiply(mesh.matrixWorld);
                const x = world.elements[12], v = world.elements[14];
                if (mesh.name.startsWith('Copper Wash')) {
                    if (z !== site.z) continue;
                } else {
                    if (v < z-step/2 || v >= z+step/2) continue;
                    const g = mesh.geometry;
                    if (!g.boundingSphere) g.computeBoundingSphere();
                    const reach = g.boundingSphere.radius * world.getMaxScaleOnAxis();
                    const d = terrain.distance(x,v);
                    if (d > Math.min(96, 7 + reach*10)) continue;
                    // Thin the costliest ground litter, not the landmark silhouettes.
                    const faces = (g.index || g.attributes.position).count / 3;
                    if (faces > 100 && reach < 1.8 &&
                        (d > 6.3 + 3*reach*reach || sin(x*567+v*839) > -.74)) continue;
                }
                if (mesh.instanceColor) {
                    mesh.getColorAt(j,tint);
                    tint.multiply(base);
                } else tint.copy(base);
                geometry(mesh, world, tint, site, emit);
            }
        });
    }
    stream.dispose();
}

export function wash(terrain, site, frames, sourcePath) {
    const batches = new Map();
    function emit(hex, a, b, c) {
        if (!batches.has(hex)) batches.set(hex, {
            name:'wash-' + hex.toString(16), vertices:[], indices:[], color:rgb(hex),
            roughness:.93, metalness:0, ids:new WeakMap()
        });
        const batch = batches.get(hex);
        for (const v of [a,b,c]) {
            if (!batch.ids.has(v)) {
                batch.ids.set(v,batch.vertices.length/6);
                batch.vertices.push(...v.slice(0,6));
            }
            batch.indices.push(batch.ids.get(v));
        }
    }
    ground(terrain, site, -frames.at(-1).position[2], emit);
    landmarks(terrain, site, frames, sourcePath, emit);
    const result = [...batches.values()];
    for (const mesh of result) delete mesh.ids;
    return result;
}
