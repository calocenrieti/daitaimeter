import hashlib
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT = ROOT / 'session-state' / 'files' / 'video_yolo_trial.py'
VIDEO = ROOT / 'sample' / 'wol_20261128110751294.mp4'


class VideoYoloTrialTest(unittest.TestCase):
    def test_video_to_eof_and_no_overwrite(self):
        with tempfile.TemporaryDirectory() as folder:
            output = pathlib.Path(folder) / 'trial.jsonl'
            recognizer = ROOT / 'model' / 'PP-OCRv6_small_rec_fp16.onnx'
            command = [sys.executable, str(SCRIPT), str(VIDEO), str(output), '--stride', '12', '--max-frames', '3',
                       '--recognizer', str(recognizer)]
            subprocess.run(command, check=True, capture_output=True)
            original = output.read_text(encoding='utf-8')
            records = [json.loads(line) for line in original.splitlines()]
            self.assertEqual(hashlib.sha256(recognizer.read_bytes()).hexdigest(), records[0]['recognizer_sha256'])
            self.assertIsNone(records[0]['timestamp_class_trained'])
            self.assertEqual(['metadata', 'frame', 'frame', 'frame', 'eof', 'summary'],
                             [record['type'] for record in records])
            self.assertEqual([0, 12, 24], [record['frame'] for record in records[1:4]])
            self.assertEqual(1, records[0]['ocr_margin'])
            self.assertEqual(.25, records[0]['threshold'])
            self.assertEqual(.8, records[0]['dedup_iou'])
            self.assertTrue(records[-1]['sampling_truncated'])
            for record in records[1:4]:
                self.assertTrue(record['detection']['rows'])
                self.assertIn('provisional', record)
                self.assertIn('committed', record)
                for row in record['detection']['rows']:
                    for item in row['items']:
                        if item['class_id'] == 0:
                            x1, y1, x2, y2 = item['box']
                            self.assertEqual([max(0., x1 - 1), max(0., y1 - 1),
                                              min(records[0]['width'] - 1., x2 + 1),
                                              min(records[0]['height'] - 1., y2 + 1)], item['ocr_box'])
            commits = [item for record in records if record['type'] in ('frame', 'eof') for item in record['committed']]
            self.assertTrue(commits)
            self.assertTrue(all(item['uncertain'] for item in commits))
            ids = [row_id for item in commits for row_id in item.get('physical_row_ids', [item['row_id']])]
            self.assertEqual(len(ids), len(set(ids)))
            self.assertEqual(len(commits), records[-1]['committed'])
            again = subprocess.run(command, capture_output=True)
            self.assertNotEqual(0, again.returncode)
            self.assertEqual(original, output.read_text(encoding='utf-8'))

    def test_missing_recognizer_fails_without_output(self):
        with tempfile.TemporaryDirectory() as folder:
            output = pathlib.Path(folder) / 'trial.jsonl'
            missing = pathlib.Path(folder) / 'missing.onnx'
            command = [sys.executable, str(SCRIPT), str(VIDEO), str(output), '--max-frames', '1',
                       '--recognizer', str(missing)]
            result = subprocess.run(command, capture_output=True)
            self.assertNotEqual(0, result.returncode)
            self.assertFalse(output.exists())
            self.assertIn(b'missing.onnx', result.stderr)


if __name__ == '__main__':
    unittest.main()
