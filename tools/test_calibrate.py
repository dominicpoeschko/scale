#!/usr/bin/env python3
"""calibrate.py against a simulated scale: noise, a creeping zero, cells of different sensitivity."""
import random
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import calibrate as c  # noqa: E402

TRUTH = [0.0430, 0.0451, 0.0433, 0.0436]
BEFORE = (0.0440, 0.0520, 0.0440, 0.0360)     # two of them far off


class Bench:
    def __init__(self, guide, drift=0.0):
        self.random = random.Random(1)
        self.guide, self.drift, self.n, self.clock = guide, drift, 0, 1000.0
        self.load = [0.0] * 4
        c.time.time = lambda: self.clock

    def rounds(self, count):
        """Feeds rounds one at a time; the readings taken."""
        taken = []
        for _ in range(count):
            self.n += 1
            self.clock += 0.24
            zero = self.drift * self.n
            codes = tuple(round(1000 * (i + 1) + zero + reads(self.load[i]) / TRUTH[i] + self.random.gauss(0, 5))
                          for i in range(4))
            r = self.guide.feed([c.Round(self.n, self.n * 240, codes)])
            if r:
                taken.append(r)
        return taken


def reads(grams):
    """What a cell with the firmware's curve reads under a load."""
    x = grams
    for _ in range(6):
        x += grams - c.straightened(x)
    return x


def corner(i, grams):
    return [grams * (0.7 if j == i else 0.1) for j in range(4)]


class Test(unittest.TestCase):
    def setUp(self):
        self.time = c.time.time

    def tearDown(self):
        c.time.time = self.time

    def run_cells(self, drift):
        guide = c.Guide("cells", c.cells_steps(), BEFORE)
        b = Bench(guide, drift)
        order, foot = [2, 0, 3, 1], -1
        while guide.step:
            step = guide.step
            foot += step.grams == 100
            b.load = [step.grams if i == order[foot]
                      else 0.0 for i in range(4)] if step.grams else [0.0] * 4
            self.assertEqual(
                len(b.rounds(60)[:1]), 1, f"{step} is not taken: {guide.note}")
        return guide

    def test_cells(self):
        guide = self.run_cells(0.0)
        for f, t in zip(c.cell_factors(guide.readings), TRUTH):
            self.assertAlmostEqual(f / t, 1, delta=0.002)
        self.assertTrue(all(abs(e) < 0.35 for _, e in c.errors(
            guide.readings, c.cell_factors(guide.readings))))

    def test_creeping_zero(self):
        guide = self.run_cells(0.05)
        for f, t in zip(c.cell_factors(guide.readings), TRUTH):
            self.assertAlmostEqual(f / t, 1, delta=0.003)

    def test_platform(self):
        guide = c.Guide("platform", c.platform_steps(), tuple(TRUTH[::-1]))
        b = Bench(guide)
        at, position = [2, 0, 3, 1], -1
        while guide.step:
            step = guide.step
            if step.grams == 0:
                b.load = [0.0] * 4
            elif "middle" in step.where:
                b.load = [step.grams / 4] * 4
            else:
                position += step.grams == 500
                b.load = corner(at[position], step.grams)
            self.assertEqual(
                len(b.rounds(60)[:1]), 1, f"{step} is not taken: {guide.note}")
        for f, t in zip(c.platform_factors(guide.readings), TRUTH):
            self.assertAlmostEqual(f / t, 1, delta=0.002)

    def test_a_corner_only_once(self):
        guide = c.Guide("platform", c.platform_steps(), tuple(TRUTH))
        b = Bench(guide)
        for load in ([0] * 4, [50] * 4, [125] * 4, [250] * 4, [0] * 4, corner(1, 500), corner(1, 1000), [0] * 4):
            b.load = load
            self.assertEqual(len(b.rounds(60)[:1]), 1, guide.note)
        b.load = corner(1, 500)
        self.assertEqual(b.rounds(60), [])
        self.assertIn("corner 2 is done", guide.note)
        b.load = [125] * 4
        self.assertEqual(b.rounds(60), [])
        self.assertIn("not over a corner", guide.note)
        b.load = corner(0, 500)
        self.assertEqual(len(b.rounds(60)[:1]), 1, guide.note)
        b.load = corner(2, 1000)
        self.assertEqual(b.rounds(60), [])
        self.assertIn("same corner", guide.note)

    def test_waits_for_the_right_load(self):
        guide = c.Guide("cells", c.cells_steps(), BEFORE)
        b = Bench(guide)
        b.rounds(40)
        self.assertEqual(guide.step.grams, 100)
        b.load = [50.0, 0, 0, 0]
        self.assertEqual(b.rounds(60), [])
        self.assertIn("waiting: 5", guide.note)
        b.load = [50.0, 50.0, 0, 0]
        self.assertEqual(b.rounds(60), [])
        self.assertIn("more than one foot", guide.note)
        b.load = [100.0, 0, 0, 0]
        self.assertEqual(len(b.rounds(40)), 1)
        b.load = [0.0] * 4
        b.rounds(40)
        b.load = [0, 50.0, 0, 0]
        self.assertEqual(b.rounds(60), [])
        self.assertIn("same foot", guide.note)

    def test_moving_is_not_read(self):
        guide = c.Guide("cells", c.cells_steps(), BEFORE)
        b = Bench(guide, drift=20)
        self.assertEqual(b.rounds(100), [])

    def test_runs(self):
        guide = c.Guide("runs", c.runs_steps(), tuple(TRUTH))
        b = Bench(guide)

        def state(mode):
            return c.State(mode, 0, b.n, 0, (0,) * 4, tuple(TRUTH), 0, 0)
        while guide.step:
            if guide.step.grams is None:
                self.assertIsNone(guide.power(
                    state("weighing")), "it was never off")
                self.assertIsNone(guide.power(None))
                self.assertIsNone(guide.power(state("taring")))
                b.n = 0
                self.assertIsNotNone(guide.power(state("weighing")))
            else:
                b.load = [guide.step.grams / 4] * 4
                taken = b.rounds(60)[:1]
                self.assertEqual(len(taken), 1, guide.note)
                taken[0].shown = taken[0].grams + 0.25
        self.assertEqual(len(guide.readings), 30)
        report = c.runs_report(guide.readings)
        self.assertIn("mean 500.25, from 500.25 to 500.25", report[-2])
        self.assertEqual(len(report), 1 + 5 + 2)

    def test_check(self):
        guide = c.Guide("check", c.check_steps(), tuple(TRUTH))
        b = Bench(guide)
        while guide.step:
            step = guide.step
            b.load = corner(1, step.grams) if "corner" in step.where else [
                step.grams / 4] * 4
            taken = b.rounds(60)[:1]
            self.assertEqual(len(taken), 1, f"{step}: {guide.note}")
            taken[0].shown = step.grams - \
                (3.0 if step.grams == 1500 else 1.0 if step.grams else 0.0)
        report = c.check_report(guide.readings)
        self.assertEqual(len(report), 9 + 2)
        self.assertIn("one by one: -1.00 g", report[-1])
        self.assertIn("one by one: -1.00 g", report[-2])

    def test_feet(self):
        cells = self.run_cells(0.0).readings
        zero = [1000, 2000, 3000, 4000]
        carried = c.feet(
            [z + g / t for z, g, t in zip(zero, (508, -33, 443, 32), TRUTH)], cells)
        self.assertAlmostEqual(carried[1], -33, delta=0.5)
        self.assertEqual(c.feet_advice(carried),
                         "foot 2 hangs in the air: make it longer")
        self.assertIn("foot 4 carries too little",
                      c.feet_advice([400, 150, 350, 40]))
        self.assertIn("good", c.feet_advice([300, 150, 280, 210]))

    def test_not_enough(self):
        self.assertIsNone(c.platform_factors([]))
        self.assertEqual(c.cell_factors([]), [None] * 4)
        middle = [c.Reading("platform", "", 0, [0] * 4, [0] * 4, 0)]
        middle += [c.Reading("platform", "in the middle", 500,
                             [2500.0] * 4, [0] * 4, t) for t in range(1, 6)]
        self.assertIsNone(c.platform_factors(middle),
                          "the middle alone does not tell the cells apart")

    def test_block(self):
        words = [c.MAGIC, 0, 0, 0, 0, 0, 7, 0,
                 60000, 1, 20] + [0] * 9 + [0] * 80
        for n in range(4, 20):
            at = 20 + (n % 16) * 5
            words[at:at + 5] = [n * 240, *
                                struct.unpack("<4I", struct.pack("<4i", n, -n, 0, 5))]
        state, rounds = c.decode(struct.pack("<100I", *words))
        self.assertEqual((state.mode, state.hold_left,
                         state.rounds), ("weighing", 60, 20))
        self.assertEqual([r.n for r in rounds], list(range(5, 20)))
        self.assertEqual(rounds[-1].codes, (19, -19, 0, 5))
        with self.assertRaises(OSError):
            c.decode(bytes(400))

    def test_session(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "calibration" / "s.jsonl"
            for g in (0, 100, 50):
                c.append(path, "reading", reading=c.Reading(
                    "cells", "", g, [0] * 4, [0] * 4, 0).__dict__)
            c.append(path, "back")
            self.assertEqual(
                [r.grams for r in c.load(path, "cells")], [0, 100])
            c.append(path, "restart", phase="cells")
            self.assertEqual(c.load(path), [])


if __name__ == "__main__":
    unittest.main()
