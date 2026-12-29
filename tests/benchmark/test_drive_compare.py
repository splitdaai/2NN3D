"""Synthetic drive fixtures exercise comparison and evidence rejection without a GPU."""
from contextlib import redirect_stdout
from io import StringIO
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import drive_compare as drive


class DriveTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.base = self.root / "before"
        self.variant = self.root / "after"
        self.out = self.root / "report.json"
        screen = patch.object(drive, "SIZE", (2, 1))
        screen.start()
        self.addCleanup(screen.stop)
        self.rows = ["frame,ms,cpu_ms,draws,triangles"]
        self.rows += [f"{i},{i+1},0.25,{10+i%2},100" for i in range(640)]
        for directory in (self.base, self.variant):
            directory.mkdir()
            (directory / "timings.csv").write_text("\n".join(self.rows))
            for i, frame in enumerate((0, 61, 137, 240, 480)):
                (directory / f"frame-{frame}.ppm").write_bytes(
                    b"P6\n2 1\n255\n" + bytes([1, 2, 3, i, 9, 10]))

    def compare(self):
        with redirect_stdout(StringIO()):
            return drive.main(["--reference", str(self.base), "--out", str(self.out),
                               f"new={self.variant}"])

    def test_paired_summary(self):
        self.assertEqual(self.compare(), 0)
        data = json.loads(self.out.read_text())
        self.assertTrue(data["passed"])
        variant = data["variants"]["new"]
        self.assertEqual(variant["ms"], {"median": 320.5, "p95": 608, "p99": 634, "max": 640})
        self.assertEqual(variant["cpu_ms"]["max"], .25)
        self.assertEqual(variant["draws"], {"min": 10, "max": 11})
        self.assertEqual(variant["triangles"], {"min": 100, "max": 100})

    def test_mismatch_preserves_per_frame_evidence(self):
        target = self.variant / "frame-137.ppm"
        target.write_bytes(target.read_bytes()[:-3] + bytes([1, 6, 5]))
        self.assertEqual(self.compare(), 1)
        variant = json.loads(self.out.read_text())["variants"]["new"]
        self.assertEqual(variant["mismatch_pixels"], 1)
        self.assertEqual(variant["images"]["137"]["max_delta"], 5)
        self.assertEqual(variant["images"]["480"]["mismatch_pixels"], 0)

    def test_matching_blank_and_frozen_frames_still_fail(self):
        for directory in (self.base, self.variant):
            (directory / "frame-61.ppm").write_bytes((directory / "frame-0.ppm").read_bytes())
            (directory / "frame-480.ppm").write_bytes(b"P6\n2 1\n255\n" + bytes(6))
        self.assertEqual(self.compare(), 1)
        ref = json.loads(self.out.read_text())["reference"]
        self.assertEqual(ref["mismatch_pixels"], 0)
        self.assertEqual(len(ref["errors"]), 2)

    def test_batching_checks_each_frame_and_rejects_unchanged_draws(self):
        def check():
            with redirect_stdout(StringIO()):
                code = drive.main(["--reference", str(self.base), "--out", str(self.out),
                                   "--check-batching", f"joined={self.variant}"])
            return code, json.loads(self.out.read_text())["variants"]["joined"]

        self.assertEqual(check()[0], 1)  # Both binaries used the reference path.
        before = self.rows[:1] + [f"{i},1,.25,{10+i%2},{100+i%2}" for i in range(640)]
        after = self.rows[:1] + [f"{i},1,.25,{9+i%2},{100+i%2}" for i in range(640)]
        (self.base / "timings.csv").write_text("\n".join(before))
        csv = self.variant / "timings.csv"
        csv.write_text("\n".join(after))
        self.assertEqual(check()[0], 0)
        # Swapping work between two positions preserves both min/max and the full distribution.
        after[44] = "43,1,.25,9,100"
        after[45] = "44,1,.25,10,101"
        csv.write_text("\n".join(after))
        code, result = check()
        self.assertEqual(code, 1)
        self.assertIn("first at 43", result["errors"][0])
        self.assertIn("first at 44", result["errors"][1])

    def test_invalid_timings(self):
        file = self.variant / "timings.csv"
        for rows in (self.rows[:-1], self.rows + [self.rows[-1]],
                     self.rows[:5] + self.rows[4:5] + self.rows[6:],
                     self.rows[:-1] + ["639,nan,1,2,3"], self.rows[:-1] + ["639,1,inf,2,3"],
                     self.rows[:-1] + ["639,1,2,3,4"], self.rows[:-1] + ["639,1,1,0,4"]):
            file.write_text("\n".join(rows))
            with self.assertRaises(ValueError):
                drive.timings(file)

    def test_bad_inputs(self):
        variant = f"new={self.variant}"
        for specs in ([variant, variant], [f"copy={self.base}"], ["unnamed"]):
            with self.assertRaises(ValueError):
                drive.compare(self.base, specs)
        target = self.variant / "frame-480.ppm"
        target.write_bytes(target.read_bytes()[:-1])
        with self.assertRaises(ValueError):
            drive.compare(self.base, [variant])
        target.unlink()
        with self.assertRaises(ValueError):
            drive.compare(self.base, [variant])
