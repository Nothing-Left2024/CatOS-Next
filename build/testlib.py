#!/usr/bin/env python3
"""testlib.py - minimal assertion framework for CatOS host-side tests.

Design goals (Phase 0):
  * zero dependencies - pure Python stdlib, no pytest, no venv
  * every check prints one machine-readable line: PASS <name> [detail]
  * a JSON report is written so CI / humans can diff runs
  * failures never abort the whole suite; the exit code is the verdict

Usage:
    from testlib import Results
    r = Results('boot')
    r.check('iso boot', True)
    r.check('no faults', False, 'saw [exc]')
    sys.exit(r.exit_code())
"""
import json
import os
import sys
import time


class Results:
    def __init__(self, suite, report_dir=None):
        self.suite = suite
        self.cases = []
        self.t0 = time.time()
        self.report_dir = report_dir or os.path.join(
            os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'build')

    def check(self, name, ok, detail=''):
        """Record one assertion.  ok may be a bool or a truthy value."""
        ok = bool(ok)
        line = ('PASS ' if ok else 'FAIL ') + name
        text = '' if detail is None else str(detail).replace('\n', ' | ')
        if text:
            line += '  ' + text[:400]
        print(line, flush=True)
        self.cases.append({'name': name, 'ok': ok, 'detail': text[:400]})
        return ok

    def contains(self, haystack, needle, name=None):
        """Common case: assert a substring appears in captured output.
        On failure show the tail of the real output, not just the needle.
        """
        h = haystack or ''
        ok = needle in h
        return self.check(name or ('contains ' + repr(needle)), ok,
                          '' if ok else ('missing %r; got: %s' % (needle, h[-160:])))

    def report(self):
        passed = sum(1 for c in self.cases if c['ok'])
        total = len(self.cases)
        elapsed = time.time() - self.t0
        print('\n[%s] %d/%d passed (%.1fs)' % (self.suite, passed, total, elapsed),
              flush=True)
        obj = {
            'suite': self.suite,
            'passed': passed,
            'total': total,
            'elapsed_sec': round(elapsed, 2),
            'cases': self.cases,
        }
        try:
            path = os.path.join(self.report_dir, 'test_%s.json' % self.suite)
            with open(path, 'w', encoding='utf-8') as fh:
                json.dump(obj, fh, ensure_ascii=False, indent=2)
        except OSError as exc:
            print('  (report write failed: %s)' % exc, flush=True)
        return passed, total

    def exit_code(self):
        return 0 if all(c['ok'] for c in self.cases) else 1


def fail_fast(msg):
    """Print a fatal bootstrap error and exit with a clear status."""
    print('ERROR ' + msg, flush=True)
    sys.exit(2)
