import pathlib
import sys
import unittest

import numpy as np

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "session-state" / "files"))

from sample_yolo_ocr import NAMES, preprocess_rfdetr, process_frame, run_rfdetr


class InputInfo:
    name = "images"
    type = "tensor(float)"
    shape = [1, 3, 512, 512]


class OutputInfo:
    def __init__(self, name):
        self.name = name


class FakeRfdetrSession:
    def __init__(self, boxes, logits):
        self.boxes = boxes
        self.logits = logits
        self.input = None

    def get_inputs(self):
        return [InputInfo()]

    def get_outputs(self):
        return [OutputInfo("dets"), OutputInfo("labels")]

    def run(self, output_names, inputs):
        if output_names != ["dets", "labels"]:
            raise AssertionError(output_names)
        self.input = inputs["images"]
        return self.boxes, self.logits


def fake_session():
    boxes = np.array([[[0.5, 0.5, 0.2, 0.1], [0.25, 0.25, 0.1, 0.1]]], dtype=np.float32)
    logits = np.full((1, 2, len(NAMES) + 1), -20, dtype=np.float32)
    logits[0, 0, 0] = 4
    logits[0, 0, -1] = 10
    logits[0, 1, 8] = 5
    return FakeRfdetrSession(boxes, logits)


class RfdetrAdapterTests(unittest.TestCase):
    def test_preprocessing_matches_fixed_resolution_training_layout(self):
        image = np.zeros((344, 482, 3), dtype=np.uint8)
        image[:] = (0, 0, 255)
        tensor = preprocess_rfdetr(image, 512, 512)
        self.assertEqual(tensor.shape, (1, 3, 512, 512))
        self.assertEqual(tensor.dtype, np.float32)
        np.testing.assert_allclose(tensor[0, :, 100, 100], [(1 - .485) / .229, (0 - .456) / .224,
                                                              (0 - .406) / .225], rtol=1e-6)
        self.assertTrue(np.all(tensor[0, :, 344:, :] == 0))
        self.assertTrue(np.all(tensor[0, :, :, 482:] == 0))

    def test_decodes_boxes_scores_and_background_in_original_image_coordinates(self):
        image = np.zeros((344, 482, 3), dtype=np.uint8)
        detector = fake_session()
        detections = run_rfdetr(image, detector, .25)
        self.assertEqual(detector.input.shape, (1, 3, 512, 512))
        self.assertEqual(len(detections), 2)
        by_class = {int(detection[5]): detection for detection in detections}
        self.assertAlmostEqual(float(by_class[0][4]), 1 / (1 + np.exp(-4)), places=6)
        np.testing.assert_allclose(by_class[0][:4], [192.8, 154.8, 289.2, 189.2], atol=1e-4)
        self.assertEqual(int(by_class[8][5]), 8)

    def test_rfdetr_flows_through_shared_detection_postprocessing(self):
        image = np.zeros((344, 482, 3), dtype=np.uint8)
        result = process_frame(image, fake_session(), None, [], True, .99, 1,
                               detector_type="rfdetr")
        self.assertEqual(result["class_counts"], {8: 1})
        item = result["unassigned_detections"][0]
        self.assertEqual(item["class_name"], "icon_arrow")
        self.assertEqual(item["text"], "⇒")
        np.testing.assert_allclose(item["box"], [96.4, 68.8, 144.6, 103.2], atol=1e-4)


if __name__ == "__main__":
    unittest.main()
