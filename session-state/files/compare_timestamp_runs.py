"""Summarize differences in the two local timestamp trial pairs."""
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent
PAIRS = [('timestamp_new_models_10fps_11s.jsonl', 'timestamp_icon_wrap_10fps_11s.jsonl'),
         ('timestamp_new_models_trial.jsonl', 'timestamp_icon_wrap_10sec_60.jsonl')]


def frames(name):
    with (ROOT / name).open(encoding='utf-8') as stream:
        return {r['frame']: r for r in map(json.loads, stream) if r['type'] == 'frame'}


def links(frame):
    return {tuple(pair) for merged in frame['detection']['merged']
            for pair in zip(merged['physical_rows'], merged['physical_rows'][1:])}


def main():
    for old, new in PAIRS:
        before, after = frames(old), frames(new)
        if before.keys() != after.keys():
            raise ValueError('Frame sets do not match')
        same = sum(before[n]['detection']['rows'] == after[n]['detection']['rows'] for n in before)
        old_links = sum(len(links(f)) for f in before.values())
        new_links = sum(len(links(f)) for f in after.values())
        added = sum(len(links(after[n]) - links(before[n])) for n in before)
        removed = sum(len(links(before[n]) - links(after[n])) for n in before)
        icon = sum('previous_trailing_icon_near_right' in m['reasons'] for f in after.values()
                   for m in f['detection']['merged'])
        print(f'{old}: {len(before)} frames; identical detection rows {same}')
        print(f'  frame links {old_links} -> {new_links}; added {added}; removed {removed}; icon groups {icon}')
        if 600 in after:
            record = after[600]
            print('  frame 600 links:', sorted(links(record)))
            print('  frame 600 tracker icon groups:',
                  sum('previous_trailing_icon_near_right' in item.get('wrap_reasons', [])
                      for item in record['provisional']))


if __name__ == '__main__':
    main()
