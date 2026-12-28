import copy
import unittest

from video_tracking import Tracker


def row(text, y, x1=10, x2=100, cls=0, height=10):
    return {'center_y': y, 'x1': x1, 'x2': x2, 'text': text,
            'items': [{'class_id': cls, 'box': [x1, y - height / 2, x2, y + height / 2]}]}


class TrackerTests(unittest.TestCase):
    def test_scroll_and_top_exit_grace(self):
        tracker = Tracker(300, 200, lost_seconds=10, grace_frames=2)
        first = tracker.step(0, 0, [row('alpha', 55), row('beta', 100)])
        ids = {x['text']: x['row_id'] for x in first['provisional']}
        second = tracker.step(1, .1, [row('alpha', 30), row('beta', 75)])
        self.assertEqual(ids, {x['text']: x['row_id'] for x in second['provisional']})
        tracker.step(2, .2, [row('alpha', 15), row('beta', 60)])
        for frame in (3, 4):
            result = tracker.step(frame, frame / 10, [row('beta', 60)])
            self.assertEqual([], result['committed'])
            missing = next(x for x in result['provisional'] if x['row_id'] == ids['alpha'])
            self.assertEqual('missing', missing['status'])
            self.assertTrue(missing['unobserved_intervals'][0]['open'])
        result = tracker.step(5, .5, [row('beta', 60)])
        self.assertEqual([(ids['alpha'], 'top_exit_after_grace')], [(x['row_id'], x['reason']) for x in result['committed']])
        self.assertIn('top_exit_is_inferred', result['committed'][0]['warnings'])
        self.assertEqual(['beta'], [x['text'] for x in tracker.finish(5, .5)])

    def test_dwell_suppresses_reappearance_and_never_recommits(self):
        tracker = Tracker(300, 200)
        line = row('stationary', 100)
        for frame in range(6):
            result = tracker.step(frame, float(frame), [line])
        self.assertEqual(['stationary_dwell'], [x['reason'] for x in result['committed']])
        committed_id = result['committed'][0]['row_id']
        self.assertEqual([], tracker.step(6, 6, [line])['committed'])
        self.assertEqual([], tracker.step(7, 6.2, [])['committed'])
        recovered = tracker.step(8, 8, [line])
        self.assertEqual([], recovered['committed'])
        suppressed = recovered['provisional'][0]
        self.assertEqual(('suppressed_committed', committed_id), (suppressed['status'], suppressed['row_id']))
        self.assertIn('suppression_may_hide_new_identical_row', suppressed['warnings'])
        self.assertTrue(suppressed['unobserved_intervals'])
        self.assertEqual([], tracker.finish(8, 8))

    def test_middle_disappearance_timeout_and_reappearance_warning(self):
        tracker = Tracker(300, 200, lost_seconds=1)
        tracker.step(0, 0, [row('middle', 100)])
        missing = tracker.step(1, .4, [])['provisional'][0]
        self.assertEqual('missing', missing['status'])
        self.assertEqual(.4, missing['unobserved_intervals'][0]['before_seconds'])
        result = tracker.step(2, 1.1, [row('middle', 100)])
        self.assertEqual('lost_timeout', result['committed'][0]['reason'])
        self.assertIn('tracking_lost', result['committed'][0]['warnings'])
        self.assertIn('possible_reappearance_after_timeout', result['provisional'][0]['warnings'])
        self.assertNotEqual(result['committed'][0]['row_id'], result['provisional'][0]['row_id'])

    def test_missing_recovery_and_skipped_frame_reset_dwell(self):
        tracker = Tracker(300, 200, dwell_seconds=2, lost_seconds=5)
        line = row('recover', 100)
        track_id = tracker.step(0, 0, [line])['provisional'][0]['row_id']
        tracker.step(1, 1, [])
        result = tracker.step(2, 2, [line])
        self.assertEqual([], result['committed'])
        recovered = result['provisional'][0]
        self.assertEqual(track_id, recovered['row_id'])
        self.assertEqual(1, recovered['unobserved_intervals'][0]['missing_step_calls'])
        result = tracker.step(4, 4, [line])
        self.assertEqual([], result['committed'])
        self.assertEqual(2, len(result['provisional'][0]['unobserved_intervals']))
        tracker.step(5, 5, [line])
        self.assertEqual('stationary_dwell', tracker.step(6, 6, [line])['committed'][0]['reason'])

    def test_duplicate_text_and_multiple_candidates_do_not_guess(self):
        tracker = Tracker(300, 200, lost_seconds=5)
        first = tracker.step(0, 0, [row('same', 80), row('same', 100)])
        old_ids = {x['row_id'] for x in first['provisional']}
        self.assertEqual(2, len(old_ids))
        result = tracker.step(1, .1, [row('same', 75), row('same', 95)])
        missing = [x for x in result['provisional'] if x['status'] == 'missing']
        visible = [x for x in result['provisional'] if x['status'] == 'visible']
        self.assertEqual(old_ids, {x['row_id'] for x in missing})
        self.assertEqual(2, len(visible))
        self.assertTrue(old_ids.isdisjoint(x['row_id'] for x in visible))
        self.assertTrue(all('ambiguous_match_tracking_failed' in x['warnings'] for x in missing))
        self.assertTrue(all('ambiguous_match_new_identity' in x['warnings'] for x in visible))

    def test_wrap_and_exclusions(self):
        tracker = Tracker(300, 200)
        result = tracker.step(0, 0, [row('long', 20, 10, 290), row('continued', 35, 25, 100)])
        self.assertEqual(1, len(result['provisional']))
        merged = result['provisional'][0]
        self.assertEqual('longcontinued', merged['text'])
        self.assertEqual(2, len(merged['physical_row_ids']))
        self.assertIn('wrap_is_heuristic', merged['warnings'])
        done = tracker.finish(0, 0)
        self.assertEqual(1, len(done))
        self.assertEqual('longcontinued', done[0]['text'])
        self.assertEqual(['eof', 'eof'], [x['reason'] for x in done[0]['physical_rows']])
        for second in (row('⇒arrow', 35, 25, 100, 8), row('[TIMESTAMP?]', 35, 25, 100, 9)):
            with self.subTest(second=second['text']):
                result = Tracker(300, 200).step(0, 0, [row('long', 20, 10, 290), second])
                self.assertEqual(2, len(result['provisional']))
        for first, second in [(row('end。', 20, 10, 290), row('more', 35, 25, 100)),
                              (row('short', 20, 10, 200), row('more', 35, 25, 100)),
                              (row('long', 20, 10, 290), row('more', 35, 10, 100))]:
            self.assertEqual(2, len(Tracker(300, 200).step(0, 0, [first, second])['provisional']))

    def test_eof_empty_and_edge_warnings(self):
        tracker = Tracker(300, 200)
        self.assertEqual({'provisional': [], 'committed': []}, tracker.step(0, 0, []))
        line = row('edge', 5, 0, 299)
        tracker.step(1, .1, [line])
        result = tracker.finish(2, .2)
        self.assertEqual('eof', result[0]['reason'])
        self.assertEqual((1, .1, 2, .2), (result[0]['last_observed_frame'], result[0]['last_observed_seconds'], result[0]['commit_frame'], result[0]['commit_seconds']))
        self.assertIn('top_edge_may_be_clipped', result[0]['warnings'])
        self.assertIn('horizontal_edge_may_be_clipped', result[0]['warnings'])
        self.assertIn('discrete_sampling_may_miss_rows_or_motion', result[0]['warnings'])
        self.assertTrue(result[0]['unobserved_intervals'])
        with self.assertRaises(ValueError):
            tracker.finish(2, .2)

    def test_monotonic_time_validation_and_invalid_input_is_atomic(self):
        tracker = Tracker(300, 200)
        line = row('test', 100)
        original = copy.deepcopy(line)
        tracker.step(2, 1, [line])
        self.assertEqual(original, line)
        for frame, seconds in [(2, 2), (3, 1), (1, 2), (3, .5), (3, float('nan'))]:
            with self.subTest(frame=frame, seconds=seconds), self.assertRaises(ValueError):
                tracker.step(frame, seconds, [line])
        with self.assertRaises(ValueError):
            tracker.step(3, 2, [{'text': 'bad'}])
        self.assertEqual('test', tracker.step(3, 2, [line])['provisional'][0]['text'])
        with self.assertRaises(ValueError):
            tracker.finish(3, 3)
        self.assertEqual('eof', tracker.finish(3, 2)[0]['reason'])

    def test_crossing_unique_matches_rejected(self):
        tracker = Tracker(300, 200)
        tracker.step(0, 0, [row('one', 60), row('two', 80)])
        result = tracker.step(1, .1, [row('two', 60), row('one', 80)])
        self.assertEqual(2, sum(x['status'] == 'missing' for x in result['provisional']))
        self.assertTrue(all('ambiguous_match_new_identity' in x['warnings'] for x in result['provisional'] if x['status'] == 'visible'))

    def test_stride_12_sampled_dwell(self):
        tracker = Tracker(300, 200)
        for index in range(26):
            result = tracker.step(index * 12, index / 5, [row('stable', 80)])
            if index < 25:
                self.assertEqual([], result['committed'])
        record = result['committed'][0]
        self.assertEqual('stationary_dwell', record['reason'])
        self.assertEqual(25, len(record['unobserved_intervals']))
        self.assertIn('stationary_only_at_sample_times', record['warnings'])
        self.assertEqual([], tracker.finish(300, 5))

    def test_dwell_resets_on_long_interval_content_and_position(self):
        for change in ('long', 'text', 'x', 'y', 'missing'):
            with self.subTest(change=change):
                tracker = Tracker(300, 200, dwell_seconds=1, lost_seconds=10)
                original = row('abcdefghij', 80)
                tracker.step(0, 0, [original])
                tracker.step(12, .4, [original])
                changed = row('abcdefghik' if change == 'text' else 'abcdefghij',
                              81 if change == 'y' else 80, x1=11 if change == 'x' else 10)
                if change == 'missing':
                    tracker.step(24, .6, [])
                when = 1.6 if change == 'long' else .8
                result = tracker.step(36, when, [changed])
                self.assertEqual([], result['committed'])
                self.assertEqual([], tracker.step(48, when + .5, [changed])['committed'])
                result = tracker.step(60, when + 1.0, [changed])
                self.assertEqual('stationary_dwell', result['committed'][0]['reason'])
                if change == 'long':
                    self.assertIn('long_sample_interval_stationary_reset', result['committed'][0]['warnings'])

    def test_wrapped_group_waits_for_both_commits(self):
        tracker = Tracker(300, 200, lost_seconds=1, grace_frames=0)
        initial = tracker.step(0, 0, [row('head', 15, 10, 290), row('tail', 30, 25, 100)])
        ids = initial['provisional'][0]['physical_row_ids']
        early = tracker.step(12, .2, [row('tail', 30, 25, 100)])
        self.assertEqual([], early['committed'])
        pending = next(r for r in early['provisional'] if r['status'] == 'pending_group')
        self.assertEqual(ids[0], pending['row_id'])
        self.assertIn('waiting_for_wrap_group_members', pending['warnings'])
        late = tracker.step(24, 1.2, [])
        self.assertEqual(1, len(late['committed']))
        joined = late['committed'][0]
        self.assertEqual('headtail', joined['text'])
        self.assertEqual(ids, joined['physical_row_ids'])
        self.assertEqual(['top_exit_after_grace', 'lost_timeout'], [x['reason'] for x in joined['physical_rows']])
        self.assertEqual([.2, 1.2], [x['commit_seconds'] for x in joined['physical_rows']])
        self.assertTrue(joined['uncertain'])
        self.assertIn('wrap_is_heuristic', joined['warnings'])
        self.assertIn('wrap_members_committed_at_different_times', joined['warnings'])
        self.assertIn('wrap_members_last_observed_at_different_times', joined['warnings'])
        self.assertEqual([], tracker.finish(24, 1.2))

    def test_wrapped_group_pending_until_eof(self):
        tracker = Tracker(300, 200, lost_seconds=10, grace_frames=0)
        tracker.step(0, 0, [row('head', 15, 10, 290), row('tail', 30, 25, 100)])
        self.assertEqual([], tracker.step(12, .2, [row('tail', 30, 25, 100)])['committed'])
        done = tracker.finish(12, .2)
        self.assertEqual(1, len(done))
        self.assertEqual(['top_exit_after_grace', 'eof'], [x['reason'] for x in done[0]['physical_rows']])

    def test_group_change_warned_without_regrouping(self):
        tracker = Tracker(300, 200, lost_seconds=10)
        tracker.step(0, 0, [row('head', 40, 10, 290), row('tail', 55, 25, 100)])
        tracker.step(12, .2, [row('head', 40, 10, 269), row('tail', 55, 25, 100)])
        result = tracker.finish(12, .2)
        self.assertEqual(1, len(result))
        self.assertEqual('headtail', result[0]['text'])
        self.assertIn('wrap_group_changed_or_id_conflict', result[0]['warnings'])

    def test_three_row_wrap_is_one_record(self):
        tracker = Tracker(300, 200)
        tracker.step(0, 0, [row('a', 20, 10, 290), row('b', 35, 25, 290), row('c', 50, 25, 100)])
        result = tracker.finish(0, 0)
        self.assertEqual(1, len(result))
        self.assertEqual('abc', result[0]['text'])
        self.assertEqual(3, len(result[0]['physical_rows']))

    def test_new_wrap_candidate_does_not_steal_group_member(self):
        tracker = Tracker(300, 200, lost_seconds=10)
        tracker.step(0, 0, [row('head', 40, 10, 290), row('tail', 60, 25, 100)])
        result = tracker.step(12, .2, [row('head', 40, 10, 290), row('new', 50, 25, 100), row('tail', 60, 25, 100)])
        self.assertEqual(3, len(result['provisional']))
        self.assertTrue(any('wrap_group_changed_or_id_conflict' in r['warnings'] for r in result['provisional']))
        done = tracker.finish(12, .2)
        self.assertEqual({'headtail', 'new'}, {r['text'] for r in done})
        group = next(r for r in done if r['text'] == 'headtail')
        self.assertIn('wrap_group_changed_or_id_conflict', group['warnings'])

    def test_rapid_scroll_warning(self):
        tracker = Tracker(300, 200)
        tracker.step(0, 0, [row('scroll', 100)])
        result = tracker.step(12, .2, [row('scroll', 75)])
        self.assertIn('rapid_scroll_tracking_uncertain', result['provisional'][0]['warnings'])

    def test_consensus_disambiguates_identical_rows_without_swallowing_new_event(self):
        tracker = Tracker(300, 300, lost_seconds=5)
        initial = [row('anchor-A', 40), row('anchor-B', 80), row('anchor-C', 120),
                   row('duplicate', 160), row('duplicate', 180)]
        first = tracker.step(0, 0, initial)
        old = [r['row_id'] for r in first['provisional'] if r['text'] == 'duplicate']
        moved = [row('anchor-A', 25), row('anchor-B', 65), row('anchor-C', 105),
                 row('duplicate', 145), row('duplicate', 165), row('duplicate', 210)]
        result = tracker.step(12, .2, moved)
        visible = [r for r in result['provisional'] if r['text'] == 'duplicate' and r['status'] == 'visible']
        self.assertEqual(old, [r['row_id'] for r in visible[:2]])
        self.assertNotIn(visible[2]['row_id'], old)
        for rec in visible[:2]:
            self.assertIn('scroll_prediction_match_may_conflate_identical_events', rec['warnings'])
            self.assertEqual(-15, rec['last_scroll_match']['displacement_y'])
            self.assertEqual(3, rec['last_scroll_match']['support'])
        self.assertEqual([], result['committed'])

    def test_insufficient_or_conflicting_motion_leaves_duplicates_ambiguous(self):
        for deltas in [(-15, -15), (-15, -15, 15, 15)]:
            with self.subTest(deltas=deltas):
                tracker = Tracker(300, 400, lost_seconds=5)
                anchors = [row('anchor-' + str(i), 40 + i * 40) for i in range(len(deltas))]
                duplicate_y = 40 + len(deltas) * 40
                first = tracker.step(0, 0, anchors + [row('same', duplicate_y), row('same', duplicate_y + 20)])
                ids = {r['row_id'] for r in first['provisional'] if r['text'] == 'same'}
                moved = [row('anchor-' + str(i), 40 + i * 40 + d) for i, d in enumerate(deltas)]
                result = tracker.step(12, .2, moved + [row('same', duplicate_y - 15), row('same', duplicate_y + 5)])
                same = [r for r in result['provisional'] if r['text'] == 'same']
                self.assertEqual(ids, {r['row_id'] for r in same if r['status'] == 'missing'})
                self.assertTrue(all('ambiguous_match_new_identity' in r['warnings'] for r in same if r['status'] == 'visible'))

    def test_consensus_does_not_override_predicted_position_tie(self):
        tracker = Tracker(300, 300, lost_seconds=5)
        first = tracker.step(0, 0, [row('anchor-A', 40), row('anchor-B', 80), row('anchor-C', 120), row('same', 160)])
        original = next(r['row_id'] for r in first['provisional'] if r['text'] == 'same')
        result = tracker.step(12, .2, [row('anchor-A', 25), row('anchor-B', 65), row('anchor-C', 105), row('same', 145), row('same', 146)])
        matches = [r for r in result['provisional'] if r['text'] == 'same']
        self.assertEqual('missing', next(r for r in matches if r['row_id'] == original)['status'])
        self.assertEqual(2, sum(r['status'] == 'visible' for r in matches))

    def test_stale_identity_competing_with_prediction_is_not_merged(self):
        tracker = Tracker(300, 300, lost_seconds=5)
        anchors = [row('anchor-A', 40), row('anchor-B', 80), row('anchor-C', 120)]
        first = tracker.step(0, 0, anchors + [row('same', 145), row('same', 160)])
        original = {r['row_id'] for r in first['provisional'] if r['text'] == 'same'}
        tracker.step(12, .2, anchors + [row('same', 160)])
        result = tracker.step(24, .4, [row('anchor-A', 25), row('anchor-B', 65), row('anchor-C', 105), row('same', 145)])
        same = [r for r in result['provisional'] if r['text'] == 'same']
        self.assertEqual(original, {r['row_id'] for r in same if r['status'] == 'missing'})
        visible = next(r for r in same if r['status'] == 'visible')
        self.assertIn('scroll_prediction_competing_missing_identity', visible['warnings'])

    def test_prediction_rejects_unique_match_against_scroll(self):
        tracker = Tracker(300, 300, lost_seconds=5)
        tracker.step(0, 0, [row('anchor-A', 40), row('anchor-B', 80), row('anchor-C', 120), row('victim', 160)])
        result = tracker.step(12, .2, [row('anchor-A', 25), row('anchor-B', 65), row('anchor-C', 105), row('victim', 170)])
        victims = [r for r in result['provisional'] if r['text'] == 'victim']
        self.assertEqual({'visible', 'missing'}, {r['status'] for r in victims})

    def test_large_scroll_consensus_precedes_spatial_gate(self):
        tracker = Tracker(300, 344, lost_seconds=5)
        source = [row('anchor-A', 140), row('anchor-B', 180), row('anchor-C', 220),
                  row('same', 260), row('same', 280)]
        first = tracker.step(0, 0, source)
        ids = [r['row_id'] for r in first['provisional']]
        moved = [row(r['text'], r['center_y'] - 95) for r in source]
        result = tracker.step(2, 1 / 30, moved)
        visible = [r for r in result['provisional'] if r['status'] == 'visible']
        self.assertEqual(ids, [r['row_id'] for r in visible])
        self.assertTrue(all(r['last_scroll_match']['displacement_y'] == -95 for r in visible))
        self.assertTrue(all('rapid_scroll_tracking_uncertain' in r['warnings'] for r in visible))

    def test_large_scroll_with_weak_evidence_does_not_force_match(self):
        tracker = Tracker(300, 344, lost_seconds=5)
        source = [row('anchor-A', 140), row('anchor-B', 180), row('same', 260), row('same', 280)]
        first = tracker.step(0, 0, source)
        ids = {r['row_id'] for r in first['provisional']}
        result = tracker.step(2, 1 / 30, [row(r['text'], r['center_y'] - 95) for r in source])
        self.assertEqual(ids, {r['row_id'] for r in result['provisional'] if r['status'] == 'missing'})
        self.assertEqual(4, sum(r['status'] == 'visible' for r in result['provisional']))

    def test_consensus_never_matches_by_position_alone(self):
        tracker = Tracker(300, 344, lost_seconds=5)
        source = [row('anchor-A', 140), row('anchor-B', 180), row('anchor-C', 220), row('old-event', 260)]
        first = tracker.step(0, 0, source)
        old_id = next(r['row_id'] for r in first['provisional'] if r['text'] == 'old-event')
        result = tracker.step(2, 1 / 30, [row('anchor-A', 45), row('anchor-B', 85), row('anchor-C', 125), row('new-event', 165)])
        self.assertEqual('missing', next(r for r in result['provisional'] if r['row_id'] == old_id)['status'])
        self.assertNotEqual(old_id, next(r['row_id'] for r in result['provisional'] if r['text'] == 'new-event'))

    def test_large_scroll_consensus_conflict_is_not_resolved(self):
        tracker = Tracker(300, 500, lost_seconds=5)
        source = [row('anchor-A', 120), row('anchor-B', 160), row('anchor-C', 280), row('anchor-D', 320),
                  row('same', 380), row('same', 400)]
        first = tracker.step(0, 0, source)
        ids = {r['row_id'] for r in first['provisional'] if r['text'] == 'same'}
        moved = [row('anchor-A', 25), row('anchor-B', 65), row('anchor-C', 280), row('anchor-D', 320),
                 row('same', 285), row('same', 305)]
        result = tracker.step(2, 1 / 30, moved)
        self.assertEqual(ids, {r['row_id'] for r in result['provisional'] if r['text'] == 'same' and r['status'] == 'missing'})


if __name__ == '__main__':
    unittest.main()
