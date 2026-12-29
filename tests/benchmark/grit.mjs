// The C drive's terrain projection, evaluated once at upload for every adapter.
export const GRIT_SIZE = 512;

export function gritUV(vertices) {
    const uv = new Float32Array(vertices.length / 3);
    const f = Math.fround;
    for (let i = 0, j = 0; i < vertices.length; i += 6) {
        const y = vertices[i+1];
        uv[j++] = f(vertices[i] + f(f(.31) * y)) / 14;
        uv[j++] = f(vertices[i+2] + f(f(1.27) * y)) / 14;
    }
    return uv;
}

// The first static part starts both the grouped ground mesh and the separate
// terrain draws. Check its projected UVs in the actual (possibly interleaved) VBO.
function verifyProjection(gl, uv, scene) {
    const expected = gritUV(scene.batches.find(b => !b.dynamic).vertices);
    const stride = (gl.getVertexAttrib(uv, gl.VERTEX_ATTRIB_ARRAY_STRIDE) || 8) / 4;
    const offset = gl.getVertexAttribOffset(uv, gl.VERTEX_ATTRIB_ARRAY_POINTER);
    if (gl.getVertexAttrib(uv, gl.VERTEX_ATTRIB_ARRAY_TYPE) !== gl.FLOAT ||
        gl.getVertexAttrib(uv, gl.VERTEX_ATTRIB_ARRAY_SIZE) !== 2 ||
        gl.getVertexAttrib(uv, gl.VERTEX_ATTRIB_ARRAY_DIVISOR) !== 0 ||
        !expected.some((v,i) => v !== expected[i % 2])) throw Error('Invalid terrain UVs');
    const actual = new Float32Array((expected.length / 2 - 1) * stride + 2);
    const previous = gl.getParameter(gl.ARRAY_BUFFER_BINDING);
    try {
        gl.bindBuffer(gl.ARRAY_BUFFER, gl.getVertexAttrib(uv, gl.VERTEX_ATTRIB_ARRAY_BUFFER_BINDING));
        gl.getBufferSubData(gl.ARRAY_BUFFER, offset, actual);
    } finally {
        gl.bindBuffer(gl.ARRAY_BUFFER, previous);
    }
    if (expected.some((v,i) => v !== actual[Math.floor(i/2) * stride + i%2]))
        throw Error('Terrain UV mismatch');
}

// Called from the first untimed audit only. Inspect the draw's actual WebGL bindings.
export function checkSurface(gl, surfaces, scene) {
    const program = gl.getParameter(gl.CURRENT_PROGRAM);
    const uv = gl.getAttribLocation(program, 'a_uv');
    const albedo = gl.getUniformLocation(program, 'u_albedo');
    if (!albedo || uv < 0 || !gl.getVertexAttrib(uv, gl.VERTEX_ATTRIB_ARRAY_ENABLED))
        throw Error('Missing terrain UV or albedo');
    const unit = gl.getUniform(program, albedo);
    const active = gl.getParameter(gl.ACTIVE_TEXTURE);
    gl.activeTexture(gl.TEXTURE0 + unit);
    try {
        const target = gl.TEXTURE_2D;
        const sampler = gl.getParameter(gl.SAMPLER_BINDING);
        const param = key => sampler ? gl.getSamplerParameter(sampler, key) : gl.getTexParameter(target, key);
        const ext = gl.getExtension('EXT_texture_filter_anisotropic');
        if (param(gl.TEXTURE_MIN_FILTER) !== gl.LINEAR_MIPMAP_LINEAR ||
            param(gl.TEXTURE_MAG_FILTER) !== gl.LINEAR ||
            param(gl.TEXTURE_WRAP_S) !== gl.REPEAT || param(gl.TEXTURE_WRAP_T) !== gl.REPEAT ||
            (ext && param(ext.TEXTURE_MAX_ANISOTROPY_EXT) !== 1))
            throw Error('Mismatched texture filtering');
        const texture = gl.getParameter(gl.TEXTURE_BINDING_2D);
        if (gl.getTexParameter(target, gl.TEXTURE_BASE_LEVEL) !== 0)
            throw Error('Mismatched texture base level');
        if (surfaces.size === 1 && !surfaces.has(texture)) {
            const last = Math.log2(GRIT_SIZE);
            if (gl.getTexParameter(target, gl.TEXTURE_MAX_LEVEL) < last ||
                param(gl.TEXTURE_MIN_LOD) > 0 || param(gl.TEXTURE_MAX_LOD) < last)
                throw Error('Restricted terrain mip range');
            verifyProjection(gl, uv, scene);
        }
        surfaces.add(texture);
    } finally {
        gl.activeTexture(active);
    }
}

// Read the bound sRGB texture back, catching flipped or substituted data even
// if every adapter silently used the same fallback. Truck draws precede terrain.
export function verifyGrit(gl, surfaces, pixels) {
    const [white, grit] = surfaces;
    if (surfaces.size !== 2 || !white || !grit) throw Error('Expected two albedos');
    const old = gl.getParameter(gl.READ_FRAMEBUFFER_BINDING);
    const probe = gl.createFramebuffer();
    if (!probe) throw Error('Unable to check terrain texture');
    try {
        const read = gl.READ_FRAMEBUFFER;
        gl.bindFramebuffer(read, probe);
        function attach(texture, level) {
            gl.framebufferTexture2D(read, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, texture, level);
            if (gl.checkFramebufferStatus(read) !== gl.FRAMEBUFFER_COMPLETE ||
                gl.getFramebufferAttachmentParameter(read, gl.COLOR_ATTACHMENT0,
                    gl.FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING) !== gl.SRGB)
                throw Error('Expected sRGB albedo');
        }
        function inspect(texture, size, expected, label) {
            attach(texture, 0);
            const bytes = new Uint8Array(expected.length);
            gl.readPixels(0, 0, size, size, gl.RGBA, gl.UNSIGNED_BYTE, bytes);
            if (bytes.some((x,i) => x !== expected[i])) throw Error(label + ' data mismatch');
        }
        inspect(white, 1, [255,255,255,255], 'Truck');
        inspect(grit, GRIT_SIZE, pixels, 'Terrain');
        // Immutable storage can have a complete but unpopulated mip chain.
        // Grit is opaque and nonblack. Mip rounding can differ across drivers.
        const texel = new Uint8Array(4);
        for (let level = 1; level <= Math.log2(GRIT_SIZE); ++level) {
            attach(grit, level);
            texel.fill(0);
            gl.readPixels(0, 0, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, texel);
            if (texel[3] !== 255 || !(texel[0] || texel[1] || texel[2]))
                throw Error('Unpopulated terrain mip ' + level);
        }
    } finally {
        gl.bindFramebuffer(gl.READ_FRAMEBUFFER, old);
        gl.deleteFramebuffer(probe);
    }
}
