import random
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'host'))
from calibrate_led import Edge, fit_delay


class LedCalibrationTests(unittest.TestCase):
    def test_fit_recovers_midpoint_despite_nonlinear_brightness_and_dropped_frames(self):
        randomizer = random.Random(37)
        switch_times = [500_000]
        for _ in range(99):
            switch_times.append(switch_times[-1] + randomizer.randint(170_000, 220_000))
        edges = [Edge(time - 1, time + 1, i % 2 == 0) for i, time in enumerate(switch_times)]
        times = [time for i, time in enumerate(range(200_000, switch_times[-1] + 600_000, 33_318)) if i % 37]
        lit_intervals = list(zip(switch_times[::2], switch_times[1::2]))
        true_delay = 23_750
        brightness = []
        for dma_time in times:
            midpoint = dma_time - true_delay
            start, end = midpoint - 10_000, midpoint + 10_000
            lit_us = sum(max(0, min(end, off) - max(start, on)) for on, off in lit_intervals)
            brightness.append(20 + 170 * (lit_us / (end - start)) ** 0.45)

        fit = fit_delay(times, brightness, edges)
        low, high = fit['observed_interval_us']
        self.assertLessEqual(low, true_delay)
        self.assertGreaterEqual(high, true_delay)
        self.assertAlmostEqual(fit['exposure_to_dma_us'], true_delay, delta=1200)
        self.assertLess(fit['rising']['upper_us'], fit['falling']['lower_us'])

        with self.assertRaisesRegex(ValueError, 'contrast'):
            fit_delay(times, [25.0] * len(times), edges)
        with self.assertRaisesRegex(ValueError, 'entire LED run'):
            fit_delay(times[:60], brightness[:60], edges)
