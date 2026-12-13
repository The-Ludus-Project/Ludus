import math
import unittest
from unittest.mock import patch

import benchmark_drift_foam as trial
import drift_foam as drift


class RiverMouthTests(unittest.TestCase):
    def test_capture_rejects_truncation_and_wrong_tick(self):
        with self.assertRaisesRegex(ValueError, 'Recapture'):
            next(drift.read_frames(b''))
        with self.assertRaisesRegex(ValueError, 'tick order'):
            next(drift.read_frames(bytes(drift.UPLOAD.size*drift.FRAMES)))

    def test_decode_channels_before_quadratic_reconstruction(self):
        # Halfway between adjacent columns with opposite packed extremes.
        frame = [0.] * (drift.UPLOAD.size // 4)
        for j in range(64):
            for i in range(48):
                frame[drift.SURFACE + 48*j + i] = (255 << 16) + 1 if i < 24 else 65535
        height, foam, sx, sy = drift.surface(frame, 0, 0)
        self.assertAlmostEqual(height, 0)
        self.assertAlmostEqual(foam, .5)
        self.assertAlmostEqual(sx, 12*48/44)
        self.assertAlmostEqual(sy, 0)

    def test_zero_foam_keeps_paint_and_authored_blend_is_preserved(self):
        clean = drift.Sample(.13, .9, .22, 0., .1, -.4)
        wake = drift.Sample(.13, .9, .22, .5, .1, -.4)
        result = [0., 0.]
        for model in (trial.candidate, trial.reference, trial.authored):
            trial.shade([clean, wake], trial.backlight(0.), model, result)
            self.assertEqual(result[0], clean.ordinary)
        self.assertAlmostEqual(result[1], drift.mix(.13, .9, .72))

    def test_explicit_channels_resolve_azimuth_and_bound_energy(self):
        sample = drift.Sample(.1, .9, 0., .25, 0., 0.)
        lights = [trial.backlight(angle) for angle in (0., math.pi/6, math.pi/3)]
        direct = [trial.integrate(sample, light) for light in lights]
        self.assertAlmostEqual(direct[0], direct[2])
        self.assertGreater(abs(direct[0]-direct[1]), .01)
        self.assertAlmostEqual(trial.mean_path(sample, lights[0]), trial.mean_path(sample, lights[1]))
        for light in [None, *lights]:
            self.assertLess(abs(trial.integrate(sample, light, 16)-trial.integrate(sample, light)), .001)
            for model in (trial.reference, trial.candidate):
                reflected, straight = model(sample, light)
                self.assertGreaterEqual(min(reflected, straight), 0.)
                self.assertLessEqual(2*reflected + straight, 1.)

    def test_shape_is_independent_of_coverage(self):
        def measure(coverage):
            samples = [drift.Sample(.15, .9, 0., coverage if i % 2 else 0., (i % 4)/5, 0.)
                       for i in range(trial.PIXELS)]
            return trial.static_trial(samples, trial.backlight(0.))

        sparse, dense = measure(.1), measure(.5)
        self.assertEqual(sparse['reference']['shape'], dense['reference']['shape'])
        self.assertGreater(dense['reference']['shape'], 0.)
        self.assertAlmostEqual(5*sparse['authored']['boundary'], dense['authored']['boundary'])

    def test_replay_compares_frame_differences_on_identical_samples(self):
        # A constant bias in the two frames cancels in the temporal residual.
        frames = [[0.]*16 for _ in range(2)]
        frames[1][15] = 1.

        def samples(frame, control=None):
            return [drift.Sample(.2 + .1*frame[15], .9, 0., .5, 0., 0.)]*trial.PIXELS

        with patch.object(trial, 'patch', samples), patch.multiple(trial, FRAMES=2, STATIC_FRAME=0):
            result = trial.replay(frames)
        direct = trial.integrate(samples(frames[0])[0], trial.backlight(0.))
        # At opposite light directions the chord distribution is unchanged.
        # The authored opaque ink misses half the water delta times D.
        self.assertAlmostEqual(result['authored']['temporal'], .05*direct)
        self.assertGreater(result['authored']['spatial'], result['authored']['temporal'])
        self.assertLess(result['candidate']['temporal'], result['authored']['temporal'])
        self.assertEqual(trial.p95(range(1, 121)), 114)


if __name__ == '__main__':
    unittest.main()
