"""Estimate the sensitivity of paced GPU p95 to balanced blocks of four rounds."""
import argparse
from bisect import bisect_left, bisect_right
from functools import cache
import json
from math import ceil
from pathlib import Path
from random import Random

from consistency import RIVALS, require
from strict import lead_runs, percentile, verified

DRAWS = 2000
SEED = 0
NOTE = ("Lower ratios favor 2NN3D. The middle 95% of paired resamples describes "
        "sensitivity to the observed runs. Few independent campaigns limit inference. "
        "Only strict.py --lead decides the target.")


def resample(campaigns, blocks):
    """Draw campaigns, then whole balanced blocks within each selected campaign."""
    rng = Random(SEED)
    for _ in range(DRAWS):
        counts = [0] * (campaigns * blocks)
        for _ in range(campaigns):
            start = rng.randrange(campaigns) * blocks
            for _ in range(blocks):
                counts[start + rng.randrange(blocks)] += 1
        yield tuple(counts)


def pooled(blocks, weights):
    """Exact nearest-rank p95 without copying or sorting every resampled frame."""
    ordered = [sorted(block) for block in blocks]
    values = sorted(x for block in ordered for x in block)

    @cache
    def p95(counts):
        chosen = [(n, block) for n, block in zip(counts, ordered) if n]
        rank = ceil(sum(n * len(block) for n, block in chosen) * 95 / 100)

        def cumulative(value):
            return sum(n * bisect_right(block, value) for n, block in chosen)

        return values[bisect_left(values, rank, key=cumulative)]

    return [p95(counts) for counts in weights]


def diagnose(paths):
    campaigns = [verified(path) for path in paths]
    runs = lead_runs(campaigns)
    config = campaigns[0]["config"]
    per_run = config["repeats"] // 4
    count = len(runs) * per_run
    # Use identical weights for each engine. First all blocks, then omit one
    # campaign at a time in input order, then take paired bootstrap samples.
    weights = [(1,) * count]
    for i in range(len(runs)):
        weights.append(tuple(int(j // per_run != i) for j in range(count)))
    weights.extend(resample(len(runs), per_run))
    results = []
    for scene in config["scenes"]:
        blocks = {e: [[] for _ in range(count)] for e in ("nn3d", *RIVALS)}
        for i, data in enumerate(campaigns):
            for t in data["trials"]:
                if t["name"] == scene and t["engine"] in blocks:
                    bucket = blocks[t["engine"]][i * per_run + t["repeat"] // 4]
                    bucket.extend(x for x in t["frameGpu"] if x is not None)
        for engine, groups in blocks.items():
            require(all(len(g) >= .90 * 4 * config["pacing"] for g in groups),
                    f"Insufficient GPU coverage in a {scene} {engine} block")
        ours = pooled(blocks["nn3d"], weights)
        for engine in RIVALS:
            other = pooled(blocks[engine], weights)
            ratios = [a / b for a, b in zip(ours, other)]
            samples = ratios[1 + len(runs):]
            wins = sum(percentile(a, 95) < percentile(b, 95)
                       for a, b in zip(blocks["nn3d"], blocks[engine]))
            results.append(dict(scene=scene, rival=engine, ratio=ratios[0], block_wins=wins,
                                omit_campaign=ratios[1:1 + len(runs)],
                                middle_95=[percentile(samples, p) for p in (2.5, 97.5)]))
    return dict(campaigns=len(runs), blocks=count, draws=DRAWS, seed=SEED,
                shader=campaigns[0]["manifest"]["shader"], paced=config["pacing"],
                note=NOTE, estimates=results)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true", help="Emit the full diagnostic as JSON")
    parser.add_argument("results", nargs="+", type=Path)
    args = parser.parse_args()
    try:
        summary = diagnose(args.results)
    except (OSError, ValueError, TypeError, KeyError, IndexError, OverflowError) as error:
        parser.error(f"Invalid evidence ({error})")
    if args.json:
        print(json.dumps(summary, indent=2, allow_nan=False))
    else:
        print(f'{summary["campaigns"]} campaigns, {summary["blocks"]} four-round blocks, '
              f'{DRAWS} draws, seed {SEED}')
        for r in summary["estimates"]:
            lo, hi = r["middle_95"]
            omit = " ".join(f"{v:.4f}" for v in r["omit_campaign"])
            print(r["scene"], r["rival"], f'GPU p95 ratio {r["ratio"]:.4f}',
                  f'[{lo:.4f}, {hi:.4f}]', f'{r["block_wins"]}/{summary["blocks"]} blocks lower',
                  f"omit each campaign {omit}")
        print(NOTE)
