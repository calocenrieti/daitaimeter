"""Offline, experimental physical-row tracker; not for production or truth extraction.

Tracker(width, height, dwell_seconds=5.0, lost_seconds=1.0, grace_frames=2)
accepts sample_yolo_ocr.process()['rows'] via step(frame_number, seconds, rows).
step returns provisional records and newly committed logical records;
finish(frame_number, seconds) commits remaining records once. Unwrapped records
retain the physical-row API. row_id is a local provisional row ID, NOT a YOLO
ID or ByteTrack ID. Commit is not proof of truth.

Matching, visibility, timeouts, edge clipping, and wrapping are heuristic. Video
sampling can miss whole rows or movement between samples. A record's warnings,
observation times and gaps must be retained downstream. Committed rows remain as
short-lived tombstones to prevent repeated emission, which can suppress a genuinely
new identical row; ambiguous associations are never silently resolved. Committed
identities are retained during absence for up to max(5*dwell_seconds,
5*lost_seconds), after which reappearance may be emitted again. Provisional
'suppressed_committed' records expose potentially false suppression. Commit-once
is per provisional identity, not a guarantee of deduplication across identities.
Wrap groups are heuristic and frozen when first observed; group changes or ID
conflicts are flagged, not silently regrouped. Group commits wait for all physical
members and contain their original records and reasons. A group can be held until
EOF. A grouped record's row_id and row refer to its first physical row; inspect
physical_row_ids and physical_rows for all member IDs, geometry, times and reasons.
Dwell is inferred from successive samples at most one second apart, with
unchanged content and position; skipped frames remain unobserved, not proof of
continuous stillness. For consecutive samples, a consensus from at least three
unique exact strings can resolve duplicate-text candidates near predicted scroll
positions, including moves up to half the image height. This remains uncertain
and can conflate separate identical events. Missing observations never use the
prediction. Conflicting or weak anchor votes
fall back to conservative ambiguous matching. Rapid movement can defeat
association. Inputs must have strictly increasing frame and time; finish can
reuse the last pair or advance both. No detector, video decoder or OCR is run.
Real-world correctness is not
guaranteed; this prototype must not be used in production.
"""

import copy
import math
import statistics
from collections import Counter
from difflib import SequenceMatcher

from wrap_rules import wrap_reasons

_SAMPLING = 'discrete_sampling_may_miss_rows_or_motion'


def _number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def _row_data(row):
    if not isinstance(row, dict) or not isinstance(row.get('text'), str):
        raise ValueError('each row must contain text and geometry')
    if not all(_number(row.get(k)) for k in ('center_y', 'x1', 'x2')) or row['x1'] > row['x2']:
        raise ValueError('invalid row geometry')
    items = row.get('items')
    if not isinstance(items, list) or not items:
        raise ValueError('each row requires items with class_id and box')
    for item in items:
        if not isinstance(item, dict) or not isinstance(item.get('class_id'), int) or isinstance(item['class_id'], bool):
            raise ValueError('invalid item class_id')
        box = item.get('box')
        if not isinstance(box, (tuple, list)) or len(box) != 4 or not all(_number(v) for v in box) or box[0] > box[2] or box[1] > box[3]:
            raise ValueError('invalid item box')
    data = copy.deepcopy(row)
    data['items'].sort(key=lambda item: item['box'][0])
    data['_y1'] = min(item['box'][1] for item in items)
    data['_y2'] = max(item['box'][3] for item in items)
    return data


def _public_row(row):
    return {k: copy.deepcopy(v) for k, v in row.items() if not k.startswith('_')}


def _height(row):
    return max(1.0, row['_y2'] - row['_y1'])


def _position(row):
    return (row['center_y'], row['x1'], row['x2'], tuple(tuple(item['box']) for item in row['items']))


def _similar(a, b, width, height, displacement=0):
    # Text and leading structural icons both matter; OCR changes are tolerated only
    # for long strings. The broad spatial gate intentionally exposes ambiguity.
    left, right = a['text'], b['text']
    if not left or not right:
        return False
    if left != right and (min(len(left), len(right)) < 8 or SequenceMatcher(None, left, right).ratio() < 0.9):
        return False
    if [i['class_id'] for i in a['items'] if i['class_id'] in (8, 9)] != [i['class_id'] for i in b['items'] if i['class_id'] in (8, 9)]:
        return False
    h = max(_height(a), _height(b))
    return (abs(b['center_y'] - a['center_y'] - displacement) <= max(3 * h, height * .15)
            and abs(a['x1'] - b['x1']) <= max(2 * h, width * .03)
            and abs(a['x2'] - b['x2']) <= max(3 * h, width * .15))


def _scroll_consensus(tracks, observations, previous_frame, width, height):
    previous = [t for t in tracks if not t['missing'] and t['last_frame'] == previous_frame]
    old_counts = Counter(t['row']['text'] for t in previous)
    new_counts = Counter(r['text'] for r in observations)
    by_text = {r['text']: r for r in observations if new_counts[r['text']] == 1}
    votes = []
    heights = []
    for t in previous:
        row = t['row']
        text = row['text']
        if len(text) < 3 or old_counts[text] != 1 or new_counts[text] != 1:
            continue
        candidate = by_text[text]
        displacement = candidate['center_y'] - row['center_y']
        # Unique exact text and horizontal/structural checks precede any vertical
        # limit; large scrolls must be able to vote for their own displacement.
        if abs(displacement) > height * .5 or not _similar(row, candidate, width, height, displacement):
            continue
        votes.append(displacement)
        heights.append(_height(row))
    if len(votes) < 3:
        return None
    tolerance = max(2.0, statistics.median(heights) * .2)
    clusters = [[v for v in votes if abs(v - center) <= tolerance] for center in votes]
    best = max(clusters, key=len)
    if len(best) < 3 or len(best) < math.ceil(len(votes) * .75):
        return None
    displacement = statistics.median(best)
    if any(abs(v - displacement) > tolerance for v in votes if v not in best):
        # A second supported motion is a conflict, not a basis for a guess.
        outliers = [v for v in votes if abs(v - displacement) > tolerance]
        if len(outliers) >= 2:
            return None
    return displacement, max(2.0, statistics.median(heights) * .3), len(best), len(votes)


class Tracker:
    def __init__(self, width, height, dwell_seconds=5.0, lost_seconds=1.0, grace_frames=2):
        if not all(_number(x) and x > 0 for x in (width, height, dwell_seconds, lost_seconds)):
            raise ValueError('dimensions and durations must be finite and positive')
        if not isinstance(grace_frames, int) or isinstance(grace_frames, bool) or grace_frames < 0:
            raise ValueError('grace_frames must be a nonnegative integer')
        self.width, self.height = width, height
        self.dwell_seconds, self.lost_seconds, self.grace_frames = dwell_seconds, lost_seconds, grace_frames
        self._tracks = []
        self._groups = []
        self._next_id = 1
        self._frame = self._seconds = None
        self._finished = False

    def _time(self, frame, seconds, finish=False):
        if not isinstance(frame, int) or isinstance(frame, bool) or frame < 0 or not _number(seconds) or seconds < 0:
            raise ValueError('frame and seconds must be nonnegative and finite')
        if self._finished:
            raise ValueError('tracker is already finished')
        if self._frame is not None:
            same = frame == self._frame and seconds == self._seconds
            if not (finish and same) and (frame <= self._frame or seconds <= self._seconds):
                raise ValueError('frame and seconds must both increase')

    def _new(self, row, frame, seconds, warnings=()):
        track = {'id': self._next_id, 'row': row, 'first_frame': frame, 'first_seconds': seconds,
                 'last_frame': frame, 'last_seconds': seconds, 'stationary_since': seconds,
                 'anchor': _position(row), 'missing': 0, 'gaps': [],
                 'warnings': {_SAMPLING, *warnings}, 'committed': False, 'group': None,
                 'emitted': False}
        self._next_id += 1
        self._tracks.append(track)
        return track

    def _edge_warnings(self, row):
        result = []
        if row['_y1'] <= 1:
            result.append('top_edge_may_be_clipped')
        if row['_y2'] >= self.height - 1:
            result.append('bottom_edge_may_be_clipped')
        if row['x1'] <= 1 or row['x2'] >= self.width - 1:
            result.append('horizontal_edge_may_be_clipped')
        return result

    def _record(self, t, frame, seconds, reason=None):
        warnings = t['warnings'] | set(self._edge_warnings(t['row']))
        gaps = copy.deepcopy(t['gaps'])
        if t['missing'] and frame > t['last_frame']:
            gaps.append({'after_frame': t['last_frame'], 'after_seconds': t['last_seconds'],
                         'before_frame': frame, 'before_seconds': seconds,
                         'missing_step_calls': t['missing'], 'open': True})
            warnings.add('unobserved_interval')
        result = {'row_id': t['id'], 'text': t['row']['text'], 'row': _public_row(t['row']),
                  'first_frame': t['first_frame'], 'first_seconds': t['first_seconds'],
                  'last_observed_frame': t['last_frame'], 'last_observed_seconds': t['last_seconds'],
                  'as_of_frame': frame, 'as_of_seconds': seconds,
                  'unobserved_intervals': gaps, 'warnings': sorted(warnings),
                  'uncertain': True, 'status': 'committed' if reason else ('missing' if t['missing'] else 'visible')}
        if 'last_scroll_match' in t:
            result['last_scroll_match'] = copy.deepcopy(t['last_scroll_match'])
        if reason:
            result['reason'] = reason
            result['commit_frame'], result['commit_seconds'] = frame, seconds
        return result

    def _commit(self, t, frame, seconds, reason):
        t['committed'] = True
        t['commit_record'] = self._record(t, frame, seconds, reason)
        return t

    def step(self, frame_number, seconds, rows):
        self._time(frame_number, seconds)
        if not isinstance(rows, (list, tuple)):
            raise ValueError('rows must be a list')
        observations = sorted((_row_data(row) for row in rows), key=lambda r: r['center_y'])
        committed = []
        # Uncommitted identities time out; committed tombstones survive longer.
        for t in self._tracks:
            retention = max(5 * self.dwell_seconds, 5 * self.lost_seconds) if t['committed'] else self.lost_seconds
            if t['missing'] and seconds - t['last_seconds'] >= retention:
                t['warnings'].add('tracking_lost')
                if not t['committed']:
                    committed.append(self._commit(t, frame_number, seconds, 'lost_timeout'))
                t['_expired'] = True
        expired = [t for t in self._tracks if t.get('_expired')]
        tracks = [t for t in self._tracks if not t.get('_expired')]
        edges = {t['id']: [j for j, r in enumerate(observations) if _similar(t['row'], r, self.width, self.height)] for t in tracks}
        consensus = None
        if self._frame is not None and seconds - self._seconds <= 1.0:
            consensus = _scroll_consensus(tracks, observations, self._frame, self.width, self.height)
        if consensus is not None:
            displacement, tolerance, _, _ = consensus
            for t in tracks:
                if t['missing'] or t['last_frame'] != self._frame:
                    continue
                for j, r in enumerate(observations):
                    if (j not in edges[t['id']] and t['row']['text'] == r['text'] and
                            abs(r['center_y'] - t['row']['center_y'] - displacement) <= tolerance and
                            _similar(t['row'], r, self.width, self.height, displacement)):
                        edges[t['id']].append(j)
        reverse = {j: [t for t in tracks if j in edges[t['id']]] for j in range(len(observations))}
        pairs = [(t, js[0]) for t in tracks if len(js := edges[t['id']]) == 1 and len(reverse[js[0]]) == 1]
        predicted_ids = set()
        conflicts = set()
        conflict_rows = set()
        if consensus is not None:
            displacement, tolerance, support, votes = consensus
            current = [t for t in tracks if not t['missing'] and t['last_frame'] == self._frame]
            current_ids = {t['id'] for t in current}
            predicted = {t['id']: [j for j in edges[t['id']]
                                    if t['row']['text'] == observations[j]['text'] and
                                    abs(observations[j]['center_y'] - t['row']['center_y'] - displacement) <= tolerance]
                         for t in current}
            pred_reverse = {j: [t for t in current if j in predicted[t['id']]] for j in range(len(observations))}
            resolved = [(t, js[0]) for t in current if len(js := predicted[t['id']]) == 1 and len(pred_reverse[js[0]]) == 1]
            # A recently missing identical row at the predicted position is a
            # competing identity: do not arbitrarily favor the visible track.
            for t, j in resolved:
                for stale in tracks:
                    if (stale['id'] not in current_ids and j in edges[stale['id']] and
                            stale['row']['text'] == observations[j]['text'] and
                            abs(stale['row']['center_y'] - observations[j]['center_y']) <= tolerance):
                        conflicts.update((t['id'], stale['id']))
                        conflict_rows.add(j)
            resolved = [(t, j) for t, j in resolved if t['id'] not in conflicts and j not in conflict_rows]
            resolved_ids = {t['id'] for t, _ in resolved}
            resolved_rows = {j for _, j in resolved}
            # Unique OCR-fuzzy matches are retained only when consistent with motion.
            pairs = [(t, j) for t, j in pairs if t['id'] not in resolved_ids and j not in resolved_rows
                     and t['id'] not in conflicts and j not in conflict_rows
                     and (t['id'] not in current_ids or
                          abs(observations[j]['center_y'] - t['row']['center_y'] - displacement) <= tolerance)]
            pairs.extend(resolved)
            predicted_ids = resolved_ids
        # Reject all crossings rather than choosing an arbitrary order.
        crossing = set()
        for i, (a, aj) in enumerate(pairs):
            for b, bj in pairs[i + 1:]:
                if (a['row']['center_y'] - b['row']['center_y']) * (aj - bj) < 0:
                    crossing.update((a['id'], b['id']))
        pairs = [(t, j) for t, j in pairs if t['id'] not in crossing]
        matched = {t['id']: j for t, j in pairs}
        used = set(matched.values())
        for t in tracks:
            if t['id'] in matched:
                row = observations[matched[t['id']]]
                if t['id'] in predicted_ids:
                    t['warnings'].add('scroll_prediction_match_may_conflate_identical_events')
                    t['last_scroll_match'] = {'from_frame': self._frame, 'to_frame': frame_number,
                                              'displacement_y': displacement, 'tolerance_px': tolerance,
                                              'support': support, 'votes': votes,
                                              'residual_px': row['center_y'] - t['row']['center_y'] - displacement}
                interval = seconds - t['last_seconds']
                if t['missing'] or frame_number - t['last_frame'] > 1 or interval > 1.0:
                    t['gaps'].append({'after_frame': t['last_frame'], 'after_seconds': t['last_seconds'],
                                      'before_frame': frame_number, 'before_seconds': seconds,
                                      'missing_step_calls': t['missing']})
                    t['warnings'].add('unobserved_interval')
                old = t['row']
                content_changed = (old['text'] != row['text'] or
                                   [(i['class_id'], i.get('text')) for i in old['items']] !=
                                   [(i['class_id'], i.get('text')) for i in row['items']])
                if content_changed:
                    t['warnings'].add('ocr_or_content_changed')
                    if t['group'] is not None:
                        for member in t['group']['members']:
                            member['warnings'].add('wrap_group_content_changed')
                position = _position(row)
                moved = position != t['anchor']
                if abs(old['center_y'] - row['center_y']) > _height(row):
                    t['warnings'].add('rapid_scroll_tracking_uncertain')
                if moved:
                    t['warnings'].add('position_changed_stationary_reset')
                if t['missing'] or interval > 1.0 or content_changed or moved:
                    t['stationary_since'], t['anchor'] = seconds, position
                    if interval > 1.0:
                        t['warnings'].add('long_sample_interval_stationary_reset')
                t.update(row=row, last_frame=frame_number, last_seconds=seconds, missing=0)
                t['warnings'].update(self._edge_warnings(row))
                if not t['committed'] and seconds - t['stationary_since'] >= self.dwell_seconds:
                    t['warnings'].add('stationary_only_at_sample_times')
                    committed.append(self._commit(t, frame_number, seconds, 'stationary_dwell'))
            else:
                t['missing'] += 1
                t['stationary_since'] = seconds
                if edges[t['id']] or t['id'] in crossing:
                    t['warnings'].add('ambiguous_match_tracking_failed')
                    if t['id'] in conflicts:
                        t['warnings'].add('scroll_prediction_competing_missing_identity')
                    elif consensus is not None:
                        t['warnings'].add('scroll_prediction_or_row_order_conflict')
                else:
                    t['warnings'].add('not_observed_tracking_may_have_failed')
                    if observations:
                        t['warnings'].add('rapid_scroll_or_id_change_possible')
                near_top = t['row']['_y1'] <= max(2.0, 2 * _height(t['row']))
                if not t['committed'] and near_top and not edges[t['id']] and t['id'] not in crossing and t['missing'] > self.grace_frames:
                    t['warnings'].add('top_exit_is_inferred')
                    committed.append(self._commit(t, frame_number, seconds, 'top_exit_after_grace'))
                elif not t['committed'] and seconds - t['last_seconds'] >= self.lost_seconds:
                    t['warnings'].add('tracking_lost')
                    committed.append(self._commit(t, frame_number, seconds, 'lost_timeout'))
        for j, row in enumerate(observations):
            if j in used:
                continue
            warnings = set(self._edge_warnings(row))
            if reverse[j] or any(t['id'] in crossing and j in edges[t['id']] for t in tracks):
                warnings.add('ambiguous_match_new_identity')
            if j in conflict_rows:
                warnings.add('scroll_prediction_competing_missing_identity')
            if any(_similar(t['row'], row, self.width, self.height) for t in expired):
                warnings.add('possible_reappearance_after_timeout')
            self._new(row, frame_number, seconds, warnings)
        self._tracks = [t for t in self._tracks if not t.get('_expired')]
        self._frame, self._seconds = frame_number, seconds
        provisional = self._provisional(frame_number, seconds)
        return {'provisional': provisional, 'committed': self._emit_ready(committed, frame_number, seconds)}

    def _link_wrap(self, a, b, frame, reasons):
        ga, gb = a['group'], b['group']
        if ga is not None and ga is gb:
            ids = [t['id'] for t in ga['members']]
            if ids.index(b['id']) != ids.index(a['id']) + 1:
                for t in ga['members']:
                    t['warnings'].add('wrap_group_order_or_id_conflict')
                return False
            return True
        if ga is None and gb is None and not a['committed'] and not b['committed']:
            group = {'members': [a, b], 'created_frame': frame, 'emitted': False, 'wrap_reasons': list(reasons)}
            a['group'] = b['group'] = group
            self._groups.append(group)
            return True
        if ga is not None and gb is None and ga['created_frame'] == frame and not b['committed'] and ga['members'][-1] is a:
            ga['members'].append(b)
            ga['wrap_reasons'].extend(reasons)
            b['group'] = ga
            return True
        for t in (a, b):
            t['warnings'].add('wrap_group_changed_or_id_conflict')
            if t['group'] is not None:
                for member in t['group']['members']:
                    member['warnings'].add('wrap_group_changed_or_id_conflict')
        return False

    def _emit_ready(self, newly_committed, frame, seconds):
        result = []
        for t in newly_committed:
            if t['group'] is None and not t['emitted']:
                t['emitted'] = True
                result.append(t['commit_record'])
        for group in self._groups:
            members = group['members']
            if group['emitted'] or not all(t['committed'] for t in members):
                continue
            physical = []
            for t in members:
                rec = copy.deepcopy(t['commit_record'])
                rec['warnings'] = sorted(set(rec['warnings']) | t['warnings'])
                physical.append(rec)
                t['emitted'] = True
            group['emitted'] = True
            group_warnings = {'wrap_is_heuristic'}
            if len({(r['last_observed_frame'], r['last_observed_seconds']) for r in physical}) > 1:
                group_warnings.add('wrap_members_last_observed_at_different_times')
            if len({(r['commit_frame'], r['commit_seconds']) for r in physical}) > 1:
                group_warnings.add('wrap_members_committed_at_different_times')
            logical = copy.deepcopy(physical[0])
            logical.update(text=''.join(r['text'] for r in physical),
                           physical_row_ids=[t['id'] for t in members], physical_rows=physical,
                           wrap_reasons=list(group['wrap_reasons']),
                           reason='wrapped_group', commit_frame=frame, commit_seconds=seconds,
                           as_of_frame=frame, as_of_seconds=seconds, uncertain=True,
                           unobserved_intervals=[gap for rec in physical for gap in rec['unobserved_intervals']],
                           warnings=sorted({w for rec in physical for w in rec['warnings']} | group_warnings))
            result.append(logical)
        self._groups = [group for group in self._groups if not group['emitted']]
        return result

    def _provisional(self, frame, seconds):
        missing = [self._record(t, frame, seconds) for t in self._tracks if t['missing'] and not t['committed']]
        suppressed = []
        for t in self._tracks:
            if t['committed'] and not t['missing']:
                rec = self._record(t, frame, seconds)
                waiting = t['group'] is not None and not t['emitted']
                rec['status'] = 'pending_group' if waiting else 'suppressed_committed'
                warning = 'waiting_for_wrap_group_members' if waiting else 'suppression_may_hide_new_identical_row'
                rec['warnings'] = sorted(set(rec['warnings'] + [warning]))
                suppressed.append(rec)
        for group in self._groups:
            if not group['emitted']:
                for t in group['members']:
                    if t['committed'] and t['missing']:
                        rec = self._record(t, frame, seconds)
                        rec['status'] = 'pending_group'
                        rec['warnings'] = sorted(set(rec['warnings'] + ['waiting_for_wrap_group_members']))
                        suppressed.append(rec)
        visible = [t for t in self._tracks if not t['missing'] and not t['committed']]
        if not visible:
            return missing + suppressed
        # Include committed visible rows when estimating the common physical left margin.
        all_visible = [t for t in self._tracks if not t['missing']]
        base_x = min(t['row']['x1'] for t in all_visible)
        heights = [item['box'][3] - item['box'][1] for t in all_visible
                   for item in t['row']['items'] if item['class_id'] == 0]
        line_height = statistics.median(heights) if heights else statistics.median(_height(t['row']) for t in all_visible)
        ordered = sorted(all_visible, key=lambda t: t['row']['center_y'])
        positions = {t['id']: index for index, t in enumerate(ordered)}
        for a, b in zip(ordered, ordered[1:]):
            candidate = wrap_reasons(a['row'], b['row'], base_x, self.width, line_height)
            ga, gb = a['group'], b['group']
            if candidate and (ga is not None or gb is not None) and ga is not gb:
                for t in (a, b):
                    t['warnings'].add('wrap_group_changed_or_id_conflict')
                    if t['group'] is not None:
                        for member in t['group']['members']:
                            member['warnings'].add('wrap_group_changed_or_id_conflict')
        for group in self._groups:
            if group['emitted']:
                continue
            for a, b in zip(group['members'], group['members'][1:]):
                if a['id'] not in positions or b['id'] not in positions:
                    continue
                valid = (positions[b['id']] == positions[a['id']] + 1 and
                         wrap_reasons(a['row'], b['row'], base_x, self.width, line_height))
                if not valid:
                    for member in group['members']:
                        member['warnings'].add('wrap_group_changed_or_id_conflict')
        result = []
        previous = None
        for t in ordered:
            row = t['row']
            if t['committed']:
                previous = t
                continue
            rec = self._record(t, frame, seconds)
            rec['physical_row_ids'] = [t['id']]
            rec['wrap_reasons'] = []
            rec['physical_rows'] = [copy.deepcopy(rec)]
            prev = previous['row'] if previous else None
            reasons = wrap_reasons(prev, row, base_x, self.width, line_height)
            if result and previous and not previous['committed'] and reasons and self._link_wrap(previous, t, frame, reasons):
                target = result[-1]
                target['text'] += rec['text']
                target['physical_row_ids'].append(t['id'])
                target['physical_rows'].extend(rec['physical_rows'])
                target['wrap_reasons'].extend(reasons)
                target['warnings'] = sorted(set(target['warnings'] + rec['warnings'] + ['wrap_is_heuristic']))
                target['unobserved_intervals'].extend(rec['unobserved_intervals'])
            else:
                rec['warnings'] = sorted(set(rec['warnings']) | t['warnings'])
                result.append(rec)
            previous = t
        return result + missing + suppressed

    def finish(self, frame_number, seconds):
        self._time(frame_number, seconds, finish=True)
        committed = []
        for t in self._tracks:
            if not t['committed']:
                if t['missing']:
                    t['warnings'].add('unobserved_at_eof')
                if frame_number > t['last_frame'] and not t['missing']:
                    t['gaps'].append({'after_frame': t['last_frame'], 'after_seconds': t['last_seconds'],
                                      'before_frame': frame_number, 'before_seconds': seconds,
                                      'missing_step_calls': 0, 'open': True})
                    t['warnings'].add('unobserved_interval')
                committed.append(self._commit(t, frame_number, seconds, 'eof'))
        self._frame, self._seconds, self._finished = frame_number, seconds, True
        return self._emit_ready(committed, frame_number, seconds)
