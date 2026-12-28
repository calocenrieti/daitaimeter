"""Experimental physical-row wrap rules shared by frame and tracker trials."""

TERMINAL = ('。', '！', '!', '.', '?', '？')
ICON_CLASSES = frozenset((1, 2, 3, 4, 5, 6, 7, 8))


def wrap_reasons(previous, current, base_x, width, line_height):
    if (previous is None or current['items'][0]['class_id'] in (8, 9)
            or previous['items'][-1]['class_id'] == 10
            or previous['text'].endswith(TERMINAL)):
        return []
    if (previous['items'][-1]['class_id'] in ICON_CLASSES
            and 0 < current['center_y'] - previous['center_y'] <= 2 * line_height):
        return ['previous_trailing_icon', 'adjacent_line', 'previous_nonterminal',
                'timestamp_detection_may_be_missing']
    if current['x1'] > base_x + 4 and previous['x2'] >= width * 0.9:
        return ['indented', 'previous_near_right', 'previous_nonterminal',
                'timestamp_detection_may_be_missing']
    return []
