"""Replay cached YOLO/OCR frame results through the experimental tracker."""
import argparse
import json
import os
import pathlib
import tempfile
from collections import Counter

from video_tracking import Tracker


def run(source, output):
    source, output = source.resolve(), output.resolve()
    if source == output or output.exists():
        raise ValueError('Output must be a new path distinct from the input')
    temp_path = None
    try:
        with source.open(encoding='utf-8') as inp, tempfile.NamedTemporaryFile(
                mode='w', encoding='utf-8', dir=output.parent, delete=False) as out:
            temp_path = pathlib.Path(out.name)
            def write(value):
                out.write(json.dumps(value, ensure_ascii=False, allow_nan=False) + '\n')
            first = json.loads(next(inp))
            if first['type'] != 'metadata':
                raise ValueError('Input does not start with metadata')
            first['tracking_replayed'] = True
            write(first)
            tracker = Tracker(first['width'], first['height'])
            last = None
            frames = 0
            reasons = Counter()
            saw_eof = saw_summary = False
            for line in inp:
                value = json.loads(line)
                if value['type'] == 'frame':
                    if saw_eof or saw_summary:
                        raise ValueError('Frame after EOF or summary')
                    tracking = tracker.step(value['frame'], value['time_seconds'], value['detection']['rows'])
                    value.update(tracking)
                    reasons.update(r['reason'] for r in tracking['committed'])
                    write(value)
                    last = value
                    frames += 1
                elif value['type'] == 'eof':
                    if saw_eof or saw_summary or last is None or value['frame'] != last['frame'] or value['time_seconds'] != last['time_seconds']:
                        raise ValueError('EOF does not match last frame')
                    value['committed'] = tracker.finish(value['frame'], value['time_seconds'])
                    reasons.update(r['reason'] for r in value['committed'])
                    write(value)
                    saw_eof = True
                elif value['type'] == 'summary':
                    if not saw_eof or saw_summary or value['sampled_frames'] != frames:
                        raise ValueError('Missing EOF, duplicate summary, or frame count mismatch')
                    value['committed'] = sum(reasons.values())
                    value['commit_reasons'] = dict(reasons)
                    value['tracking_replayed'] = True
                    write(value)
                    saw_summary = True
                else:
                    raise ValueError('Unexpected input record type')
            if not saw_summary:
                raise ValueError('Incomplete input: no summary')
            out.flush()
            os.fsync(out.fileno())
        os.link(temp_path, output)
    finally:
        if temp_path is not None:
            temp_path.unlink(missing_ok=True)
    print(f'{frames} frames, {sum(reasons.values())} experimental commits: {dict(reasons)}')
    print(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=pathlib.Path)
    parser.add_argument('output', type=pathlib.Path)
    args = parser.parse_args()
    run(args.source, args.output)


if __name__ == '__main__':
    main()
