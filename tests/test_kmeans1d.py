from concurrent.futures import ThreadPoolExecutor
import ctypes
import random
import subprocess
import sys
import sysconfig
import textwrap
import unittest

from kmeans1d import cluster
from kmeans1d.core import _DLL

class TestKmeans1D(unittest.TestCase):
    """kmeans1d tests"""
    def test(self):
        x = [4.0, 4.1, 4.2, -50, 200.2, 200.4, 200.9, 80, 100, 102]
        k = 4
        expected_clusters = [1, 1, 1, 0, 3, 3, 3, 2, 2, 2]
        expected_centroids = [-50.0, 4.1, 94.0, 200.5]

        clusters, centroids = cluster(x, k)
        self.assertEqual(clusters, expected_clusters)
        self.assertEqual(centroids, expected_centroids)

        # Next, use multithreading so that thread-safety is checked under free-threaded Python.

        num_threads = 4
        iterations_per_thread = 100000

        def run():
            for _ in range(iterations_per_thread):
                clusters, centroids = cluster(x, k)
                self.assertEqual(clusters, expected_clusters)
                self.assertEqual(centroids, expected_centroids)

        with ThreadPoolExecutor(max_workers=num_threads) as executor:
            futures = [executor.submit(run) for _ in range(num_threads)]
            [f.result() for f in futures]  # this will raise exceptions in the main thread

    def test_duplicates(self):
        # With fewer distinct values than k, only the distinct centroids that have points are returned.
        self.assertEqual(cluster([5.0] * 4, 2), ([0, 0, 0, 0], [5.0]))
        self.assertEqual(cluster([2.0, 1.0, 2.0, 1.0], 4), ([1, 0, 1, 0], [1.0, 2.0]))
        self.assertEqual(cluster([3.0, 3.0, 7.0], 3), ([0, 0, 1], [3.0, 7.0]))
        self.assertEqual(cluster([0.0] * 10 + [1.0] * 10, 3), ([0] * 10 + [1] * 10, [0.0, 1.0]))
        # With enough distinct values, all k clusters are returned.
        self.assertEqual(cluster([3.0, 1.0, 2.0], 3), ([2, 0, 1], [1.0, 2.0, 3.0]))

    @staticmethod
    def _reference_sse(values, k):
        xs = sorted(values)
        n = len(xs)
        k = min(k, n)
        ps = [0.0]
        ps2 = [0.0]
        for v in xs:
            ps.append(ps[-1] + v)
            ps2.append(ps2[-1] + v * v)

        def seg_cost(a, b):
            cnt = b - a + 1
            s = ps[b + 1] - ps[a]
            return (ps2[b + 1] - ps2[a]) - (s * s) / cnt

        dp = [seg_cost(0, i) for i in range(n)]
        for _ in range(1, k):
            ndp = [0.0] * n
            for i in range(n):
                best = dp[i]
                for j in range(1, i + 1):
                    cand = dp[j - 1] + seg_cost(j, i)
                    if cand < best:
                        best = cand
                ndp[i] = best
            dp = ndp
        return dp[-1]

    def test_edge_k_and_exact_dp(self):
        # Single cluster (k == 1), single point (n == 1), and two clusters (k == 2)
        self.assertEqual(cluster([42.5], 1), ([0], [42.5]))
        self.assertEqual(cluster([42.5], 5), ([0], [42.5]))
        self.assertEqual(cluster([10.0, 2.0, 6.0], 1), ([0, 0, 0], [6.0]))
        self.assertEqual(cluster([9.0, 1.0], 2), ([1, 0], [1.0, 9.0]))
        self.assertEqual(cluster([10.0, 1.0, 11.0, 0.0], 2), ([1, 0, 1, 0], [0.5, 10.5]))

        # Compare against a simple O(k * n^2) reference DP across odd/even/power-of-2 sizes
        # and varied k to exercise SMAWK recursion, reduction caching, interpolation, and desort.
        rng = random.Random(2027)
        for n in [3, 7, 8, 9, 15, 16, 17, 32, 33]:
            xs = [round(rng.gauss(0.0, 20.0), 4) for _ in range(n)]
            for k in sorted(set([1, 2, 3, min(5, n), min(9, n), n])):
                clusters, centroids = cluster(xs, k)
                self.assertEqual(len(clusters), n)
                self.assertLessEqual(len(centroids), k)
                self.assertEqual(centroids, sorted(centroids))
                sse = 0.0
                for c, mean in enumerate(centroids):
                    members = [v for v, cid in zip(xs, clusters) if cid == c]
                    self.assertTrue(members)
                    self.assertAlmostEqual(mean, sum(members) / len(members), places=11)
                    sse += sum((v - mean) ** 2 for v in members)
                self.assertAlmostEqual(sse, self._reference_sse(xs, k), places=9)

    def test_large_offset(self):
        # 64 groups of 8 points, 0.1 wide and spaced 1 apart, offset by 1e9. Without
        # centering, the offset loses enough precision that the groups aren't properly found.
        rng = random.Random(1)
        expected = [g for g in range(64) for _ in range(8)]
        x = [1e9 + g + rng.uniform(0, 0.1) for g in expected]
        clusters, _ = cluster(x, 64)
        self.assertEqual(clusters, expected)

    def test_too_large(self):
        # n fits in a size_t, but k * n doesn't. The object only reports a length, so no
        # memory is used.
        n = 2 ** (4 * ctypes.sizeof(ctypes.c_size_t))

        class Huge:
            def __len__(self):
                return n

        with self.assertRaises(ValueError):
            cluster(Huge(), n)

    def test_import_warnings(self):
        # Run in a new process, so kmeans1d hasn't already been imported. -W error turns any
        # warning into an error. E.g.:
        # RuntimeWarning("The global interpreter lock (GIL) has been enabled to load module
        # 'kmeans1d._core', which has not declared that it can run safely without the GIL...")
        result = subprocess.run(
            [sys.executable, '-W', 'error', '-c', 'import kmeans1d'],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_abi3t_build(self):
        # Free-threaded Python 3.15+ should use abi3t. Otherwise, it falls back to a
        # version-specific build.
        if sysconfig.get_config_var('Py_GIL_DISABLED') != 1 or sys.version_info < (3, 15):
            self.skipTest('Not free-threaded Python 3.15+')
        self.assertTrue(hasattr(_DLL, 'PyModExport__core'))

    def test_subinterpreters(self):
        # Per-interpreter GILs are supported on Python 3.12+, but this test uses
        # concurrent.interpreters, which requires Python 3.14.
        if sys.version_info < (3, 14):
            self.skipTest('concurrent.interpreters is not available')

        from concurrent import interpreters

        code = textwrap.dedent('''
            from kmeans1d import cluster
            x = [4.0, 4.1, 4.2, -50, 200.2, 200.4, 200.9, 80, 100, 102]
            for _ in range(10000):
                clusters, centroids = cluster(x, 4)
                assert clusters == [1, 1, 1, 0, 3, 3, 3, 2, 2, 2], clusters
                assert centroids == [-50.0, 4.1, 94.0, 200.5], centroids
        ''')

        num_interpreters = 4
        interpreter_list = [interpreters.create() for _ in range(num_interpreters)]
        try:
            # On versions without the fix, import ctypes one at a time first. Importing it in one
            # interpreter while others use ctypes sometimes fails due to a bug in CPython:
            #   https://github.com/python/cpython/issues/163231
            # Fixed in 3.16, 3.15.3, and 3.14.11:
            #   https://github.com/python/cpython/pull/163251
            #   https://github.com/python/cpython/pull/163277
            #   https://github.com/python/cpython/pull/163278
            v = sys.version_info[:3]
            fixed = (
                v >= (3, 16)
                or (v[:2] == (3, 15) and v >= (3, 15, 3))
                or (v[:2] == (3, 14) and v >= (3, 14, 11))
            )
            if not fixed:
                for interpreter in interpreter_list:
                    interpreter.exec('import ctypes')
            # Use multiple interpreters in parallel, since per-interpreter GILs don't share a lock.
            with ThreadPoolExecutor(max_workers=num_interpreters) as executor:
                futures = [executor.submit(interpreter.exec, code) for interpreter in interpreter_list]
                [f.result() for f in futures]  # this will raise exceptions in the main thread
        finally:
            for interpreter in interpreter_list:
                interpreter.close()

if __name__ == '__main__':
    unittest.main()
