"""Run the opt-in Wasm instance backend against its WebGL 2 fallback in Chrome."""

import argparse
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Thread

from playwright.sync_api import sync_playwright


class Handler(SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


COMPARE = """async () => {
    const {default: create} = await import('./formation.mjs');
    const {attachInstanceDevice} = await import('./web_instances.mjs');
    async function open(webgpu) {
        const canvas = document.createElement('canvas');
        const engine = await create({canvas});
        const device = await attachInstanceDevice(engine, canvas, {webgpu});
        if (device.backend !== (webgpu ? 'webgpu' : 'webgl2'))
            throw Error(device.fallback || 'Wrong backend');
        if (!engine._formation_check()) throw Error('Invalid data reached a draw');
        const total = engine._formation_init();
        if (!total) throw Error('Upload failed');
        return {canvas, engine, device, total};
    }
    const gl = await open(false);
    const gpu = await open(true);
    const copy = document.createElement('canvas');
    const ctx = copy.getContext('2d', {willReadFrequently:true});
    function pixels({canvas,engine}, width, pan, leader) {
        if (canvas.width !== width) {
            canvas.width = width;
            canvas.height = width * 9 / 16;
        }
        if (!engine._formation_leader(+leader) || !engine._formation_draw(pan))
            throw Error('Submission failed');
        copy.width = width;
        copy.height = canvas.height;
        ctx.drawImage(canvas, 0, 0);
        return new Uint32Array(ctx.getImageData(0,0,width,canvas.height).data.buffer);
    }
    const counts = [];
    try {
        let initial;
        for (const [width, pan, leader] of [
            [960,0,true], [960,0,false], [960,-9,true], [960,15,true],
            [960,138,true], [640,-33,false], [640,8,true], [960,0,true],
            [1280,0,true], [1280,3,true], [1280,-33,true], [640,0,true],
            [640,3,true], [960,8,true], [960,-33,true], [320,0,true],
            [320,-33,true], [1920,0,true]
        ]) {
            const ref = pixels(gl, width, pan, leader);
            const result = pixels(gpu, width, pan, leader);
            const expected = [];
            for (let i = 0; i < gpu.total; ++i)
                if (gpu.engine._formation_visible(i)) expected.push(i);
            const actual = await gpu.device.selection();
            if (actual.length !== expected.length || actual.some((v,i) => v !== expected[i]))
                throw Error('Incorrect GPU selection or unstable order at ' + pan);
            if (pan === 138) {
                if (actual.length || ref.some(v => v !== ref[0])) throw Error('Expected empty view');
            } else if (actual.length === 0 || actual.length === gpu.total || new Set(ref).size < 5) {
                throw Error('Trivial draw or no culling');
            }
            const changed = ref.reduce((sum,v,i) => sum + (v !== result[i]), 0);
            if (changed) throw Error(changed + ' pixels differ at pan ' + pan);
            if (!counts.length) initial = result;
            if (counts.length === 1 && !initial.some((v,i) => result[i] !== v))
                throw Error('Partial update left the leader visible');
            if (counts.length === 7 && initial.some((v,i) => result[i] !== v))
                throw Error('Unstable replay');
            counts.push(actual.length);
        }
        return {counts, total:gpu.total};
    } finally {
        for (const {engine, device} of [gl, gpu]) {
            engine._formation_deinit();
            if (engine._formation_draw(0)) throw Error('Draw after release succeeded');
            device.close();
        }
    }
}"""


def check(browser, url):
    page = browser.new_page()
    errors = []
    page.on("pageerror", lambda err: errors.append(str(err)))
    page.on("console", lambda msg: errors.append(msg.text) if msg.type == "error" else None)
    page.route(url + "check.html", lambda route: route.fulfill(
        body='<!doctype html><link rel="icon" href="data:,">', content_type="text/html"))
    page.goto(url + "check.html")
    result = page.evaluate(COMPARE)
    print("Exact RGBA and ordered instance IDs", result)
    # Deny the requested adapter before either context can claim the canvas.
    page.add_init_script("""
        Object.defineProperty(navigator,'gpu',{value:{requestAdapter:async()=>null}})
    """)
    page.goto(url + "formation.html?webgpu")
    page.wait_for_function("() => document.querySelector('output').textContent.includes('WebGL 2')")
    page.locator("#lead").uncheck()
    if not page.locator("canvas").evaluate("c => c.getContext('webgl2').getError() === 0"):
        raise RuntimeError("WebGL error after fallback")
    if page.locator("output").inner_text() != "WebGL 2 · WebGPU unavailable" or errors:
        raise RuntimeError(f"Unexpected fallback or browser errors {errors}")
    print("PASS WebGL 2 fallback after adapter refusal")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path, help="Built GPU test directory")
    parser.add_argument("--channel", default="chrome")
    args = parser.parse_args()
    if not (args.viewer / "formation.mjs").exists():
        parser.error("Build formation first with NN3D_BUILD_TESTS=ON")
    handler = partial(Handler, directory=args.viewer.resolve())
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server, sync_playwright() as pw:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with pw.chromium.launch(channel=args.channel, args=["--enable-gpu"]) as browser:
                check(browser, f"http://127.0.0.1:{server.server_port}/")
        finally:
            server.shutdown()
            thread.join()
