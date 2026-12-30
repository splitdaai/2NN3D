"""Reject misleading wins even when pooled medians and all five captures look good."""
import json
import tempfile
import unittest
from itertools import pairwise, permutations
from pathlib import Path

from consistency import comparisons, evaluate as throughput, validate
from protocol import order, receipt
from report import paired
from strict import RENDERERS, assess, evaluate, lead
from test_consistency import fixture


def run_data():
    data = fixture()
    data["config"].update(groups=40, repeats=8, pacing=60)
    data["manifest"]["shader"] = "shared-white"
    base = {(t["name"], t["engine"]): t for t in data["trials"]}
    data["trials"] = []
    for r in range(8):
        for idx, name in enumerate(data["config"]["scenes"]):
            for engine in order(RENDERERS, r, idx):
                cost = .9 if engine == "nn3d" else 1
                data["trials"].append(dict(base[name, engine], repeat=r, wall=[cost]*40,
                    frameCpu=[.1]*60, frameGpu=[cost]*60, frameGaps=[16.67]*60,
                    raf=[16.67]*60, timer=True))
    return data


def orbit_run():
    data = run_data()
    data["config"].update(groups=80, scenes=["orbit"])
    data["manifest"]["bundles"]["orbit"] = [{"file": "build/orbit.bin", "sha256": "d"*64}]
    data["trials"] = [t for t in data["trials"] if t["name"] == "forest"]
    for t in data["trials"]:
        audits = t["audit"] + [dict(frame=480, sha256="e"*64, uploads=0, triangles=4)]
        draws = 49 if t["engine"] == "stream" else 2
        t.update(name="orbit", wall=t["wall"] * 2, audit=[dict(a, draws=draws) for a in audits])
    data["parity"] = [dict(name="orbit", engine=e, frame=f, mae=0, worst=0)
                      for e in ("nn3d", "three", "babylon") for f in (0, 1, 61, 137, 240, 480)]
    return data


def our_forest(data):
    return [t for t in data["trials"] if t["engine"] == "nn3d" and t["name"] == "forest"]


class ProtocolTests(unittest.TestCase):
    def test_drive_only(self):
        data = orbit_run()
        summary = assess(data)
        self.assertTrue(summary["passed"])
        self.assertEqual(set(summary["frames"]), {"orbit"})
        self.assertEqual([c["rival"] for c in summary["checks"]], ["three", "babylon"])
        samples, _ = validate(data)
        self.assertEqual(len(list(comparisons([samples]))), 2)
        self.assertIn("Orbit Rush · Copper Wash", paired(data))
        self.assertNotIn("Geometric mean", paired(data))
        self.assertEqual(receipt(b"", data)["frames"], {"orbit": 700})

    def test_full_scene_counts_both_views_and_one_present(self):
        data = orbit_run()
        data["manifest"].update(pipeline="full-scene-v1", rigid="grouped")
        for row in data["trials"]:
            row["expected"] = 9
            for sample in row["audit"]:
                sample.update(draws=sample["draws"]*2 + 1, triangles=9,
                              shadowPixels=123 if sample["frame"] == 0 else 0,
                              passes=dict(shadow=4, lit=4, display=1))
        self.assertTrue(assess(data)["passed"])
        data["trials"][1]["audit"][0]["draws"] -= 1
        with self.assertRaisesRegex(ValueError, "display draw"):
            assess(data)

    def test_textured_drive_needs_matching_gpu_checks_for_every_adapter(self):
        data = orbit_run()
        data["manifest"]["shader"] = "shared-grit"
        with self.assertRaisesRegex(ValueError, "textured drive layout"):
            assess(data)
        data["manifest"]["rigid"] = "grouped"
        with self.assertRaisesRegex(ValueError, "terrain texture identity"):
            assess(data)
        tile = dict(file="build/grit.rgba", raw=512 * 512 * 4, sha256="f"*64)
        data["manifest"]["bundles"]["grit"] = [tile]
        for t in data["trials"]:
            t["audit"] = [dict(a, grit=True) if a["frame"] == 0 else a for a in t["audit"]]
        self.assertTrue(assess(data)["passed"])
        audit = next(a for a in data["trials"][-1]["audit"] if a["frame"] == 0)
        del audit["grit"]
        with self.assertRaisesRegex(ValueError, "texture audit mismatch"):
            assess(data)
        tile["raw"] -= 4
        with self.assertRaisesRegex(ValueError, "terrain texture identity"):
            assess(data)
        data["manifest"]["shader"] = "shared-white"
        with self.assertRaisesRegex(ValueError, "unexpected terrain texture"):
            assess(data)

    def test_textured_build_cannot_score_the_untextured_controls(self):
        data = run_data()
        data["manifest"]["shader"] = "shared-grit"
        with self.assertRaisesRegex(ValueError, "standalone drive"):
            assess(data)

    def test_only_grouped_reference_can_have_separate_draws(self):
        data = orbit_run()
        data["manifest"]["rigid"] = "grouped"
        self.assertTrue(assess(data)["passed"])
        data["manifest"]["rigid"] = "separate"
        with self.assertRaisesRegex(ValueError, "rigid draw counts"):
            assess(data)
        data["manifest"]["rigid"] = "grouped"
        row = next(t for t in data["trials"] if t["engine"] == "babylon")
        row["audit"] = [dict(a, draws=49) for a in row["audit"]]
        with self.assertRaisesRegex(ValueError, "rigid draw counts"):
            assess(data)

    def test_grouped_layout_requires_two_draws_and_a_stable_control(self):
        for draws in (1, 49):
            data = orbit_run()
            data["manifest"]["rigid"] = "grouped"
            for trial in data["trials"]:
                if trial["engine"] != "stream":
                    for a in trial["audit"]:
                        a["draws"] = draws
            with self.assertRaisesRegex(ValueError, "rigid draw counts"):
                validate(data)
            if draws == 49:
                data["manifest"]["rigid"] = "separate"
                validate(data)
        data = orbit_run()
        data["manifest"]["rigid"] = "grouped"
        trial = next(t for t in data["trials"] if t["engine"] == "stream")
        trial["audit"][0]["draws"] = 56
        with self.assertRaisesRegex(ValueError, "rigid draw counts"):
            validate(data)

    def test_unmatched_shaders_never_get_a_throughput_verdict(self):
        data = run_data()
        self.assertIn("Throughput target met", paired(data))
        data["manifest"]["shader"] = "white-vs-solid"
        self.assertNotIn("Throughput target", paired(data))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "results.json"
            path.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, "matched shader"):
                throughput([path])

    def test_incomplete_or_mixed_drive(self):
        for change in (
            lambda d: d["config"]["scenes"].append("forest"),
            lambda d: d["config"]["scenes"].append("orbit"),
            lambda d: d["config"].update(batch=7),
            lambda d: d["manifest"]["bundles"].pop("orbit"),
            lambda d: d["manifest"]["bundles"]["orbit"][0].update(file="build/other.bin"),
            lambda d: d["manifest"]["bundles"]["orbit"][0].update(sha256=""),
            lambda d: d["trials"].pop(),
            lambda d: d["trials"][-1].update(name="arena"),
            lambda d: d["parity"].pop(),
        ):
            with self.subTest(change=change):
                data = orbit_run()
                change(data)
                with self.assertRaises(ValueError):
                    assess(data)
        # A whole missing checkpoint must fail even if every trial and RGB comparison agrees.
        data = orbit_run()
        for row in data["trials"]:
            row["audit"].pop()
        data["parity"] = [item for item in data["parity"] if item["frame"] != 480]
        with self.assertRaisesRegex(ValueError, "audit frames"):
            assess(data)

    def test_balance(self):
        rounds = [order(RENDERERS, i, 3) for i in range(4)]
        self.assertCountEqual([pair for row in rounds for pair in pairwise(row)],
                              permutations(RENDERERS, 2))
        for position in zip(*rounds):
            self.assertCountEqual(position, RENDERERS)
        data = run_data()
        data["trials"][:2] = reversed(data["trials"][:2])
        with self.assertRaisesRegex(ValueError, "order"):
            assess(data)

    def test_receipt_is_invalid_after_any_timing_or_build_change(self):
        with tempfile.TemporaryDirectory() as folder:
            data = run_data()
            path = Path(folder) / "results.json"
            raw = json.dumps(data).encode()
            path.write_bytes(raw)
            with self.assertRaises(FileNotFoundError):
                evaluate(path)
            proof = path.with_suffix(".replay.json")
            proof.write_text(json.dumps(receipt(raw, data)))
            self.assertTrue(evaluate(path)["passed"])
            data["manifest"]["bundles"]["nn3d"][0]["sha256"] = "c"*64
            path.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, "replay"):
                evaluate(path)
            path.write_bytes(raw)
            partial = receipt(raw, data)
            partial["frames"]["flight"] -= 1
            proof.write_text(json.dumps(partial))
            with self.assertRaisesRegex(ValueError, "replay"):
                evaluate(path)

    def test_repeated_lead(self):
        def save(data, path):
            raw = json.dumps(data).encode()
            path.write_bytes(raw)
            path.with_suffix(".replay.json").write_text(json.dumps(receipt(raw, data)))

        with tempfile.TemporaryDirectory() as folder:
            a, b = (Path(folder) / name for name in ("a.json", "b.json"))
            data = orbit_run()
            save(data, a)
            with self.assertRaisesRegex(ValueError, "at least two"):
                lead([a])
            ours = [t for t in data["trials"] if t["engine"] == "nn3d"]
            ours[0]["wall"][0] = .87
            save(data, b)
            with self.assertRaisesRegex(ValueError, "Duplicate"):
                lead([a, b])
            ours[0]["frameGpu"][0] = .88
            save(data, b)
            self.assertTrue(all(r["passed"] for r in lead([a, b])))
            # A tie or a small regression passes the old guard. Neither is a lead.
            for cost in (1, 1.03):
                for row in ours:
                    row["frameGpu"] = [cost] * 60
                save(data, b)
                self.assertTrue(evaluate(b)["passed"])
                first, last = lead([a, b])
                self.assertTrue(first["passed"])
                self.assertFalse(last["passed"])
                self.assertEqual(last["checks"][0]["reasons"], ["no GPU p95 lead"])
            for row in data["trials"]:
                row["raf"] = [8.33] * 60
            save(data, b)
            with self.assertRaisesRegex(ValueError, "cadence"):
                lead([a, b])
            data["manifest"]["bundles"]["orbit"][0]["sha256"] = "c"*64
            save(data, b)
            with self.assertRaisesRegex(ValueError, "differ"):
                lead([a, b])

    def test_marginal_wins_and_tails(self):
        data = run_data()
        forest = our_forest(data)
        for row in forest[:2]:
            row["wall"] = [.98]*40
        self.assertEqual(assess(data)["checks"][0]["reasons"], ["paired margin"])
        for row in forest:
            row["wall"] = [.9]*37 + [1.1]*3
            row["frameGpu"][-4:] = [1.2]*4
        result = assess(data)
        self.assertFalse(result["passed"])
        self.assertEqual(result["checks"][0]["reasons"], ["batch p95", "GPU p95"])
        self.assertAlmostEqual(result["checks"][0]["gpu_p95_ratio"], 1.2)

    def test_hitches_do_not_cross_round_boundaries(self):
        data = run_data()
        forest = our_forest(data)
        forest[0]["frameGaps"][-3:] = [30, 90, 80]
        forest[1]["frameGaps"][:2] = [42, 99]
        result = assess(data)
        stats = result["frames"]["forest"]["nn3d"]
        self.assertEqual((stats["worst"], stats["hitches"], stats["longest"]), (99, 5, 3))
        self.assertEqual(result["checks"][0]["reasons"], ["callback gaps"])

    def test_disjoint_queries_do_not_become_fast_frames(self):
        data = run_data()
        row = our_forest(data)[0]
        row["frameGpu"] = [None] * 60
        result = assess(data)
        self.assertEqual(result["checks"][0]["reasons"], ["insufficient GPU timing"])
        self.assertEqual(result["frames"]["forest"]["nn3d"]["gpu_samples"], 420)
        self.assertIsNone(result["checks"][0]["gpu_p95_ratio"])

    def test_pooled_samples_cannot_hide_a_bad_order_position(self):
        data = run_data()
        row = our_forest(data)[0]
        row["frameGpu"][:6] = [None] * 6
        self.assertTrue(assess(data)["passed"])
        row["frameGpu"][6] = None
        result = assess(data)
        self.assertEqual(result["checks"][0]["reasons"], ["insufficient GPU timing"])
        self.assertEqual(result["frames"]["forest"]["nn3d"]["gpu_samples"], 473)

    def test_invalid_evidence(self):
        for mutate in (
            lambda d: d["manifest"].update(shader="white-vs-solid"),
            lambda d: d["trials"][0]["frameCpu"].pop(),
            lambda d: d["trials"][0].update(frameGpu=[float("inf")]*60),
            lambda d: d["trials"][0].update(raf=[8.33]*60),
            lambda d: d["trials"][0].update(frameGaps=[0]*60),
        ):
            data = run_data()
            mutate(data)
            with self.assertRaises(ValueError):
                assess(data)


if __name__ == "__main__":
    unittest.main()
