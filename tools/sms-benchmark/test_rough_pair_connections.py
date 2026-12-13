"""CPU regressions for probabilistic connections. No adapter or scene files required."""
import unittest

import numpy as np

import rough_pair
import rough_pair_connections as connections


class ConnectionTests(unittest.TestCase):
    def test_exact_sum_and_support(self):
        report = connections.check_discrete()
        for method in report.values():
            self.assertAlmostEqual(method['sum'], 16)
            self.assertGreater(min(method['mass']), 0)
        guided = report['pool-guided']
        self.assertEqual(guided['mass'][-1], 1/16)
        self.assertEqual(guided['density'][-1], 3/16)

    def test_repeated_candidates_and_ties(self):
        scores = np.array([[0, 0, 1, 1], [1, 1, 1, 1]])
        tied, identical = connections.enumerate_choices(scores, True)
        np.testing.assert_array_equal(np.bincount(tied), [6, 6, 2, 2])
        np.testing.assert_array_equal(np.bincount(identical), [4, 4, 4, 4])

    def test_competing_density_on_all_splits(self):
        # A coincident pair of endpoints and a near-normal direction keep all
        # three splits on the patches. Three distant auxiliaries lose every
        # comparison against the path's light vertex, even on fresh splits.
        receiver = np.zeros((3, 2))
        light = np.zeros(2)
        fixture = (receiver, light, 0.17, 0.85, 0.68)
        draws = np.full((3, 6), 0.01)
        draws[:, 4] = [0.1, 0.5, 0.9]
        pool = np.full((3, 4, 2), 0.9)
        pool[:, 0] = draws[:, 2:4]
        baseline = np.column_stack(rough_pair.sample('bdpt-mis', draws, *fixture))
        uniform = connections.sample(draws, pool, *fixture, False)
        guided = connections.sample(draws, pool, *fixture, True)
        np.testing.assert_allclose(uniform[:, :6], baseline)
        np.testing.assert_array_equal(guided[:, 6], 7/16)
        middle = (rough_pair.projected_density(baseline[:, :2] - receiver) *
                  rough_pair.projected_density(baseline[:, 2:4] - light))
        np.testing.assert_allclose(guided[:, 4], baseline[:, 4] + middle / 4)
        np.testing.assert_allclose(guided[:, 4] * guided[:, 5], baseline[:, 4] * baseline[:, 5])

    def test_shared_pool_is_one_observation(self):
        # Two independent pools with means 1 and 3. Repeating draws from
        # either pool cannot create additional independent observations.
        moments = np.array([[4., 10., 0., 0.]])
        for batch in (2, 128):
            mean, variance, error = connections.summarize(moments, 2 * batch, batch, True)
            np.testing.assert_array_equal(mean, [2])
            np.testing.assert_array_equal(variance, [2])
            np.testing.assert_array_equal(error, [1])


if __name__ == '__main__':
    unittest.main()
