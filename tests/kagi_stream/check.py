#!/usr/bin/env python3
# Reads a probe's output (tests/kagi_stream/check.sh) and checks what Kagi's fetchStream saw:
# connect, open, the four messages whole and in order (a UTF-8 character cut between two
# pieces comes out whole), close; the first message before the stream ended (streamed, not
# buffered to the end); the aborted second stream rejecting with AbortError. Exit 0 on pass.
import json
import sys

EXPECTED = [
    {'connect': True},
    {'open': True},
    {'message': True, 'tag': 'search', 'data': '{"q":"browser"}'},
    {'message': True, 'tag': 'top', 'data': '<div class="res">First café result</div>'},
    {'message': True, 'tag': 'nav', 'data': 'page 2'},
    {'message': True, 'tag': 'done', 'data': '✓'},
    {'close': True},
]
# The server spreads its five pieces 250 ms apart: a body handed over only at the end would put
# every message within a few ms of close.
STREAMED_GAP_MS = 500


def main():
    name = sys.argv[2] if len(sys.argv) > 2 else 'probe'
    end = None
    for line in open(sys.argv[1], encoding='utf-8', errors='replace'):
        if '[end] ' in line:
            end = line.split('[end] ', 1)[1].strip()
    failures = []
    if end is None:
        failures.append('no [end] line in the probe output')
        state = {}
    else:
        try:
            state = json.loads(end)
        except ValueError:
            failures.append('[end] is not JSON: ' + end[:200])
            state = {}
    if state.get('error'):
        failures.append('fetchStream failed: ' + state['error'])
    events = state.get('events') or []
    seen = [{key: value for key, value in event.items() if key != 'at'} for event in events]
    if seen != EXPECTED:
        failures.append('events differ:\n  got      %s\n  expected %s' % (json.dumps(seen, ensure_ascii=False), json.dumps(EXPECTED, ensure_ascii=False)))
    times = {}
    for event in events:
        if event.get('message') and 'first_message' not in times:
            times['first_message'] = event['at']
        if event.get('close'):
            times['close'] = event['at']
    if 'first_message' in times and 'close' in times:
        gap = times['close'] - times['first_message']
        if gap < STREAMED_GAP_MS:
            failures.append('first message only %d ms before close: the body was not streamed' % gap)
    else:
        gap = None
    if state.get('aborted') != 'AbortError':
        failures.append('aborted stream: expected AbortError, got %r' % state.get('aborted'))
    if failures:
        print('%s: FAIL' % name)
        for failure in failures:
            print('  ' + failure)
        return 1
    print('%s: PASS (%d events, first message %d ms before close, abort -> AbortError)' % (name, len(events), gap))
    return 0


if __name__ == '__main__':
    sys.exit(main())
