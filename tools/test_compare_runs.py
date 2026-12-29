"""Headless comparison regressions using synthetic native run records."""

from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from compare_runs import Rejected, compare, digest, record_pair, validate_spec


class CompareRunsTests(unittest.TestCase):
    def setUp(self):
        self.spec = {
            "version": 1,
            "fixture": "fixture.nnrp",
            "ticks": 3,
            "action_ids": [7, 3, 12],
            "settings": {"speed": 4},
            "variable": {"name": "filter", "baseline": "warm", "candidate": "cool", "visual": True},
            "baseline_args": [],
            "candidate_args": ["--cool"],
            "match_fields": ["device", "vsync"],
            "budget_fps": [60],
        }
        self.fixture = b"synthetic fixture"
        self.baseline_capture = b"P6\n2 1\n255\n\xff\x00\x00\x08\x08\x08"
        self.candidate_capture = b"P6\n2 1\n255\n\x00\x00\xff\x08\x08\x08"
        self.baseline = {
            "version": 1,
            "revision": "exact-revision",
            "target": "unit-test",
            "build": "release",
            "device": "unit-test device",
            "resolution_px": [2, 1],
            "vsync": False,
            "scene": "example.scene",
            "assets": {"example.scene": "1234567890abcdef", "other.scene": "1111111111111111"},
            "initial_scene_hash": "abababababababab",
            "action_ids": [7, 3, 12],
            "settings": {"filter": "warm", "speed": 4},
            "gameplay_hashes": ["1111111111111111", "2222222222222222", "3333333333333333"],
            "frame_times_ns": [800, 300, 500],
            "swap_intervals_ns": [16_000_000, 17_000_000],
            "draw_calls": [2, 3, 4],
            "triangles": [8, 10, 12],
            "binary_sha256": "a" * 64,
            "replay_sha256": digest(self.fixture),
            "capture_sha256": digest(self.baseline_capture),
        }
        self.candidate = deepcopy(self.baseline)
        self.candidate["settings"]["filter"] = "cool"
        self.candidate["capture_sha256"] = digest(self.candidate_capture)

    def run_cli(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            (directory / "fixture.nnrp").write_bytes(self.fixture)
            (directory / "baseline.ppm").write_bytes(self.baseline_capture)
            (directory / "candidate.ppm").write_bytes(self.candidate_capture)
            for name, data in (("spec", self.spec), ("baseline", self.baseline), ("candidate", self.candidate)):
                (directory / f"{name}.json").write_text(json.dumps(data), encoding="utf-8")
            result = subprocess.run(
                [sys.executable, str(Path(__file__).with_name("compare_runs.py")), "compare",
                 "--spec", str(directory / "spec.json"), "--baseline", str(directory / "baseline.json"),
                 "--candidate", str(directory / "candidate.json")],
                text=True, capture_output=True, check=False, timeout=20,
            )
        return result.returncode, json.loads(result.stdout)

    def reject(self, field):
        code, result = self.run_cli()
        self.assertEqual(code, 1)
        self.assertEqual(result["status"], "rejected")
        self.assertEqual(result["field"], field)

    def reject_in_memory(self, field):
        with self.assertRaises(Rejected) as error:
            validate_spec(self.spec)
            compare(self.spec, self.baseline, self.candidate, self.baseline_capture,
                    self.candidate_capture, digest(self.fixture))
        self.assertEqual(error.exception.field, field)

    def make_repeat(self):
        self.spec.pop("variable", None)
        self.spec.update(repeat={"draw_calls": [1, 4], "hud_bytes": [1, 128]}, candidate_args=[],
                         settings=deepcopy(self.baseline["settings"]))
        self.baseline.update(replay_buffer_bytes=512, inspection=[
            dict(step_ns=10, draw_ns=20, swap_ns=n - 30, program_binds=1, texture_binds=2,
                 stream_bytes=0, hud_draws=1, hud_bytes=128, gpu_ns=None if i else 0)
            for i, n in enumerate(self.baseline["frame_times_ns"])
        ])
        self.candidate = deepcopy(self.baseline)
        self.candidate_capture = self.baseline_capture

    def test_repeat_reports_slow_frames_and_fresh_gpu_samples_without_timing_gate(self):
        self.make_repeat()
        self.candidate["frame_times_ns"][2] = 90_000_000
        self.candidate["inspection"][2].update(draw_ns=89_999_520, gpu_ns=1000)
        code, report = self.run_cli()
        self.assertEqual(code, 0, report)
        sample = report["candidate"]["inspector"]
        self.assertEqual(sample["worst_frame"]["tick"], 2)
        self.assertEqual(sample["worst_frame"]["draw_calls"], 4)
        self.assertEqual(sample["stages"]["draw_ns"]["p95"], 89_999_520)
        self.assertEqual(sample["fresh_gpu_samples"], 2)
        self.assertEqual(sample["stages"]["gpu_ns"]["median"], 500)
        self.assertEqual(sample["max_per_tick"]["hud_bytes"], 128)
        self.assertEqual(sample["replay_buffer_bytes"], 512)

    def test_repeat_rejects_work_drift_and_shared_budget_overrun(self):
        self.make_repeat()
        self.candidate["inspection"][1]["stream_bytes"] = 64
        self.reject_in_memory("stream_bytes[1]")
        self.make_repeat()
        self.baseline["draw_calls"][0] = self.candidate["draw_calls"][0] = 5
        self.reject_in_memory("draw_calls[0]")
        self.baseline["draw_calls"][0] = self.candidate["draw_calls"][0] = 0
        self.reject_in_memory("draw_calls[0]")

    def test_repeat_rejects_invalid_samples(self):
        for key, value, field in (("gpu_ns", False, "inspection[0].gpu_ns"),
                                  ("step_ns", 5, "inspection[0]")):
            self.make_repeat()
            self.candidate["inspection"][0][key] = value
            self.reject_in_memory(field)

    def test_repeat_rejects_changed_or_empty_scene(self):
        capture = self.candidate_capture
        self.make_repeat()
        self.candidate_capture = capture
        self.candidate["capture_sha256"] = digest(capture)
        self.reject_in_memory("changed_pixels")
        blank = b"P6\n2 1\n255\n" + b"\x00" * 6
        self.candidate_capture = self.baseline_capture = blank
        self.candidate["capture_sha256"] = self.baseline["capture_sha256"] = digest(blank)
        self.reject_in_memory("capture")

    def test_repeat_disallows_variable_or_different_arguments(self):
        variable = self.spec["variable"]
        self.make_repeat()
        self.spec["candidate_args"] = ["--cool"]
        self.reject_in_memory("spec.candidate_args")
        self.spec.update(candidate_args=[], variable=variable)
        self.reject_in_memory("spec.repeat")
        self.spec.pop("variable")
        self.spec["repeat"]["draw_calls"] = [3, 1]
        self.reject_in_memory("spec.repeat")

    def test_embedded_nul_in_fixture_path(self):
        self.spec["fixture"] = "fixture\x00.nnrp"
        self.reject("spec.fixture")

    def test_matched_pair(self):
        code, result = self.run_cli()
        self.assertEqual(code, 0)
        self.assertEqual(result["status"], "matched")
        self.assertEqual(result["spec"], self.spec)
        self.assertEqual(result["matched_ticks"], 3)
        self.assertEqual(result["changed_pixels"], 1)
        measured = result["candidate"]
        self.assertEqual(measured["frame_times_ns"], {"median": 500, "p95": 800, "p99": 800, "worst": 800})
        self.assertEqual(measured["swap_intervals_ns"]["median"], 16_500_000)
        self.assertEqual(measured["frame_budgets"]["60"]["strictly_over"], 1)
        self.assertEqual(measured["draw_calls"], [2, 3, 4])
        self.assertEqual(measured["triangles"], [8, 10, 12])

    def test_numeric_settings_accept_integer_and_float_representations(self):
        self.spec["variable"].update(baseline=1.0, candidate=1.5)
        self.spec["settings"]["speed"] = 4.0
        self.spec["match_fields"].append("settings.speed")
        self.baseline["settings"]["filter"] = 1
        self.candidate["settings"].update(filter=1.5, speed=4.0)
        code, result = self.run_cli()
        self.assertEqual(code, 0)
        self.assertEqual(result["status"], "matched")

    def test_boolean_setting_is_distinct_from_number(self):
        self.spec["settings"]["speed"] = 1
        self.baseline["settings"]["speed"] = True
        self.candidate["settings"]["speed"] = 1
        self.reject("settings.speed")

    def test_action_ids_require_integers(self):
        self.baseline["action_ids"][1] = 3.0
        self.reject("action_ids[1]")

    def test_record_rejects_binary_or_fixture_changed_during_execution(self):
        for relative, field in (("native", "binary_sha256"), ("fixture.nnrp", "replay_sha256")):
            with self.subTest(field=field), tempfile.TemporaryDirectory() as temporary:
                directory = Path(temporary)
                binary = directory / "native"
                fixture = directory / "fixture.nnrp"
                binary.write_bytes(b"original executable")
                fixture.write_bytes(self.fixture)

                def change_input(*args, **kwargs):
                    (directory / relative).write_bytes(b"changed input")
                    return subprocess.CompletedProcess(args[0], 0, stdout="{}")

                with patch("compare_runs.subprocess.run", side_effect=change_input) as runner:
                    with self.assertRaises(Rejected) as rejection:
                        record_pair(self.spec, fixture, digest(self.fixture), binary, directory)
                self.assertEqual(rejection.exception.field, field)
                self.assertEqual(runner.call_count, 1)
                self.assertFalse((directory / "baseline.json").exists())

    def test_record_rejects_fixture_changed_before_launch(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            binary = directory / "native"
            fixture = directory / "fixture.nnrp"
            binary.write_bytes(b"original executable")
            fixture.write_bytes(b"changed fixture")
            with patch("compare_runs.subprocess.run") as runner:
                with self.assertRaises(Rejected) as rejection:
                    record_pair(self.spec, fixture, digest(self.fixture), binary, directory)
            self.assertEqual(rejection.exception.field, "replay_sha256")
            runner.assert_not_called()

    def test_budgets_are_optional(self):
        del self.spec["budget_fps"]
        result = compare(self.spec, self.baseline, self.candidate, self.baseline_capture,
                         self.candidate_capture, digest(self.fixture))
        self.assertEqual(result["baseline"]["frame_budgets"], {})

    def test_swapped_actions(self):
        self.candidate["action_ids"] = [3, 7, 12]
        self.reject("action_ids[0]")

    def test_same_swapped_actions_in_both_records(self):
        self.baseline["action_ids"] = self.candidate["action_ids"] = [3, 7, 12]
        self.reject("action_ids[0]")

    def test_different_build_identity(self):
        for field, value in (("revision", "other-revision"), ("target", "other-target"),
                             ("build", "debug"), ("binary_sha256", "b" * 64)):
            with self.subTest(field=field), patch.dict(self.candidate, {field: value}):
                self.reject(field)

    def test_changed_asset_other_than_scene(self):
        self.candidate["assets"]["other.scene"] = "2222222222222222"
        self.reject("assets.other.scene")

    def test_staged_asset_added_or_removed(self):
        path = "assets/nested/extra.bin"
        for run in ("baseline", "candidate"):
            with self.subTest(run=run):
                assets = getattr(self, run)["assets"]
                assets[path] = "3333333333333333"
                self.reject(f"assets.{path}")
                del assets[path]

    def test_same_wrong_fixture_in_both_records(self):
        self.baseline["replay_sha256"] = self.candidate["replay_sha256"] = "c" * 64
        self.reject("replay_sha256")

    def test_spec_declares_unchanged_variable(self):
        self.spec["variable"]["candidate"] = self.candidate["settings"]["filter"] = "warm"
        self.reject("settings.filter")

    def test_different_resolutions_with_valid_captures(self):
        self.candidate["resolution_px"] = [1, 2]
        self.candidate_capture = self.candidate_capture.replace(b"2 1", b"1 2")
        self.candidate["capture_sha256"] = digest(self.candidate_capture)
        self.reject("resolution_px[0]")

    def test_different_scene(self):
        self.candidate["scene"] = "other.scene"
        self.reject("scene")

    def test_different_initial_state(self):
        self.candidate["initial_scene_hash"] = "0000000000000000"
        self.reject("initial_scene_hash")

    def test_second_changed_setting(self):
        self.candidate["settings"]["speed"] = 5
        self.reject("settings.speed")

    def test_same_hidden_setting_in_both_records(self):
        self.baseline["settings"]["speed"] = self.candidate["settings"]["speed"] = 5
        self.reject("settings.speed")

    def test_second_undeclared_setting(self):
        self.candidate["settings"]["fog"] = True
        self.reject("settings.fog")

    def test_reversed_variable(self):
        self.baseline["settings"]["filter"] = "cool"
        self.candidate["settings"]["filter"] = "warm"
        self.reject("settings.filter")

    def test_unchanged_variable(self):
        self.candidate["settings"]["filter"] = "warm"
        self.reject("settings.filter")

    def test_empty_gameplay_hashes_in_both_records(self):
        self.baseline["gameplay_hashes"] = self.candidate["gameplay_hashes"] = []
        self.reject("gameplay_hashes")

    def test_mismatched_gameplay_hashes(self):
        self.candidate["gameplay_hashes"][1] = "3333333333333333"
        self.reject("gameplay_hashes[1]")

    def test_identical_captures(self):
        self.candidate_capture = self.baseline_capture
        self.candidate["capture_sha256"] = self.baseline["capture_sha256"]
        self.reject("changed_pixels")

    def test_spec_selected_match_field(self):
        self.candidate["device"] = "different device"
        self.reject("device")

    def test_unsupported_versions(self):
        with patch.dict(self.spec, version=2):
            self.reject_in_memory("spec.version")
        self.candidate["version"] = 2
        self.reject_in_memory("version")

    def test_action_list_length(self):
        self.candidate["action_ids"].pop()
        self.reject_in_memory("action_ids")

    def test_same_duplicate_ids_in_spec_and_runs(self):
        for data in (self.spec, self.baseline, self.candidate):
            data["action_ids"] = [7, 3, 7]
        self.reject_in_memory("spec.action_ids")

    def test_variable_also_fixed_in_spec(self):
        self.spec["settings"]["filter"] = "warm"
        self.reject_in_memory("spec.variable.name")

    def test_empty_identity_in_both_runs(self):
        for field in ("revision", "target", "build"):
            with self.subTest(field=field), patch.dict(self.baseline, {field: ""}), \
                    patch.dict(self.candidate, {field: ""}):
                self.reject_in_memory(field)

    def test_scene_not_in_assets(self):
        self.baseline["scene"] = self.candidate["scene"] = "missing.scene"
        self.reject_in_memory("scene")

    def test_malformed_matching_hashes(self):
        for field, value, expected in (
            ("assets", {"example.scene": "g" * 16}, "assets.example.scene"),
            ("initial_scene_hash", "a" * 15, "initial_scene_hash"),
            ("gameplay_hashes", ["a" * 16, "A" * 16, "b" * 16], "gameplay_hashes[1]"),
        ):
            with self.subTest(field=field), patch.dict(self.baseline, {field: value}), \
                    patch.dict(self.candidate, {field: value}):
                self.reject_in_memory(expected)

    def test_invalid_samples(self):
        for values in ([1, 2], [1, True, 3], [1, -1, 3]):
            with self.subTest(values=values):
                self.candidate["frame_times_ns"] = values
                self.reject_in_memory("frame_times_ns")

    def test_capture_digest_mismatch(self):
        self.candidate["capture_sha256"] = "b" * 64
        self.reject_in_memory("capture_sha256")

    def test_capture_header_and_size(self):
        capture = self.candidate_capture
        for data in (capture.replace(b"P6", b"P3"), capture[:-1]):
            with self.subTest(data=data):
                self.candidate_capture = data
                self.candidate["capture_sha256"] = digest(data)
                self.reject_in_memory("capture")


if __name__ == "__main__":
    unittest.main()
