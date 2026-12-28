"""Send-level evaluation for the battle-log pipeline (Phase 0).

The pipeline under test is `log_worker.exe`, driven by `log_replay.py`. Its output is a
JSONL stream of `frame` and `finish` records, each carrying the `logs` (sends) it produced.
This script compares those sends against a hand-verified ground truth and reports how well
the pipeline grouped, concatenated and flagged them.

Two subcommands:

    template   Turn a replay output into a ground-truth skeleton to be corrected by hand.
    evaluate   Score a replay output against a ground-truth file.

Ground truth is JSONL. The first record is a header, the rest are expected sends:

    {"type": "ground_truth_metadata", "source": "...", "verified": true, "sends": 42}
    {"index": 0, "text": "...", "has_timestamp": false, "row_count": 2, "notes": []}

`row_count` is how many visual rows the entry occupied on screen; it is the only way to
score row grouping, because the concatenated text alone cannot reveal a wrong split.
"""

import argparse
import difflib
import json
import os
import sys
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

# Notes that mean "the pipeline is unsure about this send". Kept in sync with
# src/ocr/offline_rows.cpp (IsRowLevelNote) plus the commit-time notes.
UNCERTAIN_NOTES = frozenset(
    {
        "ambiguous_wrap",
        "orphan_continuation",
        "child_after_send",
        "row_id_changed",
        "duplicate_provisional_id",
        "detection_gap",
        "indent_unknown",
        "ocr_missing",
        "eof_flush_possibly_incomplete",
        "scroll_off_inferred_from_top_exit",
    }
)


def iter_jsonl(path: str) -> Iterable[Dict[str, Any]]:
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            yield json.loads(line)


def load_replay(path: str) -> Tuple[Dict[str, Any], List[Dict[str, Any]]]:
    """Return (metadata, sends) from a log_worker replay output."""
    metadata: Dict[str, Any] = {}
    sends: List[Dict[str, Any]] = []
    for record in iter_jsonl(path):
        kind = record.get("type")
        if kind == "replay_metadata":
            metadata = record
        elif kind in ("frame", "finish"):
            for log in record.get("logs") or []:
                sends.append(log)
    return metadata, sends


def load_ground_truth(path: str) -> Tuple[Dict[str, Any], List[Dict[str, Any]]]:
    metadata: Dict[str, Any] = {}
    expected: List[Dict[str, Any]] = []
    for record in iter_jsonl(path):
        if record.get("type") == "ground_truth_metadata":
            metadata = record
        else:
            expected.append(record)
    return metadata, expected


def normalize(text: str) -> str:
    """Comparison form: whitespace is not meaningful in the battle log."""
    return "".join(text.split())


def levenshtein(reference: str, hypothesis: str) -> int:
    if reference == hypothesis:
        return 0
    if not reference:
        return len(hypothesis)
    if not hypothesis:
        return len(reference)
    previous = list(range(len(hypothesis) + 1))
    current = [0] * (len(hypothesis) + 1)
    for i, ref_char in enumerate(reference, 1):
        current[0] = i
        for j, hyp_char in enumerate(hypothesis, 1):
            cost = 0 if ref_char == hyp_char else 1
            current[j] = min(previous[j] + 1, current[j - 1] + 1, previous[j - 1] + cost)
        previous, current = current, previous
    return previous[len(hypothesis)]


def character_error_rate(reference: str, hypothesis: str) -> float:
    if not reference:
        return 0.0 if not hypothesis else 1.0
    return levenshtein(reference, hypothesis) / len(reference)


def align(
    expected: Sequence[Dict[str, Any]], actual: Sequence[Dict[str, Any]]
) -> List[Tuple[str, Optional[int], Optional[int]]]:
    """Pair expected and actual sends by text similarity.

    Sends are produced in screen order, so a sequence alignment is the right model: a
    missing send shows up as a delete, a spurious one as an insert, and a mis-grouped one
    as a replace. Matching on text (not on index) keeps a single early mistake from
    shifting every later comparison.
    """
    ref = [normalize(s.get("text", "")) for s in expected]
    hyp = [normalize(s.get("text", "")) for s in actual]
    matcher = difflib.SequenceMatcher(a=ref, b=hyp, autojunk=False)
    pairs: List[Tuple[str, Optional[int], Optional[int]]] = []
    for tag, i1, i2, j1, j2 in matcher.get_opcodes():
        if tag == "equal":
            for offset in range(i2 - i1):
                pairs.append(("match", i1 + offset, j1 + offset))
            continue
        # Within a replace block, pair the closest texts so the CER stays meaningful.
        remaining = list(range(j1, j2))
        for i in range(i1, i2):
            if not remaining:
                pairs.append(("missing", i, None))
                continue
            best = min(remaining, key=lambda j: character_error_rate(ref[i], hyp[j]))
            pairs.append(("replace", i, best))
            remaining.remove(best)
        for j in remaining:
            pairs.append(("extra", None, j))
    return pairs


def evaluate(
    expected: Sequence[Dict[str, Any]], actual: Sequence[Dict[str, Any]]
) -> Dict[str, Any]:
    pairs = align(expected, actual)
    matched = [p for p in pairs if p[0] in ("match", "replace")]
    missing = [p for p in pairs if p[0] == "missing"]
    extra = [p for p in pairs if p[0] == "extra"]

    exact = 0
    cer_total = 0.0
    row_count_ok = 0
    row_count_scored = 0
    timestamp_ok = 0
    timestamp_scored = 0
    uncertain_expected = 0
    uncertain_actual = 0
    uncertain_agreed = 0
    worst: List[Dict[str, Any]] = []

    for _, i, j in matched:
        ref = expected[i]
        hyp = actual[j]
        ref_text = normalize(ref.get("text", ""))
        hyp_text = normalize(hyp.get("text", ""))
        cer = character_error_rate(ref_text, hyp_text)
        cer_total += cer
        if ref_text == hyp_text:
            exact += 1
        else:
            worst.append(
                {
                    "expected": ref.get("text", ""),
                    "actual": hyp.get("text", ""),
                    "cer": round(cer, 4),
                    "notes": hyp.get("notes") or [],
                }
            )

        if "row_count" in ref:
            row_count_scored += 1
            if int(ref["row_count"]) == len(hyp.get("row_ids") or []):
                row_count_ok += 1

        if "has_timestamp" in ref:
            timestamp_scored += 1
            if bool(ref["has_timestamp"]) == bool(hyp.get("has_timestamp")):
                timestamp_ok += 1

        ref_uncertain = bool(ref.get("uncertain")) or bool(
            UNCERTAIN_NOTES.intersection(ref.get("notes") or [])
        )
        hyp_uncertain = bool(hyp.get("uncertain")) or bool(
            UNCERTAIN_NOTES.intersection(hyp.get("notes") or [])
        )
        uncertain_expected += int(ref_uncertain)
        uncertain_actual += int(hyp_uncertain)
        uncertain_agreed += int(ref_uncertain == hyp_uncertain)

    for _, i, _ in missing:
        worst.append({"expected": expected[i].get("text", ""), "actual": None, "cer": 1.0, "notes": ["missing"]})
    for _, _, j in extra:
        worst.append({"expected": None, "actual": actual[j].get("text", ""), "cer": 1.0, "notes": ["extra"]})

    worst.sort(key=lambda w: -w["cer"])
    matched_count = len(matched)
    return {
        "expected_sends": len(expected),
        "actual_sends": len(actual),
        "matched": matched_count,
        "missing": len(missing),
        "extra": len(extra),
        "exact_match": exact,
        "exact_match_rate": exact / matched_count if matched_count else 0.0,
        "mean_cer": cer_total / matched_count if matched_count else 0.0,
        "row_count_accuracy": row_count_ok / row_count_scored if row_count_scored else None,
        "row_count_scored": row_count_scored,
        "timestamp_accuracy": timestamp_ok / timestamp_scored if timestamp_scored else None,
        "timestamp_scored": timestamp_scored,
        "uncertain_expected": uncertain_expected,
        "uncertain_actual": uncertain_actual,
        "uncertain_agreement": uncertain_agreed / matched_count if matched_count else None,
        "worst": worst[:20],
    }


def format_report(metrics: Dict[str, Any], metadata: Dict[str, Any]) -> str:
    lines: List[str] = []
    if metadata:
        lines.append(f"input      : {metadata.get('input', '?')}")
        lines.append(f"sampled    : {metadata.get('sampled_frames', '?')} frames")
    lines.append(f"sends      : expected {metrics['expected_sends']}, actual {metrics['actual_sends']}")
    lines.append(
        f"alignment  : {metrics['matched']} matched, {metrics['missing']} missing, {metrics['extra']} extra"
    )
    lines.append(
        f"exact text : {metrics['exact_match']}/{metrics['matched']} "
        f"({metrics['exact_match_rate'] * 100:.1f}%)"
    )
    lines.append(f"mean CER   : {metrics['mean_cer'] * 100:.2f}%")
    if metrics["row_count_accuracy"] is not None:
        lines.append(f"row count  : {metrics['row_count_accuracy'] * 100:.1f}% ({metrics['row_count_scored']} scored)")
    if metrics["timestamp_accuracy"] is not None:
        lines.append(
            f"timestamp  : {metrics['timestamp_accuracy'] * 100:.1f}% ({metrics['timestamp_scored']} scored)"
        )
    if metrics["uncertain_agreement"] is not None:
        lines.append(
            f"uncertain  : agreement {metrics['uncertain_agreement'] * 100:.1f}% "
            f"(expected {metrics['uncertain_expected']}, actual {metrics['uncertain_actual']})"
        )
    if metrics["worst"]:
        lines.append("")
        lines.append("worst sends:")
        for item in metrics["worst"]:
            lines.append(f"  CER {item['cer'] * 100:6.2f}%  notes={','.join(item['notes']) or '-'}")
            lines.append(f"    expected: {item['expected']}")
            lines.append(f"    actual  : {item['actual']}")
    return "\n".join(lines)


def write_template(replay_path: str, output_path: str, verified: bool) -> int:
    metadata, sends = load_replay(replay_path)
    with open(output_path, "w", encoding="utf-8", newline="\n") as handle:
        header = {
            "type": "ground_truth_metadata",
            "source": replay_path,
            "input": metadata.get("input"),
            "verified": verified,
            "sends": len(sends),
        }
        handle.write(json.dumps(header, ensure_ascii=False) + "\n")
        for index, send in enumerate(sends):
            record = {
                "index": index,
                "text": send.get("text", ""),
                "has_timestamp": bool(send.get("has_timestamp")),
                "row_count": len(send.get("row_ids") or []),
                "notes": [],
            }
            handle.write(json.dumps(record, ensure_ascii=False) + "\n")
    return len(sends)


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    template = sub.add_parser("template", help="write a ground-truth skeleton from a replay output")
    template.add_argument("--replay", required=True, help="log_worker replay output (JSONL)")
    template.add_argument("--output", required=True, help="ground-truth file to write")
    template.add_argument(
        "--verified",
        action="store_true",
        help="mark the skeleton as already verified (only when the replay is known to be correct)",
    )

    score = sub.add_parser("evaluate", help="score a replay output against ground truth")
    score.add_argument("--replay", required=True, help="log_worker replay output (JSONL)")
    score.add_argument("--truth", required=True, help="hand-verified ground truth (JSONL)")
    score.add_argument("--json", dest="json_out", default=None, help="also write the metrics as JSON")
    score.add_argument("--max-cer", type=float, default=None, help="fail if mean CER exceeds this (0..1)")
    score.add_argument(
        "--min-exact", type=float, default=None, help="fail if the exact-match rate is below this (0..1)"
    )

    args = parser.parse_args(argv)

    if args.command == "template":
        count = write_template(args.replay, args.output, args.verified)
        print(f"wrote {count} expected sends to {args.output}")
        return 0

    metadata, sends = load_replay(args.replay)
    truth_metadata, expected = load_ground_truth(args.truth)
    if not expected:
        print(f"error: {args.truth} contains no expected sends", file=sys.stderr)
        return 2
    if not truth_metadata.get("verified", False):
        print(
            f"warning: {args.truth} is not marked verified; the numbers below only measure "
            "agreement with an unverified skeleton",
            file=sys.stderr,
        )

    metrics = evaluate(expected, sends)
    print(format_report(metrics, metadata))

    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8", newline="\n") as handle:
            json.dump({"metrics": metrics, "replay": metadata, "truth": truth_metadata}, handle, ensure_ascii=False, indent=2)
            handle.write("\n")

    failed = False
    if args.max_cer is not None and metrics["mean_cer"] > args.max_cer:
        print(f"error: mean CER {metrics['mean_cer']:.4f} exceeds {args.max_cer}", file=sys.stderr)
        failed = True
    if args.min_exact is not None and metrics["exact_match_rate"] < args.min_exact:
        print(
            f"error: exact-match rate {metrics['exact_match_rate']:.4f} is below {args.min_exact}",
            file=sys.stderr,
        )
        failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
