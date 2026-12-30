"""Collect paired resident builds in the existing four-way browser and replay protocol."""
import argparse
import gzip
import json
import shutil
import subprocess
import sys
from hashlib import sha256
from pathlib import Path
from tempfile import TemporaryDirectory

from regression import CAMPAIGNS, PROFILES, main as gate

HERE = Path(__file__).resolve().parent

# Retain the original runner's four-slot order and replay. In this experiment
# the reference uses resident data, including the same batching as the candidate.
RESIDENT = """import { setup as control } from './control/nn3d.js';
export function setup(canvas, gl, scene) { return control(canvas, gl, scene, false); }
"""


def git(*args):
    return subprocess.check_output(["git", *args], cwd=HERE.parents[1])


def checkout(path, sha, orbit):
    """Build both C trees with exactly the same adapter, scenes and dependencies."""
    path.mkdir()
    archive = git("archive", sha, "include", "src", "third_party")
    subprocess.run(["tar", "-xf", "-"], cwd=path, input=archive, check=True)
    bench = path / "tests" / "benchmark"
    (bench / "build").mkdir(parents=True)
    for pattern in ("*.c", "*.h", "*.mjs", "*.py", "package.json"):
        for source in HERE.glob(pattern):
            shutil.copyfile(source, bench / source.name)
    (bench / "node_modules").symlink_to(HERE / "node_modules", target_is_directory=True)
    shutil.copyfile(orbit, bench / "build" / "orbit.bin")
    return bench


def part(bench, path):
    data = (bench / path).read_bytes()
    return dict(file=path, sha256=sha256(data).hexdigest(), raw=len(data),
                gzip=len(gzip.compress(data, compresslevel=9)))


def prepare(control, candidate, base_sha, head_sha, flags):
    """Keep filenames relative to each adapter so Emscripten loads the right Wasm."""
    for bench in (control, candidate):
        subprocess.run(["node", "build.mjs", "--orbit", *flags], cwd=bench, check=True)
    build = candidate / "build"
    path = build / "manifest.json"
    meta = json.loads(path.read_text())
    reference = json.loads((control / "build" / "manifest.json").read_text())
    for key in ("orbit", "runner", "grit"):
        if reference["bundles"].get(key) != meta["bundles"].get(key):
            raise ValueError(f"Control and candidate disagree on {key}")
    (build / "control").mkdir(exist_ok=True)
    for name in ("nn3d.js", "engine.wasm"):
        shutil.copyfile(control / "build" / name, build / "control" / name)
    (build / "stream.js").write_text(RESIDENT)
    meta.update(baseline=base_sha, candidate=head_sha, reference="resident-v1")
    meta["bundles"]["stream"] = [part(candidate, name) for name in
                                ("build/stream.js", "build/control/nn3d.js",
                                 "build/control/engine.wasm")]
    path.write_text(json.dumps(meta, indent=2) + "\n")


def collect(args):
    base, head = (git("rev-parse", "--verify", "--end-of-options", rev+"^{commit}")
                  .decode().strip() for rev in (args.control, args.candidate))
    if base == head:
        raise ValueError("Supply two distinct revisions")
    args.out.mkdir(parents=True)
    with TemporaryDirectory(prefix="nn3d-regression-") as tmp:
        control = checkout(Path(tmp) / "control", base, args.orbit)
        candidate = checkout(Path(tmp) / "candidate", head, args.orbit)
        cmd = [sys.executable, "-B", "run.py", "--pacing", "640", "--channel", args.channel]
        if args.angle:
            cmd += ["--angle", args.angle]
        flags = ["--full-scene"] if args.full_scene else []
        for profile in PROFILES:
            if profile != "controls":
                prepare(control, candidate, base, head,
                        flags + (["--textured"] if profile == "grit" else []))
            for index in range(CAMPAIGNS):
                out = args.out / f"{profile}-{index + 1}"
                selection = ["--controls"] if profile == "controls" else []
                subprocess.run([*cmd, *selection, "--out", out], cwd=candidate, check=True)
                subprocess.run([sys.executable, "-B", "replay.py", out / "results.json"],
                               cwd=candidate, check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("control", help="Trusted local Git revision of the control engine")
    parser.add_argument("--candidate", default="HEAD", help="Trusted local Git revision to test")
    parser.add_argument("--orbit", required=True, type=Path, help="Private local orbit.bin")
    parser.add_argument("--out", required=True, type=Path, help="Fresh private results directory")
    parser.add_argument("--channel", default="chromium")
    parser.add_argument("--angle")
    parser.add_argument("--full-scene", action="store_true", help="Requires full-scene adapters")
    args = parser.parse_args()
    args.out = args.out.resolve()
    if not args.orbit.is_file() or not (HERE / "node_modules").is_dir():
        parser.error("Prepare the Cybertruck pack and install benchmark dependencies first")
    if args.full_scene and not (HERE / "full_scene.mjs").is_file():
        parser.error("This checkout does not include the full-scene adapters")
    if args.out.exists():
        parser.error("Use a new results directory to preserve previous measurements")
    collect(args)
    raise SystemExit(gate(args.out))
