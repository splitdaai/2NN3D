"""Check every workload against a paired resident control after exact RGBA replay."""
import argparse
import json
import re
import sys
from math import comb
from pathlib import Path
from statistics import median

from consistency import SCENES, require
from strict import lead_runs, percentile, verified

PROFILES = ("white", "controls", "grit")
CAMPAIGNS = 2
LIMIT = 1.05
ALPHA = .05


def sign_tail(good, count):
    """One-sided exact sign test. Count rounds, never individual frames."""
    return sum(comb(count, i) for i in range(good, count+1)) / 2**count


def settings(data, profile):
    cfg, meta = data["config"], data["manifest"]
    require(meta["reference"] == "resident-v1", "Need a resident control build")
    require(all(re.fullmatch("[0-9a-f]{40}", meta[key]) for key in ("baseline", "candidate"))
            and meta["baseline"] != meta["candidate"], "Need distinct Git revisions")
    require(meta["shader"] == ("shared-grit" if profile == "grit" else "shared-white"),
            f"Wrong shader in {profile}")
    require(cfg["scenes"] == (list(SCENES) if profile == "controls" else ["orbit"]),
            f"Wrong workloads in {profile}")
    require(cfg["pacing"] == cfg["groups"] * cfg["batch"] == 640,
            "Require the full 640-frame throughput and paced traces")
    bundles = meta["bundles"]
    require([p["file"] for p in bundles["stream"]] ==
            ["build/stream.js", "build/control/nn3d.js", "build/control/engine.wasm"]
            and [p["file"] for p in bundles["nn3d"]] == ["build/nn3d.js", "build/engine.wasm"],
            "Missing paired resident bundles")
    require(meta["rigid"] == "grouped" and meta["faceIndices"] == "renderer",
            "Use the default resident geometry layout")
    if profile != "controls":
        counts = {audit["draws"] for row in data["trials"] for audit in row["audit"]}
        require(len(counts) == 1, "Resident drive draws differ between adapters")
    device = data["trials"][0]["gpu"]
    software = r"swiftshader|llvmpipe|softpipe|software rasterizer|basic render driver|webkit webgl"
    require(not re.search(software, device, re.I), "Use identified hardware GPU timers")
    return ({k: v for k, v in cfg.items() if k != "scenes"}, data["browser"], device,
            meta["baseline"], meta["candidate"], bundles["orbit"], meta["compiler"],
            meta["versions"], meta.get("pipeline"))


def costs(rows):
    wall = [x for row in rows for x in row["wall"]]
    gpu = [x for row in rows for x in row["frameGpu"] if x is not None]
    return median(wall), percentile(wall, 95), percentile(gpu, 95)


def ratios(control, candidate):
    return [a / b for a, b in zip(costs(candidate), costs(control))]


def compare(scene, runs, summaries):
    pooled, rounds, hitches = [], [], []
    traces = {"wall": set(), "frameGpu": set()}
    for data, summary in zip(runs, summaries):
        frames = summary["frames"][scene]
        pair = []
        for engine in ("stream", "nn3d"):
            require(frames[engine]["fewest_gpu_samples"] >= .90 * data["config"]["pacing"],
                    f"Insufficient GPU coverage in {scene} / {engine}")
            rows = [t for t in data["trials"] if t["name"] == scene and t["engine"] == engine]
            for metric, seen in traces.items():
                trace = tuple(tuple(t[metric]) for t in rows)
                require(trace not in seen, f"Reused {metric} timings in {scene}")
                seen.add(trace)
            pair.append(rows)
        pooled.append(ratios(*pair))
        rounds.extend(ratios([a], [b]) for a, b in zip(*pair))
        hitches.append((frames["nn3d"]["hitches"] - frames["stream"]["hitches"])
                       / frames["nn3d"]["frames"])
    metrics = {}
    passed = max(hitches) <= .01
    for i, name in enumerate(("median", "wall95", "gpu95")):
        good = sum(r[i] < LIMIT for r in rounds)
        probability = sign_tail(good, len(rounds))
        values = [r[i] for r in pooled]
        ok = max(values) <= LIMIT and probability <= ALPHA
        metrics[name] = dict(ratios=values, within_margin=good, p=probability, passed=ok)
        passed &= ok
    return dict(rounds=len(rounds), extra_hitches=hitches, metrics=metrics, passed=passed)


def evaluate(directory):
    checks, intervals = {}, []
    for profile in PROFILES:
        paths = [directory / f"{profile}-{i+1}" / "results.json" for i in range(CAMPAIGNS)]
        runs = [verified(path) for path in paths]
        # Reuse the strict evidence checks. The cross-engine ranking is a separate question.
        summaries = lead_runs(runs)
        current = settings(runs[0], profile)
        require(all(settings(run, profile) == current for run in runs[1:]),
                "Mismatched resident campaigns")
        if not checks:
            identity = current
            white = runs[0]["manifest"]
        require(current == identity, "Revisions, pack, settings or device changed across workloads")
        if profile == "controls":
            require(runs[0]["manifest"] == white, "Control workloads use a different build")
        intervals.extend(s["interval"] for s in summaries)
        for scene in runs[0]["config"]["scenes"]:
            name = profile if scene == "orbit" else scene
            checks[name] = compare(scene, runs, summaries)
    require(max(intervals) <= 1.10 * min(intervals), "Browser cadence changed across workloads")
    return dict(control=white["baseline"], candidate=white["candidate"], checks=checks,
                passed=all(c["passed"] for c in checks.values()))


def main(directory):
    try:
        result = evaluate(directory)
    except (OSError, TypeError, ValueError, KeyError, IndexError,
            AttributeError, OverflowError) as error:
        print("Invalid regression evidence:", error, file=sys.stderr)
        return 2
    print(json.dumps(result, indent=2))
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path)
    raise SystemExit(main(parser.parse_args().results))
