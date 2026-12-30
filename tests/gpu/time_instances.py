"""Compare the original WebGPU instance host against the shared-view indirect draw path."""

import argparse
from functools import partial
from http.server import ThreadingHTTPServer
import json
from math import ceil
from pathlib import Path
import subprocess
from threading import Thread

from playwright.sync_api import sync_playwright

from web_instances import Handler

# The original GPU selection host predates the multi-batch API.
REFERENCE = "d8b1b50c9f7c0e2c89701954f0a55ec8bee8f207"


def reference(suffix):
    path = f"src/gfx/web_instances.{suffix}"
    return subprocess.check_output(
        ["git", "show", f"{REFERENCE}:{path}"], cwd=Path(__file__).parent, text=True)


def control(source):
    # Keep the same indirect and visible buffers. Seed all IDs once at upload.
    start = source.index("        const pass = encoder.beginComputePass();")
    end = source.index("        const raster = encoder.beginRenderPass(", start)
    source = source[:start] + source[end:]
    source = source.replace("indices.byteLength / 4,0,0,0,0", "indices.byteLength / 4,count,0,0,0")
    return source.replace("buffer(count * 4, usage.STORAGE | usage.COPY_SRC);",
                          "buffer(count * 4, usage.STORAGE | usage.COPY_SRC,"
                          " Uint32Array.from({length:count}, (_,i) => i));")


class Local(Handler):
    scripts = {}

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        super().end_headers()

    def do_GET(self):
        if self.path not in self.scripts:
            return super().do_GET()
        self.send_response(200)
        self.send_header("Content-Type", "text/html" if self.path == "/" else "text/javascript")
        self.end_headers()
        self.wfile.write(self.scripts[self.path].encode())


def run(args):
    original = reference("mjs").replace("'web_instances.wgsl'", "'original.wgsl'")
    Local.scripts = {
        "/": '<!doctype html><link rel="icon" href="data:,">',
        "/instance_timer.mjs": Path(__file__).with_name("instance_timer.mjs").read_text(),
        "/original.mjs": original,
        "/original.wgsl": reference("wgsl"),
        "/unculled.mjs": control(original),
    }
    handler = partial(Local, directory=args.viewer.resolve())
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server, sync_playwright() as pw:
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with pw.chromium.launch(channel=args.channel, args=["--enable-gpu"]) as browser:
                page = browser.new_page()
                errors = []
                page.on("pageerror", lambda err: errors.append(str(err)))
                page.on("console", lambda msg: errors.append(msg.text) if msg.type == "error" else None)
                page.goto(f"http://127.0.0.1:{server.server_port}/")
                result = page.evaluate(
                    "async n => (await import('./instance_timer.mjs')).run(n)", args.cycles)
                if errors:
                    raise RuntimeError(errors)
                return dict(result, reference=REFERENCE, chrome=browser.version)
        finally:
            server.shutdown()
            thread.join()


def summarize(result):
    print("Exact RGBA and ordered IDs passed. Times in ms, nearest-rank p95.")
    for name, route in result["routes"].items():
        counts = route["counts"]
        print(name, f"{sum(counts) / len(counts) / result['count']:.1%} visible")
        for host in route["rounds"][0]:
            rows = [sample for group in route["rounds"] for sample in group[host]]
            rank = ceil(len(rows) * 0.95) - 1
            values = [sorted(column)[rank] for column in zip(*rows)]
            print(f"  {host:10} n={len(rows)} submit={values[0]:.4f} completion={values[1]:.4f}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("viewer", type=Path, help="Built formation test directory")
    parser.add_argument("--channel", default="chrome")
    parser.add_argument("--cycles", type=int, default=4, help="Four balanced rounds per cycle")
    parser.add_argument("--json", type=Path, help="Optional path for all raw samples")
    options = parser.parse_args()
    if options.cycles < 1 or not (options.viewer / "formation.mjs").is_file():
        parser.error("Build formation first and use at least one cycle")
    report = run(options)
    summarize(report)
    if options.json:
        options.json.write_text(json.dumps(report, indent=2) + "\n")
