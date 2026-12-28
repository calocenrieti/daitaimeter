#!/usr/bin/env python3
"""Replay pre-computed YOLO + OCR results through the production log pipeline.

The input is a JSONL file produced by the capture tool (one ``metadata`` record followed by
one ``frame`` record per sampled frame, each carrying ``detection.rows[].items[]``). The
output is the ``log_worker`` JSON stream: one ``frame`` record per input frame plus a final
``finish`` record holding every send.

Nothing is inferred here. This is the bridge that lets the offline evaluation (Phase 0) run
against the exact same C++ state machine the DLL will use (Phase 1).

Usage:
    python src/ocr/log_replay.py --input session-state/files/video_yolo_5fps_v2.jsonl \
        --output sends.jsonl

Spec: dps_ocr_spec.md "トラッキング・行・送信の状態モデル（2026-12-22）".
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from typing import Any, Dict, Iterable, Iterator, List, Optional, TextIO

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_WORKER = os.path.join(REPO_ROOT, "x64", "Release", "ocr_sample", "log_worker.exe")

# Fields the worker accepts as key=value options, in the order they are emitted.
FLOAT_OPTIONS = (
    "line_height",
    "window_width",
    "base_x",
    "indent_margin",
    "max_indent",
    "viewport_top",
    "detection_threshold",
    "icon_threshold",
    "dedup_iou",
    "ocr_accept_threshold",
    "signature_confidence",
    "frame_width",
    "frame_height",
    "commit_confidence",
    "id_match_ratio",
    "exit_zone_lines",
    "min_confidence",
)
UNSIGNED_OPTIONS = (
    "geometry_frames",
    "track_max_age_frames",
    "commit_observations",
    "exit_grace_frames",
    "new_id_persist_frames",
    "reocr_interval_frames",
)


def escape_text(text: str) -> str:
    """Escape the characters the worker's line protocol reserves."""
    return (
        text.replace("\\", "\\\\")
        .replace("\t", "\\t")
        .replace("\r", "\\r")
        .replace("\n", "\\n")
    )


def iter_records(path: str) -> Iterator[Dict[str, Any]]:
    with open(path, "r", encoding="utf-8") as handle:
        for line_number, line in enumerate(handle, 1):
            line = line.strip()
            if not line:
                continue
            try:
                yield json.loads(line)
            except json.JSONDecodeError as exc:
                raise SystemExit(f"{path}:{line_number}: invalid JSON: {exc}") from exc


def flatten_items(frame: Dict[str, Any]) -> List[Dict[str, Any]]:
    """Flattens ``detection.rows[].items[]`` into a single detection list.

    Row grouping is deliberately discarded: the pipeline regroups rows itself, and feeding it
    the capture tool's grouping would hide grouping bugs.
    """
    detection = frame.get("detection")
    if not isinstance(detection, dict):
        return []
    items: List[Dict[str, Any]] = []
    for row in detection.get("rows") or []:
        for item in row.get("items") or []:
            box = item.get("box")
            if not isinstance(box, list) or len(box) != 4:
                continue
            items.append(
                {
                    "class_id": int(item.get("class_id", 0)),
                    "box": [float(v) for v in box],
                    "confidence": float(item.get("det_confidence") or 0.0),
                    "text": item.get("text") or "",
                    "text_confidence": float(item.get("rec_confidence") or 0.0),
                }
            )
    return items


def frame_line(frame: Dict[str, Any], items: List[Dict[str, Any]]) -> str:
    frame_id = int(frame.get("frame", 0))
    time_ms = int(round(float(frame.get("time_seconds", 0.0)) * 1000.0))
    available = 1 if isinstance(frame.get("detection"), dict) else 0
    parts = [f"F {frame_id} {time_ms} {available} {len(items)}"]
    for item in items:
        x1, y1, x2, y2 = item["box"]
        parts.append(
            "D {cls} {x1:.4f} {y1:.4f} {x2:.4f} {y2:.4f} {conf:.6f} {tconf:.6f} {text}".format(
                cls=item["class_id"],
                x1=x1,
                y1=y1,
                x2=x2,
                y2=y2,
                conf=item["confidence"],
                tconf=item["text_confidence"],
                text=escape_text(item["text"]),
            )
        )
    return "\n".join(parts) + "\n"


def first_frame_geometry(records: Iterable[Dict[str, Any]]) -> Dict[str, float]:
    """Pulls the capture tool's own geometry estimate, used only as an explicit override."""
    for record in records:
        if record.get("type") != "frame":
            continue
        detection = record.get("detection")
        if not isinstance(detection, dict):
            continue
        geometry: Dict[str, float] = {}
        for key in ("line_height", "base_x"):
            value = detection.get(key)
            if isinstance(value, (int, float)) and value > 0:
                geometry[key] = float(value)
        if geometry:
            return geometry
    return {}


def build_options(args: argparse.Namespace, metadata: Dict[str, Any]) -> List[str]:
    options: Dict[str, Any] = {
        "session_id": args.session_id,
        "idle_send_ms": args.idle_send_ms,
        "ocr_timestamp": 1 if args.ocr_timestamp else 0,
    }
    for name in FLOAT_OPTIONS + UNSIGNED_OPTIONS:
        value = getattr(args, name, None)
        if value is not None:
            options[name] = value

    if "frame_width" not in options and isinstance(metadata.get("width"), (int, float)):
        options["frame_width"] = float(metadata["width"])
    if "frame_height" not in options and isinstance(metadata.get("height"), (int, float)):
        options["frame_height"] = float(metadata["height"])
    if "detection_threshold" not in options and isinstance(metadata.get("threshold"), (int, float)):
        options["detection_threshold"] = float(metadata["threshold"])

    return [f"{key}={value}" for key, value in options.items()]


def resolve_icon_threshold(args: argparse.Namespace, records: List[Dict[str, Any]]) -> Optional[float]:
    if args.icon_threshold is not None:
        return args.icon_threshold
    for record in records:
        detection = record.get("detection")
        if isinstance(detection, dict):
            value = detection.get("icon_threshold")
            if isinstance(value, (int, float)):
                return float(value)
    return None


def replay(
    worker: str,
    options: List[str],
    frames: List[Dict[str, Any]],
    out: TextIO,
    limit: Optional[int],
) -> Dict[str, int]:
    command = [worker] + options
    process = subprocess.Popen(
        command,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        bufsize=1,
    )
    assert process.stdin is not None and process.stdout is not None

    counts = {"frames": 0, "sends": 0, "rejected": 0}
    try:
        for frame in frames:
            if limit is not None and counts["frames"] >= limit:
                break
            items = flatten_items(frame)
            process.stdin.write(frame_line(frame, items))
            process.stdin.flush()
            line = process.stdout.readline()
            if not line:
                break
            out.write(line)
            record = json.loads(line)
            counts["frames"] += 1
            if not record.get("accepted", False):
                counts["rejected"] += 1
            counts["sends"] += len(record.get("logs") or [])

        process.stdin.write("Q\n")
        process.stdin.flush()
        line = process.stdout.readline()
        if line:
            out.write(line)
            counts["sends"] += len(json.loads(line).get("logs") or [])
    finally:
        try:
            process.stdin.close()
        except OSError:
            pass
        stderr = process.stderr.read() if process.stderr is not None else ""
        process.wait()
        if process.returncode != 0:
            sys.stderr.write(stderr)
            raise SystemExit(f"log_worker exited with {process.returncode}")
    return counts


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--input", required=True, help="YOLO + OCR JSONL from the capture tool")
    parser.add_argument("--output", required=True, help="destination JSONL for the worker stream")
    parser.add_argument("--worker", default=DEFAULT_WORKER, help="path to log_worker.exe")
    parser.add_argument("--session-id", default="replay", help="echoed in every send record")
    parser.add_argument("--idle-send-ms", type=int, default=1000, help="no new tracking id for this long -> send")
    parser.add_argument("--limit", type=int, default=None, help="stop after this many frames")
    parser.add_argument("--stride", type=int, default=1, help="keep every Nth frame")
    parser.add_argument("--ocr-timestamp", action="store_true", help="also OCR the timestamp class")
    parser.add_argument(
        "--geometry",
        choices=("derived", "explicit"),
        default="derived",
        help="derived: the pipeline estimates line_height/base_x; explicit: reuse the capture tool's",
    )
    parser.add_argument("--line-height", type=float, default=None, help="explicit line height override")
    parser.add_argument("--base-x", type=float, default=None, help="explicit base_x override")
    parser.add_argument("--max-indent", type=float, default=None, help="how far a wrapped row may be indented")
    parser.add_argument("--icon-threshold", type=float, default=None, help="defaults to the value in the input")
    parser.add_argument("--detection-threshold", type=float, default=None)
    parser.add_argument("--ocr-accept-threshold", type=float, default=None)
    parser.add_argument("--signature-confidence", type=float, default=None)
    parser.add_argument("--commit-confidence", type=float, default=None)
    parser.add_argument("--commit-observations", type=int, default=None)
    parser.add_argument("--exit-grace-frames", type=int, default=None)
    parser.add_argument("--new-id-persist-frames", type=int, default=None)
    parser.add_argument("--geometry-frames", type=int, default=None)
    parser.add_argument("--reocr-interval-frames", type=int, default=None)
    parser.add_argument("--track-max-age-frames", type=int, default=None)
    args = parser.parse_args(argv)

    if not os.path.isfile(args.worker):
        raise SystemExit(f"worker not found: {args.worker}")

    records = list(iter_records(args.input))
    metadata = next((r for r in records if r.get("type") == "metadata"), {})
    frames = [r for r in records if r.get("type") == "frame"]
    if args.stride > 1:
        frames = frames[:: args.stride]
    if not frames:
        raise SystemExit(f"{args.input}: no frame records")

    if args.geometry == "explicit":
        geometry = first_frame_geometry(frames)
        if args.line_height is None:
            args.line_height = geometry.get("line_height")
        if args.base_x is None:
            args.base_x = geometry.get("base_x")
        if args.line_height is None or args.base_x is None:
            raise SystemExit("--geometry explicit needs line_height and base_x in the input or on the command line")

    args.icon_threshold = resolve_icon_threshold(args, frames)
    options = build_options(args, metadata)

    with open(args.output, "w", encoding="utf-8", newline="\n") as out:
        header = {
            "type": "replay_metadata",
            "input": os.path.abspath(args.input),
            "source": metadata.get("source"),
            "source_sha256": metadata.get("source_sha256"),
            "detector_sha256": metadata.get("detector_sha256"),
            "recognizer_sha256": metadata.get("recognizer_sha256"),
            "width": metadata.get("width"),
            "height": metadata.get("height"),
            "stride": args.stride,
            "sampled_frames": len(frames),
            "geometry": args.geometry,
            "worker_options": options,
        }
        out.write(json.dumps(header, ensure_ascii=False) + "\n")
        counts = replay(args.worker, options, frames, out, args.limit)

    print(
        f"replayed {counts['frames']} frames ({counts['rejected']} rejected), "
        f"{counts['sends']} sends -> {args.output}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
