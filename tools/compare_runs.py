"""Record and compare two native nn3d runs against a JSON specification."""

import argparse
import hashlib
import json
from pathlib import Path
import re
from statistics import median
import subprocess
import tempfile

NANOSECONDS_PER_SECOND = 1_000_000_000
INPUT_MAX_ACTIONS = 32
RUN_NAMES = ("baseline", "candidate")
CPU = ("step_ns", "draw_ns", "swap_ns")
WORK = ("draw_calls", "triangles", "program_binds", "texture_binds", "stream_bytes",
        "hud_draws", "hud_bytes")
SAME_RUN_FIELDS = (
    "revision", "target", "build", "scene", "assets", "initial_scene_hash",
    "binary_sha256", "replay_sha256",
)


class Rejected(ValueError):
    def __init__(self, field, reason):
        super().__init__(reason)
        self.field = field


def require(condition, field, reason):
    if not condition:
        raise Rejected(field, reason)


def read_json(path, field):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, ValueError) as error:
        raise Rejected(field, str(error)) from error


def get_field(document, path):
    current = document
    for part in path.split("."):
        require(isinstance(current, dict) and part in current, path, "field is missing")
        current = current[part]
    return current


def same_kind(actual, expected, *, numeric):
    return type(actual) is type(expected) or (
        numeric and type(actual) in (int, float) and type(expected) in (int, float)
    )


def equal(actual, expected, field, reason, *, numeric=False):
    require(same_kind(actual, expected, numeric=numeric), field, reason)
    if isinstance(expected, dict):
        difference = actual.keys() ^ expected.keys()
        if difference:
            raise Rejected(f"{field}.{min(difference)}", reason)
        for key in sorted(expected):
            equal(actual[key], expected[key], f"{field}.{key}", reason, numeric=numeric)
    elif isinstance(expected, list):
        require(len(actual) == len(expected), field, reason)
        for index, (value, reference) in enumerate(zip(actual, expected)):
            equal(value, reference, f"{field}[{index}]", reason, numeric=numeric)
    else:
        require(actual == expected, field, reason)


def validate_spec(spec):
    require(isinstance(spec, dict), "spec", "expected an object")
    equal(get_field(spec, "version"), 1, "spec.version", "unsupported specification version")
    fixture = get_field(spec, "fixture")
    require(isinstance(fixture, str) and fixture and "\x00" not in fixture,
            "spec.fixture", "expected a fixture path")
    ticks = get_field(spec, "ticks")
    require(type(ticks) is int and ticks > 0, "spec.ticks", "expected a positive tick count")
    actions = get_field(spec, "action_ids")
    require(isinstance(actions, list) and actions and
            all(type(action) is int and 0 <= action < INPUT_MAX_ACTIONS for action in actions) and
            len(set(actions)) == len(actions), "spec.action_ids", "expected distinct nn3d action IDs")
    settings = get_field(spec, "settings")
    require(isinstance(settings, dict), "spec.settings", "expected fixed settings")
    if "repeat" in spec:
        limits = spec["repeat"]
        require("variable" not in spec and isinstance(limits, dict) and limits and
                all(name in WORK and isinstance(bounds, list) and len(bounds) == 2 and
                    all(type(value) is int for value in bounds) and 0 <= bounds[0] <= bounds[1]
                    for name, bounds in limits.items()),
                "spec.repeat", "expected per-tick work ranges instead of a variable")
        equal(get_field(spec, "baseline_args"), get_field(spec, "candidate_args"),
              "spec.candidate_args", "replay arguments differ")
    else:
        name = get_field(spec, "variable.name")
        require(isinstance(name, str) and name and name not in settings,
                "spec.variable.name", "expected a setting absent from the fixed settings")
        baseline = get_field(spec, "variable.baseline")
        candidate = get_field(spec, "variable.candidate")
        require(same_kind(baseline, candidate, numeric=True) and baseline != candidate,
                f"settings.{name}", "spec must declare two distinct values of the same type")
        require(type(get_field(spec, "variable.visual")) is bool, "spec.variable.visual",
                "expected a boolean")
    for run_name in RUN_NAMES:
        field = f"{run_name}_args"
        args = get_field(spec, field)
        require(isinstance(args, list) and all(isinstance(arg, str) and "\x00" not in arg for arg in args),
                f"spec.{field}", "expected a list of arguments")
    match_fields = get_field(spec, "match_fields")
    require(isinstance(match_fields, list) and
            all(isinstance(path, str) and all(path.split(".")) for path in match_fields),
            "spec.match_fields", "expected a list of record field paths")
    budgets = spec.get("budget_fps", [])
    require(isinstance(budgets, list) and
            all(type(fps) is int and 0 < fps <= NANOSECONDS_PER_SECOND for fps in budgets),
            "spec.budget_fps", "expected positive integer frame rates at most 1,000,000,000")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def read_bytes(path, field):
    try:
        return path.read_bytes()
    except OSError as error:
        raise Rejected(field, str(error)) from error


def digest_file(path, field):
    value = hashlib.sha256()
    try:
        with path.open("rb") as source:
            for chunk in iter(lambda: source.read(1024 * 1024), b""):
                value.update(chunk)
    except OSError as error:
        raise Rejected(field, str(error)) from error
    return value.hexdigest()


def check_hash(value, length, field):
    require(isinstance(value, str) and re.fullmatch(f"[0-9a-f]{{{length}}}", value) is not None,
            field, f"expected a {length}-digit lowercase hex digest")


def check_run(run, run_name, spec, replay_sha):
    require(isinstance(run, dict), run_name, "expected a run record")
    equal(get_field(run, "version"), 1, "version", "unsupported record version")
    actions = get_field(run, "action_ids")
    equal(actions, spec["action_ids"], "action_ids", f"{run_name} action order differs from spec")
    expected = dict(spec["settings"])
    if "variable" in spec:
        variable = spec["variable"]
        expected[variable["name"]] = variable[run_name]
    equal(get_field(run, "settings"), expected, "settings", f"{run_name} settings differ from spec",
          numeric=True)
    for field in ("revision", "target", "build", "scene"):
        value = get_field(run, field)
        require(isinstance(value, str) and value, field, f"{run_name} identity is missing")
    assets = get_field(run, "assets")
    require(isinstance(assets, dict) and run["scene"] in assets, "scene",
            f"{run_name} scene must appear in its asset digests")
    for path, value in assets.items():
        check_hash(value, 16, f"assets.{path}")
    check_hash(get_field(run, "initial_scene_hash"), 16, "initial_scene_hash")
    check_hash(get_field(run, "binary_sha256"), 64, "binary_sha256")
    equal(get_field(run, "replay_sha256"), replay_sha, "replay_sha256",
          f"{run_name} fixture digest differs from the spec fixture")
    hashes = get_field(run, "gameplay_hashes")
    require(isinstance(hashes, list) and len(hashes) == spec["ticks"],
            "gameplay_hashes", f"{run_name} must have one gameplay hash per tick")
    for index, value in enumerate(hashes):
        check_hash(value, 16, f"gameplay_hashes[{index}]")


def check_capture(run, capture, run_name):
    check_hash(get_field(run, "capture_sha256"), 64, "capture_sha256")
    require(digest(capture) == run["capture_sha256"], "capture_sha256",
            f"{run_name} capture digest differs from record")
    size = get_field(run, "resolution_px")
    require(isinstance(size, list) and len(size) == 2 and
            all(type(value) is int and value > 0 for value in size),
            "resolution_px", f"{run_name} capture requires positive width and height")
    width, height = size
    header = f"P6\n{width} {height}\n255\n".encode()
    require(capture.startswith(header) and len(capture) == len(header) + width * height * 3,
            "capture", f"{run_name} capture size or header differs from record")
    return capture[len(header):]


def distribution(samples):
    if not samples:
        return {"median": None, "p95": None, "p99": None, "worst": None}
    ordered = sorted(samples)
    return {
        "median": median(ordered),
        "p95": ordered[(95 * len(ordered) + 99) // 100 - 1],
        "p99": ordered[(99 * len(ordered) + 99) // 100 - 1],
        "worst": ordered[-1],
    }


def get_samples(run, field, count):
    samples = get_field(run, field)
    require(isinstance(samples, list) and len(samples) == count and
            all(type(value) is int and value >= 0 for value in samples),
            field, f"expected {count} nonnegative integer samples")
    return samples


def inspect(run, ticks):
    """Separate deterministic counters from elapsed times and asynchronous timer results."""
    rows = get_field(run, "inspection")
    require(isinstance(rows, list) and len(rows) == ticks, "inspection", "need one row per tick")
    memory = get_field(run, "replay_buffer_bytes")
    require(type(memory) is int and memory > 0, "replay_buffer_bytes", "missing storage size")
    totals = get_samples(run, "frame_times_ns", ticks)
    work = {k: get_samples(run, k, ticks) if k in ("draw_calls", "triangles") else [] for k in WORK}
    times = {k: [] for k in (*CPU, "gpu_ns")}
    for i, row in enumerate(rows):
        for field in (*CPU, "gpu_ns", *WORK[2:]):
            value = get_field(row, field)
            if field == "gpu_ns" and value is None:
                continue
            require(type(value) is int and value >= 0, f"inspection[{i}].{field}",
                    "expected a nonnegative integer")
            (times if field in times else work)[field].append(value)
        require(sum(row[k] for k in CPU) == totals[i], f"inspection[{i}]",
                "CPU stage intervals must partition the measured frame")
    worst = totals.index(max(totals))
    return work, {
        "stages": {k: distribution(values) for k, values in times.items()},
        "fresh_gpu_samples": len(times["gpu_ns"]),
        "replay_buffer_bytes": memory,
        "max_per_tick": {k: max(values) for k, values in work.items()},
        "worst_frame": {"tick": worst, "total_ns": totals[worst],
                        **{k: values[worst] for k, values in work.items()},
                        **{k: rows[worst][k] for k in CPU}},
    }


def check_repeat(limits, baseline, candidate, changed, reports, ticks):
    require(not changed, "changed_pixels", "repeated capture differs")
    for field in ("device", "vsync", "replay_buffer_bytes"):
        equal(get_field(candidate, field), get_field(baseline, field), field, "repeat differs")
    work = []
    for name, run in zip(RUN_NAMES, (baseline, candidate)):
        counters, report = inspect(run, ticks)
        reports[name]["inspector"] = report
        work.append(counters)
    for field in WORK:
        equal(work[1][field], work[0][field], field, "repeat work differs")
    for field, (minimum, maximum) in limits.items():
        for tick, value in enumerate(work[0][field]):
            require(minimum <= value <= maximum, f"{field}[{tick}]",
                    f"{value} outside [{minimum}, {maximum}]")


def measurements(run, ticks, budgets):
    frame_times = get_samples(run, "frame_times_ns", ticks)
    swaps = get_samples(run, "swap_intervals_ns", ticks - 1)
    return {
        "frame_times_ns": distribution(frame_times),
        "swap_intervals_ns": distribution(swaps),
        "draw_calls": get_samples(run, "draw_calls", ticks),
        "triangles": get_samples(run, "triangles", ticks),
        "frame_budgets": {
            str(fps): {
                "budget_ns": NANOSECONDS_PER_SECOND / fps,
                "strictly_over": sum(ns * fps > NANOSECONDS_PER_SECOND for ns in swaps),
            }
            for fps in budgets
        },
    }


def compare(spec, baseline, candidate, baseline_capture, candidate_capture, replay_sha):
    for run_name, run in zip(RUN_NAMES, (baseline, candidate)):
        check_run(run, run_name, spec, replay_sha)
    match_fields = dict.fromkeys((*SAME_RUN_FIELDS, *spec["match_fields"], "resolution_px", "gameplay_hashes"))
    for path in match_fields:
        equal(get_field(candidate, path), get_field(baseline, path), path, "candidate differs from baseline",
              numeric=path == "settings" or path.startswith("settings."))
    before = check_capture(baseline, baseline_capture, "baseline")
    after = check_capture(candidate, candidate_capture, "candidate")
    changed = 0 if before == after else sum(
        before[index:index + 3] != after[index:index + 3] for index in range(0, len(before), 3))
    reports = {name: measurements(run, spec["ticks"], spec.get("budget_fps", []))
               for name, run in zip(RUN_NAMES, (baseline, candidate))}
    if "repeat" in spec:
        require(before != before[:3] * (len(before) // 3), "capture", "uniform replay image")
        check_repeat(spec["repeat"], baseline, candidate, changed, reports, spec["ticks"])
    else:
        require(changed > 0 or not spec["variable"]["visual"], "changed_pixels",
                "identical captures for a declared visual change")
    return {
        "status": "matched",
        "spec": spec,
        "matched_ticks": spec["ticks"],
        "changed_pixels": changed,
        **reports,
    }


def record_pair(spec, fixture, replay_sha, binary, directory):
    binary_sha = digest_file(binary, "binary_sha256")

    def verify_inputs():
        require(digest_file(binary, "binary_sha256") == binary_sha, "binary_sha256",
                "binary changed while recording the pair")
        require(digest_file(fixture, "replay_sha256") == replay_sha, "replay_sha256",
                "fixture changed while recording the pair")

    actions = ",".join(map(str, spec["action_ids"]))
    for name in RUN_NAMES:
        capture = directory / f"{name}.ppm"
        command = [str(binary), "--nn3d-replay", str(fixture), str(capture), actions, *spec[f"{name}_args"]]
        try:
            verify_inputs()
            try:
                result = subprocess.run(command, check=True, capture_output=True, text=True, timeout=180)
            finally:
                verify_inputs()
            record = json.loads(result.stdout)
        except subprocess.CalledProcessError as error:
            detail = error.stderr.strip() or error.stdout.strip()
            raise Rejected(name, f"runner exited {error.returncode}: {detail[-1000:]}") from error
        except Rejected:
            raise
        except (OSError, ValueError, subprocess.TimeoutExpired) as error:
            raise Rejected(name, str(error)) from error
        require(isinstance(record, dict), name, "runner did not emit an object")
        record.update(binary_sha256=binary_sha, replay_sha256=replay_sha,
                      capture_sha256=digest(read_bytes(capture, f"{name}.capture")))
        (directory / f"{name}.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")


def compare_paths(spec, baseline, candidate, replay_sha):
    return compare(spec, read_json(baseline, "baseline"), read_json(candidate, "candidate"),
                   read_bytes(baseline.with_suffix(".ppm"), "baseline.capture"),
                   read_bytes(candidate.with_suffix(".ppm"), "candidate.capture"), replay_sha)


def record_and_compare(spec, fixture, replay_sha, binary, directory):
    record_pair(spec, fixture, replay_sha, binary.resolve(), directory.resolve())
    return compare_paths(spec, directory / "baseline.json", directory / "candidate.json", replay_sha)


def execute(args):
    spec = read_json(args.spec, "spec")
    validate_spec(spec)
    fixture = (args.spec.parent / spec["fixture"]).resolve()
    replay_sha = digest_file(fixture, "spec.fixture")
    if args.command == "compare":
        return compare_paths(spec, args.baseline, args.candidate, replay_sha)
    if args.output_dir is not None:
        try:
            args.output_dir.mkdir()
        except OSError as error:
            raise Rejected("output_dir", str(error)) from error
        return record_and_compare(spec, fixture, replay_sha, args.binary, args.output_dir)
    with tempfile.TemporaryDirectory(prefix="nn3d-compare-") as directory:
        return record_and_compare(spec, fixture, replay_sha, args.binary, Path(directory))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    run = commands.add_parser("run", help="record and compare a fresh pair")
    run.add_argument("--spec", type=Path, required=True)
    run.add_argument("--binary", type=Path, required=True)
    run.add_argument("--output-dir", type=Path, help="new directory to retain records and captures")
    recheck = commands.add_parser("compare", help="compare saved records and adjacent .ppm captures")
    recheck.add_argument("--spec", type=Path, required=True)
    recheck.add_argument("--baseline", type=Path, required=True)
    recheck.add_argument("--candidate", type=Path, required=True)
    try:
        print(json.dumps(execute(parser.parse_args()), indent=2))
    except Rejected as error:
        print(json.dumps({"status": "rejected", "field": error.field, "reason": str(error)}))
        return 1
    except OSError as error:
        print(json.dumps({"status": "rejected", "field": "output", "reason": str(error)}))
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
