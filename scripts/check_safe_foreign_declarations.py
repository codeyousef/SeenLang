#!/usr/bin/env python3
"""FEL-3116: a `@safe` foreign declaration must not hide a raw address.

For every `@safe` extern in seen_std/src and compiler_seen/src that is bound to
a function defined in seen_runtime/, compare each Seen parameter and the
result with the C definition:

* a C pointer parameter (other than the managed SeenArray*/SeenString/
  StringBuilder* handles that Seen passes for Array/String/class values) whose
  Seen type is an integer is a false promise;
* a C integer parameter that the body casts to a pointer
  (`(T*)(uintptr_t)p`, `(T*)p`) is an address carried as an integer;
* a C pointer result returned as a Seen integer is the same in reverse.

Exit 1 and list every mismatch. `--list-unbound` also prints the `@safe`
declarations with no definition in seen_runtime/ for manual review.
"""
import os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SEEN_DIRS = ['seen_std/src', 'compiler_seen/src']
INTEGER = re.compile(r'^(Int|UInt|Int8|Int16|Int32|Int64|UInt8|UInt16|UInt32|UInt64|Byte|Char|Bool)\??$')
MANAGED_C = re.compile(r'\b(SeenArray|SeenString|StringBuilder|SeenHashMap|SeenStringBuilder)\b')

def seen_safe_externs():
    out = []
    for d in SEEN_DIRS:
        for dp, _, fs in os.walk(os.path.join(ROOT, d)):
            for f in fs:
                if not f.endswith('.seen'):
                    continue
                path = os.path.join(dp, f)
                lines = open(path, encoding='utf-8', errors='replace').read().split('\n')
                for i, ln in enumerate(lines):
                    m = re.match(r'\s*(?:pub\s+)?extern\s*(?:"[^"]*"\s*)?fun\s+(\w+)\s*\((.*)$', ln)
                    if not m:
                        continue
                    j = i - 1; safe = False
                    while j >= 0 and lines[j].strip().startswith('@'):
                        if lines[j].strip() == '@safe':
                            safe = True
                        j -= 1
                    if not safe:
                        continue
                    sig = m.group(2); k = i
                    while sig.count('(') + 1 > sig.count(')') and k + 1 < len(lines):
                        k += 1; sig += ' ' + lines[k].strip()
                    close = 0; depth = 1
                    for idx, ch in enumerate(sig):
                        if ch == '(':
                            depth += 1
                        elif ch == ')':
                            depth -= 1
                            if depth == 0:
                                close = idx; break
                    params = sig[:close]; rest = sig[close + 1:]
                    rm = re.search(r'\br:\s*([^{]+)', rest)
                    result = rm.group(1).strip() if rm else ''
                    ptypes = []
                    for part in split_top(params):
                        if ':' in part:
                            ptypes.append(part.split(':', 1)[1].strip())
                    rel = os.path.relpath(path, ROOT)
                    out.append((m.group(1), ptypes, result, f'{rel}:{i + 1}'))
    return out

def split_top(text):
    parts = []; depth = 0; cur = ''
    for ch in text:
        if ch in '<([':
            depth += 1
        elif ch in '>)]':
            depth -= 1
        if ch == ',' and depth == 0:
            parts.append(cur); cur = ''
        else:
            cur += ch
    if cur.strip():
        parts.append(cur)
    return [p.strip() for p in parts if p.strip()]

def c_definitions():
    defs = {}
    for dp, _, fs in os.walk(os.path.join(ROOT, 'seen_runtime')):
        for f in fs:
            if not f.endswith('.c'):
                continue
            text = open(os.path.join(dp, f), encoding='utf-8', errors='replace').read()
            for m in re.finditer(r'(?m)^(?:static\s+)?(?:inline\s+)?([A-Za-z_][\w\s\*]*?[\s\*])(\w+)\s*\(([^)]*)\)\s*\{', text):
                ret, name, params = m.group(1).strip(), m.group(2), m.group(3)
                if name in defs or ret.startswith('return') or ret.startswith('else'):
                    continue
                start = m.end(); depth = 1; i = start
                while i < len(text) and depth:
                    if text[i] == '{':
                        depth += 1
                    elif text[i] == '}':
                        depth -= 1
                    i += 1
                body = text[start:i]
                plist = [] if params.strip() in ('', 'void') else [p.strip() for p in params.split(',')]
                defs[name] = (ret, plist, body, os.path.relpath(os.path.join(dp, f), ROOT))
    return defs

def c_param_name(decl):
    m = re.search(r'(\w+)\s*(\[\s*\])?$', decl)
    return m.group(1) if m else ''

def main():
    defs = c_definitions()
    mismatches = []; unbound = []
    for name, ptypes, result, where in seen_safe_externs():
        if name not in defs:
            unbound.append(f'{where}: {name}')
            continue
        ret, cparams, body, cfile = defs[name]
        for idx, stype in enumerate(ptypes):
            if idx >= len(cparams):
                break
            cdecl = cparams[idx]; pname = c_param_name(cdecl)
            is_ptr = '*' in cdecl and not MANAGED_C.search(cdecl)
            if is_ptr and INTEGER.match(stype):
                mismatches.append(f'{where}: {name} parameter {idx + 1} is `{stype}` in Seen but `{cdecl}` in {cfile}')
                continue
            if INTEGER.match(stype) and pname and '*' not in cdecl:
                cast = re.compile(r'\(\s*(?:const\s+)?[\w\s]+\*+\s*\)\s*\(?\s*(?:\(\s*u?intptr_t\s*\)\s*)?' + re.escape(pname) + r'\b')
                if cast.search(body):
                    mismatches.append(f'{where}: {name} parameter {idx + 1} (`{pname}`) is an integer the C body uses as an address ({cfile})')
        if '*' in ret and not MANAGED_C.search(ret) and INTEGER.match(result or 'Void'):
            mismatches.append(f'{where}: {name} returns `{ret}` in {cfile} but `{result}` in Seen')
    for m in mismatches:
        print('MISMATCH ' + m)
    if '--list-unbound' in sys.argv:
        for u in unbound:
            print('UNBOUND ' + u)
    print(f'checked {len(seen_safe_externs())} @safe declarations: {len(mismatches)} mismatch(es), {len(unbound)} without a runtime definition')
    return 1 if mismatches else 0

if __name__ == '__main__':
    sys.exit(main())
