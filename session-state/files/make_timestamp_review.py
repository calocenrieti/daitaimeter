"""Create a local visual review from the sampled video trial; outputs are not ground truth."""
import argparse
import hashlib
import html
import json
from pathlib import Path
import subprocess

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'session-state' / 'files' / 'timestamp_new_models_10fps_11s.jsonl'
OUTPUT = ROOT / 'session-state' / 'files' / 'timestamp_visual_review'
FRAMES = [0, 120, 240, 360, 480, 600]


def digest(path):
    value = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            value.update(chunk)
    return value.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=SOURCE)
    parser.add_argument('--output', type=Path, default=OUTPUT)
    parser.add_argument('--frames', type=int, nargs='+', default=FRAMES)
    args = parser.parse_args()
    if args.frames != sorted(set(args.frames)) or any(number < 0 for number in args.frames):
        parser.error('--frames must be unique nonnegative frame numbers in increasing order')
    source, output, frame_numbers = args.source, args.output, args.frames
    with source.open(encoding='utf-8') as stream:
        records = [json.loads(line) for line in stream]
    metadata = records[0]
    video = Path(metadata['source'])
    if metadata['type'] != 'metadata' or digest(video) != metadata['source_sha256']:
        raise ValueError('Video does not match trial metadata')
    frames = {record['frame']: record for record in records if record['type'] == 'frame' and record['frame'] in frame_numbers}
    if set(frames) != set(frame_numbers):
        raise ValueError('Trial output does not contain all requested frames')
    if output.exists():
        raise FileExistsError(f'Output directory already exists: {output}')
    output.mkdir()
    width, height = metadata['width'], metadata['height']
    expression = '+'.join(f'eq(n\\,{n})' for n in frame_numbers)
    command = ['ffmpeg', '-v', 'error', '-i', str(video), '-map', '0:v:0', '-vf', f'select={expression}',
               '-fps_mode', 'passthrough', '-frames:v', str(len(frame_numbers)), '-f', 'rawvideo', '-pix_fmt', 'bgr24', 'pipe:1']
    decoded = subprocess.run(command, capture_output=True, check=True).stdout
    frame_size = width * height * 3
    if len(decoded) != frame_size * len(frame_numbers):
        raise ValueError('Unexpected number of decoded frames')

    page = ['<!doctype html><html lang="ja"><head><meta charset="utf-8">',
            '<title>動画 OCR 確認</title>',
            '<style>body{font-family:Meiryo,sans-serif;margin:24px;color:#222} '
            'section{border-top:2px solid #bbb;padding:16px 0} '
            '.layout{display:flex;gap:24px;align-items:flex-start;flex-wrap:wrap} '
            'img{width:min(100%,1058px);height:auto;image-rendering:pixelated;border:1px solid #888} '
            '.picture{flex:1 1 540px} .results{flex:1 1 520px} '
            'li{padding:3px 0;overflow-wrap:anywhere} .wrap{background:#fff0c4} '
            '.small{font-size:.9em;color:#444} code{background:#eee}</style></head><body>',
            '<h1>動画 OCR 確認</h1>',
            f'<p>{len(frame_numbers)}フレームの検出矩形と、同じフレームの仮結合結果です。OCR・結合・追跡は正解ではありません。'
            '動画と結果にはキャラクター名等が含まれます。外部公開しないでください。</p>',
            '<p>画像左の番号は物理行番号です。<strong style="color:#088000">緑：文字</strong>、'
            '<strong style="color:#d48000">橙：アイコン</strong>、'
            '<strong style="color:#008b9b">水色：タイムスタンプ</strong>。'
            '四角は検出矩形で、OCR用の1px余白は表示していません。'
            '画像はクリックすると元の解像度で開きます。</p>',
            '<p><code>[TIMESTAMP?]</code> は検出箇所の代替表示で、時刻はOCRしていません。'
            '<code>[PHYS]</code> 等もアイコンの代替表示です。'
            '黄色は複数物理行を仮結合した結果です。「行末アイコン条件」は今回追加した条件による結合です。'
            '空白があっても未検出とは限りません。</p>']
    for index, number in enumerate(frame_numbers):
        frame = frames[number]
        image = np.frombuffer(decoded[index * frame_size:(index + 1) * frame_size], dtype=np.uint8).reshape(height, width, 3).copy()
        original_name = f'frame_{number:06d}_original.png'
        annotated_name = f'frame_{number:06d}_bbox.png'
        if not cv2.imwrite(str(output / original_name), image):
            raise RuntimeError(f'Could not write {original_name}')
        canvas = np.full((height, width + 45, 3), 255, dtype=np.uint8)
        canvas[:, 45:] = image
        rows = frame['detection']['rows']
        for row_number, row in enumerate(rows, 1):
            y = max(10, min(height - 2, round(row['center_y']) + 4))
            cv2.putText(canvas, str(row_number), (3, y), cv2.FONT_HERSHEY_SIMPLEX, .38, (0, 0, 0), 1, cv2.LINE_AA)
            for item in row['items']:
                x1, y1, x2, y2 = (round(value) for value in item['box'])
                cls = item['class_id']
                color = (0, 190, 0) if cls == 0 else (200, 190, 0) if cls == 9 else (0, 150, 255)
                cv2.rectangle(canvas, (x1 + 45, y1), (x2 + 45, y2), color, 1)
        if not cv2.imwrite(str(output / annotated_name), canvas):
            raise RuntimeError(f'Could not write {annotated_name}')
        page.append(f'<section><h2>{frame["time_seconds"]:.1f}秒（元フレーム {number}）</h2>')
        page.append(f'<div class="layout"><div class="picture"><a href="{annotated_name}"><img src="{annotated_name}" alt="検出矩形"></a>'
                    f'<p><a href="{original_name}">矩形なしの元画像を開く</a></p></div><div class="results">')
        page.append('<h3>このフレームの仮結合</h3><ol>')
        for merged in frame['detection']['merged']:
            row_ids = ', '.join(map(str, merged['physical_rows']))
            text = html.escape(merged['text'])
            css = ' class="wrap"' if len(merged['physical_rows']) > 1 else ''
            icon_note = ' <b>（行末アイコン条件）</b>' if any(
                reason in merged['reasons'] for reason in ('previous_trailing_icon', 'previous_trailing_icon_near_right')) else ''
            page.append(f'<li{css}><b>行 {row_ids}</b>：{text}{icon_note}</li>')
        page.append('</ol><details><summary>追跡を考慮した暫定結果を表示</summary>'
                    '<p class="small">追跡の結果は上のフレーム単位の仮結合と異なる場合があります。'
                    'missing は現在画面上で見えていない候補、suppressed は出力済み候補です。</p><ul>')
        for item in frame['provisional']:
            status = html.escape(item['status'])
            ids = html.escape(', '.join(map(str, item.get('physical_row_ids', [item['row_id']]))))
            text = html.escape(item['text'])
            css = ' class="wrap"' if len(item.get('physical_row_ids', [])) > 1 else ''
            page.append(f'<li{css}>[{status}] ID {ids}：{text}</li>')
        page.append('</ul></details></div></div></section>')
    page.append('</body></html>')
    (output / 'index.html').write_text('\n'.join(page), encoding='utf-8')
    print(f'Created {len(frame_numbers)} frames: {output / "index.html"}')


if __name__ == '__main__':
    main()
