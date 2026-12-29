"""Compare two playable Spaceship browser packages with matched flight inputs."""
import argparse
from hashlib import sha256
from io import BytesIO
import json
from math import ceil, isfinite
from pathlib import Path
import re
from statistics import median

from PIL import Image, ImageChops
from playwright.sync_api import sync_playwright

ORIGIN = "http://localhost/"
TYPES = {"html": "text/html", "js": "text/javascript", "data": "application/octet-stream",
         "wasm": "application/wasm"}
HEADERS = {"Cross-Origin-Opener-Policy": "same-origin",
           "Cross-Origin-Embedder-Policy": "require-corp", "Cache-Control": "no-store"}
LABELS = ("reference", "candidate")
STAGES = ("launch", "approach", "crossing", "reset")
SIZE = (960, 540)
LAUNCH = re.compile(r"2NN3D Spaceship\s+0 m/s\s+Gates 0/6")
CROSSED = re.compile(r"2NN3D Spaceship\s+[1-9]\d* m/s\s+Gates 1/6")

# SDL reads a virtual clock. Sample real callback starts and returns with the original clock.
# A rendered Spaceship frame draws HUD glyphs with drawArrays, unlike idle rAF callbacks.
PROBE = r"""
(() => {
    const real = performance.now.bind(performance);
    const raf = requestAnimationFrame.bind(window);
    const epoch = Date.now();
    let time = 1000, draws = 0, active = null, frames = 0;
    performance.now = () => time;
    Date.now = () => Math.round(epoch + time - 1000);
    const gl = WebGL2RenderingContext.prototype;
    const draw = gl.drawArrays;
    gl.drawArrays = function(mode, first, count) {
        if (mode === this.TRIANGLES && count > 3) ++draws;
        return draw.call(this, mode, first, count);
    };
    window.requestAnimationFrame = callback => raf(stamp => {
        const before = draws, start = real();
        callback.call(window, time);
        const end = real();
        if (draws === before) return;
        ++frames;
        if (!active) return;
        const a = active;
        if (stamp === a.stamp || document.hidden) {
            active = null;
            a.reject(Error("Duplicate frame or hidden page"));
            return;
        }
        a.stamp = stamp;
        if (a.previous !== undefined) a.result.gap_ms.push(start - a.previous);
        a.previous = start;
        a.result.callback_ms.push(end - start);
        a.result.titles.push(document.title);
        if (--a.left) {
            time += a.step;
        } else {
            active = null;
            a.resolve(a.result);
        }
    });
    window.flight = {
        ready: () => frames >= 30,
        advance: ([count, hz]) => new Promise((resolve, reject) => {
            if (active || !count) throw Error("Invalid flight request");
            const step = 1000 / hz;
            active = {resolve, reject, left: count, step,
                      result: {callback_ms: [], gap_ms: [], titles: []}};
            time += step;
            setTimeout(() => {
                if (active?.resolve === resolve) {
                    active = null;
                    reject(Error("Flight stalled"));
                }
            }, 30000);
        }),
        device() {
            const ctx = document.querySelector('#canvas').getContext('webgl2');
            if (!crossOriginIsolated || !ctx || ctx.isContextLost() || ctx.getError() ||
                ctx.drawingBufferWidth !== 960 || ctx.drawingBufferHeight !== 540)
                throw Error("Missing clock isolation, wrong drawing buffer or WebGL failure");
            const ext = ctx.getExtension('WEBGL_debug_renderer_info');
            return ctx.getParameter(ext ? ext.UNMASKED_RENDERER_WEBGL : ctx.RENDERER);
        }
    };
})();
"""

# Use an empty page to calibrate display opportunities, independent of game speed or simulated Hz.
CALIBRATE = """async () => {
    const stamps = [];
    while (stamps.length < 32) stamps.push(await new Promise(requestAnimationFrame));
    return stamps.slice(2).map((t,i) => t - stamps[i+1]);
}"""


def require(ok, message):
    if not ok:
        raise ValueError(message)


def distribution(samples):
    ordered = sorted(samples)
    require(ordered and all(isfinite(t) and t > 0 for t in ordered), "Invalid timing samples")
    return {"count": len(ordered), "median": median(ordered), "p95": ordered[ceil(.95*len(ordered))-1],
            "p99": ordered[ceil(.99*len(ordered))-1], "max": ordered[-1]}


def summarize(trials, repeats, hz, interval):
    require(isfinite(interval) and interval > 0, "Invalid calibrated refresh interval")
    expected = [(r, i, label) for r in range(repeats)
                for i, label in enumerate(LABELS[::-1] if r % 2 else LABELS)]
    require(repeats > 0 and [(t["round"], t["order"], t["label"]) for t in trials] == expected,
            "Incomplete or out-of-order paired runs")
    count = round(2.7 * hz)
    for t in trials:
        require(len(t["callback_ms"]) == len(t["titles"]) == count and
                len(t["gap_ms"]) == count - 1, "Incomplete flight")
        require(t["titles"] == trials[0]["titles"] and CROSSED.fullmatch(t["titles"][-1]),
                "Flight progress differs between trials")
    summary = {}
    medians = {}
    for label in LABELS:
        rows = [t for t in trials if t["label"] == label]
        medians[label] = [median(t["callback_ms"]) for t in rows]
        gaps = [dt for t in rows for dt in t["gap_ms"]]
        stats = {"callback_ms": distribution([dt for t in rows for dt in t["callback_ms"]]),
                 "gap_ms": distribution(gaps), "round_medians_ms": medians[label]}
        for key, multiple in (("hitches", 1.5), ("long_hitches", 2.5)):
            hits = sum(dt > interval * multiple for dt in gaps)
            stats[key] = {"threshold_ms": interval * multiple, "count": hits,
                          "fraction": hits / len(gaps)}
        summary[label] = stats
    ratios = [b/a for a, b in zip(medians["reference"], medians["candidate"])]
    summary["paired"] = {"callback_ratios": ratios, "median_ratio": median(ratios),
                         "candidate_faster_rounds": sum(r < 1 for r in ratios)}
    return summary


def compare_images(a, b):
    require(a.size == b.size == SIZE, "Unexpected canvas size")
    require(sum(hi - lo for lo, hi in a.getextrema()) > 300, "Blank reference")
    delta = ImageChops.difference(a, b)
    worst = max(hi for _, hi in delta.getextrema())
    require(worst == 0, f"Canvas mismatch, maximum channel delta {worst}")
    return sha256(a.tobytes()).hexdigest()


def run_flight(browser, files, hz, snapshots=None):
    with browser.new_context(viewport={"width": 1440, "height": 960}, locale="en-US") as ctx:
        page = ctx.new_page()
        errors = []
        missing = set(files)

        def serve(route):
            name = route.request.url.removeprefix(ORIGIN)
            if name not in files:
                route.abort()
                return
            missing.discard(name)
            route.fulfill(body=files[name], headers=HEADERS, content_type=TYPES[name.split(".")[-1]])

        page.on("pageerror", lambda exc: errors.append(str(exc)))
        page.route("**/*", serve)
        page.add_init_script(PROBE)
        page.goto(ORIGIN + "spaceship.html", wait_until="domcontentloaded")
        page.wait_for_function("() => flight.ready()", polling=50)
        gpu = page.evaluate("flight.device()")
        canvas = page.locator("#canvas")

        def capture(stage):
            if snapshots is None:
                return
            raw = page.screenshot(clip=canvas.bounding_box())
            image = Image.open(BytesIO(raw)).convert("RGB")
            image.save(snapshots / (stage + ".png"))

        def advance(count):
            return page.evaluate("args => flight.advance(args)", [count, hz])

        require(LAUNCH.fullmatch(page.title()), "Expected launch")
        capture("launch")
        canvas.click()
        page.keyboard.down("w")
        count = round(2.7 * hz)
        if snapshots is None:
            # No Playwright calls, screenshots or readbacks inside this continuous segment.
            samples = advance(count)
        else:
            approach = round(1.2 * hz)
            advance(approach)
            require("Gates 0/6" in page.title(), "Expected gate approach")
            capture("approach")
            advance(count - approach)
            samples = None
        require(CROSSED.fullmatch(page.title()), "Did not cross the first gate")
        capture("crossing")
        page.keyboard.up("w")
        page.keyboard.press("r")
        advance(4)
        require(LAUNCH.fullmatch(page.title()), "Failed to reset")
        capture("reset")
        require(gpu == page.evaluate("flight.device()"), "GPU changed during flight")
        require(not errors and not missing, f"Page errors {errors}, missing inputs {missing}")
        return gpu, samples


def benchmark(browser, packages, out, hz, repeats):
    with browser.new_context() as ctx:
        calibration = ctx.new_page().evaluate(CALIBRATE)
    interval = distribution(calibration)["median"]
    result = {"config": {"hz": hz, "repeats": repeats, "size": SIZE},
              "browser": browser.version, "refresh_ms": calibration, "interval_ms": interval,
              "packages": {}, "captures": {}, "trials": []}
    for label in LABELS:
        files = packages[label]
        result["packages"][label] = {
            name: {"bytes": len(body), "sha256": sha256(body).hexdigest()}
            for name, body in files.items()}
        folder = out / label
        folder.mkdir()
        gpu, _ = run_flight(browser, files, hz, folder)
        require(result.setdefault("gpu", gpu) == gpu, "GPU changed between captures")
    for stage in STAGES:
        images = [Image.open(out / label / (stage + ".png")).convert("RGB") for label in LABELS]
        result["captures"][stage] = compare_images(*images)
    require(len(set(result["captures"].values())) >= 3, "Frozen picture during flight")
    for r in range(repeats):
        for i, label in enumerate(LABELS[::-1] if r % 2 else LABELS):
            gpu, trial = run_flight(browser, packages[label], hz)
            require(gpu == result["gpu"], "GPU changed between trials")
            result["trials"].append({"round": r, "order": i, "label": label, **trial})
            print(f"Round {r + 1} {label} median {median(trial['callback_ms']):.4f} ms", flush=True)
    result["summary"] = summarize(result["trials"], repeats, hz, interval)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--channel", default="chrome")
    parser.add_argument("--repeats", type=int, default=4)
    parser.add_argument("--hz", type=int, choices=[60, 75, 90, 120, 144], default=60)
    args = parser.parse_args()
    if args.repeats < 1:
        parser.error("At least one paired round is required")
    packages = {label: {f"spaceship.{ext}": (directory / f"spaceship.{ext}").read_bytes()
                        for ext in TYPES}
                for label, directory in zip(LABELS, (args.reference, args.candidate))}
    args.out.mkdir(parents=True, exist_ok=True)
    if any(args.out.iterdir()):
        parser.error("Choose a new or empty output directory")
    with sync_playwright() as pw, pw.chromium.launch(channel=args.channel) as browser:
        result = benchmark(browser, packages, args.out, args.hz, args.repeats)
    (args.out / "results.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result["summary"], indent=2))


if __name__ == "__main__":
    main()
