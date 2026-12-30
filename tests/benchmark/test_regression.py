"""Demand matched, replayed controls and detect regressions hidden by averages."""
import json
from pathlib import Path
import tempfile
import unittest

from protocol import receipt
from regression import CAMPAIGNS, PROFILES, compare, evaluate, settings
from strict import lead_runs
from test_strict import orbit_run, run_data


def trial_set(profile, campaign):
    data = run_data() if profile == "controls" else orbit_run()
    data["config"].update(pacing=640, groups=80)
    meta = data["manifest"]
    meta.update(reference="resident-v1", baseline="a"*40, candidate="b"*40, compiler="emcc",
                versions={}, rigid="grouped", faceIndices="renderer")
    bundles = meta["bundles"]
    bundles["orbit"] = [dict(file="build/orbit.bin", sha256="d"*64)]
    bundles["stream"] = [dict(file="build/"+f, sha256="a"*64)
                         for f in ("stream.js", "control/nn3d.js", "control/engine.wasm")]
    bundles["nn3d"] = [dict(file="build/"+f, sha256="b"*64) for f in ("nn3d.js", "engine.wasm")]
    if profile == "grit":
        meta["shader"] = "shared-grit"
        bundles["grit"] = [dict(file="build/grit.rgba", sha256="c"*64, raw=512*512*4)]
    for row in data["trials"]:
        if profile != "controls":
            row["audit"] = [dict(a, draws=2, grit=profile == "grit" and not a["frame"])
                            for a in row["audit"]]
        cost = (1.01 if row["engine"] == "nn3d" else 1) + campaign / 1000
        row.update(wall=[cost]*80, frameGpu=[cost]*640, frameCpu=[.02]*640,
                   frameGaps=[16.67]*640, raf=[16.67]*640)
    return data


def write(path, data):
    path.parent.mkdir(exist_ok=True)
    path.write_text(json.dumps(data))
    path.with_suffix(".replay.json").write_text(json.dumps(receipt(path.read_bytes(), data)))


class RegressionTests(unittest.TestCase):
    def test_complete_suite_distinguishes_regression_from_competitor_lead(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for profile in PROFILES:
                for i in range(CAMPAIGNS):
                    path = root / f"{profile}-{i + 1}" / "results.json"
                    write(path, trial_set(profile, i))
            result = evaluate(root)
            self.assertTrue(result["passed"])
            self.assertEqual(len(result["checks"]), 7)
            # Even a passing receipt for each build cannot mix GPUs across profiles.
            for i in range(CAMPAIGNS):
                path = root / f"grit-{i + 1}" / "results.json"
                data = trial_set("grit", i)
                for row in data["trials"]:
                    row["gpu"] = "another device"
                write(path, data)
            with self.assertRaisesRegex(ValueError, "changed across workloads"):
                evaluate(root)
            path.write_bytes(path.read_bytes() + b" ")
            with self.assertRaisesRegex(ValueError, "pixel replay"):
                evaluate(root)

    def test_hitch_budget_rejects_fast_frames_with_stalled_callbacks(self):
        runs = [trial_set("white", i) for i in range(CAMPAIGNS)]
        for row in runs[0]["trials"]:
            if row["engine"] == "nn3d":
                row["frameGaps"][:7] = [50]*7
        outcome = compare("orbit", runs, lead_runs(runs))
        self.assertTrue(all(metric["passed"] for metric in outcome["metrics"].values()))
        self.assertFalse(outcome["passed"])

    def test_normal_streaming_control_is_ineligible(self):
        data = trial_set("white", 0)
        data["manifest"]["reference"] = "stream"
        with self.assertRaisesRegex(ValueError, "resident"):
            settings(data, "white")
        data["manifest"]["reference"] = "resident-v1"
        for row in data["trials"]:
            if row["engine"] == "stream":
                for audit in row["audit"]:
                    audit["draws"] = 49
        with self.assertRaisesRegex(ValueError, "drive draws"):
            settings(data, "white")

    def test_one_slow_scene_in_one_campaign_blocks_the_suite(self):
        runs = [trial_set("controls", i) for i in range(CAMPAIGNS)]
        for row in runs[-1]["trials"]:
            if row["name"] == "flight" and row["engine"] == "nn3d":
                row["frameGpu"][-40:] = [4]*40
        summaries = lead_runs(runs)
        self.assertTrue(compare("forest", runs, summaries)["passed"])
        self.assertFalse(compare("flight", runs, summaries)["metrics"]["gpu95"]["passed"])

    def test_inconsistent_rounds_block_a_good_pooled_median(self):
        runs = [trial_set("white", i) for i in range(CAMPAIGNS)]
        for data in runs:
            for row in data["trials"]:
                if row["engine"] == "nn3d" and row["repeat"] < 3:
                    row["wall"] = [1.2]*41 + [1]*39
        metrics = compare("orbit", runs, lead_runs(runs))["metrics"]
        self.assertLess(max(metrics["median"]["ratios"]), 1.05)
        self.assertFalse(metrics["median"]["passed"])

    def test_matching_control_timing_or_missing_baseline_samples_are_invalid(self):
        runs = [trial_set("white", i) for i in range(CAMPAIGNS)]
        for row in runs[-1]["trials"]:
            if row["engine"] == "stream":
                row["frameGpu"] = [1]*640
        with self.assertRaisesRegex(ValueError, "Reused"):
            compare("orbit", runs, lead_runs(runs))
        control = next(row for row in runs[-1]["trials"] if row["engine"] == "stream")
        control["frameGpu"][:65] = [None]*65
        with self.assertRaisesRegex(ValueError, "coverage"):
            compare("orbit", runs, lead_runs(runs))
