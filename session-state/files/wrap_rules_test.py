import unittest
from unittest.mock import patch

import numpy as np

from sample_yolo_ocr import process_frame
from video_tracking import Tracker
from wrap_rules import wrap_reasons


def row(text, y, x1, x2, last_class=0):
    return {'text': text, 'center_y': y, 'x1': x1, 'x2': x2,
            'items': [{'class_id': last_class, 'box': [x1, y - 5, x2, y + 5]}]}


class FakeDetector:
    def get_inputs(self):
        return [type('Input', (), {'name': 'images'})()]

    def run(self, names, inputs):
        output = np.zeros((1, 300, 6), dtype=np.float32)
        scale = 640 / 300
        for i, (box, cls) in enumerate((([10, 15, 250, 25], 0), ([251, 15, 270, 25], 1),
                                        ([25, 30, 100, 40], 0))):
            output[0, i] = [*(v * scale for v in box), .95, cls]
        return [output]


class WrapRulesTests(unittest.TestCase):
    def test_icon_extension_and_boundaries(self):
        first = row('attack[PHYS]', 20, 10, 260, 1)
        second = row('123 damage', 35, 25, 100)
        self.assertIn('previous_trailing_icon', wrap_reasons(first, second, 10, 300, 10))
        self.assertIn('previous_trailing_icon', wrap_reasons(row('attack[PHYS]', 20, 10, 100, 1),
                                                              row('next', 35, 10, 100), 10, 300, 10))
        for left, right in [
            (row('attack', 20, 10, 260), second),
            (first, row('next', 41, 25, 100)),
            (first, row('timestamp', 35, 25, 100, 9)),
            (first, row('arrow', 35, 25, 100, 8)),
            (row('end。', 20, 10, 260, 1), second),
            (row('timestamp', 20, 10, 260, 9), second),
        ]:
            with self.subTest(left=left, right=right):
                self.assertEqual([], wrap_reasons(left, right, 10, 300, 10))
        self.assertIn('previous_near_right', wrap_reasons(row('text', 20, 10, 280), second, 10, 300, 10))

    def test_text_wrap_threshold_and_exclusions(self):
        continuation = row('メージ。', 35, 18.83, 66.46)
        for has_timestamp in (False, True):
            with self.subTest(has_timestamp=has_timestamp):
                first = row('30567ダ', 20, 11.96, 448.11)
                if has_timestamp:
                    first['items'].insert(0, {'class_id': 9, 'box': [11.96, 15, 20, 25]})
                reasons = wrap_reasons(first, continuation, 11.96, 482, 14.69)
                self.assertIn('previous_near_right', reasons)
                tracker = Tracker(482, 200)
                provisional = tracker.step(0, 0, [first, continuation])['provisional']
                self.assertEqual('30567ダメージ。', provisional[0]['text'])
                committed = tracker.finish(0, 0)
                self.assertEqual('30567ダメージ。', committed[0]['text'])
                self.assertIn('previous_near_right', committed[0]['wrap_reasons'])
        self.assertTrue(wrap_reasons(row('head', 20, 10, 270), row('tail', 35, 25, 100), 10, 300, 10))
        for first, second in [
            (row('head', 20, 10, 269.9), row('tail', 35, 25, 100)),
            (row('head', 20, 10, 270), row('tail', 35, 14, 100)),
            (row('head', 20, 10, 270), row('arrow', 35, 25, 100, 8)),
            (row('head', 20, 10, 270), row('time', 35, 25, 100, 9)),
            (row('end。', 20, 10, 270), row('tail', 35, 25, 100)),
        ]:
            with self.subTest(first=first, second=second):
                self.assertEqual([], wrap_reasons(first, second, 10, 300, 10))

    def test_all_supported_icon_classes_with_and_without_timestamp(self):
        second = row('続き', 35, 25, 100)
        for cls in range(1, 9):
            for has_timestamp in (False, True):
                with self.subTest(cls=cls, has_timestamp=has_timestamp):
                    first = row('先頭[ICON]', 20, 10, 260, cls)
                    if has_timestamp:
                        first['items'].insert(0, {'class_id': 9, 'box': [10, 15, 20, 25]})
                    self.assertIn('previous_trailing_icon',
                                  wrap_reasons(first, second, 10, 300, 10))
                    result = Tracker(300, 200).step(0, 0, [first, second])
                    self.assertEqual('先頭[ICON]続き', result['provisional'][0]['text'])
        for x2 in (260, 280, 290):
            with self.subTest(icon='hq', x2=x2):
                first = row('先頭[HQ]', 20, 10, x2, 10)
                self.assertEqual([], wrap_reasons(first, second, 10, 300, 10))
                self.assertEqual(2, len(Tracker(300, 200).step(0, 0, [first, second])['provisional']))

    def test_frame_postprocessing_uses_icon_rule(self):
        with patch('sample_yolo_ocr.recognizer', side_effect=[('attack', .99), ('123', .99)]):
            result = process_frame(np.zeros((300, 300, 3), dtype=np.uint8), FakeDetector(), None, [], True, .25, 1)
        self.assertEqual([1, 2], result['merged'][0]['physical_rows'])
        self.assertEqual('attack[PHYS]123', result['merged'][0]['text'])
        self.assertIn('previous_trailing_icon', result['merged'][0]['reasons'])

    def test_tracker_preserves_icon_reason_on_commit(self):
        tracker = Tracker(300, 200)
        rows = [row('attack[PHYS]', 20, 10, 260, 1), row('123', 35, 25, 100)]
        result = tracker.step(0, 0, rows)
        self.assertEqual('attack[PHYS]123', result['provisional'][0]['text'])
        self.assertIn('previous_trailing_icon', result['provisional'][0]['wrap_reasons'])
        again = tracker.step(1, .1, rows)
        self.assertNotIn('wrap_group_changed_or_id_conflict', again['provisional'][0]['warnings'])
        committed = tracker.finish(1, .1)
        self.assertEqual(1, len(committed))
        self.assertEqual('attack[PHYS]123', committed[0]['text'])
        self.assertIn('previous_trailing_icon', committed[0]['wrap_reasons'])
        self.assertTrue(committed[0]['uncertain'])


if __name__ == '__main__':
    unittest.main()
