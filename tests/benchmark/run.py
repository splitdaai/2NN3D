"""Run independent WebGL 2 pages serially. Artifacts are written under --out only."""
import argparse
import base64
from contextlib import contextmanager
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from statistics import median
from hashlib import sha256
from threading import Thread

from PIL import Image, ImageChops
from playwright.sync_api import sync_playwright

from consistency import ALL_SCENES, SCENES, audit_frames, check_orbit, ORBIT_LENGTH
from protocol import order

HERE = Path(__file__).resolve().parent
BUILD = HERE / "build"
ENGINES = ("stream", "nn3d", "three", "babylon")


class Handler(SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()


@contextmanager
def server(directory=BUILD):
    with ThreadingHTTPServer(("127.0.0.1", 0), partial(Handler, directory=directory)) as http:
        thread = Thread(target=http.serve_forever, daemon=True)
        thread.start()
        try:
            yield f"http://127.0.0.1:{http.server_port}/"
        finally:
            http.shutdown()
            thread.join()


def trial(browser, url, args, name, engine, repeat):
    with browser.new_context() as ctx:
        page = ctx.new_page()
        errors = []
        page.on("pageerror", lambda e: errors.append(str(e)))
        page.on("console", lambda msg: errors.append(msg.text) if msg.type == "error" else None)
        page.set_default_timeout(15000)
        page.goto(url)
        try:
            stats = page.evaluate("""async opts => (await import('./runner.js')).start(opts)""",
                                  dict(name=name, engine=engine, width=args.width, height=args.height))
            if not stats["isolated"]:
                raise RuntimeError("Missing high resolution clock isolation")
            times = page.evaluate("a => measure(...a)", [args.groups, args.batch, args.warmup])
            if args.pacing:
                times.update(page.evaluate("n => pacing(n)", args.pacing))
                for i in range(args.inputs):
                    page.keyboard.press("ArrowRight")
                    page.wait_for_function("n => latency.length >= n", arg=i+1)
                times["input"] = page.evaluate("latency")
            session = ctx.new_cdp_session(page)
            session.send("HeapProfiler.collectGarbage")
            heap = session.send("Runtime.getHeapUsage")
            audit = []
            for frame in audit_frames(name):
                sample = page.evaluate("f => audit(f)", frame)
                png = base64.b64decode(sample.pop("png").split(",")[1])
                path = args.out / f"{name}-{engine}-{frame}.png"
                sample.update(frame=frame, sha256=sha256(png).hexdigest())
                if repeat and png != path.read_bytes():
                    raise RuntimeError(f"Unstable replay {path}")
                if not repeat:
                    path.write_bytes(png)
                audit.append(sample)
            if errors:
                raise RuntimeError("Browser errors")
        except Exception:
            print(*[e[:500] for e in errors[:3]], flush=True)
            raise
    if len({a["sha256"] for a in audit}) < 2:
        raise RuntimeError(f"Frozen playback in {name} / {engine}")
    return dict(name=name, engine=engine, repeat=repeat, audit=audit, heap=heap, **stats, **times)


def compare(out, name):
    checks = []
    for frame in audit_frames(name):
        with Image.open(out / f"{name}-stream-{frame}.png") as src:
            ref = src.convert("RGB")
        if all(lo == hi for lo, hi in ref.getextrema()):
            raise RuntimeError("Blank frame")
        for engine in ENGINES[1:]:
            with Image.open(out / f"{name}-{engine}-{frame}.png") as dst:
                delta = ImageChops.difference(ref, dst.convert("RGB"))
            hist = delta.histogram()
            mae = sum((i % 256)*n for i,n in enumerate(hist))/sum(hist)
            worst = max(hi for _, hi in delta.getextrema())
            checks.append(dict(name=name, engine=engine, frame=frame, mae=mae, worst=worst))
    return checks


def options(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--out", type=Path, default=HERE / "results")
    workloads = p.add_mutually_exclusive_group()
    workloads.add_argument("--scenes", nargs="+", choices=tuple(ALL_SCENES),
                           default=("orbit",), help="default: Cybertruck on Copper Wash")
    workloads.add_argument("--controls", action="store_const", dest="scenes",
                           const=tuple(SCENES), help="run the five synthetic scenes separately")
    p.add_argument("--channel", default="chromium")
    p.add_argument("--angle", default=None)
    for key, default in dict(width=1280, height=720, repeats=8, groups=None, batch=8,
                             warmup=144, pacing=64, inputs=3).items():
        p.add_argument("--"+key, type=int, default=default)
    args = p.parse_args(argv)
    if (args.out / "results.json").exists():
        p.error("Choose a fresh output directory to preserve previous measurements")
    if args.groups is None:
        args.groups = ORBIT_LENGTH // args.batch if "orbit" in args.scenes and args.batch > 0 else 80
    if min(args.width, args.height, args.groups, args.repeats, args.batch) < 1:
        p.error("dimensions and sample counts must be positive")
    if min(args.warmup, args.inputs, args.pacing) < 0:
        p.error("warmup, input and pacing counts must be nonnegative")
    if "orbit" in args.scenes:
        if len(args.scenes) != 1 or args.groups * args.batch != ORBIT_LENGTH:
            p.error("Run Copper Wash by itself with exactly 640 frames. Use --controls separately.")
        if not (BUILD / "orbit.bin").is_file():
            p.error("Missing Cybertruck pack. Follow ORBIT.md, then rebuild. "
                    "For synthetic scenes only, use --controls.")
    if not (BUILD / "manifest.json").is_file():
        p.error("Run npm run build before timing the renderer.")
    return args


def main():
    args = options()
    result = dict(config={k:v for k,v in vars(args).items() if k != "out"}, manifest=json.loads((BUILD/"manifest.json").read_text()),
                  trials=[], parity=[])
    try:
        check_orbit(result["config"], result["manifest"])
    except ValueError as error:
        raise SystemExit(f"{error}. Rebuild after preparing the drive.") from error
    args.out.mkdir(exist_ok=True, parents=True)
    for parts in result["manifest"]["bundles"].values():
        for part in parts:
            if sha256((HERE / part["file"]).read_bytes()).hexdigest() != part["sha256"]:
                raise SystemExit("Mismatched build. Rebuild before running.")
    flags = ["--enable-gpu", "--disable-background-timer-throttling"]
    if args.angle:
        flags.append("--use-angle="+args.angle)
    with sync_playwright() as pw, server() as url:
        with pw.chromium.launch(channel=args.channel, args=flags) as browser:
            result["browser"] = browser.version
            for repeat in range(args.repeats):
                for idx, name in enumerate(args.scenes):
                    for engine in order(ENGINES, repeat, idx):
                        row = trial(browser, url, args, name, engine, repeat)
                        if result["trials"] and result["trials"][0]["gpu"] != row["gpu"]:
                            raise RuntimeError("GPU changed between trials")
                        result["trials"].append(row)
                        print(repeat, name, engine, "submit / wall / GPU",
                              *(round(median(row[k]),4) if row[k] else None
                                for k in ("submit","wall","gpuMs")), flush=True)
                    if not repeat:
                        checks = compare(args.out, name)
                        result["parity"].extend(checks)
                        print(name, "maximum RGB error", max(c["worst"] for c in checks), flush=True)
                    (args.out/"results.json").write_text(json.dumps(result, default=str, indent=2))
    if any(c["worst"] for c in result["parity"]):
        raise SystemExit("Visual mismatch. Inspect results before interpreting timings.")


if __name__ == "__main__":
    main()
