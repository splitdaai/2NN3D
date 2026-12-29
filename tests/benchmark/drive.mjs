// ORB1 is generated locally from a trusted source checkout. All four adapters
// consume the same ordered geometry, 60 Hz path and camera samples.
export function driveScene(buffer, aspect, camera) {
    const u = new Uint32Array(buffer), f = new Float32Array(buffer);
    let at = 3;
    const count = u[1], frames = u[2], stride = 11;
    if (u[0] !== 0x3142524f || !count || count > 64 || frames !== 640)
        throw Error('Invalid ORB1 header');
    const scene = {
        batches: [], clip:new Float32Array(16), eye:new Float32Array(3), aspect,
        clear:[.51, .73, .88], fog:.0027, ambient:.52,
        light:[-.67, -.91, -.29], sun:[.72, .65, .57]
    };
    // Rigid sets expose their shared motion to any renderer. Keep the original
    // meshes and per-part data for the full geometry audit and streaming path.
    const root = () => ({data:new Float32Array([0,0,0,0,1,1,1,1]), first:0, end:1});
    const truck = root(), terrain = root();
    const moving = [];
    for (let i=0; i<count; i++) {
        const vehicle = u[at++], n = u[at++], size = u[at++];
        if (vehicle > 1 || !n || !size || size%3 || at+5+n*6+size > u.length)
            throw Error('Invalid ORB1 mesh dimensions');
        const color = f.subarray(at, at+3);
        at += 5; // Native rendering also consumes roughness and metalness.
        const vertices = f.subarray(at, at+n*6);
        at += n*6;
        const indices = u.subarray(at, at+size);
        at += size;
        if (indices.some(v => v >= n) || !vertices.every(Number.isFinite) ||
            !color.every(Number.isFinite)) throw Error('Invalid ORB1 geometry');
        const batch = {vertices, indices, dynamic:!!vehicle, first:0, end:1,
                       data:new Float32Array([0,0,0,0,1,...color])};
        batch.rigid = vehicle ? truck : terrain;
        scene.batches.push(batch);
        if (vehicle) moving.push(batch);
    }
    if (!moving.length || moving.length === count || at + stride*frames !== f.length ||
        !f.subarray(at).every(Number.isFinite)) throw Error('Invalid ORB1 trajectory');
    moving.push(truck);
    scene.update = frame => {
        const i = at + stride * (frame % frames);
        for (const batch of moving) {
            const d = batch.data;
            d[0] = f[i]; d[1] = f[i+1]; d[2] = f[i+2]; d[3] = f[i+3];
        }
        camera(scene, f[i+4],f[i+5],f[i+6],f[i+7],f[i+8],f[i+9],
               1 / Math.tan(f[i+10] * Math.PI / 360));
    };
    scene.update(0);
    return scene;
}
