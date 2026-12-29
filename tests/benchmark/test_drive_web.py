"""Adversarial checks for the full-browser comparison without a GPU or game data."""
from copy import deepcopy
import unittest

from drive_web import FRAMES, SIDES, compare


class BrowserDriveTests(unittest.TestCase):
    def setUp(self):
        device = {"gpu": "fixture", "samples": 4, "floating": True}
        self.rows = [dict(side=side, pair=i, timer=True, device=device,
                          frameCpu=[.2]*FRAMES, frameGpu=[.8]*FRAMES,
                          frameGaps=[16.67]*FRAMES, raf=[16.67]*FRAMES)
                     for i, order in enumerate((SIDES, SIDES[::-1])) for side in order]
        self.replay = {s: dict(device=device, hashes=[f"{i:064x}" for i in range(FRAMES)],
                               draws=[150]*FRAMES, triangles=[552072]*FRAMES) for s in SIDES}

    def test_changes_between_captures_fail_even_when_submission_work_falls(self):
        self.replay["after"]["draws"] = [80]*FRAMES
        result = compare(self.rows, self.replay)
        self.assertTrue(result["passed"])
        self.assertEqual(result["summary"]["after"]["gpu_samples"], FRAMES*2)
        self.replay["after"]["hashes"][273] = "f"*64
        result = compare(self.rows, self.replay)
        self.assertFalse(result["passed"])
        self.assertEqual(result["differing_frames"], [273])

    def test_missing_measurements_in_one_run_cannot_be_pooled_away(self):
        self.rows[0]["frameGpu"][-65:] = [None]*65
        with self.assertRaisesRegex(ValueError, "coverage"):
            compare(self.rows, self.replay)

    def test_rejects_format_switch_or_frozen_replay(self):
        wrong = deepcopy(self.replay)
        wrong["after"]["device"] = {"gpu": "fixture", "samples": 4, "floating": False}
        with self.assertRaisesRegex(ValueError, "scene format"):
            compare(self.rows, wrong)
        for run in self.replay.values():
            run["hashes"][-1] = run["hashes"][-2]
        with self.assertRaisesRegex(ValueError, "repeated"):
            compare(self.rows, self.replay)


if __name__ == "__main__":
    unittest.main()
