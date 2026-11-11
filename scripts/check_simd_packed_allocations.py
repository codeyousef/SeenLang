#!/usr/bin/env python3
"""Check raw kernel IR so packed hot loops cannot hide boxed lane allocations."""
import re
import sys
from pathlib import Path


SAFETY_HELPERS = {'__seen_nullchk', '__seen_nullchk_ptr', '__seen_sdiv',
                  '__seen_srem', '__seen_udiv', '__seen_urem'}


def check(directory):
    files = sorted(directory.glob('*.ll'))
    if directory.is_symlink() or not 1 <= len(files) <= 128:
        raise ValueError('invalid packed-kernel IR directory')
    names = {'unsafePackedGet', 'packedSet', 'packedIndexGeometryValid', 'transformPackedSimdBytes'}
    bodies = {}
    for path in files:
        if path.is_symlink() or not path.is_file() or path.stat().st_size > 16 * 1024**2:
            raise ValueError('invalid packed-kernel IR module')
        text = path.read_text()
        for match in re.finditer(r'^define [^\n]*@([A-Za-z_][A-Za-z0-9_]*)\([^\n]*\)[^\n]*\{\n.*?^}', text, re.M | re.S):
            name = match[1]
            if name in names:
                if name in bodies:
                    raise ValueError('duplicate packed-kernel function: ' + name)
                bodies[name] = match[0]
    if set(bodies) != names:
        raise ValueError('missing packed-kernel functions: ' + ', '.join(sorted(names - set(bodies))))
    def callees(body):
        calls = re.findall(r'^\s*(?:%[^=\n]+=\s*)?(?:(?:tail|musttail|notail)\s+)?(?:call|invoke)\b([^\n]*)', body, re.M)
        result = set()
        for instruction in calls:
            target = re.search(r'@([^\s(]+)\(', instruction)
            if target is None:
                raise ValueError('indirect call in packed-kernel evidence')
            # The compiler's per-module safety helpers (null-handle and
            # division-by-zero traps) are internal, alwaysinline and never
            # allocate; they fold into a compare and a cold branch.
            if target[1] in SAFETY_HELPERS:
                continue
            result.add(target[1])
        return result
    allowed = {'unsafePackedGet': set(), 'packedSet': {'packedIndexGeometryValid'},
               'packedIndexGeometryValid': set()}
    for name, allowed_callees in allowed.items():
        actual = callees(bodies[name])
        if not actual <= allowed_callees:
            raise ValueError('packed scalar helper calls an allocator or unproved helper: ' + name)
    calls = callees(bodies['transformPackedSimdBytes'])
    if 'unsafePackedGet' not in calls or 'packedGet' in calls:
        raise ValueError('bulk unpacking omitted the allocation-free prevalidated read')
    print('PASS: packed lane helpers have no allocating callees and bulk unpacking avoids boxed Options')


def self_test(directory):
    """Prove the safety-helper allowance is exact and ordinary calls fail."""
    def module(packed_set_call):
        bodies = {
            'unsafePackedGet': '',
            'packedSet': packed_set_call,
            'packedIndexGeometryValid': '  %q = call i64 @__seen_udiv(i64 %a, i64 %b, i64 9)\n',
            'transformPackedSimdBytes': '  call void @unsafePackedGet()\n',
        }
        return ''.join('define void @' + name + '() {\nentry:\n' + body +
                       '  ret void\n}\n' for name, body in bodies.items())
    cases = [
        ('allowed', '  call void @packedIndexGeometryValid()\n  call void @__seen_nullchk_ptr(ptr %p, i64 1, i64 3)\n', True),
        ('allocator', '  call ptr @malloc(i64 8)\n', False),
        ('lookalike', '  call i64 @__seen_udiv_slow(i64 1, i64 2, i64 3)\n', False),
        ('prefix', '  call void @__seen_nullchk_extra(i64 0)\n', False),
    ]
    directory.mkdir(parents=True, exist_ok=False)
    for label, call, should_pass in cases:
        target = directory / label
        target.mkdir()
        (target / 'm.ll').write_text(module(call))
        try:
            check(target)
            passed = True
        except ValueError:
            passed = False
        if passed != should_pass:
            raise ValueError('self-test case ' + label + ' gave the wrong verdict')
    print('PASS: packed-kernel check self-test (exact helper allowance, ordinary calls rejected)')


if __name__ == '__main__':
    try:
        if len(sys.argv) == 3 and sys.argv[1] == '--self-test':
            self_test(Path(sys.argv[2]))
            raise SystemExit(0)
        check(Path(sys.argv[1]))
    except (OSError, UnicodeError, ValueError, IndexError) as error:
        raise SystemExit('simd-packed-allocations: ' + str(error)) from error
