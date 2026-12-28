import importlib.util
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
PATH = ROOT / "src" / "ocr" / "evaluate_video.py"
spec = importlib.util.spec_from_file_location("evaluate_video", PATH)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)


def box(x, y, w=10, h=10):
    return [[x, y], [x + w, y], [x + w, y + h], [x, y + h]]


def prediction(frame, lines):
    return {"type": "frame", "frame": frame, "source_time_seconds": frame / 30,
            "lines": [{"box": box(x, y), "text": text, "track_id": identity} for x, y, text, identity in lines]}


def reference(frame, lines):
    return {"frame": frame, "source_time_seconds": frame / 30, "reviewed": True,
            "lines": [{"box": [x, y, x + 10, y + 10], "text": text, "truth_id": identity}
                      for x, y, text, identity in lines]}


class EvaluationTests(unittest.TestCase):
    def setUp(self):
        self.metadata = {"type": "metadata", "mode": "tracked", "width": 100, "height": 100, "sampled_frames": 3}
        self.frames = [prediction(0, [(0, 0, "A 12", 1), (20, 0, "B", 2)]),
                       prediction(1, [(0, 0, "A 13", 3), (40, 0, "noise", 4)]),
                       prediction(2, [(0, 0, "B", 3)])]
        self.truth = {"version": 1, "width": 100, "height": 100,
                      "frames": [reference(0, [(0, 0, "A 12", "a"), (20, 0, "B", "b")]),
                                 reference(1, [(0, 0, "A 12", "a"), (20, 0, "B", "b")]),
                                 reference(2, [(0, 0, "B", "b")])]}

    def test_metrics_and_identity_errors(self):
        result = module.evaluate(self.metadata, self.frames, self.truth, 0.5)
        self.assertEqual(result["detection"], {"reference_observations": 5, "matched": 4, "missed": 1,
                                               "unmatched_predictions": 1, "recall": 0.8, "precision": 0.8,
                                               "reference_lines": 2, "reference_lines_seen_at_least_once": 2})
        ocr = result["ocr_matched_only"]
        self.assertEqual((ocr["exact_lines"], ocr["character_edits"], ocr["reference_characters"]), (3, 1, 10))
        self.assertEqual(ocr["cer"], 0.1)
        self.assertEqual((ocr["number_sequence_exact"], ocr["lines_with_reference_numbers"]), (1, 2))
        self.assertEqual(result["tracking"], {"adjacent_observation_id_switches": 1,
                                              "truth_ids_with_multiple_track_ids": 2,
                                              "track_ids_associated_with_multiple_truth_ids": 1})

    def test_unreviewed_template_and_mismatched_frames_are_rejected(self):
        template = module.make_template(self.metadata, self.frames)
        with self.assertRaisesRegex(ValueError, "not been reviewed"):
            module.evaluate(self.metadata, self.frames, template, 0.5)
        self.truth["frames"][0]["source_time_seconds"] = 1
        with self.assertRaisesRegex(ValueError, "timestamps"):
            module.evaluate(self.metadata, self.frames, self.truth, 0.5)
        self.truth["frames"][0]["source_time_seconds"] = 0
        self.metadata["source_sha256"] = "a" * 64
        with self.assertRaisesRegex(ValueError, "source hash"):
            module.evaluate(self.metadata, self.frames, self.truth, 0.5)
        self.truth["source_sha256"] = "a" * 64
        self.assertTrue(module.evaluate(self.metadata, self.frames, self.truth, 0.5)["source_identity_verified"])
        self.truth["frames"][0]["source_time_seconds"] = float("nan")
        with self.assertRaisesRegex(ValueError, "timestamps"):
            module.evaluate(self.metadata, self.frames, self.truth, 0.5)

    def test_invalid_prediction_metadata_and_time_are_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "pred.jsonl"
            def write_records():
                path.write_text("\n".join(json.dumps(x) for x in
                                          [self.metadata, *self.frames, {"type": "summary", "frames": 3}]),
                                encoding="utf-8")
            self.metadata["source_sha256"] = "invalid"
            write_records()
            with self.assertRaisesRegex(ValueError, "source hash"):
                module.load_predictions(path)
            self.metadata["source_sha256"] = "a" * 64
            self.metadata["width"] = 0
            write_records()
            with self.assertRaisesRegex(ValueError, "dimensions"):
                module.load_predictions(path)
            self.metadata["width"] = 100
            self.frames[0]["source_time_seconds"] = float("nan")
            write_records()
            with self.assertRaisesRegex(ValueError, "timestamp"):
                module.load_predictions(path)

    def test_matching_maximizes_cardinality_before_iou(self):
        refs = [[0, 0, 10, 10], [4, 0, 14, 10]]
        preds = [[1, 0, 11, 10], [0, 0, 6, 10]]
        matches = module.assign(refs, preds, 0.45)
        self.assertEqual(set(matches), {(0, 1), (1, 0)})
        self.assertEqual(module.assign([], preds, 0.5), [])

    def test_empty_and_duplicate_ids(self):
        empty = {"version": 1, "width": 100, "height": 100, "frames": [reference(0, [])]}
        result = module.evaluate(self.metadata, [prediction(0, [])], empty, 0.5)
        self.assertIsNone(result["detection"]["recall"])
        self.assertIsNone(result["ocr_matched_only"]["cer"])
        self.truth["frames"][0]["lines"][1]["truth_id"] = "a"
        with self.assertRaisesRegex(ValueError, "unique"):
            module.evaluate(self.metadata, self.frames, self.truth, 0.5)

    def test_cli_template_and_output_overwrite_protection(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            pred, truth = root / "pred.jsonl", root / "truth.json"
            pred.write_text("\n".join(json.dumps(x) for x in [self.metadata, *self.frames, {"type": "summary", "frames": 3}]), encoding="utf-8")
            args = [sys.executable, str(PATH), "template", str(pred), str(truth)]
            subprocess.run(args, check=True, capture_output=True)
            saved = truth.read_bytes()
            self.assertNotEqual(subprocess.run(args, capture_output=True).returncode, 0)
            self.assertEqual(truth.read_bytes(), saved)
            run = subprocess.run([sys.executable, str(PATH), "evaluate", str(pred), str(truth)], capture_output=True)
            self.assertNotEqual(run.returncode, 0)
            truth.write_text(json.dumps(self.truth), encoding="utf-8")
            run = subprocess.run([sys.executable, str(PATH), "evaluate", str(pred), str(truth)], capture_output=True, check=True)
            self.assertEqual(json.loads(run.stdout)["detection"]["missed"], 1)


if __name__ == "__main__":
    unittest.main()
