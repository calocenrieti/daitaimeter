import json
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
EXE = ROOT / "x64" / "Release" / "ocr_sample" / "ocr_sample.exe"
MODELS = ROOT / "model"
IMAGE = ROOT / "sample" / "image.png"


class SampleOcrTests(unittest.TestCase):
    def run_sample(self, image, models, result, boxes):
        return subprocess.run([str(EXE), str(image), str(models), str(result), str(boxes)],
                              capture_output=True, text=True, encoding="utf-8", errors="replace")

    def test_sample_image_and_unicode_output_paths(self):
        with tempfile.TemporaryDirectory(prefix="ocr_") as directory:
            folder = pathlib.Path(directory) / "日本語"
            folder.mkdir()
            result, boxes = folder / "結果.json", folder / "領域.png"
            run = self.run_sample(IMAGE, MODELS, result, boxes)
            self.assertEqual(run.returncode, 0, run.stderr)
            payload = json.loads(result.read_text(encoding="utf-8"))
            self.assertEqual((payload["image_width"], payload["image_height"]), (482, 345))
            self.assertGreater(payload["elapsed_ms"], 0)
            self.assertGreaterEqual(len(payload["results"]), 10)
            matches = [item for item in payload["results"]
                       if "59720" in item["text"] and "ダメージ" in item["text"]]
            self.assertEqual(len(matches), 1)
            self.assertAlmostEqual(matches[0]["box"][0][0], 39, delta=4)
            self.assertAlmostEqual(matches[0]["box"][0][1], 32, delta=4)
            for index, item in enumerate(payload["results"]):
                self.assertEqual(item["id"], index)
                self.assertEqual(len(item["box"]), 4)
                for x, y in item["box"]:
                    self.assertGreaterEqual(x, 0)
                    self.assertLess(x, payload["image_width"])
                    self.assertGreaterEqual(y, 0)
                    self.assertLess(y, payload["image_height"])
                self.assertGreaterEqual(item["detection_confidence"], 0.45)
                self.assertLessEqual(item["detection_confidence"], 1)
                self.assertGreaterEqual(item["recognition_confidence"], 0)
                self.assertLessEqual(item["recognition_confidence"], 1)
            self.assertEqual(boxes.read_bytes()[:8], b"\x89PNG\r\n\x1a\n")

    def test_missing_image_and_model_report_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = pathlib.Path(directory)
            result, boxes = folder / "result.json", folder / "boxes.png"
            missing_image = self.run_sample(folder / "missing.png", MODELS, result, boxes)
            self.assertNotEqual(missing_image.returncode, 0)
            self.assertIn("Cannot open image", missing_image.stderr)
            missing_model = self.run_sample(IMAGE, folder, result, boxes)
            self.assertNotEqual(missing_model.returncode, 0)
            self.assertIn("OCR failed", missing_model.stderr)
            self.assertFalse(result.exists())

    def test_prevents_overwriting_input(self):
        with tempfile.TemporaryDirectory() as directory:
            run = self.run_sample(IMAGE, MODELS, IMAGE, pathlib.Path(directory) / "boxes.png")
            self.assertNotEqual(run.returncode, 0)
            self.assertIn("paths must be different", run.stderr)


if __name__ == "__main__":
    unittest.main()
