"""Exercise the winner gate independently of Chrome and the C build."""
import io
import json
import tempfile
import unittest
from contextlib import redirect_stdout
from itertools import product
from pathlib import Path

from consistency import ENGINES, FRAMES, RIVALS, SCENES, compare, evaluate, scores, validate


def fixture():
    cfg = dict(groups=3, repeats=4, batch=8, width=1280, height=720, warmup=144,
               scenes=list(SCENES))
    manifest = {"bundles": {name: [{"sha256": "a"*64}] for name in (*ENGINES, "runner")}}
    trials = []
    for s, e, i in product(SCENES, ENGINES, range(4)):
        audit = [dict(frame=f, sha256=f"{f:064x}", draws=1, uploads=0, triangles=4)
                 for f in sorted(FRAMES)]
        wall = [90, 91, 92] if e == "nn3d" else [99, 100, 101]
        trials.append(dict(name=s, engine=e, repeat=i, wall=wall, audit=audit,
                           isolated=True, gpu="test", expected=4))
    parity = [dict(name=s, engine=e, frame=f, mae=0, worst=0)
              for s, e, f in product(SCENES, ("nn3d", *RIVALS), FRAMES)]
    return dict(browser="test", config=cfg, trials=trials, manifest=manifest, parity=parity)


class ConsistencyTests(unittest.TestCase):
    def verdict(self, samples):
        with redirect_stdout(io.StringIO()):
            return compare([samples], "fixture")

    def test_threshold_and_outlier_round(self):
        samples, _ = validate(fixture())
        for i in range(4):
            samples["forest", "nn3d", i] = [95, 95, 95] if i < 3 else [100, 100, 130]
        self.assertTrue(self.verdict(samples))
        self.assertEqual(scores([samples])["forest", "nn3d"][:2], (95, 130))
        # Losing one scene to just one rival must veto a good overall average.
        samples["forest", "three", 0] = [95]*3
        self.assertFalse(self.verdict(samples))

    def test_order_pairing_counts_ties_as_nonwins_despite_good_pooled_median(self):
        data = fixture()
        data["trials"].reverse()
        samples, _ = validate(data)
        for i in range(2):
            samples["arena", "nn3d", i] = [80, 80, 100]
            samples["arena", "babylon", i] = [80, 80, 100]
        ours, other = (scores([samples])["arena", e][0] for e in ("nn3d", "babylon"))
        self.assertLess(ours / other, .95)
        self.assertFalse(self.verdict(samples))

    def test_floating_point_residue_cannot_win_a_round(self):
        samples, _ = validate(fixture())
        for i in range(2):
            samples["physics", "nn3d", i] = [0.23593749944120646]*3
            samples["physics", "three", i] = [0.23593750037252903]*3
        self.assertFalse(self.verdict(samples))

    def test_require_actual_geometry_on_both_views(self):
        data = fixture()
        data["manifest"]["pipeline"] = "full-scene-v1"
        for row in data["trials"]:
            row["expected"] = 9
            for a in row["audit"]:
                a.update(triangles=9, draws=3, passes=dict(shadow=4, lit=4, display=1),
                         shadowPixels=200 if a["frame"] == 0 else 0)
        validate(data)
        first = data["trials"][0]["audit"][0]
        first["shadowPixels"] = 0
        with self.assertRaisesRegex(ValueError, "shadow coverage"):
            validate(data)
        first["shadowPixels"] = 200
        first["passes"].update(shadow=0, lit=8)
        with self.assertRaisesRegex(ValueError, "scene passes"):
            validate(data)
        del data["manifest"]["pipeline"]
        with self.assertRaisesRegex(ValueError, "opaque pipeline"):
            validate(data)

    def test_invalid_evidence(self):
        for change in (
            lambda d: d["config"].update(repeats=3),
            lambda d: d["trials"].pop(),
            lambda d: d["trials"].append(d["trials"][0]),
            lambda d: d["trials"][-1].update(gpu="other"),
            lambda d: d["trials"][0].update(wall=[1, float("nan"), 1]),
            lambda d: d["parity"].pop(),
            lambda d: d["parity"][0].update(worst=1),
            lambda d: d["trials"][0]["audit"].pop(),
            lambda d: d["trials"][-1]["audit"][0].update(sha256="f"*64),
            lambda d: d["trials"][0]["audit"][0].update(triangles=3),
        ):
            data = fixture()
            change(data)
            with self.assertRaises(ValueError):
                validate(data)

    def test_independent_runs_cannot_pool_away_failures_or_mixed_builds(self):
        with tempfile.TemporaryDirectory() as directory, redirect_stdout(io.StringIO()):
            a, b = [Path(directory)/n for n in ("a.json", "b.json")]
            data = fixture()
            a.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, "duplicate timing"):
                evaluate([a, a])
            for row in data["trials"]:
                if row["engine"] == "nn3d" and row["name"] == "city":
                    row["wall"] = [98]*3
            b.write_text(json.dumps(data))
            self.assertFalse(evaluate([a, b]))
            data["manifest"]["bundles"]["nn3d"][0]["sha256"] = "b"*64
            b.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, "builds"):
                evaluate([a, b])


if __name__ == "__main__":
    unittest.main()
