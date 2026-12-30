"""Verify every rendered frame of a completed timing run in a separate local replay."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
from subprocess import check_output

from playwright.sync_api import sync_playwright

from protocol import receipt
from run import BUILD, ENGINES, HERE, server

# Independent contexts allow a direct byte comparison without saving thousands of PNGs.
REPLAY = """async ({name, width, height, warmup, frames, pacing, engines, gpu}) => {
    const {workload, renderer} = await import('./runner.js');
    const draws = [];
    for (const engine of engines) {
        const canvas = document.createElement('canvas');
        canvas.width = width;
        canvas.height = height;
        const gl = canvas.getContext('webgl2', {
            alpha:false, antialias:false, depth:true, stencil:false, preserveDrawingBuffer:false
        });
        const debug = gl.getExtension('WEBGL_debug_renderer_info');
        if (gl.getParameter(debug ? debug.UNMASKED_RENDERER_WEBGL : gl.RENDERER) !== gpu)
            throw Error('Device changed during replay');
        const scene = await workload(name, width / height);
        const draw = await renderer(canvas, gl, scene, engine);
        const bytes = new Uint8Array(width * height * 4);
        const rgba = new Uint32Array(bytes.buffer);
        const render = frame => { scene.update(frame); draw(); };
        render(0);
        for (let i = 0; i < warmup; i++) render(i);
        draws.push(frame => {
            render(frame);
            gl.readPixels(0, 0, width, height, gl.RGBA, gl.UNSIGNED_BYTE, bytes);
            if (gl.isContextLost() || gl.getError() || gl.drawingBufferWidth !== width ||
                gl.drawingBufferHeight !== height || gl.getParameter(gl.SAMPLES))
                throw Error('Invalid framebuffer in ' + engine);
            return rgba;
        });
    }
    // Pacing seeks back to frame zero after the throughput trace. Exercise that
    // transition too, including dirty spans that depend on the previous frame.
    for (let i = 0; i < frames + pacing; ++i) {
        const frame = i < frames ? i : i - frames;
        const reference = draws[0](frame);
        for (let e = 1; e < draws.length; ++e) {
            const pixels = draws[e](frame);
            for (let i = 0; i < pixels.length; ++i) {
                if (pixels[i] !== reference[i])
                    throw Error(name + ' frame ' + frame + ' ' + engines[e] +
                        ' differs from ' + engines[0] + ' at pixel ' + i);
            }
        }
        if (i % 32 === 31) await new Promise(resolve => setTimeout(resolve, 0));
    }
    return frames + pacing;
}"""


def replay(path):
    raw = path.read_bytes()
    data = json.loads(raw)
    proof = path.with_suffix(".replay.json")
    proof.unlink(missing_ok=True)
    cfg = data["config"]
    manifest = data["manifest"]
    if json.loads((BUILD / "manifest.json").read_text()) != manifest:
        raise ValueError("Rebuild the exact measured adapters before replay")
    for parts in manifest["bundles"].values():
        for part in parts:
            if sha256((HERE / part["file"]).read_bytes()).hexdigest() != part["sha256"]:
                raise ValueError("Bundle changed after timing")
    # Require current sources to rebuild the same runner used by timing and replay.
    runner = check_output(["node", "--input-type=module", "-e", """
        import {build} from "esbuild";
        const result = await build({entryPoints:['runner.mjs'],write:false,format:'esm',
            define:{BENCH_TEXTURED:process.argv[1], BENCH_FULL_SCENE:process.argv[2]},
            target:'es2022',bundle:true,minify:true,legalComments:'eof'});
        process.stdout.write(result.outputFiles[0].contents);
    """, json.dumps(manifest.get("shader") == "shared-grit"),
        json.dumps(manifest.get("pipeline") == "full-scene-v1")], cwd=HERE, timeout=30)
    if runner != (BUILD / "runner.js").read_bytes():
        raise ValueError("Scene code changed after timing")
    flags = ["--enable-gpu"]
    if cfg["angle"]:
        flags.append("--use-angle=" + cfg["angle"])
    frames = cfg["groups"] * cfg["batch"]
    if not frames or not data["parity"] or any(c["worst"] for c in data["parity"]):
        raise ValueError("Need a timed run with passing snapshots")
    with sync_playwright() as pw, server() as url:
        with pw.chromium.launch(channel=cfg["channel"], args=flags) as browser:
            if browser.version != data["browser"]:
                raise ValueError("Browser version changed")
            for name in cfg["scenes"]:
                with browser.new_context() as context:
                    page = context.new_page()
                    page.goto(url)
                    count = page.evaluate(REPLAY, dict(
                        name=name, width=cfg["width"], height=cfg["height"],
                        engines=ENGINES, warmup=cfg["warmup"], frames=frames,
                        pacing=cfg["pacing"], gpu=data["trials"][0]["gpu"]))
                    if count != frames + cfg["pacing"]:
                        raise ValueError("Incomplete pixel replay")
                    print(f"{name} · {count} frames · all four RGBA buffers identical", flush=True)

    if path.read_bytes() != raw:
        raise ValueError("Timing results changed during replay")
    proof.write_text(json.dumps(receipt(raw, data), indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path)
    replay(parser.parse_args().results)
