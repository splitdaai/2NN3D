// The same typed arrays and 60 Hz time samples drive every renderer. Each batch
// describes a mesh with xyz + normal, followed by packed nn3d instance_t records.
export const scenes = ['forest', 'city', 'physics', 'flight', 'arena'];
const {sin, cos, floor, abs, PI} = Math;
const tau = PI * 2;

function random(i) {
    let x = Math.imul(i ^ (i >>> 16), 0x7feb352d);
    x = Math.imul(x ^ (x >>> 15), 0x846ca68b);
    return ((x ^ (x >>> 16)) >>> 0) / 4294967296;
}

// Flat-shaded convex faces. CCW winding viewed from outside.
function solid(faces) {
    const vertices = [], indices = [];
    for (const [a, b, c, d] of faces) {
        const u = b.map((x, i) => x - a[i]), v = c.map((x, i) => x - a[i]);
        const n = [u[1]*v[2] - u[2]*v[1], u[2]*v[0] - u[0]*v[2], u[0]*v[1] - u[1]*v[0]];
        const len = Math.hypot(...n);
        const k = vertices.length / 6;
        for (const p of d ? [a,b,c,d] : [a,b,c]) vertices.push(...p, ...n.map(x => x / len));
        indices.push(k, k+1, k+2);
        if (d) indices.push(k, k+2, k+3);
    }
    return {vertices: new Float32Array(vertices), indices: new Uint32Array(indices)};
}

function box(width, h, depth) {
    const x = width / 2, z = depth / 2;
    const a = [-x,0,-z], b = [x,0,-z], c = [x,0,z], d = [-x,0,z];
    const e = [-x,h,-z], f = [x,h,-z], g = [x,h,z], j = [-x,h,z];
    return solid([[a,b,c,d], [e,j,g,f], [d,c,g,j], [b,a,e,f], [c,b,f,g], [a,d,j,e]]);
}

function batch(s, mesh, count, dynamic = false) {
    const b = {...mesh, data: new Float32Array(8 * count), dynamic, first:0, end:count};
    s.batches.push(b);
    return b;
}

function put(batch, i, x, y, z, yaw, scale, color, gain = 1) {
    const a = batch.data, k = i * 8;
    a[k] = x; a[k+1] = y; a[k+2] = z; a[k+3] = yaw; a[k+4] = scale;
    a[k+5] = color[0] * gain; a[k+6] = color[1] * gain; a[k+7] = color[2] * gain;
}

function ground(s, width, depth, color) {
    put(batch(s, box(width, 1, depth), 1), 0, 0, -1, 0, 0, 1, color);
}

// Projection times right-handed look-at, column major, near 0.1 and far 800.
export function camera(s, x, y, z, tx, ty, tz, f = 1.85) {
    const p = s.clip, w = f / s.aspect;
    const len = Math.hypot(x-tx, y-ty, z-tz);
    const a = (x-tx)/len, b = (y-ty)/len, c = (z-tz)/len;
    const h = Math.hypot(a, c), r = c/h, t = -a/h;
    const m = -800.1 / 799.9, depth = a*x + b*y + c*z;
    p[0] = w*r; p[1] = f*b*t; p[2] = m*a; p[3] = -a;
    p[4] = 0; p[5] = f*h; p[6] = m*b; p[7] = -b;
    p[8] = w*t; p[9] = -f*b*r; p[10] = m*c; p[11] = -c;
    p[12] = -w*(r*x + t*z); p[13] = -f*(b*t*x + h*y - b*r*z);
    p[14] = -m*depth - 160/799.9; p[15] = depth;
    s.eye[0] = x; s.eye[1] = y; s.eye[2] = z;
}

function forest(s) {
    s.clear = [0.83, 0.91, 0.96]; s.fog = 0.008;
    s.light = [-0.9, -0.6, -0.25]; s.sun = [1.0, 0.84, 0.64];
    ground(s, 600, 600, [0.12, 0.63, 0.85]);
    const faces = [];
    for (const [height, base, radius] of [[2.2,0,1.15], [3.6,1.25,0.88]]) {
        for (let i = 0; i < 5; i++) {
            const a = tau*i/5, b = tau*(i+1)/5;
            faces.push([[radius*cos(a),base,radius*sin(a)], [0,height,0],
                        [radius*cos(b),base,radius*sin(b)]]);
        }
    }
    const pines = batch(s, solid(faces), 100000);
    const greens = [[0.04,0.30,0.23], [0.08,0.43,0.29], [0.18,0.52,0.24], [0.58,0.62,0.16]];
    const bend = z => 12*sin(z*0.055);
    const hill = (x,z) => 0.2 + abs(x - bend(z)) * (0.17 + 0.09*sin(z*0.066 + x*0.036));
    for (let i = 0; i < 100000; i++) {
        const z = 110 - floor(i/250) + random(i*4);
        const offset = i%250 - 125 + random(i*4+1);
        const x = bend(z) + offset + (offset < 0 ? -4 : 4);
        const r = random(i*4+2);
        const color = greens[Math.min(3, floor(1.6 + 1.2*sin(0.077*x + z*0.09) + r))];
        put(pines, i, x, hill(x,z)-0.25, z, r*tau, 0.7 + random(i*4+3), color);
    }
    // Sloping banks close the canopy, leaving a winding channel through the valley.
    const banks = [];
    for (const side of [-1, 1]) {
        const point = (z,d) => {
            const x = bend(z) + side*d;
            return [x, d === 3 ? -0.05 : hill(x,z), z];
        };
        for (let z = -290; z < 114; z += 2) {
            for (let d = 3; d < 133; d += 10) {
                const face = [point(z,d), point(z+2,d), point(z+2,d+10), point(z,d+10)];
                banks.push(side === 1 ? face : face.reverse());
            }
        }
    }
    put(batch(s, solid(banks), 1), 0, 0, 0, 0, 0, 1, [0.09,0.21,0.10]);
    return time => {
        const z = 82 - 54*sin(time*0.26);
        camera(s, bend(z)+5, 17+3*sin(time*0.53), z, bend(z-30), 3, z-30);
    };
}

const neon = [[0.15,1,0.93], [1,0.21,0.56], [1,0.64,0.18], [0.29,0.49,1]];

function city(s) {
    s.clear = [0.085,0.055,0.195]; s.fog = 0.014; s.ambient = 0.66;
    s.sun = [0.24,0.23,0.56];
    ground(s, 120, 120, [0.075,0.07,0.18]);
    const towers = batch(s, box(3, 10, 3), 256);
    towers.keepSource = true; // Sample tower centres from the CPU on each update.
    const lights = batch(s, box(0.33, 0.33, 0.33), 256, true);
    const windows = batch(s, box(2.7, 0.4, 0.05), 256*4*8, true);
    // All adapters receive the same packed poses. Only RGB changes after initialization.
    windows.tintOnly = true;
    for (let i = 0; i < 256; i++) {
        const x = (i%16 - 7.5)*6, z = (floor(i/16) - 7.5)*6;
        const scale = 0.35 + 1.05*random(i+1);
        put(towers, i, x, 0, z, 0, scale, [0.075,0.09,0.19]);
        for (let j = 0; j < 32; j++) {
            const a = (j%4) * PI/2;
            put(windows, 32*i+j, x+1.5*scale*sin(a), (1+floor(j/4))*scale,
                z+1.5*scale*cos(a), a, scale, neon[i%4]);
        }
    }
    // Each tower's moving emitter lights its own floor strips, sampled at
    // their centres with inverse-square falloff. This is shared CPU work.
    return time => {
        for (let i = 0; i < 256; i++) {
            const phase = i*3.7 + time*1.8, size = towers.data[i*8+4];
            const x = towers.data[i*8] + 2.5*size*sin(phase);
            const y = size*(5 + 4.6*cos(phase*0.73)), z = towers.data[i*8+2] + 2.5*size*cos(phase);
            const col = neon[(i+floor(i/16))%4];
            put(lights, i, x, y, z, 0, 1, col, 3);
            const a = windows.data;
            for (let j = i*256; j < (i+1)*256; j += 8) {
                const dx = a[j]-x, dy = a[j+1]-y, dz = a[j+2]-z;
                const gain = 0.12 + 4/(1 + dx*dx + dy*dy + dz*dz);
                a[j+5] = col[0]*gain; a[j+6] = col[1]*gain; a[j+7] = col[2]*gain;
            }
        }
        const angle = time*0.22 + 0.42;
        camera(s, 57*sin(angle), 24 + 4*sin(time), 57*cos(angle), 0, 5, 0);
    };
}

function ball() {
    const vertices = [], indices = [];
    for (let ring = 0; ring <= 6; ring++) {
        const h = ring * PI / 6;
        for (let j = 0; j < 10; j++) {
            const yaw = j*tau/10;
            const x = sin(h)*cos(yaw), y = cos(h), z = sin(h)*sin(yaw);
            vertices.push(x,y,z,x,y,z);
            const a = ring*10 + j, b = ring*10 + (j+1)%10;
            if (ring > 0 && ring < 6) indices.push(a,b,a+10);
            if (ring < 5) indices.push(a+10,b,b+10);
        }
    }
    return {vertices: new Float32Array(vertices), indices: new Uint32Array(indices)};
}

function physics(s) {
    s.clear = [0.65,0.79,0.98]; s.fog = 0.008;
    ground(s, 45, 31, [0.23,0.28,0.39]);
    const border = batch(s, box(45,0.4,0.45), 2);
    for (let i = 0; i < 2; i++) put(border, i, 0, 0, 15 - 30*i, 0, 1, neon[0]);
    const balls = batch(s, ball(), 1000, true);
    const spots = batch(s, box(1.4,0.01,1.4), 1000, true);
    const shadow = [0.065,0.089,0.16];
    // Exact ballistic replay between elastic bounces. Each ball stays in
    // its own 1 m lane, so playback can seek without integrating prior frames.
    return time => {
        for (let i = 0; i < 1000; i++) {
            const x = i%40 - 19.5, z = floor(i/40) - 12;
            const period = 1 + random(i+1)*1.8;
            const phase = (time + random(i+2)*period) % period;
            const h = 4.905*phase*(period-phase);
            put(balls, i, x, 0.4+h, z, 0, 0.4, neon[(floor(i/40) + i)%4]);
            put(spots, i, x, 0, z, 0, 0.52/(1+0.18*h), shadow);
        }
        const a = 0.38 + time*0.32;
        camera(s, 24*sin(a), 14+4*sin(time*0.57), 24*cos(a), 0, 3, 0);
    };
}

function flight(s) {
    s.clear = [1,0.77,0.56]; s.fog = 0.007; s.sun = [1.05,0.85,0.7];
    const rows = 80, across = 32, pitch = 6;
    const cliffs = batch(s, box(6,54,6), rows*across, true);
    const track = batch(s, box(24,1,6), rows, true);
    const lines = batch(s, box(0.26,0.08,5.4), rows*2, true);
    const road = [0.19,0.24,0.31], rock = [0.97,0.37,0.18], white = [1,1,1];
    const wing = solid([
        [[-3,0,1], [0,0.4,0], [0,0,-3]], [[3,0,1], [0,0,-3], [0,0.4,0]],
        [[-3,0,1], [0,0,1], [0,0.4,0]], [[3,0,1], [0,0.4,0], [0,0,1]]
    ]);
    const ship = batch(s, wing, 1, true);
    const engine = batch(s, box(0.5,0.32,1.8), 2, true);
    const trail = batch(s, box(0.25,0.16,1.75), 2, true);
    const slots = new Float64Array(rows).fill(NaN);
    const turn = z => 6*sin(z*0.028);
    return time => {
        const z = -120*time;
        // Refill just the rows crossing the horizon of this ring buffer.
        const end = floor(z/pitch) + 4;
        let lo = rows, hi = 0;
        for (let i = end-rows+1; i <= end; i++) {
            const k = ((i%rows) + rows)%rows;
            if (slots[k] === i) continue;
            slots[k] = i;
            lo = Math.min(lo,k);
            hi = Math.max(hi,k+1);
            const x = turn(i*pitch);
            put(track, k, x, -1, i*pitch, 0, 1, road);
            for (let j = 0; j < 2; j++) {
                put(lines, 2*k+j, x + 18*j-9, 0, i*pitch, 0, 1, neon[0], 1.35);
            }
            for (let j = 0; j < across; j++) {
                const d = j-15.5, r = random(i*across+j);
                const h = 3 + abs(d)*2.2 + 7*sin(i*0.39+j*0.71) + r*7;
                put(cliffs, k*across+j, x + d*pitch + Math.sign(d)*12,
                    Math.max(1,h)-54, i*pitch, 0, 1, rock, 0.6+0.4*r);
            }
        }
        // On a seek the span can wrap. Uploading through the gap is conservative.
        cliffs.first = lo*across; cliffs.end = hi*across;
        track.first = lo; track.end = hi;
        lines.first = lo*2; lines.end = hi*2;
        const x = turn(z), y = 5 + sin(2*time), yaw = 0.17*cos(z*0.028);
        put(ship, 0, x, y, z, yaw, 1, white);
        for (let j = 0; j < 2; j++) {
            put(engine, j, x+2*j-1, y, z+0.1, yaw, 1, road);
            put(trail, j, x+2*j-1, y, z+1.65, yaw, 1, neon[0], 1.5);
        }
        camera(s, x, y+3, z+9, turn(z-24), 5, z-24);
    };
}

function arena(s) {
    s.clear = [0.15,0.22,0.37]; s.fog = 0.013;
    ground(s, 46, 46, [0.17,0.28,0.34]);
    const stadium = batch(s, box(2,1.1,2), 72*5);
    for (let i = 0; i < 72*5; i++) {
        const a = i*tau/72, step = floor(i/72);
        put(stadium, i, (19+step)*sin(a), step, (19+step)*cos(a), a, 1,
            step === 3 ? neon[i%4] : s.clear);
    }
    const circle = batch(s, box(0.9,0.015,0.09), 100);
    for (let i = 0; i < 100; i++) {
        const a = i*tau/100;
        put(circle, i, 14*sin(a), 0, 14*cos(a), a, 1, neon[0]);
    }
    const players = 64;
    const body = batch(s, box(0.72,0.84,0.44), players, true);
    const head = batch(s, box(0.6,0.55,0.56), players, true);
    const visor = batch(s, box(0.5,0.17,0.07), players, true);
    const limbs = batch(s, box(0.24,0.62,0.26), players*4, true);
    const dark = [0.05,0.09,0.16];
    // Interpolate synthetic 10 Hz snapshots of opposing runners. Time
    // between snapshots also drives the alternating arm and leg poses.
    return time => {
        const tick = floor(time*10), alpha = time*10 - tick;
        for (let i = 0; i < players; i++) {
            const lane = floor(i/16), radius = 5+lane*3.4, dir = lane%2 ? 1 : -1;
            const speed = dir*0.46/radius;
            const a = i*tau/16 + tick*speed, b = a+speed;
            const x = radius*(sin(a) + (sin(b)-sin(a))*alpha);
            const z = radius*(cos(a) + (cos(b)-cos(a))*alpha);
            const yaw = a+speed*alpha + dir*PI/2, c = cos(yaw), f = sin(yaw);
            const stride = sin(i+time*11), y = 0.65 + 0.1*abs(stride);
            const color = neon[lane%2];
            put(body, i, x, y, z, yaw, 1, color);
            put(head, i, x, y+0.88, z, yaw, 1, color, 1.35);
            put(visor, i, x+f*0.28, y+1.1, z+c*0.28, yaw, 1, dark);
            for (let j = 0; j < 4; j++) {
                const side = (j%2)*2-1, arm = j < 2;
                const dx = side*(arm ? 0.49 : 0.19), dz = side*stride*(arm ? 0.26 : -0.21);
                put(limbs, i*4+j, x+dx*c+dz*f, arm ? y+0.11 : Math.max(dz,0),
                    z-dx*f+dz*c, yaw, 1, dark);
            }
        }
        const a = time*0.43;
        camera(s, 17*sin(a), 8+3*sin(time), 17*cos(a), 0, 1, 0);
    };
}

export function createScene(name, aspect) {
    if (!scenes.includes(name) || !Number.isFinite(aspect) || aspect <= 0) {
        throw new RangeError('Invalid scene or aspect ratio');
    }
    const s = {
        batches: [], clip: new Float32Array(16), eye: new Float32Array(3), aspect,
        light: [-0.75,-1,-0.35], sun: [0.88,0.86,0.85], ambient: 0.34
    };
    const draw = {forest, city, physics, flight, arena}[name](s);
    s.update = frame => draw(frame / 60);
    s.update(0);
    return s;
}
