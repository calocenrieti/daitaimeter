"""Prepare manual annotations and evaluate sampled video OCR results."""

import argparse
import json
import math
import pathlib
import re
import sys


def load_predictions(path):
    with path.open(encoding="utf-8") as source:
        records = [json.loads(line) for line in source if line.strip()]
    if len(records) < 3 or records[0].get("type") != "metadata" or records[-1].get("type") != "summary":
        raise ValueError("Expected metadata, frame records and summary")
    metadata = records[0]
    frames = records[1:-1]
    if any(not isinstance(metadata.get(name), int) or isinstance(metadata[name], bool) or metadata[name] <= 0
           for name in ("width", "height")):
        raise ValueError("Invalid image dimensions")
    source_hash = metadata.get("source_sha256")
    if source_hash is not None and (not isinstance(source_hash, str) or re.fullmatch(r"[0-9a-f]{64}", source_hash) is None):
        raise ValueError("Invalid source hash")
    if (metadata.get("mode") not in ("baseline", "tracked") or
            any(frame.get("type") != "frame" for frame in frames) or
            len(frames) != metadata.get("sampled_frames") or len(frames) != records[-1].get("frames")):
        raise ValueError("Incomplete or invalid prediction file")
    if any(not isinstance(frame.get("frame"), int) or isinstance(frame["frame"], bool) or frame["frame"] < 0 or
           not isinstance(frame.get("source_time_seconds"), (int, float)) or isinstance(frame["source_time_seconds"], bool) or
           not math.isfinite(frame["source_time_seconds"]) for frame in frames):
        raise ValueError("Invalid frame number or timestamp")
    if any(b["frame"] <= a["frame"] or b["source_time_seconds"] <= a["source_time_seconds"]
           for a, b in zip(frames, frames[1:])):
        raise ValueError("Prediction frames must be strictly ordered")
    return metadata, frames


def bounds(box):
    if not isinstance(box, list) or len(box) != 4:
        raise ValueError("Box must contain four points")
    if any(not isinstance(p, list) or len(p) != 2 or
           any(not isinstance(v, (int, float)) or isinstance(v, bool) or not math.isfinite(v) for v in p)
           for p in box):
        raise ValueError("Invalid box coordinates")
    xs, ys = zip(*box)
    rect = [min(xs), min(ys), max(xs), max(ys)]
    if rect[0] >= rect[2] or rect[1] >= rect[3]:
        raise ValueError("Box must have positive area")
    return rect


def rectangle(value, width, height):
    if not isinstance(value, list) or len(value) != 4 or any(
            not isinstance(v, (int, float)) or isinstance(v, bool) or not math.isfinite(v) for v in value):
        raise ValueError("Reference box must be [left, top, right, bottom]")
    x0, y0, x1, y1 = value
    if not (0 <= x0 < x1 <= width and 0 <= y0 < y1 <= height):
        raise ValueError("Reference box lies outside the image or has no area")
    return value


def iou(a, b):
    intersection = max(0, min(a[2], b[2]) - max(a[0], b[0])) * max(0, min(a[3], b[3]) - max(a[1], b[1]))
    union = (a[2] - a[0]) * (a[3] - a[1]) + (b[2] - b[0]) * (b[3] - b[1]) - intersection
    return intersection / union


def assign(reference, predicted, threshold):
    """Maximum cardinality, then maximum IoU matching with optional unmatched rows."""
    n, m = len(reference), len(predicted)
    if not n:
        return []
    weights = [[(n + 1 + score if score >= threshold else 0) for score in (iou(a, b) for b in predicted)] + [0] * n
               for a in reference]
    # Rectangular Hungarian algorithm: rows <= columns, with zero-weight dummy columns.
    columns = m + n
    u, v, p, way = [0.0] * (n + 1), [0.0] * (columns + 1), [0] * (columns + 1), [0] * (columns + 1)
    for i in range(1, n + 1):
        p[0] = i
        j0 = 0
        minimum = [float("inf")] * (columns + 1)
        used = [False] * (columns + 1)
        while True:
            used[j0] = True
            i0, delta, j1 = p[j0], float("inf"), 0
            for j in range(1, columns + 1):
                if not used[j]:
                    cost = -weights[i0 - 1][j - 1] - u[i0] - v[j]
                    if cost < minimum[j]:
                        minimum[j], way[j] = cost, j0
                    if minimum[j] < delta:
                        delta, j1 = minimum[j], j
            for j in range(columns + 1):
                if used[j]:
                    u[p[j]] += delta
                    v[j] -= delta
                else:
                    minimum[j] -= delta
            j0 = j1
            if p[j0] == 0:
                break
        while j0:
            j1 = way[j0]
            p[j0] = p[j1]
            j0 = j1
    return [(p[j] - 1, j - 1) for j in range(1, m + 1) if p[j] and weights[p[j] - 1][j - 1] > 0]


def edit_distance(a, b):
    previous = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        current = [i]
        for j, cb in enumerate(b, 1):
            current.append(min(current[-1] + 1, previous[j] + 1, previous[j - 1] + (ca != cb)))
        previous = current
    return previous[-1]


def make_template(metadata, frames):
    return {
        "version": 1,
        "width": metadata["width"],
        "height": metadata["height"],
        "source_sha256": metadata.get("source_sha256"),
        "instructions": "Review EVERY frame against the source image; remove non-log regions, add missed regions, set reviewed=true, fill truth_id and text. Suggestions are NOT ground truth.",
        "frames": [{"frame": frame["frame"], "source_time_seconds": frame["source_time_seconds"],
                    "reviewed": False,
                    "lines": [{"truth_id": None, "box": bounds(line["box"]), "text": None,
                               "ocr_suggestion": line["text"]} for line in frame["lines"]]}
                   for frame in frames],
    }


def evaluate(metadata, frames, truth, threshold):
    if not 0 < threshold <= 1:
        raise ValueError("IoU threshold must be in (0, 1]")
    if (truth.get("version") != 1 or truth.get("width") != metadata["width"] or
            truth.get("height") != metadata["height"] or not isinstance(truth.get("frames"), list)):
        raise ValueError("Reference dimensions or version do not match predictions")
    if truth.get("source_sha256") != metadata.get("source_sha256"):
        raise ValueError("Reference source hash does not match predictions")
    reference_frames = truth["frames"]
    if len(reference_frames) != len(frames):
        raise ValueError("Reference must contain all prediction frames")
    matched, missed, extra, exact, edits, chars, digit_exact, digit_lines = 0, 0, 0, 0, 0, 0, 0, 0
    switches = 0
    previous_ids = {}
    truth_ids, found_ids = set(), set()
    associations, reverse_associations = {}, {}
    details = []
    for ref, frame in zip(reference_frames, frames):
        reference_time = ref.get("source_time_seconds")
        if (not isinstance(reference_time, (int, float)) or isinstance(reference_time, bool) or
                not math.isfinite(reference_time) or ref.get("frame") != frame["frame"] or
                abs(reference_time - frame["source_time_seconds"]) > 0.000001):
            raise ValueError("Reference frame numbers or timestamps do not match predictions")
        if ref.get("reviewed") is not True or not isinstance(ref.get("lines"), list):
            raise ValueError(f"Frame {frame['frame']} has not been reviewed")
        lines = ref["lines"]
        ids = [line.get("truth_id") for line in lines]
        if any(not isinstance(i, str) or not i.strip() for i in ids) or len(set(ids)) != len(ids):
            raise ValueError(f"Frame {frame['frame']} needs unique nonempty truth_id values")
        if any(not isinstance(line.get("text"), str) for line in lines):
            raise ValueError(f"Frame {frame['frame']} needs reviewed text for every line")
        boxes = [rectangle(line.get("box"), metadata["width"], metadata["height"]) for line in lines]
        predictions = frame["lines"]
        predicted_boxes = [bounds(line["box"]) for line in predictions]
        if metadata["mode"] == "tracked":
            track_ids = [line.get("track_id") for line in predictions]
            if any(not isinstance(i, int) or isinstance(i, bool) or i <= 0 for i in track_ids) or len(set(track_ids)) != len(track_ids):
                raise ValueError("Tracked predictions require unique positive track IDs per frame")
        pairs = assign(boxes, predicted_boxes, threshold)
        truth_ids.update(ids)
        matched += len(pairs)
        missed += len(lines) - len(pairs)
        extra += len(predictions) - len(pairs)
        current_ids = {}
        for ri, pi in pairs:
            ref_line, prediction = lines[ri], predictions[pi]
            expected, actual = ref_line["text"], prediction["text"]
            if not isinstance(actual, str):
                raise ValueError("Prediction text must be a string")
            distance = edit_distance(expected, actual)
            chars += len(expected)
            edits += distance
            exact += expected == actual
            expected_numbers = re.findall(r"[0-9]+", expected)
            if expected_numbers:
                digit_lines += 1
                digit_exact += expected_numbers == re.findall(r"[0-9]+", actual)
            identity = ref_line["truth_id"]
            found_ids.add(identity)
            track_id = prediction.get("track_id")
            if metadata["mode"] == "tracked":
                if identity in previous_ids and previous_ids[identity] != track_id:
                    switches += 1
                current_ids[identity] = track_id
                associations.setdefault(identity, set()).add(track_id)
                reverse_associations.setdefault(track_id, set()).add(identity)
            details.append({"frame": frame["frame"], "truth_id": identity, "track_id": track_id,
                            "iou": iou(boxes[ri], predicted_boxes[pi]), "text_exact": expected == actual,
                            "character_edits": distance, "expected_numbers": expected_numbers,
                            "predicted_numbers": re.findall(r"[0-9]+", actual)})
        previous_ids = current_ids
    def ratio(a, b):
        return a / b if b else None
    return {"mode": metadata["mode"], "frames": len(frames), "iou_threshold": threshold,
            "source_identity_verified": metadata.get("source_sha256") is not None,
            "detection": {"reference_observations": matched + missed, "matched": matched, "missed": missed,
                          "unmatched_predictions": extra, "recall": ratio(matched, matched + missed),
                          "precision": ratio(matched, matched + extra), "reference_lines": len(truth_ids),
                          "reference_lines_seen_at_least_once": len(found_ids)},
            "ocr_matched_only": {"exact_lines": exact, "evaluated_lines": matched,
                                 "exact_line_rate": ratio(exact, matched), "character_edits": edits,
                                 "reference_characters": chars, "cer": ratio(edits, chars),
                                 "number_sequence_exact": digit_exact, "lines_with_reference_numbers": digit_lines,
                                 "number_sequence_exact_rate": ratio(digit_exact, digit_lines)},
            "tracking": ({"adjacent_observation_id_switches": switches,
                          "truth_ids_with_multiple_track_ids": sum(len(v) > 1 for v in associations.values()),
                          "track_ids_associated_with_multiple_truth_ids": sum(len(v) > 1 for v in reverse_associations.values())}
                         if metadata["mode"] == "tracked" else None),
            "matches": details}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    template = sub.add_parser("template", help="Create an explicitly unreviewed reference template")
    template.add_argument("predictions", type=pathlib.Path)
    template.add_argument("output", type=pathlib.Path)
    report = sub.add_parser("evaluate", help="Evaluate against a manually reviewed reference")
    report.add_argument("predictions", type=pathlib.Path)
    report.add_argument("reference", type=pathlib.Path)
    report.add_argument("--iou", type=float, default=0.5)
    args = parser.parse_args()
    try:
        metadata, frames = load_predictions(args.predictions)
        if args.command == "template":
            with args.output.open("x", encoding="utf-8") as out:
                json.dump(make_template(metadata, frames), out, ensure_ascii=False, indent=2)
                out.write("\n")
        else:
            truth = json.loads(args.reference.read_text(encoding="utf-8"))
            print(json.dumps(evaluate(metadata, frames, truth, args.iou), ensure_ascii=True, indent=2))
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"Evaluation failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
