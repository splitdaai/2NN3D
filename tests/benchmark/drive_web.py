"""Compare full-renderer C revisions in WebGL 2. Run locally with trusted builds only."""
import argparse
from base64 import b64decode
from hashlib import sha256
import json
from pathlib import Path
from statistics import median
from tempfile import TemporaryDirectory

from PIL import Image
from playwright.sync_api import Error, sync_playwright

from drive_compare import CHECKPOINTS, FRAMES, SIZE, require
from run import HERE, server
from strict import paced

SIDES = ("before", "after")
WARMUP = 48


def stage(folder, pack, drivers):
    # Only these files are exposed on loopback. Every trial uses this same snapshot.
    files = {"orbit.bin": pack, "pacing.mjs": HERE / "pacing.mjs",
             "drive_web.mjs": HERE / "drive_web.mjs"}
    for side, directory in zip(SIDES, drivers):
        for name in ("orbit_drive.mjs", "orbit_drive.wasm"):
            files[f"{side}/{name}"] = directory / name
    (folder / "index.html").write_text(
        f'<!doctype html><link rel="icon" href="data:,"><canvas id="canvas" '
        f'width="{SIZE[0]}" height="{SIZE[1]}"></canvas>')
    digests = {}
    for name, path in files.items():
        blob = path.read_bytes()
        dest = folder / name
        dest.parent.mkdir(exist_ok=True)
        dest.write_bytes(blob)
        digests[name] = sha256(blob).hexdigest()
    return digests


def trial(browser, url, side, replay=False):
    with browser.new_context(viewport=dict(width=SIZE[0], height=SIZE[1]),
                             device_scale_factor=1) as context:
        page = context.new_page()
        errors = []
        page.on("pageerror", lambda e: errors.append(str(e)))
        page.on("console", lambda m: errors.append(m.text) if m.type == "error" else None)
        page.goto(url)
        page.evaluate("""opts => {
            window.task = import('./drive_web.mjs').then(m => m.drive(opts));
            window.task.then(() => window.finished = true, () => window.finished = true);
        }""", dict(side=side, count=FRAMES, warmup=WARMUP, width=SIZE[0], height=SIZE[1],
                   replay=replay, checkpoints=CHECKPOINTS))
        page.wait_for_function("() => window.finished", timeout=120000)
        row = page.evaluate("() => window.task")
        require(not errors, f"Browser errors in {side}: {errors[:3]}")
        return row


def screenshots(row, out, side):
    require(len(row["hashes"]) == FRAMES, "Incomplete frame hashes")
    pictures = row.pop("pictures")
    require(set(pictures) == set(map(str, CHECKPOINTS)), "Incomplete browser captures")
    for index, data in pictures.items():
        dest = out / f"{side}-{index}.png"
        dest.write_bytes(b64decode(data, validate=True))
        with Image.open(dest) as image:
            require(image.size == SIZE and any(a != b for a, b in image.convert("RGB").getextrema()),
                    f"Blank or malformed screenshot at {index}")
            # Canvas PNGs are upright. WebGL readback starts at the bottom row.
            rgba = image.convert("RGBA").tobytes("raw", "RGBA", 0, -1)
            require(sha256(rgba).hexdigest() == row["hashes"][int(index)],
                    f"Screenshot differs from framebuffer at {index}")


def compare(trials, replay):
    device = trials[0]["device"]
    require(all(t["device"] == device for t in [*trials, *replay.values()]),
            "Renderer, scene format or sample count changed")
    interval = median(t for row in trials for t in row["raf"])
    stats = {}
    for side in SIDES:
        rows = [t for t in trials if t["side"] == side]
        stats[side] = paced(rows, FRAMES, interval)
        require(all(sum(v is not None for v in row["frameGpu"]) >= .90 * FRAMES for row in rows),
                f"Insufficient timer coverage for {side}")
        item = replay[side]
        require(len(item["hashes"]) == len(set(item["hashes"])) == FRAMES,
                f"Incomplete or repeated replay for {side}")
        for key in ("draws", "triangles"):
            require(len(item[key]) == FRAMES and all(v > 0 for v in item[key]),
                    f"Invalid {key} in {side} replay")
    a, b = (replay[s]["hashes"] for s in SIDES)
    changed = [i for i in range(FRAMES) if a[i] != b[i]]
    return dict(differing_frames=changed, passed=not changed, summary=stats, interval=interval)


def run(args):
    args.out.mkdir(parents=True)
    results = dict(frames=FRAMES, warmup=WARMUP, pairs=args.pairs, channel=args.channel,
                   angle=args.angle, trials=[], replay={})
    flags = ["--enable-gpu", "--disable-background-timer-throttling"]
    if args.angle:
        flags.append("--use-angle=" + args.angle)
    with TemporaryDirectory() as folder, sync_playwright() as pw:
        results["sha256"] = stage(Path(folder), args.pack, [args.before, args.after])
        with server(folder) as url, pw.chromium.launch(channel=args.channel, args=flags) as browser:
            results["browser"] = browser.version
            for pair in range(args.pairs):
                for side in (SIDES[::-1] if pair % 2 else SIDES):
                    row = trial(browser, url, side)
                    results["trials"].append(dict(side=side, pair=pair, **row))
                    print(f"Pair {pair + 1} {side}", flush=True)
            for side in SIDES:
                row = trial(browser, url, side, replay=True)
                screenshots(row, args.out, side)
                results["replay"][side] = row
    results.update(compare(results["trials"], results["replay"]))
    (args.out / "web.json").write_text(json.dumps(results, allow_nan=False) + "\n")
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pack", type=Path)
    for side in SIDES:
        parser.add_argument(side, type=Path, help="Build directory with orbit_drive.mjs and .wasm")
    parser.add_argument("--out", required=True, type=Path, help="A new local output directory")
    parser.add_argument("--channel", default="chromium")
    parser.add_argument("--angle")
    parser.add_argument("--pairs", type=int, default=8)
    args = parser.parse_args()
    if args.pairs < 2 or args.pairs % 2:
        parser.error("Choose a positive even number of pairs to balance order")
    try:
        result = run(args)
    except (OSError, ValueError, Error) as error:
        parser.error(str(error))
    print(f"{FRAMES} frames, {len(result['differing_frames'])} differing RGBA frames")
    if not result["passed"]:
        return 1
    for side, stats in result["summary"].items():
        print(f"{side} CPU p95 {stats['cpu95']:.4f} ms, GPU p95 {stats['gpu95']:.4f} ms")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
