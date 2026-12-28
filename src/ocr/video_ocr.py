import argparse
import hashlib
import json
import math
import os
import pathlib
import struct
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
DEFAULT_WORKER = ROOT / "x64" / "Release" / "ocr_sample" / "video_worker.exe"


def read_exact(stream, count):
    chunks = []
    remaining = count
    while remaining:
        data = stream.read(remaining)
        if not data:
            raise RuntimeError(f"Video decoder ended early ({remaining} bytes missing)")
        chunks.append(data)
        remaining -= len(data)
    return b"".join(chunks)


def run(args):
    video, output = args.video.resolve(), args.output.resolve()
    if video == output:
        raise ValueError("Video and output paths must be different")
    if output.exists():
        raise FileExistsError(f"Output already exists: {output}")
    digest = hashlib.sha256()
    with video.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    probe = subprocess.run([args.ffprobe, "-v", "error", "-select_streams", "v:0",
                            "-show_entries", "stream=width,height:frame=best_effort_timestamp_time",
                            "-of", "json", str(video)], capture_output=True, check=True)
    metadata = json.loads(probe.stdout)
    streams = metadata.get("streams", [])
    if len(streams) != 1:
        raise ValueError("Expected one selected video stream")
    width, height = streams[0]["width"], streams[0]["height"]
    frames = metadata.get("frames", [])
    if not frames:
        raise ValueError("Video contains no decoded frames")
    timestamps = [float(frame["best_effort_timestamp_time"]) for frame in frames]
    if any(not math.isfinite(t) for t in timestamps) or any(b <= a for a, b in zip(timestamps, timestamps[1:])):
        raise ValueError("Video frame timestamps must be finite and strictly increasing")
    selected = list(enumerate(timestamps))[::args.stride]
    if args.max_frames is not None:
        selected = selected[:args.max_frames]
    decoder_command = [args.ffmpeg, "-v", "error", "-i", str(video), "-map", "0:v:0",
                       "-vf", f"select=not(mod(n\\,{args.stride}))", "-fps_mode", "passthrough"]
    if args.max_frames is not None:
        decoder_command += ["-frames:v", str(args.max_frames)]
    decoder_command += ["-f", "rawvideo", "-pix_fmt", "bgr24", "pipe:1"]
    worker_command = [str(args.worker), str(args.models), str(width), str(height), args.mode]
    start = time.perf_counter()
    with tempfile.TemporaryFile() as decoder_errors, tempfile.TemporaryFile() as worker_errors:
        decoder = subprocess.Popen(decoder_command, stdout=subprocess.PIPE, stderr=decoder_errors)
        worker = None
        temp_path = None
        try:
            worker = subprocess.Popen(worker_command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=worker_errors)
            ready = worker.stdout.readline()
            if not ready or json.loads(ready) != {"ready": True}:
                raise RuntimeError("OCR worker failed to initialize")
            with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=output.parent, delete=False) as temp:
                temp_path = pathlib.Path(temp.name)
                try:
                    temp.write(json.dumps({"type": "metadata", "mode": args.mode, "width": width, "height": height,
                                           "stride": args.stride, "source_start_seconds": timestamps[0],
                                           "source_sha256": digest.hexdigest(),
                                           "sampled_frames": len(selected)}, ensure_ascii=False) + "\n")
                    for number, timestamp in selected:
                        frame = read_exact(decoder.stdout, width * height * 3)
                        worker.stdin.write(struct.pack("<Qd", number, timestamp - timestamps[0]))
                        worker.stdin.write(frame)
                        worker.stdin.flush()
                        line = worker.stdout.readline()
                        if not line:
                            raise RuntimeError(f"OCR worker stopped at frame {number}")
                        result = json.loads(line)
                        if result["frame"] != number:
                            raise RuntimeError("OCR worker frame sequence mismatch")
                        result["type"] = "frame"
                        result["source_time_seconds"] = timestamp
                        result["source_frames_skipped"] = min(args.stride - 1, number)
                        if args.mode == "tracked" and result["source_frames_skipped"]:
                            result["possible_missed_lines"] = True
                        temp.write(json.dumps(result, ensure_ascii=False) + "\n")
                    if decoder.stdout.read(1):
                        raise RuntimeError("Decoder returned more frames than the timestamp list")
                    worker.stdin.close()
                    if worker.wait() != 0:
                        raise RuntimeError("OCR worker failed")
                    if decoder.wait() != 0:
                        raise RuntimeError("Video decoder failed")
                    temp.write(json.dumps({"type": "summary", "frames": len(selected),
                                           "wall_seconds": time.perf_counter() - start}) + "\n")
                    temp.flush()
                    os.fsync(temp.fileno())
                finally:
                    temp.flush()
            os.link(temp_path, output)
        except (OSError, RuntimeError, ValueError, json.JSONDecodeError, KeyError) as error:
            for process in (decoder, worker):
                if process is not None and process.poll() is None:
                    process.terminate()
                    process.wait()
            decoder_errors.seek(0)
            worker_errors.seek(0)
            detail = (decoder_errors.read() + worker_errors.read()).decode("utf-8", errors="replace").strip()
            raise RuntimeError(f"{error}\n{detail}" if detail else str(error)) from error
        finally:
            for process in (decoder, worker):
                if process is not None and process.poll() is None:
                    process.terminate()
                    process.wait()
            if temp_path is not None:
                temp_path.unlink(missing_ok=True)
    print(f"Processed {len(selected)} frames in {time.perf_counter() - start:.2f} s: {output}")


def main():
    parser = argparse.ArgumentParser(description="Run PP-OCRv6 on sampled video frames")
    parser.add_argument("video", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    parser.add_argument("--mode", choices=("baseline", "tracked"), default="tracked")
    parser.add_argument("--stride", type=int, default=30, help="Process every Nth source frame")
    parser.add_argument("--max-frames", type=int)
    parser.add_argument("--models", type=pathlib.Path, default=ROOT / "model")
    parser.add_argument("--worker", type=pathlib.Path, default=DEFAULT_WORKER)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    args = parser.parse_args()
    if args.stride < 1 or (args.max_frames is not None and args.max_frames < 1):
        parser.error("--stride and --max-frames must be positive")
    try:
        run(args)
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        print(f"Video OCR failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
