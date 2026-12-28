import json
import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
RUNNER = ROOT / "src" / "ocr" / "video_ocr.py"
WORKER = ROOT / "x64" / "Release" / "ocr_sample" / "video_worker.exe"
MODELS = ROOT / "model"
VIDEO = ROOT / "sample" / "wol_20261128110751294.mp4"
IMAGE = ROOT / "sample" / "image.png"


class VideoOcrTests(unittest.TestCase):
    def test_video_modes_and_failure_reporting(self):
        with tempfile.TemporaryDirectory(prefix="video_ocr_") as directory:
            folder = pathlib.Path(directory) / "日本語"
            folder.mkdir()
            results = {}
            for mode in ("baseline", "tracked"):
                output = folder / (mode + ".jsonl")
                run = subprocess.run([sys.executable, str(RUNNER), str(VIDEO), str(output), "--mode", mode,
                                      "--stride", "1", "--max-frames", "3"], capture_output=True, text=True, encoding="utf-8")
                self.assertEqual(run.returncode, 0, run.stderr)
                data = [json.loads(line) for line in output.read_text(encoding="utf-8").splitlines()]
                self.assertEqual(data[0]["mode"], mode)
                self.assertRegex(data[0]["source_sha256"], r"^[0-9a-f]{64}$")
                self.assertEqual(data[-1]["frames"], 3)
                frames = data[1:-1]
                self.assertEqual([frame["frame"] for frame in frames], [0, 1, 2])
                self.assertAlmostEqual(frames[1]["time_seconds"], 1 / 60, places=5)
                self.assertEqual(frames[0]["recognition_count"], len(frames[0]["lines"]))
                results[mode] = frames
            baseline, tracked = results["baseline"], results["tracked"]
            self.assertEqual([line["text"] for line in baseline[0]["lines"]],
                             [line["text"] for line in tracked[0]["lines"]])
            self.assertLess(tracked[1]["recognition_count"], baseline[1]["recognition_count"])
            self.assertEqual([line["track_id"] for line in tracked[0]["lines"]],
                             [line["track_id"] for line in tracked[1]["lines"]])
            self.assertLess(sum(frame["recognition_count"] for frame in tracked),
                            sum(frame["recognition_count"] for frame in baseline))
            existing = folder / "baseline.jsonl"
            original = existing.read_bytes()
            run = subprocess.run([sys.executable, str(RUNNER), str(VIDEO), str(existing), "--max-frames", "1"], capture_output=True)
            self.assertNotEqual(run.returncode, 0)
            self.assertEqual(existing.read_bytes(), original)
            output = folder / "missing.jsonl"
            run = subprocess.run([sys.executable, str(RUNNER), str(VIDEO), str(output), "--worker", str(folder / "missing.exe"),
                                  "--max-frames", "1"], capture_output=True)
            self.assertNotEqual(run.returncode, 0)
            self.assertFalse(output.exists())

    def test_shift_and_empty_frame(self):
        width, height = 482, 345
        original = subprocess.run(["ffmpeg", "-v", "error", "-i", str(IMAGE), "-frames:v", "1", "-f", "rawvideo",
                                   "-pix_fmt", "bgr24", "pipe:1"], capture_output=True, check=True).stdout
        self.assertEqual(len(original), width * height * 3)
        row = width * 3
        shifted = original[6 * row:] + bytes(6 * row)
        duplicate = bytearray(len(original))
        fragment = original[30 * row:50 * row]
        duplicate[40 * row:60 * row] = fragment
        duplicate[80 * row:100 * row] = fragment
        worker = subprocess.Popen([str(WORKER), str(MODELS), str(width), str(height), "tracked"],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.assertEqual(json.loads(worker.stdout.readline()), {"ready": True})
        frames = []
        samples = ((original, 0.0), (original, 1 / 60), (shifted, 2 / 60),
                   (shifted, 3.1), (bytes(len(original)), 3.2), (duplicate, 3.3), (duplicate, 3.4))
        for index, (image, timestamp) in enumerate(samples):
            worker.stdin.write(struct.pack("<Qd", index, timestamp))
            worker.stdin.write(image)
            worker.stdin.flush()
            frames.append(json.loads(worker.stdout.readline()))
        worker.stdin.close()
        worker.wait(timeout=30)
        error = worker.stderr.read().decode(errors="replace")
        worker.stdout.close()
        worker.stderr.close()
        self.assertEqual(worker.returncode, 0, error)
        first, second, moved, rerecognized, empty, repeated, repeated_again = frames
        self.assertGreater(len(first["lines"]), 10)
        self.assertEqual(second["recognition_count"], 0)
        self.assertAlmostEqual(moved["scroll_y"], -6, delta=3)
        self.assertGreaterEqual(len(set(line["track_id"] for line in second["lines"]) &
                                    set(line["track_id"] for line in moved["lines"])), 8)
        self.assertGreater(rerecognized["recognition_count"], 0)
        self.assertTrue(any(line["ambiguous"] for line in rerecognized["lines"]))
        self.assertTrue(any(candidate["observations"] >= 2 for line in rerecognized["lines"]
                            for candidate in line["candidates"]))
        self.assertEqual(empty["lines"], [])
        self.assertTrue(empty["possible_missed_lines"])
        self.assertEqual(set(empty["lost_ids"]), set(line["track_id"] for line in rerecognized["lines"]))
        duplicates = [line for line in repeated["lines"] if "59720" in line["text"]]
        self.assertEqual(len(duplicates), 2)
        self.assertNotEqual(duplicates[0]["track_id"], duplicates[1]["track_id"])
        again = {line["track_id"] for line in repeated_again["lines"] if "59720" in line["text"]}
        self.assertEqual(again, {line["track_id"] for line in duplicates})


if __name__ == "__main__":
    unittest.main()
