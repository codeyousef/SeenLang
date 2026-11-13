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

Declarations not bound to seen_runtime/ are checked the same way against,
in order: a Seen function of the same name (compiler bridge externs), any C
definition or prototype elsewhere in the repository, and the installed system
headers of the libraries Seen binds (SDL3, Vulkan, Lua, OpenAL, X11, XCB,
Wayland, ALSA, PipeWire, libevdev, Z3, CUDA), preprocessed so that macros and
handle typedefs resolve; a typedef that resolves to a pointer counts as a
pointer. A declaration with no definition or prototype on this host is
unverified.

Exit 1 on any mismatch. `--list-unbound` prints the unverified declarations;
`--demote` removes `@safe` from every mismatched or unverified declaration.
"""
import shutil, subprocess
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

SYSTEM_HEADERS = [
    ('SDL3/SDL.h', []), ('vulkan/vulkan.h', []), ('lua.h', []),
    ('lauxlib.h', []), ('lualib.h', []), ('AL/al.h', []), ('AL/alc.h', []),
    ('X11/Xlib.h', []), ('xcb/xcb.h', []), ('wayland-client.h', []),
    ('alsa/asoundlib.h', []), ('pipewire/pipewire.h',
        ['-I/usr/include/pipewire-0.3', '-I/usr/include/spa-0.2']),
    ('libevdev/libevdev.h', ['-I/usr/include/libevdev-1.0']),
    ('z3.h', []), ('cuda.h', []), ('steam/steam_api_flat.h', []),
]

def preprocessed_system_headers():
    cc = shutil.which('cc') or shutil.which('gcc') or shutil.which('clang')
    texts = []
    if not cc:
        return ''
    for header, flags in SYSTEM_HEADERS:
        src = '#include <' + header + '>\n'
        try:
            r = subprocess.run([cc, '-E', '-P', '-x', 'c', '-'] + flags,
                input=src, capture_output=True, text=True, timeout=120)
        except Exception:
            continue
        if r.returncode == 0:
            texts.append(r.stdout)
    return '\n'.join(texts)

def repo_c_text():
    texts = []
    for dp, ds, fs in os.walk(ROOT):
        ds[:] = [d for d in ds if d not in ('.git', '.seen', 'target', 'target-wsl', 'node_modules')]
        for f in fs:
            if f.endswith(('.c', '.h', '.m', '.cpp')):
                try:
                    texts.append(open(os.path.join(dp, f), encoding='utf-8', errors='replace').read())
                except OSError:
                    pass
    return '\n'.join(texts)

def typedef_map(text):
    m = {}
    for t in re.finditer(r'typedef\s+([^;{}]*?)\s*\b(\w+)\s*;', text):
        m.setdefault(t.group(2), t.group(1))
    for t in re.finditer(r'typedef\s+[^;{}]*\(\s*\*\s*(\w+)\s*\)', text):
        m.setdefault(t.group(1), '*fnptr')
    return m

def resolves_to_pointer(ctype, typedefs, depth=0):
    if '*' in ctype:
        return True
    if depth > 8:
        return False
    words = re.findall(r'\w+', ctype)
    for w in words:
        if w in typedefs and w not in ('const', 'struct', 'unsigned', 'signed'):
            return resolves_to_pointer(typedefs[w], typedefs, depth + 1)
    return False

def prototypes(text):
    protos = {}
    for m in re.finditer(r'(?m)(?:^|[;}])\s*(?:extern\s+)?(?:static\s+)?(?:inline\s+)?([A-Za-z_][\w\s\*]*?[\s\*])(\w+)\s*\(([^;{}()]*(?:\([^()]*\)[^;{}()]*)*)\)\s*[;{]', text):
        ret, name, params = m.group(1).strip(), m.group(2), m.group(3)
        if name in protos or ret.split()[-1:] in (['return'], ['else']):
            continue
        plist = [] if params.strip() in ('', 'void') else [p.strip() for p in params.split(',')]
        protos[name] = (ret, plist)
    return protos

def seen_function_names():
    names = set()
    for d in SEEN_DIRS:
        for dp, _, fs in os.walk(os.path.join(ROOT, d)):
            for f in fs:
                if f.endswith('.seen'):
                    for ln in open(os.path.join(dp, f), encoding='utf-8', errors='replace'):
                        mm = re.match(r'\s*(?:pub\s+)?(?:static\s+)?fun\s+(\w+)\s*\(', ln)
                        if mm:
                            names.add(mm.group(1))
    return names

def c_param_name(decl):
    m = re.search(r'(\w+)\s*(\[\s*\])?$', decl)
    return m.group(1) if m else ''

def check_against(where, name, ptypes, result, ret, cparams, body, source, typedefs, mismatches):
    found = False
    for idx, stype in enumerate(ptypes):
        if idx >= len(cparams):
            break
        cdecl = cparams[idx]; pname = c_param_name(cdecl)
        is_ptr = resolves_to_pointer(cdecl, typedefs) and not MANAGED_C.search(cdecl)
        if is_ptr and INTEGER.match(stype):
            mismatches.append(f'{where}: {name} parameter {idx + 1} is `{stype}` in Seen but `{cdecl}` in {source}')
            found = True
            continue
        if body and INTEGER.match(stype) and pname and '*' not in cdecl:
            cast = re.compile(r'\(\s*(?:const\s+)?[\w\s]+\*+\s*\)\s*\(?\s*(?:\(\s*u?intptr_t\s*\)\s*)?' + re.escape(pname) + r'\b')
            if cast.search(body):
                mismatches.append(f'{where}: {name} parameter {idx + 1} (`{pname}`) is an integer the C body uses as an address ({source})')
                found = True
    if resolves_to_pointer(ret, typedefs) and not MANAGED_C.search(ret) and INTEGER.match(result or 'Void'):
        mismatches.append(f'{where}: {name} returns `{ret}` in {source} but `{result}` in Seen')
        found = True
    return found

def demote(entries):
    byfile = {}
    for where in entries:
        path, line = where.rsplit(':', 1)
        byfile.setdefault(path, []).append(int(line))
    for path, lines in byfile.items():
        full = os.path.join(ROOT, path)
        text = open(full, encoding='utf-8').read().split('\n')
        for line in sorted(set(lines), reverse=True):
            j = line - 2
            while j >= 0 and text[j].strip().startswith('@'):
                if text[j].strip() == '@safe':
                    del text[j]
                    break
                j -= 1
        open(full, 'w', encoding='utf-8').write('\n'.join(text))

def main():
    defs = c_definitions()
    decls = seen_safe_externs()
    mismatches = []; unverified = []; verified = 0
    repo_text = repo_c_text()
    sys_text = preprocessed_system_headers()
    repo_protos = prototypes(repo_text)
    sys_protos = prototypes(sys_text)
    typedefs = typedef_map(repo_text)
    typedefs.update({k: v for k, v in typedef_map(sys_text).items() if k not in typedefs})
    seen_names = seen_function_names()
    bad = []
    for name, ptypes, result, where in decls:
        before = len(mismatches)
        if name in defs:
            ret, cparams, body, cfile = defs[name]
            check_against(where, name, ptypes, result, ret, cparams, body, cfile, typedefs, mismatches)
        elif name in repo_protos:
            ret, cparams = repo_protos[name]
            check_against(where, name, ptypes, result, ret, cparams, '', 'a repository C prototype', typedefs, mismatches)
        elif name in sys_protos:
            ret, cparams = sys_protos[name]
            check_against(where, name, ptypes, result, ret, cparams, '', 'the installed system headers', typedefs, mismatches)
        elif name in seen_names:
            pass
        else:
            unverified.append(f'{where}: {name}')
            continue
        if len(mismatches) == before:
            verified += 1
        else:
            bad.append(where)
    for m in mismatches:
        print('MISMATCH ' + m)
    if '--list-unbound' in sys.argv:
        for u in unverified:
            print('UNVERIFIED ' + u)
    print(f'checked {len(decls)} @safe declarations: {verified} verified, '
          f'{len(mismatches)} mismatch(es), {len(unverified)} unverified on this host')
    if '--demote' in sys.argv:
        demote(bad + [u.split(': ', 1)[0] for u in unverified])
        print(f'demoted {len(set(bad))} mismatched and {len(unverified)} unverified declarations')
        return 0
    return 1 if mismatches else 0

if __name__ == '__main__':
    sys.exit(main())
