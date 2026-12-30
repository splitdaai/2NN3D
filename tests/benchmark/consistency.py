"""Check repeated wall times against both rivals using complete run.py results."""
import argparse
from itertools import product
import json
from math import ceil, isfinite
from pathlib import Path
import re
from statistics import geometric_mean, median

ENGINES = {"nn3d": "2NN3D", "three": "Three.js", "babylon": "Babylon.js", "stream": "2NN3D base"}
SCENES = {
    "forest": ("Forest", "100,000 trees along a winding river"),
    "city": ("Night city", "256 moving lights with CPU shading for 8,192 window strips"),
    "physics": ("Physics", "1,000 independent balls following analytic bounce trajectories"),
    "flight": ("Flight", "Terrain streaming through a rolling buffer at 120 m/s"),
    "arena": ("Arena", "64 animated runners interpolated from synthetic 10 Hz updates"),
}
ALL_SCENES = {**SCENES, "orbit": ("Orbit Rush · Copper Wash",
                                  "640-frame Cybertruck and camera replay on the Copper Wash route")}
RIVALS = ("three", "babylon")

# These views cover startup, partial terrain updates, a seek and a full ring wrap.
FRAMES = {0, 1, 61, 137, 240}
ORBIT_LENGTH = 640
DIGEST = re.compile("[0-9a-f]{64}")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def audit_frames(name):
    return sorted(FRAMES | {480} if name == "orbit" else FRAMES)


def check_orbit(cfg, manifest):
    textured = manifest.get("shader") == "shared-grit"
    tiles = manifest.get("bundles", {}).get("grit", [])
    if textured:
        require(list(cfg["scenes"]) == ["orbit"], "textured builds require the standalone drive")
        require(manifest.get("rigid") in ("grouped", "separate"), "missing textured drive layout")
        require(len(tiles) == 1 and tiles[0].get("file") == "build/grit.rgba"
                and tiles[0].get("raw") == 512 * 512 * 4
                and DIGEST.fullmatch(tiles[0].get("sha256", "")), "missing terrain texture identity")
    else:
        require(not tiles, "unexpected terrain texture in this shader profile")
    if "orbit" not in cfg["scenes"]:
        return
    require(list(cfg["scenes"]) == ["orbit"], "run Orbit Rush as a standalone campaign")
    require(cfg["groups"] * cfg["batch"] == ORBIT_LENGTH, "Orbit Rush requires 640 timed frames")
    files = manifest["bundles"].get("orbit", [])
    require(len(files) == 1 and files[0].get("file") == "build/orbit.bin"
            and DIGEST.fullmatch(files[0].get("sha256", "")), "missing Orbit Rush build identity")


def check_layout(trials, layout, full=False):
    """One moving set followed by static scenery, or all source parts individually."""
    require(layout in ("grouped", "separate"), "Unknown rigid layout")
    stream = set()
    contenders = set()
    for trial in trials:
        counts = stream if trial["engine"] == "stream" else contenders
        for a in trial["audit"]:
            require(type(a["draws"]) is int, "Invalid rigid draw counts")
            draws = a["draws"]
            if full:
                require(draws % 2 == 1, "Expected two geometry views and one display draw")
                draws = (draws-1)//2
            counts.add(draws)
    require(len(stream) == 1 and min(stream) >= 2 and
            contenders == ({2} if layout == "grouped" else stream),
            "Mismatched rigid draw counts")


def validate(data, *, smoke=False):
    """Reject partial runs before computing any ranks. The stored audits cover every round."""
    cfg = data["config"]
    rounds, groups = cfg["repeats"], cfg["groups"]
    require(type(rounds) is int and rounds > 0, "invalid round count")
    require(smoke or rounds >= 4, "need at least four rounds per run")
    scenes = cfg["scenes"]
    require(list(scenes) == ["orbit"] or sorted(scenes) == sorted(SCENES),
            "need the five distinct scenes or standalone Orbit Rush")
    for field in ("groups", "batch", "width", "height", "warmup"):
        require(type(cfg[field]) is int and cfg[field] > 0, f"invalid {field}")
    check_orbit(cfg, data["manifest"])
    pipeline = data["manifest"].get("pipeline", "opaque")
    require(pipeline in ("opaque", "full-scene-v1"), "Unknown render pipeline")
    full = pipeline == "full-scene-v1"
    for engine in (*ENGINES, "runner"):
        files = data["manifest"]["bundles"][engine]
        require(files and all(DIGEST.fullmatch(f["sha256"]) for f in files),
                f"missing build identity for {engine}")

    gpu = data["trials"][0]["gpu"]
    require(gpu and data["browser"], "missing device or browser identity")
    frames = {a["frame"] for a in data["trials"][0]["audit"]}
    require(set(audit_frames(scenes[0])) <= frames, "missing audit frames")
    remaining = set(product(scenes, ("nn3d", *RIVALS), frames))
    for check in data["parity"]:
        key = check["name"], check["engine"], check["frame"]
        require(key in remaining and check["worst"] == check["mae"] == 0,
                f"duplicate, unexpected or mismatched RGB comparison {key}")
        remaining.remove(key)
    require(not remaining, "incomplete RGB comparisons")

    samples, images, totals, shadows = {}, {}, {}, {}
    for t in data["trials"]:
        scene, engine, i = key = t["name"], t["engine"], t["repeat"]
        require(scene in scenes and engine in ENGINES and type(i) is int and 0 <= i < rounds
                and key not in samples, f"unexpected or duplicate trial {key}")
        require(t["gpu"] == gpu and t["isolated"] is True, f"device or clock changed in {key}")
        wall = t["wall"]
        require(len(wall) == groups and all(type(x) in (float, int) and isfinite(x) and x > 0
                                            for x in wall), f"invalid wall samples in {key}")
        samples[key] = wall
        expected = totals.setdefault(scene, t["expected"])
        require(expected == t["expected"] > 0, f"workload changed in {key}")
        audit = t["audit"]
        require(len(audit) == len(frames) and {a["frame"] for a in audit} == frames
                and len({a["sha256"] for a in audit}) > 1, f"incomplete or frozen audit in {key}")
        textured = data["manifest"].get("shader") == "shared-grit"
        for a in audit:
            require(a.get("grit", False) is (textured and a["frame"] == 0),
                    f"terrain texture audit mismatch in {key}")
            require(a["triangles"] == expected and a["draws"] > 0 and a["uploads"] >= 0,
                    f"draw count or geometry mismatch in {key}")
            if full:
                pixels = a.get("shadowPixels")
                require(type(pixels) is int, f"missing shadow coverage in {key}")
                if a["frame"] == 0:
                    require(0 < pixels <= cfg["width"] * cfg["height"]
                            and shadows.setdefault(scene, pixels) == pixels,
                            f"inconsistent shadow coverage in {key}")
                else:
                    require(pixels == 0, f"unexpected shadow probe in {key}")
                triangles = (expected-1)//2
                require(expected == 2*triangles+1 and triangles > 0
                        and a.get("passes") == dict(shadow=triangles, lit=triangles, display=1),
                        f"incomplete scene passes in {key}")
            else:
                require("passes" not in a, f"inconsistent opaque pipeline in {key}")
            digest = a["sha256"]
            require(DIGEST.fullmatch(digest) and images.setdefault((scene, a["frame"]), digest)
                    == digest, f"capture mismatch in {key} at frame {a['frame']}")
    require(len(samples) == rounds * len(scenes) * len(ENGINES), "incomplete trials")
    if "orbit" in scenes and "rigid" in data["manifest"]:
        check_layout(data["trials"], data["manifest"]["rigid"], full)
    return samples, (cfg, data["manifest"], data["browser"], gpu, images, totals)


def scores(datasets):
    """Pool wall samples for medians and nearest-rank p95. Pair round medians by run and index."""
    result = {}
    scenes = {scene for scene, _, _ in datasets[0]}
    require(scenes == {"orbit"} or scenes == set(SCENES), "incomplete or mixed campaign")
    require(all(set(run) == set(datasets[0]) for run in datasets), "mismatched trial sets")
    for scene, engine in product(scenes, ("nn3d", *RIVALS)):
        rounds = [run[s, e, i] for run in datasets for s, e, i in sorted(run)
                  if s == scene and e == engine]
        values = sorted(x for row in rounds for x in row)
        result[scene, engine] = (median(values), values[ceil(.95 * len(values)) - 1],
                                 *map(median, rounds))
    if scenes == {"orbit"}:
        return result
    for engine in ("nn3d", *RIVALS):
        rows = (result[scene, engine] for scene in SCENES)
        result["geo", engine] = tuple(map(geometric_mean, zip(*rows)))
    return result


def comparisons(datasets):
    rows = scores(datasets)
    scenes = ("orbit",) if ("orbit", "nn3d") in rows else (*SCENES, "geo")
    for scene, rival in product(scenes, RIVALS):
        ours, tail, *left = rows[scene, "nn3d"]
        theirs, p95, *right = rows[scene, rival]
        # performance.now subtraction can leave sub-nanosecond noise on equal medians.
        wins = sum(y - x >= 1e-6 for x, y in zip(left, right))
        ratio = ours / theirs
        ok = ratio <= .95 and 4 * wins >= 3 * len(left)
        status = "PASS" if ok else "BEHIND" if ratio > 1.05 else "INCONCLUSIVE"
        yield scene, rival, ours, tail, theirs, p95, ratio, wins, len(left), status


def compare(datasets, label):
    orbit = ("orbit", "nn3d", 0) in datasets[0]
    detail = ALL_SCENES["orbit"][0] if orbit else "geo weights each scene equally"
    print(f"\n{label}  ·  Wall ms per frame  ·  {detail}")
    print("Scene      Rival      2NN3D p50/p95   Rival p50/p95   Ratio    Won    Result")
    passed = True
    for scene, rival, ours, tail, theirs, p95, ratio, wins, count, status in comparisons(datasets):
        print(f"{scene:10} {rival:8} {ours:7.4f}/{tail:6.4f}  {theirs:7.4f}/{p95:6.4f}"
              f"   {ratio:6.3f}  {wins:2}/{count:<2}  {status}")
        passed &= status == "PASS"
    return passed


def evaluate(paths):
    datasets = []
    for path in paths:
        data = json.loads(path.read_text())
        require(data["manifest"].get("shader") != "white-vs-solid",
                "Use the matched shader control to compare throughput")
        samples, identity = validate(data)
        if datasets:
            require(identity == reference, "settings, builds, devices or replay differ between runs")
            require(samples not in datasets, "duplicate timing data")
        else:
            reference = identity
        datasets.append(samples)
    print("Require median 2NN3D/rival ≤ 0.95 and faster round medians in ≥ 75% of pairs."
          "\nEvery comparison must pass against each rival. P95 is diagnostic.")
    passed = [compare([samples], path) for samples, path in zip(datasets, paths)]
    if len(datasets) > 1:
        passed.append(compare(datasets, "Pooled runs"))
    return all(passed)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", nargs="+", type=Path)
    try:
        success = evaluate(parser.parse_args().results)
    except (OSError, ValueError, TypeError, KeyError, IndexError, OverflowError) as error:
        parser.error(f"Invalid evidence ({error})")
    print("Throughput target met" if success else "Throughput target missed")
    raise SystemExit(0 if success else 1)
