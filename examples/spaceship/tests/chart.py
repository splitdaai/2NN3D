"""Check the live flight chart in the same framebuffer as the chase camera."""

import argparse
from pathlib import Path
from urllib.parse import urlsplit

from playwright.sync_api import sync_playwright

from browser import FILES, FIRST_GATE, LAUNCH, ORIGIN, TIMEOUT_MS, frames, interrupt_graphics, require

CHART_FILES = {**FILES, "web_instances.mjs": "text/javascript", "web_instances.wgsl": "text/plain"}
BACKEND = "name => window.Module?.instanceDevice?.backend === name"
CAPTURE = """() => new Promise(resolve => requestAnimationFrame(() => {
    const c = document.querySelector("#canvas");
    const gl = c.getContext("webgl2");
    const bytes = new Uint8Array(c.width * c.height * 4);
    gl.readPixels(0, 0, c.width, c.height, gl.RGBA, gl.UNSIGNED_BYTE, bytes);
    const pixels = new Uint32Array(bytes.buffer);
    const inset = [];
    let amber = 0, white = 0, hull = 0;
    for (let y = 0; y < c.height; ++y) for (let x = 0; x < c.width; ++x) {
        const i = y * c.width + x;
        const red = bytes[4*i], green = bytes[4*i+1], blue = bytes[4*i+2];
        if (x >= 18 && x < 202 && y >= 18 && y < 202) {
            inset.push(pixels[i]);
            if (red > 240 && green > 120 && blue < 80) ++amber;
            if (red > 240 && green > 240 && blue > 240) ++white;
        } else {
            if (x === (c.width >> 1) && blue > 100 && blue > red + 50) ++hull;
        }
    }
    resolve({inset, amber, white, hull, error:gl.getError()});
}))"""


def capture(page, check_gate=False):
    frame = page.evaluate(CAPTURE)
    require(frame["error"] == 0 and frame["hull"] > 5, "The regular camera or GL state failed")
    if check_gate:
        require(frame["amber"] > 10 and frame["white"] > 10, "Missing gate or pilot")
    return frame["inset"]


def load(page, mode, backend):
    page.goto(f"{ORIGIN}spaceship.html?render=chart-{mode}", wait_until="domcontentloaded")
    page.wait_for_function(LAUNCH)
    page.wait_for_function(BACKEND, arg=backend)
    frames(page)


def check_bounds(page):
    # Probe the actual present call once. Check every other pixel in the same frame.
    changed = page.evaluate("""() => new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(Error("No chart composite")), 5000);
        const gl = document.querySelector("#canvas").getContext("webgl2");
        const [w, h] = [gl.drawingBufferWidth, gl.drawingBufferHeight];
        const read = () => {
            const saved = gl.getParameter(gl.READ_FRAMEBUFFER_BINDING);
            gl.bindFramebuffer(gl.READ_FRAMEBUFFER, null);
            const rgba = new Uint8Array(w*h*4);
            gl.readPixels(0,0,w,h,gl.RGBA,gl.UNSIGNED_BYTE,rgba);
            gl.bindFramebuffer(gl.READ_FRAMEBUFFER, saved);
            return new Uint32Array(rgba.buffer);
        };
        const blit = gl.blitFramebuffer;
        gl.blitFramebuffer = (...args) => {
            if (args[4] !== 18 || args[5] !== 18) return blit.call(gl, ...args);
            clearTimeout(timer);
            gl.blitFramebuffer = blit;
            const before = read();
            blit.call(gl, ...args);
            const after = read();
            let pixels = 0;
            for (let i = 0; i < after.length; ++i) {
                if (before[i] === after[i]) continue;
                const x = i % w, y = Math.floor(i / w);
                if (x < 18 || x >= 202 || y < 18 || y >= 202) return resolve(-1);
                ++pixels;
            }
            resolve(pixels);
        };
    })""")
    require(changed > 0, "The chart missed the canvas or overwrote other game pixels")


def measure_frames(page, backend, count):
    if count <= 0:
        return
    sample = page.evaluate("""async n => {
        const frame = () => new Promise(requestAnimationFrame);
        for (let i = 0; i < 30; ++i) await frame();
        const times = [];
        let previous = await frame();
        for (let i = 0; i < n; ++i) {
            const next = await frame();
            times.push(next - previous);
            previous = next;
        }
        times.sort((a,b) => a-b);
        return [times[Math.ceil(n/2)-1], times[Math.ceil(0.95*n)-1]];
    }""", count)
    require(page.evaluate(BACKEND, backend), "The backend changed during timing")
    print(f"{backend} flight callback intervals over {count} frames in ms "
          f"median {sample[0]:.2f}, p95 {sample[1]:.2f}")


def check(page, directory, count):
    def serve(route):
        name = urlsplit(route.request.url).path.lstrip("/")
        if name in CHART_FILES:
            route.fulfill(path=directory / name, content_type=CHART_FILES[name])
        else:
            route.abort()

    errors = []
    page.on("pageerror", lambda error: errors.append(str(error)))
    page.route("**/*", serve)
    page.add_init_script("""
        if (window.GPUAdapter) {
            const create = GPUAdapter.prototype.requestDevice;
            GPUAdapter.prototype.requestDevice = async function(...args) {
                window.testDevice = await create.apply(this, args);
                return window.testDevice;
            };
        }
    """)
    load(page, "gl", "webgl2")
    reference = capture(page, True)
    check_bounds(page)
    measure_frames(page, "webgl2", count)
    load(page, "gpu", "webgpu")
    require(capture(page, True) == reference, "WebGPU changed launch pixels")
    check_bounds(page)
    measure_frames(page, "webgpu", count)
    page.locator("#canvas").click()
    page.keyboard.down("w")
    try:
        page.wait_for_function(FIRST_GATE)
        # Exclude the changing distance caption. The next gate must actually move.
        map_row = 28 * 184
        require(capture(page, True)[map_row:] != reference[map_row:],
                "The chart stayed at the start")
    finally:
        page.keyboard.up("w")
    page.keyboard.press("r")
    page.wait_for_function(LAUNCH)
    frames(page)
    require(capture(page, True) == reference, "Reset retained stale records")
    page.evaluate("() => window.testDevice.destroy()")
    page.wait_for_function(BACKEND, arg="webgl2")
    require(capture(page, True) == reference, "Device loss changed the chart")
    notice = interrupt_graphics(page)
    page.evaluate("window.loss.restoreContext()")
    notice.wait_for(state="detached")
    page.wait_for_function(BACKEND, arg="webgpu")
    require(capture(page, True) == reference, "Context restoration changed the chart")
    page.evaluate("""() => {
        const gl = document.querySelector("#canvas").getContext("webgl2");
        const send = gl.texSubImage2D;
        gl.texSubImage2D = (...args) => {
            if (!(args.at(-1) instanceof HTMLCanvasElement)) return send.call(gl, ...args);
            gl.texSubImage2D = send;
            throw new Error("Refused cross-device transfer");
        };
    }""")
    page.wait_for_function(BACKEND, arg="webgl2")
    require(capture(page, True) == reference, "Transfer failure left a stale chart")
    page.add_init_script("""
        Object.defineProperty(navigator, 'gpu', {value:{requestAdapter:async()=>null}});
    """)
    load(page, "gpu", "webgl2")
    require(capture(page, True) == reference, "Adapter denial changed the chart")
    require(not errors, f"Uncaught browser errors {errors}")
    print("Exact course inset, moving pilot, reset, device loss, GL restore and adapter refusal.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="Spaceship build with SPACESHIP_WEB_CHART")
    parser.add_argument("--channel", default="chrome")
    parser.add_argument("--frames", type=int, default=0, help="Optional frame cadence sample")
    args = parser.parse_args()
    for name in CHART_FILES:
        if not (args.directory / name).is_file():
            parser.error(f"Missing build file {args.directory / name}")
    with sync_playwright() as playwright:
        with playwright.chromium.launch(channel=args.channel, args=["--enable-gpu"]) as app:
            page = app.new_page(locale="en-US")
            page.set_default_timeout(TIMEOUT_MS)
            check(page, args.directory, args.frames)
