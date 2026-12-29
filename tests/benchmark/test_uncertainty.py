"""Check paired GPU resampling against explicit frame replication and exact fixtures."""
import json
from pathlib import Path
import tempfile
import unittest

from protocol import receipt
from strict import percentile
from test_strict import orbit_run
from uncertainty import diagnose, pooled


def save(path, factor):
    data = orbit_run()
    for row in data["trials"]:
        block = row["repeat"] // 4
        base = factor * (1 + block)
        row["wall"][0] = base
        row["frameGpu"] = [base * {"nn3d": 1, "babylon": 1, "three": 2, "stream": 3}[row["engine"]]] * 60
    raw = json.dumps(data).encode()
    path.write_bytes(raw)
    path.with_suffix(".replay.json").write_text(json.dumps(receipt(raw, data)))
    return data


class UncertaintyTests(unittest.TestCase):
    def test_weighted_p95_matches_explicit_pool_with_ties_and_gaps(self):
        blocks = [[.1] * 17 + [.7], [.3] * 18 + [.5, .8], [.2] * 20]
        weights = [(1, 1, 1), (0, 3, 0), (2, 1, 0), (0, 1, 2)]
        expected = [percentile([x for n, b in zip(w, blocks) for x in b * n], 95) for w in weights]
        self.assertEqual(pooled(blocks, weights), expected)

    def test_paired_resampling_preserves_scale_and_excludes_ties(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = [Path(tmp) / name for name in ("a.json", "b.json")]
            save(a, 1)
            save(b, 50)
            report = diagnose([a, b])
            self.assertEqual(report["blocks"], 4)
            fast, tied = report["estimates"]
            self.assertEqual(fast["middle_95"], [.5, .5])
            self.assertEqual(fast["block_wins"], 4)
            self.assertEqual(tied["middle_95"], [1, 1])
            self.assertEqual(tied["block_wins"], 0)
            with self.assertRaisesRegex(ValueError, "Duplicate"):
                diagnose([a, a])
            b.write_bytes(b.read_bytes() + b" ")
            with self.assertRaisesRegex(ValueError, "replay"):
                diagnose([a, b])

    def test_leave_out_and_local_gpu_coverage(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = [Path(tmp) / name for name in ("a.json", "b.json")]
            save(a, 1)
            data = save(b, 2)
            rows = [t for t in data["trials"] if t["engine"] == "nn3d"]
            for row in rows:
                row["frameGpu"] = [8] * 60

            def update():
                raw = json.dumps(data).encode()
                b.write_bytes(raw)
                b.with_suffix(".replay.json").write_text(json.dumps(receipt(raw, data)))

            update()
            estimate = diagnose([a, b])["estimates"][0]
            self.assertEqual(estimate["ratio"], 1)
            self.assertEqual(estimate["omit_campaign"], [1, .5])
            self.assertEqual(estimate["middle_95"], [.5, 2])
            self.assertEqual(estimate["block_wins"], 2)
            # 455/480 samples survive globally, but only 215/240 in one block.
            rows[0]["frameGpu"][:25] = [None] * 25
            update()
            with self.assertRaisesRegex(ValueError, "GPU coverage"):
                diagnose([a, b])
