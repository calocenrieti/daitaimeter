"""Compare CPU and DirectML inference on the same real image; not a zero-copy test."""
import argparse
import math
from pathlib import Path
import subprocess
import tempfile

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]


def run(probe, mode, model, tensor, folder, tag):
    input_path = folder / f'{tag}_{mode}_input.f32'
    output_path = folder / f'{tag}_{mode}_output.f32'
    np.ascontiguousarray(tensor, dtype=np.float32).tofile(input_path)
    command = [str(probe), mode, str(model), str(input_path), str(output_path),
               *map(str, tensor.shape[1:])]
    result = subprocess.run(command, capture_output=True, text=True, encoding='utf-8', errors='replace')
    print(f'\n--- {tag}: {mode} ---', flush=True)
    print(result.stdout, end='', flush=True)
    if result.stderr:
        print(result.stderr, end='', flush=True)
    if result.returncode:
        raise RuntimeError(f'{tag} {mode} failed (exit {result.returncode})')
    output = np.fromfile(output_path, dtype=np.float32)
    if not output.size or not np.isfinite(output).all():
        raise ValueError(f'{tag} {mode} output is empty or non-finite')
    return output


def detector_input(image):
    height, width = image.shape[:2]
    scale = min(640 / width, 640 / height)
    nw, nh = round(width * scale), round(height * scale)
    left, top = (640 - nw) // 2, (640 - nh) // 2
    padded = cv2.copyMakeBorder(cv2.resize(image, (nw, nh)), top, 640 - nh - top,
                                left, 640 - nw - left, cv2.BORDER_CONSTANT, value=(114, 114, 114))
    return np.ascontiguousarray(padded[:, :, ::-1].transpose(2, 0, 1)[None], dtype=np.float32) / 255, (scale, left, top)


def recognition_input(image, output, transform):
    scale, left, top = transform
    detections = output.reshape(300, 6)
    candidates = [d for d in detections if d[4] >= .25 and d[5] == 0]
    if not candidates:
        raise ValueError('CPU detector found no text region for recognition test')
    d = max(candidates, key=lambda a: (a[2] - a[0]) * (a[3] - a[1]))
    h, w = image.shape[:2]
    x1, y1 = max(0., (float(d[0]) - left) / scale - 1), max(0., (float(d[1]) - top) / scale - 1)
    x2, y2 = min(w - 1., (float(d[2]) - left) / scale + 1), min(h - 1., (float(d[3]) - top) / scale + 1)
    width, height = int(x2 - x1), int(y2 - y1)
    if width < 2 or height < 2:
        raise ValueError('Detector produced an invalid OCR crop')
    source = np.float32([[x1, y1], [x2, y1], [x2, y2], [x1, y2]])
    target = np.float32([[0, 0], [width - 1, 0], [width - 1, height - 1], [0, height - 1]])
    crop = cv2.warpPerspective(image, cv2.getPerspectiveTransform(source, target), (width, height),
                               flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
    if height >= width * 1.5:
        crop = cv2.rotate(crop, cv2.ROTATE_90_COUNTERCLOCKWISE)
    resized_width = math.ceil(48 * crop.shape[1] / crop.shape[0])
    input_width = max(320, resized_width)
    if input_width > 3200:
        raise ValueError('OCR crop width exceeds supported limit')
    resized = cv2.resize(crop, (resized_width, 48)).astype(np.float32)
    tensor = np.zeros((1, 3, 48, input_width), dtype=np.float32)
    tensor[0, :, :, :resized_width] = ((resized / 255 - .5) * 2).transpose(2, 0, 1)
    print(f'OCR crop in source image: [{x1:.1f}, {y1:.1f}, {x2:.1f}, {y2:.1f}]', flush=True)
    return tensor


def decode(output, dictionary):
    if output.size % len(dictionary):
        raise ValueError('OCR output shape does not match dictionary')
    steps = output.reshape(-1, len(dictionary))
    indices = steps.argmax(axis=1)
    result = []
    previous = -1
    for index in indices:
        index = int(index)
        if index and index != previous:
            result.append(dictionary[index])
        previous = index
    return ''.join(result)


def compare_detections(cpu, gpu, threshold=.25, min_iou=.9):
    left = cpu.reshape(-1, 6)
    right = gpu.reshape(-1, 6)
    left = left[left[:, 4] >= threshold]
    right = right[right[:, 4] >= threshold]
    candidates = []
    for i, a in enumerate(left):
        for j, b in enumerate(right):
            if a[5] != b[5]:
                continue
            intersection = max(0., min(a[2], b[2]) - max(a[0], b[0])) * max(0., min(a[3], b[3]) - max(a[1], b[1]))
            area_a = max(0., a[2] - a[0]) * max(0., a[3] - a[1])
            area_b = max(0., b[2] - b[0]) * max(0., b[3] - b[1])
            union = area_a + area_b - intersection
            iou = intersection / union if union > 0 else 0.
            if iou >= min_iou:
                candidates.append((float(iou), i, j))
    matched_left, matched_right, ious = set(), set(), []
    for iou, i, j in sorted(candidates, reverse=True):
        if i not in matched_left and j not in matched_right:
            matched_left.add(i)
            matched_right.add(j)
            ious.append(iou)
    return len(left), len(right), len(ious), min(ious) if ious else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('--probe', type=Path, default=ROOT / 'x64' / 'Release' / 'ep_probe' / 'ep_probe.exe')
    parser.add_argument('--mode', choices=('dml', 'auto', 'auto-install'), default='dml',
                        help='auto-install may download execution providers')
    args = parser.parse_args()
    image = cv2.imdecode(np.fromfile(args.image, dtype=np.uint8), cv2.IMREAD_COLOR)
    if image is None:
        raise ValueError('Cannot read input image')
    dictionary = [''] + (ROOT / 'model' / 'ppocrv6_dict.txt').read_text(encoding='utf-8').splitlines() + [' ']
    if len(dictionary) != 18710:
        raise ValueError('Unexpected dictionary size')
    probe = args.probe.resolve()
    with tempfile.TemporaryDirectory(prefix='ff14_ep_smoke_') as temporary:
        folder = Path(temporary)
        tensor, transform = detector_input(image)
        detector = ROOT / 'model' / 'best_fp16.onnx'
        cpu = run(probe, 'cpu', detector, tensor, folder, 'yolo')
        gpu = run(probe, args.mode, detector, tensor, folder, 'yolo')
        if cpu.size != 1800 or gpu.size != 1800:
            raise ValueError('Unexpected YOLO output size')
        cpu_count, gpu_count, matched, min_iou = compare_detections(cpu, gpu)
        print(f'YOLO confidence >= 0.25, same class and IoU >= 0.90: CPU={cpu_count}, selected={gpu_count}, '
              f'greedy matches={matched}, minimum matched IoU={min_iou}', flush=True)
        if matched != cpu_count or matched != gpu_count:
            raise RuntimeError('YOLO CPU/selected EP detections differ under the smoke-test matching criteria')
        rec_tensor = recognition_input(image, cpu, transform)
        recognizer = ROOT / 'model' / 'PP-OCRv6_small_rec_fp16.onnx'
        cpu_rec = run(probe, 'cpu', recognizer, rec_tensor, folder, 'rec')
        gpu_rec = run(probe, args.mode, recognizer, rec_tensor, folder, 'rec')
        if cpu_rec.size != gpu_rec.size:
            raise ValueError('CPU and selected EP OCR output sizes differ')
        cpu_text, gpu_text = decode(cpu_rec, dictionary), decode(gpu_rec, dictionary)
        print(f'OCR decoded texts equal: {cpu_text == gpu_text}; max abs diff={np.max(np.abs(cpu_rec - gpu_rec)):.6g}')
        print('OCR CPU:', cpu_text)
        print('OCR selected EP:', gpu_text)
        if cpu_text != gpu_text:
            raise RuntimeError('CPU and selected EP recognition text differs for this crop')


if __name__ == '__main__':
    main()
