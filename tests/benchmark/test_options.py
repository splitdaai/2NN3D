"""Check that selecting benchmarks cannot change the workload silently."""
from contextlib import redirect_stderr
from io import StringIO
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import run


class BenchmarkOptionsTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        build = Path(temp.name)
        override = patch.object(run, "BUILD", build)
        override.start()
        self.addCleanup(override.stop)
        (build / "manifest.json").write_text("{}")
        self.args = ["--out", str(build / "out")]

    def test_missing_game_input_keeps_controls_explicit(self):
        with redirect_stderr(StringIO()) as log, self.assertRaises(SystemExit):
            run.options(self.args)
        self.assertIn("ORBIT.md", log.getvalue())
        controls = run.options(self.args + ["--controls"])
        self.assertEqual(tuple(controls.scenes), tuple(run.SCENES))

    def test_default_covers_drive_and_strict_schedule(self):
        (run.BUILD / "orbit.bin").touch()
        options = run.options(self.args)
        self.assertEqual(list(options.scenes), ["orbit"])
        self.assertEqual(options.batch * options.groups, run.ORBIT_LENGTH)
        self.assertGreaterEqual(options.repeats, 8)
        self.assertEqual(options.repeats % 4, 0)
        self.assertGreaterEqual(options.pacing, 60)
        for args in (["--groups", "79"], ["--batch", "7"], ["--scenes", "orbit", "forest"],
                     ["--scenes", "orbit", "--controls"]):
            with self.subTest(args=args), redirect_stderr(StringIO()), self.assertRaises(SystemExit):
                run.options(self.args + args)
