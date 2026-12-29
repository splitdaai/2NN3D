"""Check visual parity and report single-run native drive diagnostics."""
import argparse
import csv
from hashlib import sha256
from io import StringIO
import json
from math import ceil, isfinite
from pathlib import Path
from statistics import median

from PIL import Image, ImageChops

FRAMES = 640
SIZE = (960, 540)
CHECKPOINTS = (0, 61, 137, 240, 480)
COLUMNS = ("frame", "ms", "cpu_ms", "draws", "triangles")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def timings(path, keep_work=False):
    raw = path.read_bytes()
    reader = csv.reader(StringIO(raw.decode("ascii")), strict=True)
    require(tuple(next(reader, ())) == COLUMNS, f"{path}: incorrect CSV header")
    values = {key: [] for key in COLUMNS[1:]}
    for i, row in enumerate(reader):
        require(i < FRAMES and len(row) == len(COLUMNS) and row[0] == str(i),
                f"{path}: expected ordered frames 0 through {FRAMES-1}, bad row {i+2}")
        for key, field in zip(COLUMNS[1:], row[1:]):
            if key in ("ms", "cpu_ms"):
                number = float(field)
                valid = isfinite(number) and number > 0 and "_" not in field
            else:
                number = int(field)
                valid = field.isdecimal() and number > 0
            require(valid, f"{path}: invalid {key} at frame {i}")
            values[key].append(number)
        require(values["cpu_ms"][-1] <= values["ms"][-1], f"{path}: CPU exceeds total at {i}")
    require(len(values["ms"]) == FRAMES, f"{path}: incomplete drive")
    stats = {"timings_sha256": sha256(raw).hexdigest()}
    if keep_work:
        stats["submissions"] = {k: values[k] for k in ("draws", "triangles")}
    for key, samples in values.items():
        if key in ("ms", "cpu_ms"):
            samples.sort()
            stats[key] = {"median": median(samples), "p95": samples[ceil(.95 * FRAMES) - 1],
                          "p99": samples[ceil(.99 * FRAMES) - 1], "max": samples[-1]}
        else:
            stats[key] = {"min": min(samples), "max": max(samples)}
    return stats


def picture(path):
    # Match drive_capture's P6 wire format, including the exact RGB payload length.
    raw = path.read_bytes()
    header = f"P6\n{SIZE[0]} {SIZE[1]}\n255\n".encode("ascii")
    require(raw.startswith(header) and len(raw) == len(header) + 3 * SIZE[0] * SIZE[1],
            f"{path}: expected a {SIZE[0]}x{SIZE[1]} RGB PPM")
    return Image.frombytes("RGB", SIZE, raw[len(header):])


def inspect(directory, reference, keep_work=False):
    stats = timings(directory / "timings.csv", keep_work)
    expected = {f"frame-{i}.ppm" for i in CHECKPOINTS}
    require({p.name for p in directory.glob("frame-*.ppm")} == expected,
            f"{directory}: missing or unexpected frame files")
    errors, hashes, images = [], set(), {}
    for frame in CHECKPOINTS:
        image = picture(directory / f"frame-{frame}.ppm")
        digest = sha256(image.tobytes()).hexdigest()
        if all(lo == hi for lo, hi in image.getextrema()):
            errors.append(f"Blank frame {frame}")
        if digest in hashes:
            errors.append(f"Repeated picture at frame {frame}")
        hashes.add(digest)
        # Count changed pixels once, even if all three channels changed.
        r, g, b = ImageChops.difference(image, reference.setdefault(frame, image)).split()
        delta = ImageChops.lighter(r, ImageChops.lighter(g, b))
        changed = SIZE[0] * SIZE[1] - delta.histogram()[0]
        if changed:
            errors.append(f"{changed} mismatching pixels at frame {frame}")
        images[str(frame)] = {"sha256": digest, "max_delta": delta.getextrema()[1],
                              "mismatch_pixels": changed}
    return dict(stats, images=images, errors=errors,
                max_delta=max(v["max_delta"] for v in images.values()),
                mismatch_pixels=sum(v["mismatch_pixels"] for v in images.values()))


def compare(baseline, variants, *, check_batching=False):
    directories = {"reference": baseline}
    for item in variants:
        label, separator, path = item.partition("=")
        require(separator and label.strip() and path.strip() and label == label.strip(),
                f"Expected label=directory, got {item!r}")
        require(label not in directories, f"Duplicate or reserved label {label!r}")
        directories[label] = Path(path)
    require(len(directories) > 1, "Supply at least one variant")
    files = [(d / "timings.csv").stat() for d in directories.values()]
    require(len({(s.st_dev, s.st_ino) for s in files}) == len(files),
            "Each run needs its own timing file")
    reference = {}
    runs = {name: inspect(d, reference, check_batching) for name, d in directories.items()}
    if check_batching:
        before = runs["reference"]["submissions"]
        for label, run in runs.items():
            if label == "reference":
                continue
            after = run["submissions"]
            changed = [i for i in range(FRAMES)
                       if after["triangles"][i] != before["triangles"][i]]
            missed = [i for i in range(FRAMES) if after["draws"][i] >= before["draws"][i]]
            if changed:
                run["errors"].append(f"Different triangle count at {len(changed)} frames, "
                                     f"first at {changed[0]}")
            if missed:
                run["errors"].append(f"No draw reduction at {len(missed)} frames, "
                                     f"first at {missed[0]}")
    passed = not any(run["errors"] for run in runs.values())
    baseline_stats = runs.pop("reference")
    return {"frames": FRAMES, "size": SIZE, "checkpoints": CHECKPOINTS,
            "measurement": "single native run with one blocking readback per frame",
            "reference": baseline_stats, "variants": runs, "passed": passed}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--check-batching", action="store_true",
                        help="Require identical triangle counts and fewer draws at every frame")
    parser.add_argument("variants", metavar="label=directory", nargs="+")
    args = parser.parse_args(argv)
    try:
        report = compare(args.reference, args.variants, check_batching=args.check_batching)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
    except (ValueError, OSError, csv.Error) as error:
        parser.error(str(error))
    print("Single-run diagnostics with blocking readback. Times in ms. No FPS estimate.")
    print("Run                Median      p95      p99      Max   CPU median"
          "   Pixel changes   Max delta")
    for label, run in {"reference": report["reference"], **report["variants"]}.items():
        t = run["ms"]
        print(f"{label:17} {t['median']:8.3f} {t['p95']:8.3f} {t['p99']:8.3f} {t['max']:8.3f}"
              f" {run['cpu_ms']['median']:12.3f} {run['mismatch_pixels']:15} {run['max_delta']:11}")
        for reason in run["errors"]:
            print("  " + reason)
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
