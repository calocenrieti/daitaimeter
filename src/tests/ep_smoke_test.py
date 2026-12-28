import pathlib
import sys
import unittest

import numpy as np

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'src' / 'ocr'))
from ep_smoke import compare_detections, decode, detector_input, recognition_input


class EpSmokeTests(unittest.TestCase):
    def test_detection_matching_ignores_order_and_respects_class_and_threshold(self):
        a = np.array([[0, 0, 10, 10, .9, 0], [20, 20, 30, 30, .8, 1], [1, 1, 2, 2, .1, 0]], dtype=np.float32)
        b = a[[1, 0, 2]].copy()
        self.assertEqual((2, 2, 2, 1.), compare_detections(a, b))
        b[0, 5] = 2
        self.assertEqual((2, 2, 1, 1.), compare_detections(a, b))
        b[1, 2] = 8
        self.assertEqual((2, 2, 0, None), compare_detections(a, b))

    def test_decode_ctc_repeats_and_blank(self):
        dictionary = ['', 'a', 'b']
        values = np.eye(3, dtype=np.float32)[[1, 1, 0, 1, 2]]
        self.assertEqual('aab', decode(values.flatten(), dictionary))
        with self.assertRaises(ValueError):
            decode(np.zeros(4, dtype=np.float32), dictionary)

    def test_input_preparation_and_missing_detections(self):
        image = np.zeros((100, 200, 3), dtype=np.uint8)
        tensor, transform = detector_input(image)
        self.assertEqual((1, 3, 640, 640), tensor.shape)
        self.assertEqual(np.float32, tensor.dtype)
        with self.assertRaisesRegex(ValueError, 'no text region'):
            recognition_input(image, np.zeros(1800, dtype=np.float32), transform)


if __name__ == '__main__':
    unittest.main()
