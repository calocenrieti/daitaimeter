import argparse
import collections
import json
import math
import pathlib
import time

import cv2
import numpy as np
import onnxruntime as ort
from PIL import Image

from wrap_rules import wrap_reasons

ROOT = pathlib.Path(__file__).resolve().parents[2]
SAMPLES = ROOT / 'session-state' / 'files' / 'annotation_frames'
OUTPUT = ROOT / 'session-state' / 'files' / 'yolo_ocr_samples'
NAMES = ['text_segment', 'icon_phys', 'icon_mag', 'icon_spec', 'icon_server',
         'icon_buff', 'icon_debuff', 'icon_pop', 'icon_arrow', 'timestamp', 'icon_hq']
TOKENS = {1: '[PHYS]', 2: '[MAG]', 3: '[SPEC]', 4: '@', 5: '[BUFF]',
          6: '[DEBUFF]', 7: '[POP]', 8: '⇒', 9: '[TIMESTAMP?]', 10: '[HQ]'}


def recognizer(session, image, box, dictionary):
    x1, y1, x2, y2 = box
    width, height = int(x2 - x1), int(y2 - y1)
    if width < 2 or height < 2:
        raise ValueError(f'Text box is too small: {box}')
    source = np.float32([[x1, y1], [x2, y1], [x2, y2], [x1, y2]])
    target = np.float32([[0, 0], [width - 1, 0], [width - 1, height - 1], [0, height - 1]])
    crop = cv2.warpPerspective(image, cv2.getPerspectiveTransform(source, target), (width, height),
                               flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
    if height >= width * 1.5:
        crop = cv2.rotate(crop, cv2.ROTATE_90_COUNTERCLOCKWISE)
    resized_width = math.ceil(48 * crop.shape[1] / crop.shape[0])
    input_width = max(320, resized_width)
    if input_width > 3200:
        raise ValueError(f'Recognition crop width exceeds 3200: {box}')
    resized = cv2.resize(crop, (resized_width, 48)).astype(np.float32)
    tensor = np.zeros((1, 3, 48, input_width), dtype=np.float32)
    tensor[0, :, :, :resized_width] = ((resized / 255.0 - 0.5) * 2).transpose(2, 0, 1)
    probabilities = session.run(None, {session.get_inputs()[0].name: tensor})[0]
    if len(probabilities.shape) != 3 or probabilities.shape[0] != 1 or probabilities.shape[2] != len(dictionary):
        raise ValueError(f'Unexpected recognizer output: {probabilities.shape}')
    text, scores, previous = [], [], -1
    for step in probabilities[0]:
        index = int(np.argmax(step))
        if index != 0 and index != previous:
            text.append(dictionary[index])
            scores.append(float(step[index]))
        previous = index
    return ''.join(text), sum(scores) / len(scores) if scores else 0.0


def overlap(a, b):
    x1, y1 = max(a[0], b[0]), max(a[1], b[1])
    x2, y2 = min(a[2], b[2]), min(a[3], b[3])
    area = max(0, x2 - x1) * max(0, y2 - y1)
    return area / ((a[2] - a[0]) * (a[3] - a[1]) + (b[2] - b[0]) * (b[3] - b[1]) - area)


def rfdetr_input_shape(detector):
    inputs = detector.get_inputs()
    if len(inputs) != 1 or inputs[0].type != 'tensor(float)':
        raise ValueError('RF-DETR expects one float32 image input')
    shape = inputs[0].shape
    if (len(shape) != 4 or shape[:2] != [1, 3]
            or not all(isinstance(size, int) and size > 0 for size in shape[2:])):
        raise ValueError(f'RF-DETR expects a fixed [1, 3, H, W] input, got {shape}')
    if {output.name for output in detector.get_outputs()} != {'dets', 'labels'}:
        raise ValueError('RF-DETR expects ONNX outputs named dets and labels')
    return inputs[0], shape[2], shape[3]


def preprocess_rfdetr(image, height, width):
    source_height, source_width = image.shape[:2]
    scale = min(1.0, height / source_height, width / source_width)
    resized_height = max(1, round(source_height * scale))
    resized_width = max(1, round(source_width * scale))
    rgb = cv2.cvtColor(image, cv2.COLOR_BGR2RGB)
    resized = Image.fromarray(rgb).resize((resized_width, resized_height), Image.Resampling.BILINEAR)
    pixels = np.asarray(resized, dtype=np.float32) / 255.0
    mean = np.array([0.485, 0.456, 0.406], dtype=np.float32)
    std = np.array([0.229, 0.224, 0.225], dtype=np.float32)
    normalized = (pixels - mean) / std
    tensor = np.zeros((1, 3, height, width), dtype=np.float32)
    tensor[0, :, :resized_height, :resized_width] = normalized.transpose(2, 0, 1)
    return tensor


def run_rfdetr(image, detector, threshold):
    input_info, height, width = rfdetr_input_shape(detector)
    boxes, logits = detector.run(['dets', 'labels'], {
        input_info.name: preprocess_rfdetr(image, height, width),
    })
    if (boxes.ndim != 3 or boxes.shape[0] != 1 or boxes.shape[2] != 4
            or logits.shape != (1, boxes.shape[1], len(NAMES) + 1)):
        raise ValueError(f'Invalid RF-DETR outputs: dets={boxes.shape}, labels={logits.shape}')
    if not np.isfinite(boxes).all() or not np.isfinite(logits).all():
        raise ValueError('RF-DETR returned non-finite boxes or logits')
    probabilities = 1.0 / (1.0 + np.exp(-np.clip(logits[0], -80, 80)))
    flat_scores = probabilities.reshape(-1)
    order = np.argsort(-flat_scores, kind='stable')[:300]
    source_height, source_width = image.shape[:2]
    detections = []
    for flat_index in order:
        query, cls = divmod(int(flat_index), logits.shape[2])
        confidence = flat_scores[flat_index]
        if confidence < threshold:
            break
        if cls == len(NAMES):
            continue
        cx, cy, box_width, box_height = boxes[0, query]
        x1 = (cx - box_width / 2) * source_width
        y1 = (cy - box_height / 2) * source_height
        x2 = (cx + box_width / 2) * source_width
        y2 = (cy + box_height / 2) * source_height
        detections.append([x1, y1, x2, y2, confidence, cls])
    return detections


def process_frame(image, detector, rec, dictionary, dedupe, threshold, margin, ocr_threshold=0, icon_threshold=None,
                  detector_type='yolo'):
    h, w = image.shape[:2]
    if detector_type == 'rfdetr':
        raw_detections = run_rfdetr(
            image, detector, min(threshold, icon_threshold if icon_threshold is not None else threshold)
        )
        scale, left, top = 1.0, 0, 0
    elif detector_type == 'yolo':
        scale = min(640 / w, 640 / h)
        nw, nh = round(w * scale), round(h * scale)
        left, top = (640 - nw) // 2, (640 - nh) // 2
        padded = cv2.copyMakeBorder(cv2.resize(image, (nw, nh)), top, 640 - nh - top,
                                    left, 640 - nw - left, cv2.BORDER_CONSTANT, value=(114, 114, 114))
        tensor = np.ascontiguousarray(padded[:, :, ::-1].transpose(2, 0, 1)[None], dtype=np.float32) / 255
        result = detector.run(None, {detector.get_inputs()[0].name: tensor})[0]
        if result.shape != (1, 300, 6) or not np.isfinite(result).all():
            raise ValueError(f'Invalid YOLO detector output: {result.shape}')
        raw_detections = result[0]
    else:
        raise ValueError(f'Unknown detector type: {detector_type}')

    detections = []
    for x1, y1, x2, y2, confidence, raw_class in raw_detections:
        if confidence < min(threshold, icon_threshold if icon_threshold is not None else threshold):
            continue
        cls = int(raw_class)
        if raw_class != cls or not 0 <= cls < len(NAMES):
            raise ValueError(f'Unexpected class id: {raw_class}')
        class_threshold = threshold if cls == 0 or icon_threshold is None else icon_threshold
        if confidence < class_threshold:
            continue
        box = [max(0., min(float((x1 - left) / scale), w - 1.)),
               max(0., min(float((y1 - top) / scale), h - 1.)),
               max(0., min(float((x2 - left) / scale), w - 1.)),
               max(0., min(float((y2 - top) / scale), h - 1.))]
        if box[2] - box[0] < 2 or box[3] - box[1] < 2:
            continue
        detections.append({'class_id': cls, 'class_name': NAMES[cls], 'box': box,
                           'det_confidence': float(confidence)})
    original_count = len(detections)
    if dedupe:
        kept = []
        for item in sorted(detections, key=lambda d: d['det_confidence'], reverse=True):
            if not any(item['class_id'] == other['class_id'] and overlap(item['box'], other['box']) >= 0.8 for other in kept):
                kept.append(item)
        detections = kept
    suppressed_count = original_count - len(detections)
    for d in detections:
        cls = d['class_id']
        if cls == 0:
            x1, y1, x2, y2 = d['box']
            d['ocr_box'] = [max(0., x1 - margin), max(0., y1 - margin),
                            min(w - 1., x2 + margin), min(h - 1., y2 + margin)]
            text, rec_confidence = recognizer(rec, image, d['ocr_box'], dictionary)
        else:
            text, rec_confidence = TOKENS[cls], None
        d['text'], d['rec_confidence'] = text, rec_confidence
    rejected_ocr = [d for d in detections if d['class_id'] == 0 and d['rec_confidence'] < ocr_threshold]
    detections = [d for d in detections if d['class_id'] != 0 or d['rec_confidence'] >= ocr_threshold]
    text_heights = [d['box'][3] - d['box'][1] for d in detections if d['class_id'] == 0]
    if not text_heights:
        return {'width': w, 'height': h, 'confidence_threshold': threshold, 'ocr_margin': margin,
                'icon_threshold': icon_threshold if icon_threshold is not None else threshold,
                'ocr_threshold': ocr_threshold, 'rejected_ocr': rejected_ocr,
                'dedup_iou': 0.8 if dedupe else None, 'suppressed_count': suppressed_count,
                'line_height': None, 'base_x': None,
                'class_counts': dict(sorted(collections.Counter(d['class_id'] for d in detections).items())),
                'rows': [], 'merged': [], 'unassigned_detections': detections}
    line_height = float(np.median(text_heights))
    rows = []
    for d in sorted(detections, key=lambda a: (a['box'][1] + a['box'][3]) / 2):
        center = (d['box'][1] + d['box'][3]) / 2
        candidates = [r for r in rows if abs(center - r['center_y']) < line_height * 0.5]
        if candidates:
            row = min(candidates, key=lambda r: abs(center - r['center_y']))
            row['items'].append(d)
        else:
            rows.append({'center_y': center, 'items': [d]})
    for row in rows:
        row['items'].sort(key=lambda d: d['box'][0])
        row['text'] = ''.join(d['text'] for d in row['items'])
        row['x1'] = min(d['box'][0] for d in row['items'])
        row['x2'] = max(d['box'][2] for d in row['items'])
    rows.sort(key=lambda r: r['center_y'])
    base_x = min(row['x1'] for row in rows)
    merged = []
    for index, row in enumerate(rows):
        prev = rows[index - 1] if index else None
        reasons = wrap_reasons(prev, row, base_x, w, line_height)
        if reasons:
            merged[-1]['physical_rows'].append(index + 1)
            merged[-1]['text'] += row['text']
            merged[-1]['uncertain'] = True
            merged[-1]['reasons'].extend(reasons)
        else:
            merged.append({'physical_rows': [index + 1], 'text': row['text'],
                           'uncertain': False, 'reasons': []})
    return {'width': w, 'height': h, 'confidence_threshold': threshold,
            'icon_threshold': icon_threshold if icon_threshold is not None else threshold,
            'ocr_margin': margin, 'ocr_threshold': ocr_threshold, 'rejected_ocr': rejected_ocr,
            'dedup_iou': 0.8 if dedupe else None, 'suppressed_count': suppressed_count,
            'line_height': line_height, 'base_x': base_x,
            'class_counts': dict(sorted(collections.Counter(d['class_id'] for d in detections).items())),
            'rows': rows, 'merged': merged}


def process(path, detector, rec, dictionary, dedupe, threshold, margin, ocr_threshold=0, icon_threshold=None,
            detector_type='yolo'):
    image = cv2.imread(str(path))
    if image is None:
        raise RuntimeError(f'Cannot load image: {path}')
    result = process_frame(image, detector, rec, dictionary, dedupe, threshold, margin, ocr_threshold,
                           icon_threshold, detector_type)
    result['source'] = str(path)
    result['detector_type'] = detector_type
    canvas = image.copy()
    for row in result['rows']:
        for item in row['items']:
            x1, y1, x2, y2 = [round(v) for v in item['box']]
            color = (0, 220, 0) if item['class_id'] == 0 else (0, 120, 255)
            cv2.rectangle(canvas, (x1, y1), (x2, y2), color, 1)
            cv2.putText(canvas, str(item['class_id']), (x1, max(9, y1)), cv2.FONT_HERSHEY_SIMPLEX, .3, color, 1)
    for item in result['rejected_ocr']:
        x1, y1, x2, y2 = [round(v) for v in item['box']]
        cv2.rectangle(canvas, (x1, y1), (x2, y2), (0, 0, 255), 1)
        cv2.putText(canvas, '0', (x1, max(9, y1)), cv2.FONT_HERSHEY_SIMPLEX, .3, (0, 0, 255), 1)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    suffix = f'_conf{round(threshold * 100):03d}' + ('_dedup' if dedupe else '') + f'_margin{margin}'
    suffix += f'_ocr{round(ocr_threshold * 100):03d}' if ocr_threshold else ''
    suffix += f'_icon{round(icon_threshold * 100):03d}' if icon_threshold is not None else ''
    suffix += '_rfdetr' if detector_type == 'rfdetr' else ''
    image_path = OUTPUT / f'{path.stem}{suffix}_boxes.png'
    if not cv2.imwrite(str(image_path), canvas):
        raise RuntimeError(f'Cannot write {image_path}')
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--detector-type', choices=('yolo', 'rfdetr'), default='yolo')
    parser.add_argument('--detector', type=pathlib.Path,
                        help='Detector ONNX path; RF-DETR defaults to model/rfdetr.onnx')
    parser.add_argument('--dedup', action='store_true')
    parser.add_argument('--threshold', type=float, default=0.25)
    parser.add_argument('--margin', type=int, default=0)
    parser.add_argument('--ocr-threshold', type=float, default=0)
    parser.add_argument('--icon-threshold', type=float)
    parser.add_argument('images', nargs='+')
    args = parser.parse_args()
    if not 0 < args.threshold <= 1:
        parser.error('--threshold must be in (0, 1]')
    if args.icon_threshold is not None and not 0 < args.icon_threshold <= 1:
        parser.error('--icon-threshold must be in (0, 1]')
    if not 0 <= args.ocr_threshold <= 1:
        parser.error('--ocr-threshold must be in [0, 1]')
    if args.margin < 0:
        parser.error('--margin must be nonnegative')
    ort_options = ort.SessionOptions()
    ort_options.intra_op_num_threads = 4
    default_detector = ROOT / 'model' / ('best_fp16.onnx' if args.detector_type == 'yolo' else 'rfdetr.onnx')
    detector_path = args.detector or default_detector
    detector = ort.InferenceSession(str(detector_path), ort_options, providers=['CPUExecutionProvider'])
    if args.detector_type == 'rfdetr':
        rfdetr_input_shape(detector)
    rec = ort.InferenceSession(str(ROOT / 'model' / 'PP-OCRv6_small_rec.onnx'), ort_options, providers=['CPUExecutionProvider'])
    dictionary = [''] + (ROOT / 'model' / 'ppocrv6_dict.txt').read_text(encoding='utf-8').splitlines() + [' ']
    if len(dictionary) != 18710:
        raise ValueError('Unexpected OCR dictionary size')
    start = time.perf_counter()
    for filename in args.images:
        result = process(SAMPLES / filename, detector, rec, dictionary, args.dedup, args.threshold, args.margin,
                         args.ocr_threshold, args.icon_threshold, args.detector_type)
        suffix = f'_conf{round(args.threshold * 100):03d}' + ('_dedup' if args.dedup else '') + f'_margin{args.margin}'
        suffix += f'_ocr{round(args.ocr_threshold * 100):03d}' if args.ocr_threshold else ''
        suffix += f'_icon{round(args.icon_threshold * 100):03d}' if args.icon_threshold is not None else ''
        suffix += '_rfdetr' if args.detector_type == 'rfdetr' else ''
        path = OUTPUT / f'{pathlib.Path(filename).stem}{suffix}.json'
        path.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')
        path.with_suffix('.txt').write_text('\n'.join(row['text'] for row in result['rows']) + '\n', encoding='utf-8')
        (OUTPUT / f'{path.stem}_merged.txt').write_text(
            '\n'.join(row['text'] for row in result['merged']) + '\n', encoding='utf-8')
        print(f'{filename}: {len(result["rows"])} rows, {result["class_counts"]}', flush=True)
    print(f'Elapsed: {time.perf_counter()-start:.2f} seconds', flush=True)


if __name__ == '__main__':
    main()
