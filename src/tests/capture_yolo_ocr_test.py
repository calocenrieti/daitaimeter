"""Compare verified and no-readback capture paths on explicitly supplied local images."""

import argparse
import pathlib
import subprocess
import sys
import unicodedata

ROOT = pathlib.Path(__file__).resolve().parents[2]


def run(executable, image, mode, frames):
    args = [str(executable), str(ROOT / 'x64' / 'Release' / 'ff14dpsdll.dll'),
            str(ROOT / 'model' / 'best_fp16.onnx'), str(ROOT / 'model'), str(image), '--frames', str(frames)]
    if mode != 'verified':
        args.append('--' + mode)
    timeout = max(600, frames * 300) if mode.startswith('ep-auto') else max(120, frames * 30 + 90)
    try:
        completed = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True, encoding='utf-8', errors='strict', check=False, timeout=timeout)
    except subprocess.TimeoutExpired as error:
        raise RuntimeError(f'{mode} run timed out for {image.name} after {timeout}s') from error
    if completed.returncode:
        raise RuntimeError(f'{mode} run failed for {image.name} '
                           f'(exit {completed.returncode}): {completed.stderr}')
    sequences = []
    output = []
    lines = completed.stdout.splitlines()
    if mode.startswith('ep-auto'):
        if not any(line.startswith('selected stage=') and 'input_memory=CPU output_memory=CPU' in line for line in lines):
            raise RuntimeError(f'Automatic EP selection was not reported for {image.name}')
        if sum(line.startswith('OCR recognized=') and '(CPU input; CPU outputs)' in line for line in lines) != frames:
            raise RuntimeError(f'Automatic EP input/output reporting failed for {image.name}')
    else:
        if sum(line.startswith('assignment=DmlExecutionProvider ') for line in lines) != 1:
            raise RuntimeError(f'YOLO session was not initialized exactly once for {image.name}')
        if sum(line.startswith('OCR assignment=DmlExecutionProvider ') for line in lines) != 1:
            raise RuntimeError(f'OCR session was not initialized exactly once for {image.name}')
    for line in lines:
        if line.startswith('FRAME index='):
            fields = dict(part.split('=', 1) for part in line.split()[1:])
            if int(fields['index']) != len(output) + 1:
                raise RuntimeError(f'Unexpected frame index in {image.name}')
            sequences.append(int(fields['sequence']))
            output.append([])
        elif line.startswith(('OCR box=', 'ICON class=', 'ROW ', 'MERGED ')):
            if not output:
                raise RuntimeError(f'Output before frame header in {image.name}')
            output[-1].append(line)
    if len(output) != frames or any(b <= a for a, b in zip(sequences, sequences[1:])):
        raise RuntimeError(f'Frame count or sequence mismatch in {image.name}')
    for records in output:
        if not any(line.startswith('OCR box=') for line in records):
            raise RuntimeError(f'No OCR regions in {image.name}')
        if not any(line.startswith('MERGED ') for line in records):
            raise RuntimeError(f'No assembled rows in {image.name}')
    if any(records != output[0] for records in output[1:]):
        raise RuntimeError(f'Results changed between captures of {image.name}')
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('images', nargs='+', type=pathlib.Path)
    parser.add_argument('--expect-merged', help='Require this exact merged text in every frame')
    parser.add_argument('--frames', type=int, default=1, choices=range(1, 1001), metavar='N')
    parser.add_argument('--compare-auto', choices=('ep-auto', 'ep-auto-install'),
                        help='Also compare automatic EP merged text; ep-auto-install may install providers')
    parser.add_argument('--allow-nfkc-differences', action='store_true',
                        help='Permit and report text differences that disappear under NFKC normalization')
    args = parser.parse_args()
    if args.allow_nfkc_differences and not args.compare_auto:
        parser.error('--allow-nfkc-differences requires --compare-auto')
    executable = ROOT / 'x64' / 'Release' / 'capture_yolo_ocr' / 'ffxiv_dx11.exe'
    for image in args.images:
        image = image.resolve(strict=True)
        verified = run(executable, image, 'verified', args.frames)
        gpu_only = run(executable, image, 'gpu-only', args.frames)
        if verified != gpu_only:
            raise RuntimeError(f'Verified and GPU-only outputs differ for {image.name}')
        if args.expect_merged and any(not any(line.startswith('MERGED ') and line.partition(' text=')[2] == args.expect_merged for line in frame) for frame in verified):
            raise RuntimeError(f'Expected merged text not found in {image.name}')
        if args.compare_auto:
            automatic = run(executable, image, args.compare_auto, args.frames)
            merged = lambda frames: [[line.partition(' text=')[::2] for line in frame if line.startswith('MERGED ')] for frame in frames]
            expected_rows, actual_rows = merged(verified), merged(automatic)
            if [[row[0] for row in frame] for frame in actual_rows] != [[row[0] for row in frame] for frame in expected_rows]:
                raise RuntimeError(f'Automatic EP merge structure differs from DirectML for {image.name}')
            differences = [(expected[1], actual[1]) for expected_frame, actual_frame in zip(expected_rows, actual_rows)
                           for expected, actual in zip(expected_frame, actual_frame) if expected[1] != actual[1]]
            if differences and (not args.allow_nfkc_differences or any(unicodedata.normalize('NFKC', expected) != unicodedata.normalize('NFKC', actual) for expected, actual in differences)):
                raise RuntimeError(f'Automatic EP merged text differs from DirectML for {image.name}: {len(differences)} lines')
            if differences:
                print(f'{image.name}: {len(differences)} merged lines differ exactly but match under NFKC')
        print(f'{image.name}: checks passed for {len(verified)} frames')


if __name__ == '__main__':
    try:
        main()
    except (OSError, RuntimeError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
