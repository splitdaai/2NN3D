"""Flight scoring and fidelity guard tests. Browser runs are exercised separately."""
import unittest

from PIL import Image

from flight import SIZE, compare_images, summarize


def samples():
    rows = []
    for r, order in enumerate((("reference", "candidate"), ("candidate", "reference"))):
        for i, label in enumerate(order):
            # A few slow frames must remain visible even if the median improves.
            normal = 1 if label == "candidate" else 2
            rows.append({"label": label, "round": r, "order": i,
                         "callback_ms": [normal]*160 + [9, 10],
                         "gap_ms": [16]*158 + [24, 25, 41],
                         "titles": ["2NN3D Spaceship  0 m/s  Gates 0/6"]*161 +
                                   ["2NN3D Spaceship  42 m/s  Gates 1/6"]})
    return rows


class FlightTests(unittest.TestCase):
    def test_tails_and_refresh_thresholds(self):
        result = summarize(samples(), 2, 60, 16)
        self.assertEqual(result["candidate"]["callback_ms"]["p99"], 9)
        self.assertEqual(result["candidate"]["hitches"]["count"], 4)
        self.assertEqual(result["candidate"]["long_hitches"]["count"], 2)
        self.assertEqual(result["paired"]["median_ratio"], .5)
        self.assertEqual(result["paired"]["candidate_faster_rounds"], 2)

    def test_malformed_pairs_never_score(self):
        incomplete = samples()
        incomplete[1]["gap_ms"].pop()
        changed = samples()
        changed[2]["titles"][0] = "different"
        invalid = samples()
        invalid[3]["callback_ms"][2] = float("nan")
        for trial in (samples()[:-1], samples()[::-1], incomplete, changed, invalid):
            with self.assertRaises(ValueError):
                summarize(trial, 2, 60, 16)

    def test_visual_guard(self):
        a = Image.new("RGB", SIZE, "black")
        with self.assertRaisesRegex(ValueError, "Blank"):
            compare_images(a, a.copy())
        a.putpixel((0, 0), (255, 255, 255))
        b = a.copy()
        self.assertEqual(len(compare_images(a, b)), 64)
        b.putpixel((2, 1), (0, 1, 0))
        with self.assertRaisesRegex(ValueError, "delta 1"):
            compare_images(a, b)
