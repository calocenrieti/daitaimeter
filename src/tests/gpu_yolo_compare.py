"""Compare CPU YOLO against D3D12 preprocessing and DirectML GPU tensor input."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'src' / 'ocr'))
from ep_smoke import compare_detections, detector_input, run


def print_unmatched(reference, result):
    left = reference.reshape(-1, 6)
    right = result.reshape(-1, 6)
    def iou(a, b):
        intersection = max(0., min(a[2], b[2]) - max(a[0], b[0])) * max(0., min(a[3], b[3]) - max(a[1], b[1]))
        union = max(0., (a[2] - a[0]) * (a[3] - a[1])) + max(0., (b[2] - b[0]) * (b[3] - b[1])) - intersection
        return float(intersection / union) if union > 0 else 0.
    candidates = sorted(((iou(a, b), i, j) for i, a in enumerate(left) for j, b in enumerate(right)
                         if a[4] >= .25 and b[4] >= .25 and a[5] == b[5] and iou(a, b) >= .9), reverse=True)
    matched_left, matched_right = set(), set()
    for _, i, j in candidates:
        if i not in matched_left and j not in matched_right:
            matched_left.add(i)
            matched_right.add(j)
    for label, rows, other, matched in [('CPU', left, right, matched_left), ('GPU', right, left, matched_right)]:
        for index, row in enumerate(rows):
            if row[4] < .25 or index in matched:
                continue
            same_class = [candidate for candidate in other if candidate[5] == row[5]]
            best = max(same_class, key=lambda candidate: iou(row, candidate), default=None)
            detail = f'closest IoU={iou(row, best):.4f}, confidence={best[4]:.6f}' if best is not None else 'no same-class candidate'
            print(f'  unmatched {label}: class={int(row[5])}, confidence={row[4]:.6f}; {detail}', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('images', nargs='+', type=Path)
    parser.add_argument('--adapter', type=int, default=0, help='DXGI adapter index')
    parser.add_argument('--gpu-probe', type=Path, default=ROOT / 'x64' / 'Release' / 'gpu_yolo_probe' / 'gpu_yolo_probe.exe')
    parser.add_argument('--cpu-probe', type=Path, default=ROOT / 'x64' / 'Release' / 'ep_probe' / 'ep_probe.exe')
    parser.add_argument('--model', type=Path, default=ROOT / 'model' / 'best_fp16.onnx')
    args = parser.parse_args()
    if args.adapter < 0:
        parser.error('adapter must be non-negative')
    differences = False
    with tempfile.TemporaryDirectory(prefix='ff14_gpu_yolo_') as temporary:
        folder = Path(temporary)
        for index, image_path in enumerate(args.images):
            image = cv2.imdecode(np.fromfile(image_path, dtype=np.uint8), cv2.IMREAD_COLOR)
            if image is None:
                raise ValueError(f'Cannot read image: {image_path}')
            height, width = image.shape[:2]
            rgba = cv2.cvtColor(image, cv2.COLOR_BGR2RGBA)
            raw_path = folder / f'{index}.rgba'
            gpu_path = folder / f'{index}.f32'
            tensor_path = folder / f'{index}_tensor.f32'
            rgba.tofile(raw_path)
            print(f'\nImage {index + 1}: {image_path.name}, {width}x{height}', flush=True)
            command = [str(args.gpu_probe.resolve()), str(raw_path), str(width), str(height),
                       str(args.model.resolve()), str(gpu_path), str(args.adapter), str(tensor_path)]
            subprocess.run(command, check=True)
            gpu = np.fromfile(gpu_path, dtype=np.float32)
            gpu_input = np.fromfile(tensor_path, dtype=np.float32).reshape(1, 3, 640, 640)
            cpu_input, _ = detector_input(image)
            delta = np.abs(cpu_input - gpu_input)
            print(f'Input: max difference={delta.max():.8f}, differing values (>1e-6)={np.count_nonzero(delta > 1e-6)}', flush=True)
            cpu = run(args.cpu_probe.resolve(), 'cpu', args.model.resolve(), cpu_input, folder, f'original{index}')
            cpu_same = run(args.cpu_probe.resolve(), 'cpu', args.model.resolve(), gpu_input, folder, f'same_input{index}')
            dml_same = run(args.cpu_probe.resolve(), 'dml', args.model.resolve(), gpu_input, folder, f'dml_input{index}')
            if any(values.size != 1800 or not np.isfinite(values).all() for values in (gpu, cpu, cpu_same, dml_same)):
                raise ValueError('Invalid YOLO output')
            for label, reference in [('OpenCV CPU vs GPU', cpu), ('same input CPU vs GPU', cpu_same),
                                     ('same input DirectML CPU buffer vs GPU buffer', dml_same)]:
                count_cpu, count_gpu, matched, min_iou = compare_detections(reference, gpu)
                print(f'{label}: confidence >= 0.25, same class, IoU >= 0.90: CPU={count_cpu}, GPU={count_gpu}, '
                      f'matched={matched}, minimum IoU={min_iou}', flush=True)
                if not count_cpu or matched != count_cpu or matched != count_gpu:
                    print_unmatched(reference, gpu)
                    differences = True
    if differences:
        raise RuntimeError('YOLO detections differ under the smoke-test criteria')


if __name__ == '__main__':
    main()
