import { pace } from './pacing.mjs';

// Load a fresh C renderer for each timed run and again for the untimed replay.
export async function drive({side, count, warmup, checkpoints, replay, width, height}) {
    const canvas = document.querySelector('canvas');
    const {default: create} = await import('./' + side + '/orbit_drive.mjs');
    const app = await create({canvas});
    const response = await fetch('./orbit.bin');
    if (!response.ok) throw Error('Missing drive pack');
    app.FS.writeFile('/orbit.bin', new Uint8Array(await response.arrayBuffer()));
    const game = app._drive_open();
    if (!game) throw Error('Could not load the drive');
    try {
        const gl = canvas.getContext('webgl2');
        const debug = gl.getExtension('WEBGL_debug_renderer_info');
        const gpu = gl.getParameter(debug ? debug.UNMASKED_RENDERER_WEBGL : gl.RENDERER);
        const timer = gl.getExtension('EXT_disjoint_timer_query_webgl2');
        const bits = timer && gl.getQuery(timer.TIME_ELAPSED_EXT, timer.QUERY_COUNTER_BITS_EXT);
        if (!bits || !crossOriginIsolated) throw Error('Isolated WebGL 2 GPU timers required');
        const pixel = new Uint8Array(4);
        const drain = () => gl.readPixels(0, 0, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, pixel);
        function check() {
            if (gl.getError() || gl.isContextLost() || gl.drawingBufferWidth !== width ||
                gl.drawingBufferHeight !== height || document.hidden)
                throw Error('Invalid framebuffer or hidden tab');
        }
        const render = i => {
            if (app._drive_frame(game, i) !== 4) throw Error('Draw failed or 4× MSAA unavailable');
        };
        for (let i=0; i<warmup; ++i) {
            if (!replay) await new Promise(resolve => requestAnimationFrame(resolve));
            render(i);
        }
        drain();
        check();
        const device = {gpu, bits, width, height, samples:4, floating:!!app._drive_floating(game)};
        if (!replay) {
            const times = await pace({count, timed:true, timer, gl, render, drain, check});
            return {device, timer:true, ...times};
        }
        const pixels = new Uint8Array(width * height * 4);
        const hashes = [], pictures = {}, draws = [], triangles = [];
        for (let i=0; i<count; ++i) {
            render(i);
            gl.readPixels(0, 0, width, height, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
            check();
            if (!!app._drive_floating(game) !== device.floating) throw Error('Scene format changed');
            draws.push(app._drive_draws(game));
            triangles.push(app._drive_triangles(game));
            if (checkpoints.includes(i)) pictures[i] = canvas.toDataURL('image/png').split(',')[1];
            const hash = await crypto.subtle.digest('SHA-256', pixels);
            hashes.push(Array.from(new Uint8Array(hash), b => b.toString(16).padStart(2, '0')).join(''));
        }
        return {device, hashes, pictures, draws, triangles};
    } finally {
        app._game_destroy(game);
    }
}
