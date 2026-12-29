const nextFrame = () => new Promise(resolve => requestAnimationFrame(resolve));

// One update and draw per animation callback. Never drain or read query results in
// the timed loop. The callback gap includes browser scheduling, not just GPU work.
export async function pace({count, timed, timer, gl, render, drain, check}) {
    const raf = [], frameCpu = [], frameGaps = [], frameGpu = [];
    const queries = timed ? Array.from({length:count}, () => gl.createQuery()) : [];
    let hidden = document.hidden;
    const interrupted = () => { hidden = true; };
    document.addEventListener('visibilitychange', interrupted);
    try {
        if (timed) gl.getParameter(timer.GPU_DISJOINT_EXT);
        let stamp = await nextFrame();
        let began = performance.now();
        for (let i=0; i<count; ++i) {
            const q = queries[i];
            if (q) gl.beginQuery(timer.TIME_ELAPSED_EXT, q);
            const start = performance.now();
            render(i);
            frameCpu.push(performance.now() - start);
            if (q) gl.endQuery(timer.TIME_ELAPSED_EXT);
            const next = await nextFrame();
            const now = performance.now();
            raf.push(next - stamp);
            frameGaps.push(now - began);
            stamp = next;
            began = now;
        }
        drain();
        check();
        if (hidden) throw Error('Hidden tab during frame pacing');
        if (timed) {
            const deadline = performance.now()+3000;
            while (!gl.getQueryParameter(queries.at(-1), gl.QUERY_RESULT_AVAILABLE)
                   && performance.now()<deadline && !gl.isContextLost())
                await new Promise(r => setTimeout(r, 1));
            const disjoint = gl.getParameter(timer.GPU_DISJOINT_EXT);
            for (const q of queries) {
                const valid = !disjoint && gl.getQueryParameter(q, gl.QUERY_RESULT_AVAILABLE);
                const ns = valid ? gl.getQueryParameter(q, gl.QUERY_RESULT) : 0;
                frameGpu.push(ns > 0 ? ns / 1e6 : null);
            }
        }
        check();
        return {raf, frameGaps, frameCpu, frameGpu};
    } finally {
        document.removeEventListener('visibilitychange', interrupted);
        for (const q of queries) gl.deleteQuery(q);
    }
}
