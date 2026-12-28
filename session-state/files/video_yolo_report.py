"""Create a human-readable report from an experimental video JSONL result."""
import argparse
import json
from collections import Counter


def describe(record):
    identifiers = record.get('physical_row_ids', [record.get('row_id')])
    warnings = ', '.join(record.get('warnings', []))
    return (f"ID={identifiers} [{record.get('status', '?')}] {record.get('text', '')}"
            + (f" (reason={record['reason']})" if record.get('reason') else '')
            + (f"  warnings={warnings}" if warnings else ''))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('input')
    parser.add_argument('output')
    args = parser.parse_args()

    def entries():
        with open(args.input, encoding='utf-8') as stream:
            for line in stream:
                yield json.loads(line)

    metadata = summary = last_frame = last = None
    frame_count = 0
    reasons = Counter()
    saw_eof = False
    for index, entry in enumerate(entries()):
        if index == 0:
            if entry['type'] != 'metadata':
                raise ValueError('Input must start with metadata')
            metadata = entry
        elif entry['type'] == 'frame':
            if saw_eof:
                raise ValueError('Frame after EOF')
            frame_count += 1
            last_frame = entry['frame']
            reasons.update(record.get('reason') for record in entry['committed'])
        elif entry['type'] == 'eof':
            if saw_eof or entry['frame'] != last_frame:
                raise ValueError('Invalid EOF')
            saw_eof = True
            reasons.update(record.get('reason') for record in entry['committed'])
        elif entry['type'] == 'summary':
            if not saw_eof or summary is not None:
                raise ValueError('Invalid summary')
            summary = entry
        else:
            raise ValueError('Unexpected input record type')
        last = entry
    if not metadata or not saw_eof or not last or last.get('type') != 'summary':
        raise ValueError('Input is not a completed result')
    if not frame_count or summary['sampled_frames'] != frame_count:
        raise ValueError('Missing frames or frame count mismatch')
    if summary['committed'] != sum(reasons.values()):
        raise ValueError('Commit count mismatch')
    with open(args.output, 'x', encoding='utf-8') as out:
        out.write('実験結果: OCR・追跡・確定は正解ではありません。\n')
        out.write('間引きによる欠落、追跡の誤対応や重複、折り返しの誤判定があります。\n')
        out.write('動画時刻は先頭フレームを 0 秒とした値です。\n')
        out.write(f"抽出フレーム: {frame_count} / stride={metadata['stride']} / OCR余白={metadata['ocr_margin']}px\n")
        out.write(f"確定の理由別件数: {dict(reasons)}\n")
        out.write('理由: top_exit_after_grace=上端退出の推定、stationary_dwell=滞留の推定、\n')
        out.write('      lost_timeout=画面内で追跡を失った候補、eof=処理終端時の残り、\n')
        out.write('      wrapped_group=複数物理行の仮結合（個別理由はJSONに記録）。\n')
        out.write('lost_timeout や eof は実際のスクロール退出を示すものではありません。\n\n')
        out.write('=== 暫定スナップショット（約5秒間隔と最終フレーム） ===\n')
        next_time = 0.0
        for frame in entries():
            if frame['type'] != 'frame':
                continue
            if frame['time_seconds'] + 1e-6 < next_time and frame['frame'] != last_frame:
                continue
            next_time = frame['time_seconds'] + 5.0
            out.write(f"\n--- {frame['time_seconds']:.3f}s (frame {frame['frame']}) ---\n")
            for record in frame['provisional']:
                out.write(describe(record) + '\n')
        out.write('\n=== 確定イベント（実験・不確実） ===\n')
        for entry in entries():
            if entry['type'] in ('frame', 'eof'):
                for record in entry['committed']:
                    out.write(f"{entry.get('time_seconds', 0):.3f}s {describe(record)}\n")
    print(f'{frame_count} frames, {sum(reasons.values())} commits: {args.output}')


if __name__ == '__main__':
    main()
