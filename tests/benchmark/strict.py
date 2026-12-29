"""Evaluate balanced, paced trials only after exact, build-matched visual replay."""
import argparse
import json
from math import ceil, isfinite
from pathlib import Path
from statistics import median

from consistency import RIVALS, require, scores, validate
from protocol import order, receipt

# This is also the order of the control and the three adapters during replay.
RENDERERS = ("stream", "nn3d", "three", "babylon")


def percentile(samples, p):
    return sorted(samples)[ceil(len(samples) * p / 100) - 1]


def real(value):
    return type(value) in (float, int) and isfinite(value)


def paced(rows, count, interval):
    cpu, gpu, gaps = [], [], []
    hitches = longest = 0
    for t in rows:
        for key in ("frameCpu", "frameGaps", "raf"):
            require(len(t[key]) == count and all(real(x) and x >= 0 for x in t[key]),
                    f"Invalid {key} trace")
        require(min(t["frameGaps"]) > 0 and min(t["raf"]) > 0,
                "Duplicate callback or invalid frame interval")
        require(abs(median(t["raf"]) / interval - 1) <= .10, "Inconsistent browser cadence")
        require(len(t["frameGpu"]) == (count if t["timer"] else 0) and
                all(x is None or (real(x) and x > 0) for x in t["frameGpu"]),
                "Invalid GPU timer trace")
        cpu.extend(t["frameCpu"])
        gpu.extend(x for x in t["frameGpu"] if x is not None)
        gaps.extend(t["frameGaps"])
        streak = 0
        for gap in t["frameGaps"]:
            late = gap > 1.5 * interval
            hitches += late
            streak = streak + 1 if late else 0
            longest = max(longest, streak)
    return dict(frames=len(cpu), cpu95=percentile(cpu, 95), cpu99=percentile(cpu, 99),
                gpu95=percentile(gpu, 95) if gpu else None, gpu_samples=len(gpu),
                gap95=percentile(gaps, 95), gap99=percentile(gaps, 99),
                worst=max(gaps), hitches=hitches, longest=longest)


def assess(data):
    samples, _ = validate(data)
    cfg = data["config"]
    rounds, count = cfg["repeats"], cfg["pacing"]
    require(data["manifest"]["shader"] == "shared-white", "Use the matched shader control")
    require(rounds >= 8 and rounds % 4 == 0, "Need 8 or more rounds in blocks of 4")
    require(type(count) is int and count >= 60, "Need at least 60 paced frames per trial")
    require(cfg["groups"] >= 40 and cfg["groups"] * cfg["batch"] >= 241,
            "Need at least 40 groups covering all audit positions")
    trials = data["trials"]
    if "orbit" in cfg["scenes"] and "rigid" in data["manifest"]:
        layout = data["manifest"]["rigid"]
        require(layout in ("grouped", "separate"), "Unknown rigid layout")
        draws = {a["draws"] for t in trials for a in t["audit"]
                 if t["engine"] != "stream" or layout == "separate"}
        require(len(draws) == 1, "Mismatched rigid draw counts")
    observed = [(t["repeat"], t["name"], t["engine"]) for t in trials]
    schedule = [(r, scene, e) for r in range(rounds)
                for i, scene in enumerate(cfg["scenes"]) for e in order(RENDERERS, r, i)]
    require(schedule == observed, "Unbalanced or incomplete renderer order")
    interval = median(x for t in trials for x in t["raf"])
    require(real(interval) and interval > 0, "Invalid browser cadence")
    times = scores([samples])
    frames, checks = {}, []
    for scene in cfg["scenes"]:
        frames[scene] = {}
        for engine in RENDERERS:
            rows = [t for t in trials if t["name"] == scene and t["engine"] == engine]
            frames[scene][engine] = paced(rows, count, interval)
        for engine in RIVALS:
            ours, tail, *a = times[scene, "nn3d"]
            rival, other_tail, *b = times[scene, engine]
            wins = sum(x <= .95*y for x, y in zip(a, b))
            reasons = []
            if ours > .95 * rival:
                reasons.append("median")
            if 8 * wins < 7 * rounds:
                reasons.append("paired margin")
            if tail > 1.05 * other_tail:
                reasons.append("batch p95")
            left, right = frames[scene]["nn3d"], frames[scene][engine]
            gpu_ratio = None
            if min(left["gpu_samples"], right["gpu_samples"]) < .90 * left["frames"]:
                reasons.append("insufficient GPU timing")
            else:
                gpu_ratio = left["gpu95"] / right["gpu95"]
                if left["gpu95"] > 1.05 * right["gpu95"]:
                    reasons.append("GPU p95")
            if left["hitches"] - right["hitches"] > .01 * left["frames"]:
                reasons.append("callback gaps")
            checks.append(dict(scene=scene, rival=engine, median_ratio=ours/rival,
                               p95_ratio=tail/other_tail, gpu_p95_ratio=gpu_ratio,
                               wins=wins, reasons=reasons))
    return dict(rounds=rounds, interval=interval, frames=frames, checks=checks,
                passed=all(not c["reasons"] for c in checks))


def evaluate(path):
    raw = path.read_bytes()
    data = json.loads(raw)
    proof = json.loads(path.with_suffix(".replay.json").read_text())
    require(proof == receipt(raw, data), "Stale or incomplete pixel replay")
    return assess(data)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path)
    try:
        result = evaluate(parser.parse_args().results)
    except (OSError, ValueError, TypeError, KeyError, IndexError, OverflowError) as error:
        parser.error(f"Invalid evidence ({error})")
    for row in result["checks"]:
        gpu = row["gpu_p95_ratio"]
        cost = "unavailable" if gpu is None else f"{gpu-1:+.1%}"
        print(row["scene"], row["rival"], f'wall {row["median_ratio"]-1:+.1%}', f"GPU p95 {cost}",
              f'{row["wins"]}/{result["rounds"]}', ", ".join(row["reasons"]) or "PASS")
    print("Strict target met" if result["passed"] else "Strict target missed")
    raise SystemExit(0 if result["passed"] else 1)
