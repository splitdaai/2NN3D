// The main canvas stays owned by SDL. Both backends resolve into a private
// texture before a pixel-exact WebGL 2 blit. No JS pixel arrays or readPixels.
addToLibrary({
    $webInset: {
        state: null,
        release(s) {
            const gl = s.gl;
            gl.deleteTexture(s.color);
            gl.deleteRenderbuffer(s.depth);
            gl.deleteFramebuffer(s.target);
            s.target = s.color = s.depth = null;
        },
        resize(s, width, height) {
            if (s.target && s.width === width && s.height === height) return true;
            webInset.release(s);
            const gl = s.gl;
            s.target = gl.createFramebuffer();
            s.color = gl.createTexture();
            s.depth = gl.createRenderbuffer();
            if (!s.target || !s.color || !s.depth) {
                webInset.release(s);
                return false;
            }
            gl.bindFramebuffer(gl.FRAMEBUFFER, s.target);
            gl.bindTexture(gl.TEXTURE_2D, s.color);
            gl.texStorage2D(gl.TEXTURE_2D, 1, gl.RGBA8, width, height);
            gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0,
                                    gl.TEXTURE_2D, s.color, 0);
            gl.bindTexture(gl.TEXTURE_2D, null);
            gl.bindRenderbuffer(gl.RENDERBUFFER, s.depth);
            gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_COMPONENT24, width, height);
            gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT,
                                       gl.RENDERBUFFER, s.depth);
            gl.bindRenderbuffer(gl.RENDERBUFFER, null);
            const ready = gl.checkFramebufferStatus(gl.FRAMEBUFFER) === gl.FRAMEBUFFER_COMPLETE;
            gl.bindFramebuffer(gl.FRAMEBUFFER, null);
            if (!ready) {
                webInset.release(s);
                return false;
            }
            s.width = width;
            s.height = height;
            if (s.canvas) {
                s.canvas.width = width;
                s.canvas.height = height;
            }
            return true;
        },
        fallback(s) {
            s.gpu?.close();
            s.gpu = null;
            s.canvas = null;
            Module['instanceDevice'] = s.fallback;
        }
    },

    web_inset_open__deps: ['$webInset'],
    web_inset_open(request) {
        const gl = Module['ctx'];
        if (Module['instanceDevice'] || !gl || gl.isContextLost() ||
            gl.getContextAttributes().antialias) return false;
        const s = {gl, fallback:{backend:'webgl2', mode:() => 1}};
        s.limit = Math.min(gl.getParameter(gl.MAX_TEXTURE_SIZE),
                           gl.getParameter(gl.MAX_RENDERBUFFER_SIZE));
        webInset.state = s;
        Module['instanceDevice'] = s.fallback;
        if (request && globalThis.navigator?.gpu && globalThis.document) {
            s.canvas = document.createElement('canvas');
            import('./web_instances.mjs')
                .then(m => webInset.state === s ? m.createGPU(s.canvas) : null)
                .then(device => {
                    if (webInset.state !== s) return device?.close();
                    // Synchronous submission failures must also restore the game framebuffer.
                    for (const op of ['upload', 'update', 'draw']) {
                        const submit = device[op];
                        device[op] = (...args) => {
                            try { return submit(...args); }
                            catch { return false; }
                        };
                    }
                    s.gpu = device;
                })
                .catch(() => { s.canvas = null; });
        }
        return true;
    },

    web_inset_begin__deps: ['$webInset'],
    web_inset_begin(x, y, width, height) {
        const s = webInset.state;
        const gl = Module['ctx'];
        if (!s || s.gl !== gl || gl.isContextLost() || width > s.limit || height > s.limit ||
            x + width > gl.drawingBufferWidth || y + height > gl.drawingBufferHeight ||
            !webInset.resize(s, width, height)) return 0;
        s.x = x;
        s.y = y;
        if (s.gpu && !s.gpu.mode()) webInset.fallback(s);
        Module['instanceDevice'] = s.gpu || s.fallback;
        gl.bindFramebuffer(gl.FRAMEBUFFER, s.target);
        gl.viewport(0, 0, width, height);
        return Module['instanceDevice'].mode();
    },

    web_inset_end__deps: ['$webInset'],
    web_inset_end(drawn) {
        const s = webInset.state;
        const {gl, x, y, width, height} = s;
        gl.bindFramebuffer(gl.DRAW_FRAMEBUFFER, null);
        gl.viewport(0, 0, gl.drawingBufferWidth, gl.drawingBufferHeight);
        try {
            if (gl.isContextLost()) return 0;
            if (!drawn) {
                if (!s.gpu) return 0;
                webInset.fallback(s);
                return -1;
            }
            if (s.gpu) {
                gl.bindTexture(gl.TEXTURE_2D, s.color);
                gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, gl.RGBA, gl.UNSIGNED_BYTE, s.canvas);
            }
            // Canvas sources are top-down. The GL fallback rendered bottom-up.
            gl.blitFramebuffer(0, s.gpu ? height : 0, width, s.gpu ? 0 : height,
                               x, y, x + width, y + height, gl.COLOR_BUFFER_BIT, gl.NEAREST);
            return 1;
        } catch {
            if (!s.gpu) return 0;
            webInset.fallback(s);
            return -1;
        } finally {
            gl.bindTexture(gl.TEXTURE_2D, null);
            gl.bindFramebuffer(gl.READ_FRAMEBUFFER, null);
        }
    },

    web_inset_close__deps: ['$webInset'],
    web_inset_close() {
        const s = webInset.state;
        webInset.state = null;
        s.gpu?.close();
        webInset.release(s);
        delete Module['instanceDevice'];
    }
});
