// Keep the engine's column-major matrices and the two vec4 instance attributes.
struct View {
    clip: mat4x4<f32>,
    clearAmbient: vec4<f32>,
    lightIntensity: vec4<f32>,
    sun: vec3<f32>,
}
struct Instance {
    rootYaw: vec4<f32>,
    scaleTint: vec4<f32>,
}

@group(0) @binding(0) var<uniform> view: View;
@group(0) @binding(1) var<storage, read> records: array<Instance>;
@group(0) @binding(2) var<storage, read_write> ranks: array<u32>;
@group(0) @binding(3) var<storage, read_write> blocks: array<u32>;
// The first five words are the WebGPU drawIndexedIndirect ABI. Keep the
// mesh radius with this batch so the camera only needs one upload per pass.
struct Draw {
    indexCount: u32,
    instanceCount: u32,
    firstIndex: u32,
    baseVertex: i32,
    firstInstance: u32,
    radius: f32,
}
@group(0) @binding(4) var<storage, read_write> command: Draw;
@group(0) @binding(5) var<storage, read_write> selected: array<u32>;
// The same buffer becomes read-only during the subsequent render pass.
@group(0) @binding(6) var<storage, read> visible: array<u32>;

// Test all six original GL clip planes before remapping Z for WebGPU.
fn inFrustum(item: Instance) -> bool {
    let p = view.clip * vec4f(item.rootYaw.xyz, 1.0);
    let rows = transpose(view.clip);
    let radius = command.radius * item.scaleTint.x;
    for (var i = 0u; i < 3u; i++) {
        let w = rows[3].xyz;
        let axis = rows[i].xyz;
        if (p.w + p[i] < -radius * length(w + axis) ||
            p.w - p[i] < -radius * length(w - axis)) {
            return false;
        }
    }
    return true;
}

// A stable prefix scan preserves the last writer at equal depth. Inactive lanes
// in the final group must still participate in every barrier.
var<workgroup> prefix: array<u32, 64>;
@compute @workgroup_size(64)
fn classify(@builtin(global_invocation_id) id: vec3u, @builtin(local_invocation_index) lane: u32,
            @builtin(workgroup_id) group: vec3u) {
    var keep = false;
    if (id.x < arrayLength(&records)) {
        keep = inFrustum(records[id.x]);
    }
    prefix[lane] = select(0u, 1u, keep);
    workgroupBarrier();
    for (var step = 1u; step < 64u; step *= 2u) {
        var earlier = 0u;
        if (lane >= step) {
            earlier = prefix[lane - step];
        }
        workgroupBarrier();
        prefix[lane] += earlier;
        workgroupBarrier();
    }
    if (id.x < arrayLength(&records)) {
        ranks[id.x] = select(0u, prefix[lane], keep);
    }
    if (lane == 63u) {
        blocks[group.x] = prefix[lane];
    }
}

// At most 4096 totals. One invocation turns them into exclusive offsets and
// updates instanceCount in the five-word drawIndexedIndirect record.
@compute @workgroup_size(1)
fn offsets() {
    var total = 0u;
    for (var i = 0u; i < arrayLength(&blocks); i++) {
        let count = blocks[i];
        blocks[i] = total;
        total += count;
    }
    command.instanceCount = total;
}

@compute @workgroup_size(64)
fn compact(@builtin(global_invocation_id) id: vec3u, @builtin(workgroup_id) group: vec3u) {
    if (id.x < arrayLength(&ranks)) {
        let rank = ranks[id.x];
        if (rank > 0u) {
            selected[blocks[group.x] + rank - 1u] = id.x;
        }
    }
}

struct Surface {
    @builtin(position) position: vec4f,
    @location(0) normal: vec3f,
    @location(1) @interpolate(flat) tint: vec3f,
}

@vertex
fn vertex(@location(0) point: vec3f, @location(1) normal: vec3f,
          @builtin(instance_index) i: u32) -> Surface {
    let item = records[visible[i]];
    let c = cos(item.rootYaw.w);
    let s = sin(item.rootYaw.w);
    let turn = mat2x2f(c, -s, s, c);
    let pair = turn * point.xz;
    let n = turn * normal.xz;
    let world = item.rootYaw.xyz + vec3f(pair.x, point.y, pair.y) * item.scaleTint.x;
    let p = view.clip * vec4f(world, 1.0);
    // Rasterize in the same bottom-up viewport as WebGL. Flipping the sign
    // before viewport rounding matters for subpixel triangle edges.
    return Surface(vec4f(p.x, -p.y, 0.5 * (p.z + p.w), p.w),
                   vec3f(n.x, normal.y, n.y), item.scaleTint.yzw);
}

@fragment
fn fragment(input: Surface) -> @location(0) vec4f {
    let direction = view.lightIntensity.xyz;
    let travel = direction / max(length(direction), 1e-20);
    let direct = max(dot(normalize(input.normal), -travel), 0.0);
    let sun = view.sun * view.lightIntensity.w;
    let light = vec3f(view.clearAmbient.w) + sun * direct;
    return vec4f(input.tint * light, 1.0);
}

// Display the bottom-up image without filtering, resampling or a CPU copy.
@group(0) @binding(7) var source: texture_2d<f32>;

@vertex
fn screen(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    let xy = array<vec2f,3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(xy[i], 0.0, 1.0);
}

@fragment
fn present(@builtin(position) p: vec4f) -> @location(0) vec4f {
    let row = i32(textureDimensions(source).y) - 1 - i32(p.y);
    return textureLoad(source, vec2i(i32(p.x), row), 0);
}
