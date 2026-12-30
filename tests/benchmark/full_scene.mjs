// Run each engine's geometry path twice. The common resolve consumes its real colour and
// depth attachments so the same material, shadow filter and display mapping apply everywhere.
const SIZE = 2048;
const RADIUS = 84;
const DEPTH = 320;

// Orthographic light camera centred ahead of the viewer. Snap in light space to prevent
// subtexel shadow drift as the camera flies, without changing the game camera itself.
export function lightClip(out, {eye, light, clip}) {
    const [x,y,z] = light;
    const n = Math.hypot(x,y,z), h = Math.hypot(x,z);
    if (!(h > 0 && n > 0)) throw Error('Expected oblique sunlight');
    const cx = eye[0] + 36*clip[3], cy = eye[1] + 36*clip[7], cz = eye[2] + 36*clip[11];
    function axis(i, a, b, c, extent) {
        out[i] = a / extent;
        out[4+i] = b / extent;
        out[8+i] = c / extent;
        const d = -(a*cx + b*cy + c*cz) / extent;
        out[12+i] = i === 2 ? d : Math.round(d * SIZE/2) * 2/SIZE;
    }
    axis(0, -z/h, 0, x/h, RADIUS);
    axis(1, -x*y/(h*n), h/n, -y*z/(h*n), RADIUS);
    axis(2, x/n, y/n, z/n, DEPTH);
    out[3] = out[7] = out[11] = 0;
    out[15] = 1;
}

const VERTEX = `#version 300 es
out vec2 uv;
out vec3 ray;
uniform mat4 camera;
void main() {
    uv = vec2(gl_VertexID == 1 ? 2.0 : 0.0, gl_VertexID == 2 ? 2.0 : 0.0);
    vec2 ndc = 2.0 * uv - 1.0;
    gl_Position = vec4(ndc, 0.0, 1.0);
    mat4 rows = transpose(camera);
    vec3 x = rows[0].xyz, y = rows[1].xyz;
    ray = rows[3].xyz + x * (ndc.x / dot(x,x)) + y * (ndc.y / dot(y,y));
}`;

const fragment = shadowTest => `#version 300 es
precision highp float;
precision highp sampler2D;
in vec2 uv;
in vec3 ray;
uniform vec3 eye;
uniform float fog;
uniform mat4 light;
uniform sampler2D colour, depth;
vec3 v_shadow;
${shadowTest}
out vec4 result;
float visibility(float z) {
    // Match near/far in scenes.mjs. Perspective depth and the ray share camera-space Z.
    float distanceZ = 80.0 / (800.0 - z * 799.9);
    vec3 world = eye + ray * distanceZ;
    v_shadow = (light * vec4(world, 1.0)).xyz * 0.5 + 0.5;
    vec2 gradient = shadow_gradient();
    if (z >= 1.0) return 1.0;
    int layer;
    float sun = shadow_attenuation(gradient, layer);
    float edge = max(abs(v_shadow.x - 0.5), abs(v_shadow.y - 0.5));
    return mix(1.0, sun, exp(-fog * distanceZ) * (1.0-smoothstep(0.4,0.5,edge)));
}
void main() {
    vec3 lit = texture(colour,uv).rgb * visibility(texture(depth,uv).r);
    vec3 mapped = lit * (2.51 * lit + 0.03) / (lit * (2.43 * lit + 0.59) + 0.14);
    result = vec4(pow(clamp(mapped, 0.0, 1.0), vec3(1.0/2.2)), 1.0);
}`;

function display(gl, receiver) {
    const program = gl.createProgram();
    for (const [kind, source] of [[gl.VERTEX_SHADER,VERTEX], [gl.FRAGMENT_SHADER,fragment(receiver)]]) {
        const shader = gl.createShader(kind);
        gl.shaderSource(shader, source);
        gl.compileShader(shader);
        if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) throw Error(gl.getShaderInfoLog(shader));
        gl.attachShader(program, shader);
        gl.deleteShader(shader);
    }
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) throw Error(gl.getProgramInfoLog(program));
    return program;
}

function target(gl, width, height, lit) {
    const framebuffer = gl.createFramebuffer();
    if (!framebuffer) throw Error('Framebuffer allocation failed');
    gl.bindFramebuffer(gl.FRAMEBUFFER, framebuffer);
    function attach(format, point) {
        const texture = gl.createTexture();
        gl.bindTexture(gl.TEXTURE_2D, texture);
        gl.texStorage2D(gl.TEXTURE_2D, 1, format, width, height);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
        gl.framebufferTexture2D(gl.FRAMEBUFFER, point, gl.TEXTURE_2D, texture, 0);
        return texture;
    }
    const depth = attach(gl.DEPTH_COMPONENT24, gl.DEPTH_ATTACHMENT);
    const colour = lit && attach(gl.RGBA16F, gl.COLOR_ATTACHMENT0);
    if (!lit) {
        gl.drawBuffers([gl.NONE]);
        gl.readBuffer(gl.NONE);
    }
    if (gl.checkFramebufferStatus(gl.FRAMEBUFFER) !== gl.FRAMEBUFFER_COMPLETE)
        throw Error('Incomplete scene framebuffer');
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    return {framebuffer, width, height, depth, colour};
}

export function fullScene(gl, scene, draw, receiver) {
    if (!gl.getExtension('EXT_color_buffer_float')) throw Error('HDR scene target unavailable');
    const width = gl.drawingBufferWidth, height = gl.drawingBufferHeight;
    const active = gl.getParameter(gl.ACTIVE_TEXTURE);
    // The workload uses unit zero for albedo. Keep the three output textures on private units.
    gl.activeTexture(gl.TEXTURE0 + 12);
    const shadow = target(gl, SIZE, SIZE, false), lit = target(gl, width, height, true);
    const program = display(gl, receiver), previous = gl.getParameter(gl.CURRENT_PROGRAM);
    const uniform = name => gl.getUniformLocation(program, name);
    const camera = uniform('camera'), light = uniform('light'), eye = uniform('eye');
    gl.useProgram(program);
    const strength = uniform('u_shadow_strength');
    gl.uniform1i(uniform('u_shadow_filtered'), 1);
    gl.uniform1f(uniform('u_shadow_bias'), 0.00008);
    gl.uniform1f(strength, 0.54);
    gl.uniform1f(uniform('fog'), scene.fog);
    for (const [slot, name, tex] of [[12,'depth',lit.depth], [13,'colour',lit.colour], [14,'u_shadow_map',shadow.depth]]) {
        gl.activeTexture(gl.TEXTURE0 + slot);
        gl.bindTexture(gl.TEXTURE_2D, tex);
        gl.uniform1i(uniform(name), slot);
    }
    gl.activeTexture(active);
    gl.useProgram(previous);
    const clip = new Float32Array(16), sunlight = new Float32Array(16);
    function frame() {
        clip.set(scene.clip);
        lightClip(sunlight, scene);
        scene.clip.set(sunlight);
        gl.bindFramebuffer(gl.FRAMEBUFFER, shadow.framebuffer);
        gl.viewport(0,0,SIZE,SIZE);
        draw(true, SIZE);
        scene.clip.set(clip);
        gl.bindFramebuffer(gl.FRAMEBUFFER, lit.framebuffer);
        gl.viewport(0,0,width,height);
        draw(false);
        gl.bindFramebuffer(gl.FRAMEBUFFER, null);
        present();
    }
    function present() {
        // Leave the engine's cached program and vertex array current for the next view.
        const bound = gl.getParameter(gl.CURRENT_PROGRAM);
        const vao = gl.getParameter(gl.VERTEX_ARRAY_BINDING);
        gl.bindVertexArray(null);
        gl.disable(gl.DEPTH_TEST);
        gl.useProgram(program);
        gl.uniformMatrix4fv(camera, false, clip);
        gl.uniformMatrix4fv(light, false, sunlight);
        gl.uniform3fv(eye, scene.eye);
        gl.drawArrays(gl.TRIANGLES, 0, 3);
        gl.useProgram(bound);
        gl.bindVertexArray(vao);
        gl.enable(gl.DEPTH_TEST);
    }
    // A submitted shadow view alone does not prove the map influenced a visible pixel.
    // Test its actual contribution outside timings, then restore the normal display.
    frame.shadowPixels = () => {
        function capture() {
            const pixels = new Uint8Array(width * height * 4);
            gl.readPixels(0, 0, width, height, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
            return new Uint32Array(pixels.buffer);
        }
        const normal = capture();
        const previous = gl.getParameter(gl.CURRENT_PROGRAM);
        gl.useProgram(program);
        gl.uniform1f(strength, 0);
        present();
        const unshadowed = capture();
        gl.uniform1f(strength, 0.54);
        present();
        gl.useProgram(previous);
        let count = 0;
        for (let i = 0; i < normal.length; i++) count += normal[i] !== unshadowed[i];
        if (!count) throw Error('The shadow map had no effect');
        return count;
    };
    // Called only by untimed GL instrumentation.
    frame.pass = () => {
        const bound = gl.getParameter(gl.DRAW_FRAMEBUFFER_BINDING);
        const [name, target] = bound === shadow.framebuffer ? ['shadow', shadow] :
            bound === lit.framebuffer ? ['lit', lit] : ['display', lit];
        const [x,y,w,h] = gl.getParameter(gl.VIEWPORT);
        if (x || y || w !== target.width || h !== target.height || (name === 'display' && bound))
            throw Error('Unexpected target or viewport in ' + name);
        return name;
    };
    return frame;
}
