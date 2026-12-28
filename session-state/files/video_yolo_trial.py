"""CPU-only YOLO or RF-DETR/OCR trial on a pre-cropped log video; row IDs are not tracker IDs."""
import argparse
import hashlib
import json
import math
import os
import pathlib
import subprocess
import tempfile
import time

import numpy as np
import onnxruntime as ort

from sample_yolo_ocr import ROOT, process_frame, rfdetr_input_shape
from video_tracking import Tracker


def digest(path):
    value = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            value.update(chunk)
    return value.hexdigest()


def read_exact(stream, size):
    chunks = []
    while size:
        data = stream.read(size)
        if not data:
            raise RuntimeError(f'Decoder ended early: {size} bytes missing')
        chunks.append(data)
        size -= len(data)
    return b''.join(chunks)


def run(args):
    video, output = args.video.resolve(), args.output.resolve()
    if video == output or output.exists():
        raise ValueError('Output must be a new path distinct from the video')
    if not output.parent.is_dir():
        raise ValueError('Output directory does not exist')
    probe = subprocess.run([args.ffprobe, '-v', 'error', '-select_streams', 'v:0',
                            '-show_entries', 'stream=width,height:frame=best_effort_timestamp_time',
                            '-of', 'json', str(video)], capture_output=True, check=True)
    meta = json.loads(probe.stdout)
    if len(meta['streams']) != 1 or not meta['frames']:
        raise ValueError('Expected one video stream with decoded frame timestamps')
    width, height = meta['streams'][0]['width'], meta['streams'][0]['height']
    timestamps = [float(frame['best_effort_timestamp_time']) for frame in meta['frames']]
    if any(not math.isfinite(t) for t in timestamps) or any(b <= a for a, b in zip(timestamps, timestamps[1:])):
        raise ValueError('Frame timestamps must be finite and strictly increasing')
    selected = list(enumerate(timestamps))[::args.stride]
    if args.max_frames is not None:
        selected = selected[:args.max_frames]
    model = args.detector or ROOT / 'model' / ('best_fp16.onnx' if args.detector_type == 'yolo' else 'rfdetr.onnx')
    rec_model = args.recognizer or ROOT / 'model' / 'PP-OCRv6_small_rec.onnx'
    dictionary_path = ROOT / 'model' / 'ppocrv6_dict.txt'
    opts = ort.SessionOptions()
    opts.intra_op_num_threads = 4
    detector = ort.InferenceSession(str(model), opts, providers=['CPUExecutionProvider'])
    if args.detector_type == 'rfdetr':
        rfdetr_input_shape(detector)
    rec = ort.InferenceSession(str(rec_model), opts, providers=['CPUExecutionProvider'])
    dictionary = [''] + dictionary_path.read_text(encoding='utf-8').splitlines() + [' ']
    if len(dictionary) != 18710:
        raise ValueError('Unexpected OCR dictionary size')
    tracker = Tracker(width, height)
    command = [args.ffmpeg, '-v', 'error', '-i', str(video), '-map', '0:v:0',
               '-vf', f'select=not(mod(n\\,{args.stride}))', '-fps_mode', 'passthrough',
               '-frames:v', str(len(selected)), '-f', 'rawvideo', '-pix_fmt', 'bgr24', 'pipe:1']
    started = time.perf_counter()
    temp_path = None
    with tempfile.TemporaryFile() as errors:
        decoder = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=errors)
        try:
            with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=output.parent, delete=False) as out:
                temp_path = pathlib.Path(out.name)
                def write(value):
                    out.write(json.dumps(value, ensure_ascii=False, allow_nan=False) + '\n')
                write({'type': 'metadata', 'source': str(video), 'source_sha256': digest(video),
                       'detector_sha256': digest(model), 'detector_type': args.detector_type,
                       'recognizer_sha256': digest(rec_model), 'dictionary_sha256': digest(dictionary_path),
                       'width': width, 'height': height,
                       'stride': args.stride, 'source_start_seconds': timestamps[0],
                       'threshold': 0.25, 'dedup_iou': 0.8, 'ocr_margin': 1,
                       'ep': 'CPUExecutionProvider', 'timestamp_class_trained': None,
                       'notes': ['experimental_row_tracker_not_bytetrack', 'sampled_frames_can_miss_events',
                                 'no_ground_truth_validation', 'commits_are_provisional_experiment_only']})
                total_committed = 0
                for index, (number, timestamp) in enumerate(selected):
                    raw = read_exact(decoder.stdout, width * height * 3)
                    image = np.frombuffer(raw, dtype=np.uint8).reshape((height, width, 3))
                    result = process_frame(image, detector, rec, dictionary, True, 0.25, 1,
                                           detector_type=args.detector_type)
                    tracking = tracker.step(number, timestamp - timestamps[0], result['rows'])
                    total_committed += len(tracking['committed'])
                    write({'type': 'frame', 'frame': number, 'time_seconds': timestamp - timestamps[0],
                           'source_time_seconds': timestamp, 'source_frames_skipped': 0 if index == 0 else number - selected[index - 1][0] - 1,
                           'detection': result, **tracking})
                    if (index + 1) % 50 == 0:
                        print(f'{index + 1}/{len(selected)} frames; {total_committed} commits', flush=True)
                if decoder.stdout.read(1):
                    raise RuntimeError('Decoder returned too many frames')
                if decoder.wait() != 0:
                    errors.seek(0)
                    raise RuntimeError('Decoder failed: ' + errors.read().decode('utf-8', errors='replace'))
                number, timestamp = selected[-1]
                final = tracker.finish(number, timestamp - timestamps[0])
                total_committed += len(final)
                write({'type': 'eof', 'frame': number, 'time_seconds': timestamp - timestamps[0], 'committed': final})
                write({'type': 'summary', 'sampled_frames': len(selected), 'committed': total_committed,
                       'wall_seconds': time.perf_counter() - started,
                       'video_fully_sampled': args.stride == 1 and len(selected) == len(timestamps),
                       'sampling_truncated': selected[-1][0] != len(timestamps) - 1})
                out.flush()
                os.fsync(out.fileno())
            os.link(temp_path, output)
        finally:
            if decoder.poll() is None:
                decoder.terminate()
                decoder.wait()
            if decoder.stdout:
                decoder.stdout.close()
            if temp_path is not None:
                temp_path.unlink(missing_ok=True)
    print(f'Processed {len(selected)} frames in {time.perf_counter() - started:.2f}s: {output}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('video', type=pathlib.Path)
    parser.add_argument('output', type=pathlib.Path)
    parser.add_argument('--stride', type=int, default=6)
    parser.add_argument('--max-frames', type=int)
    parser.add_argument('--detector-type', choices=('yolo', 'rfdetr'), default='yolo')
    parser.add_argument('--detector', type=pathlib.Path,
                        help='Detector ONNX path; RF-DETR defaults to model/rfdetr.onnx')
    parser.add_argument('--recognizer', type=pathlib.Path,
                        help='Recognizer ONNX path; defaults to model/PP-OCRv6_small_rec.onnx')
    parser.add_argument('--ffmpeg', default='ffmpeg')
    parser.add_argument('--ffprobe', default='ffprobe')
    args = parser.parse_args()
    if args.stride < 1 or (args.max_frames is not None and args.max_frames < 1):
        parser.error('stride and max-frames must be positive')
    run(args)


if __name__ == '__main__':
    main()
