import contextlib
import io
import unittest

import numpy as np

from gpu_yolo_compare import print_unmatched


class UnmatchedTests(unittest.TestCase):
    def test_unmatched_gpu_reports_nearest_below_threshold(self):
        cpu = np.array([[0, 0, 10, 10, .2, 5], [20, 20, 30, 30, .9, 0]], dtype=np.float32)
        gpu = np.array([[20, 20, 30, 30, .9, 0], [0, 0, 10, 10, .8, 5]], dtype=np.float32)
        stream = io.StringIO()
        with contextlib.redirect_stdout(stream):
            print_unmatched(cpu, gpu)
        self.assertIn('unmatched GPU: class=5', stream.getvalue())
        self.assertIn('closest IoU=1.0000, confidence=0.200000', stream.getvalue())
        self.assertNotIn('unmatched CPU', stream.getvalue())

    def test_matching_order_and_duplicate(self):
        cpu = np.array([[0, 0, 10, 10, .9, 0], [20, 20, 30, 30, .8, 1]], dtype=np.float32)
        gpu = np.array([[20, 20, 30, 30, .8, 1], [0, 0, 10, 10, .9, 0], [0, 0, 10, 10, .7, 0]], dtype=np.float32)
        stream = io.StringIO()
        with contextlib.redirect_stdout(stream):
            print_unmatched(cpu, gpu)
        self.assertEqual(1, stream.getvalue().count('unmatched GPU'))
        self.assertNotIn('unmatched CPU', stream.getvalue())


if __name__ == '__main__':
    unittest.main()
