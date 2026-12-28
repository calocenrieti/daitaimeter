import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).with_name('video_yolo_report.py')


class ReportTest(unittest.TestCase):
    def test_completed_report_and_existing_output(self):
        with tempfile.TemporaryDirectory() as folder:
            folder = pathlib.Path(folder)
            source, output = folder / 'source.jsonl', folder / 'report.txt'
            records = [
                {'type': 'metadata', 'stride': 2, 'ocr_margin': 1},
                {'type': 'frame', 'frame': 0, 'time_seconds': 0.0,
                 'provisional': [{'row_id': 1, 'status': 'visible', 'text': '例', 'warnings': []}],
                 'committed': []},
                {'type': 'eof', 'frame': 0, 'time_seconds': 0.0,
                 'committed': [{'row_id': 1, 'status': 'committed', 'reason': 'eof', 'text': '例', 'warnings': []}]},
                {'type': 'summary', 'sampled_frames': 1, 'committed': 1},
            ]
            source.write_text(''.join(json.dumps(record, ensure_ascii=False) + '\n' for record in records), encoding='utf-8')
            command = [sys.executable, str(SCRIPT), str(source), str(output)]
            subprocess.run(command, check=True, capture_output=True)
            text = output.read_text(encoding='utf-8')
            self.assertIn('frame 0', text)
            self.assertIn('例', text)
            self.assertIn('reason=eof', text)
            self.assertIn('実際のスクロール退出を示すものではありません', text)
            self.assertNotEqual(0, subprocess.run(command, capture_output=True).returncode)
            self.assertEqual(text, output.read_text(encoding='utf-8'))

    def test_incomplete_input_does_not_publish_report(self):
        with tempfile.TemporaryDirectory() as folder:
            folder = pathlib.Path(folder)
            source, output = folder / 'source.jsonl', folder / 'report.txt'
            records = [{'type': 'metadata', 'stride': 2, 'ocr_margin': 1},
                       {'type': 'frame', 'frame': 0, 'time_seconds': 0.0, 'provisional': [], 'committed': []},
                       {'type': 'summary', 'sampled_frames': 1, 'committed': 0}]
            source.write_text(''.join(json.dumps(record) + '\n' for record in records), encoding='utf-8')
            result = subprocess.run([sys.executable, str(SCRIPT), str(source), str(output)], capture_output=True)
            self.assertNotEqual(0, result.returncode)
            self.assertFalse(output.exists())


if __name__ == '__main__':
    unittest.main()
