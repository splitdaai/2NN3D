// Measure the instance host after Wasm marshaling. Keep all diagnostics out of timed frames.
import create from './formation.mjs';

const width = 960, height = 540, poses = 12;
const count = 32768, stride = 8;
const cases = [
    {name:'unculled', path:'./unculled.mjs', groups:1, original:true},
    {name:'original', path:'./original.mjs', groups:1, original:true},
    {name:'single', path:'./web_instances.mjs', groups:1},
    {name:'batched', path:'./web_instances.mjs', groups:8}
];

// Reuse the compiled viewer's actual asset instead of shipping a second copy.
function geometry(engine) {
    const host = engine.instanceDevice;
    const upload = host.upload;
    let mesh;
    host.upload = (owner, vertices, indices, instances, radius) => {
        mesh = {vertices:vertices.slice(), indices:indices.slice(), radius};
        return upload(owner, vertices, indices, instances, radius);
    };
    if (!engine._formation_init(0)) throw Error('Fixture upload failed');
    engine._formation_deinit();
    host.upload = upload;
    return mesh;
}

function fleet() {
    const records = new Float32Array(count * stride);
    for (let i = 0; i < count; i++) {
        const x = (i % 256 - 127.5) * (36 / 256);
        const y = (Math.floor(i / 256) - 63.5) / 16;
        const z = -8 - ((i * 73) % 257) * (20 / 256);
        const yaw = 0.01 * (i % 45);
        records.set([x, y, z, yaw, 0.026, 0.2 + i % 5 / 6, 0.7, 0.9], i * stride);
    }
    return records;
}

function camera(pan, radius) {
    // Perspective camera along -Z, near 1 and far 64. Every hull is inside Y and Z.
    const view = new Float32Array([
        1,0,0,0, 0,width/height,0,0, 0,0,-65/63,-1, -pan,0,-128/63,0,
        0.03,0.06,0.12,0.32, 0.45,-1,-0.2,0.71, 1,0.91,0.8,radius
    ]);
    return {original:view, current:view.subarray(0, 27)};
}

function visible(records, view) {
    const ids = [];
    for (let i = 0; i < count; i++) {
        const x = records[i * stride] + view[12];
        const depth = -records[i * stride + 2];
        const radius = records[i * stride + 4] * view[27];
        if (Math.abs(x) <= depth + radius * Math.SQRT2) ids.push(i);
    }
    return ids;
}

async function open(test) {
    const {attachInstanceDevice} = await import(test.path);
    const canvas = Object.assign(document.createElement('canvas'), {width,height});
    const engine = await create({canvas});
    // Capture the queue only during initialization. The actual draw path is unchanged.
    const request = GPUAdapter.prototype.requestDevice;
    let queue;
    GPUAdapter.prototype.requestDevice = async function(...args) {
        const device = await request.apply(this, args);
        queue = device.queue;
        return device;
    };
    try {
        const device = await attachInstanceDevice(engine, canvas, {webgpu:true});
        if (device.backend !== 'webgpu') throw Error(device.fallback || 'WebGPU required');
        return {...test, engine, canvas, queue, device};
    } finally {
        GPUAdapter.prototype.requestDevice = request;
    }
}

function prepare(test, mesh, records) {
    const host = test.engine.instanceDevice;
    const owners = Uint32Array.from({length:test.groups}, (_, i) => i+1);
    const size = records.length / test.groups;
    for (let i = 0; i < test.groups; i++) {
        const part = records.subarray(i * size, (i+1) * size);
        if (!host.upload(owners[i], mesh.vertices, mesh.indices, part, mesh.radius))
            throw Error('Resident upload failed');
    }
    test.draw = test.original ? view => host.draw(1, view.original)
                              : view => host.draw(owners, view.current);
}

async function verify(test, view, expected) {
    if (!test.draw(view)) throw Error(test.name + ' rejected view');
    const copy = Object.assign(document.createElement('canvas'), {width,height});
    const ctx = copy.getContext('2d', {willReadFrequently:true});
    ctx.drawImage(test.canvas, 0, 0);
    const pixels = new Uint32Array(ctx.getImageData(0,0,width,height).data.buffer);
    if (!pixels.some(v => v !== pixels[0])) throw Error('Empty image');
    let offset = 0;
    for (let i = 0; i < test.groups; i++) {
        const ids = await test.device.selection(i);
        for (const id of ids) {
            const target = test.name === 'unculled' ? offset : expected[offset];
            if (id + i * count / test.groups !== target)
                throw Error(test.name + ' selection order ' + offset);
            offset++;
        }
    }
    if (offset !== (test.name === 'unculled' ? count : expected.length))
        throw Error(test.name + ' selection count');
    return pixels;
}

async function time(test, view) {
    const start = performance.now();
    const ok = test.draw(view);
    const submitted = performance.now();
    if (!ok) throw Error('Draw failed');
    await test.queue.onSubmittedWorkDone();
    return [submitted - start, performance.now() - start];
}

async function route(tests, records, radius, pan, cycles) {
    const views = Array.from({length:poses}, (_, i) => camera(pan + (i - poses / 2) / 8, radius));
    const counts = [];
    for (const view of views) {
        const ids = visible(records, view.original);
        counts.push(ids.length);
        let reference;
        for (const test of tests) {
            const pixels = await verify(test, view, ids);
            if (reference && pixels.some((v,i) => v !== reference[i]))
                throw Error(test.name + ' RGBA mismatch at ' + -view.original[12]);
            reference = pixels;
        }
    }
    // Warm all four queues. Rotate which renderer goes first at each pose.
    for (const test of tests)
        for (const view of views) await time(test, view);
    const rounds = [];
    for (let r = 0; r < cycles * tests.length; r++) {
        const samples = Object.fromEntries(tests.map(t => [t.name, []]));
        for (let i = 0; i < poses; i++) {
            for (let j = 0; j < tests.length; j++) {
                const test = tests[(r + i + j) % tests.length];
                samples[test.name].push(await time(test, views[i]));
            }
        }
        rounds.push(samples);
    }
    return {counts, rounds};
}

export async function run(cycles) {
    if (!crossOriginIsolated) throw Error('High-resolution timing requires COOP/COEP');
    const adapter = await navigator.gpu?.requestAdapter();
    if (!adapter) throw Error('No WebGPU adapter');
    const tests = [];
    try {
        for (const test of cases) tests.push(await open(test));
        const mesh = geometry(tests.find(t => t.name === 'single').engine);
        const records = fleet();
        for (const test of tests) prepare(test, mesh, records);
        const routes = {};
        for (const [name, pan] of [['dense',0],['mixed',18],['sparse',35]])
            routes[name] = await route(tests, records, mesh.radius, pan, cycles);
        return {
            width, height, count, poses, trianglesPerHull:mesh.indices.byteLength/12,
            vendor:adapter.info.vendor, architecture:adapter.info.architecture,
            browser:navigator.userAgent, units:['submit_ms','completion_ms'], routes
        };
    } finally {
        for (const test of tests) test.device.close();
    }
}
