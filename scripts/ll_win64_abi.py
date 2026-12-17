#!/usr/bin/env python3
"""Transform LLVM IR for Windows x64 ABI compatibility.

On Windows x64, structs > 8 bytes are passed by pointer (callee gets ptr in rcx/rdx/r8/r9).
LLVM IR generated for Linux SysV ABI passes them by value (struct fields in registers) or
via lowerSysVStringAbi `@__seen_w64n.*` thunks that split `%SeenString` into `(i64, ptr)`
and return `{ i64, ptr }`. This script first unwraps any SysV `@__seen_w64n.*` string-ABI
thunks back to original struct signatures, then rewrites all >8-byte struct parameters to
`byval` and struct return values to `sret`, matching the Windows x64 C ABI.

Usage: python3 ll_win64_abi.py input.ll output.ll
"""
import re
import sys

LLVM_VALUE = r'%[-\w.$]+|%"[^"]+"'
LLVM_GLOBAL = r'@"(?:[^"\\]|\\.)+"|@[-\w.$]+'
LLVM_CALLEE = rf'(?:{LLVM_GLOBAL}|{LLVM_VALUE})'

HEADER_RE = re.compile(rf'^(declare|define)\s+(.+?)\s+({LLVM_GLOBAL})\(')
SIG_RE = re.compile(rf'(.+?)\s+({LLVM_GLOBAL})\(')
PARAM_TYPE_NAME_RE = re.compile(rf'^(.+?)\s+({LLVM_VALUE})$')
STRUCT_DEF_RE = re.compile(r'^(%\w+|%"[^"]+")\s*=\s*type\s*\{([^}]*)\}', re.MULTILINE)
DECL_DEF_RE = re.compile(r'^(declare|define)\s+(.*)')
LABEL_RE = re.compile(r'^[A-Za-z$._-][-\w.$]*:\s*(?:;.*)?$')
MAIN_DEF_RE = re.compile(r'define void @main\(i32 (%\w+), ptr (%\w+)\)')
WEAK_GLOBAL_RE = re.compile(r'^(@[-\w.$]+\s+=\s+)weak\s+global\b', re.MULTILINE)
MEM_ATTR_RE = re.compile(r'\b(?:readonly|readnone|writeonly|argmemonly|inaccessiblememonly)\b')
MEMORY_CALL_RE = re.compile(r'\bmemory\([^)]*\)')
RET_CALL_RE = re.compile(
    rf'\s*({LLVM_VALUE})\s*=\s*(?:tail\s+)?call\s+(?:[a-z]+\s+)*(%\w+|%"[^"]+")\s+({LLVM_CALLEE})\(([^)]*)\)(.*)'
)
ANY_CALL_RE = re.compile(
    rf'(\s*(?:(?:{LLVM_VALUE})\s*=\s*)?(?:tail\s+)?call\s+.+?\s+{LLVM_CALLEE})\(([^)]*)\)(.*)'
)
SIMPLE_IDENT_RE = re.compile(r'^[A-Za-z$._-][-\w.$]*$')
LINKAGE_KEYWORDS = frozenset({
    'internal', 'private', 'external', 'dso_local', 'dso_preemptable',
    'hidden', 'protected', 'default', 'linkonce', 'linkonce_odr',
    'weak', 'weak_odr', 'available_externally',
})


def w64_naive_name(func_name):
    raw = func_name[1:]
    if raw.startswith('"') and raw.endswith('"'):
        return '@"__seen_w64n.' + raw[1:]
    return '@__seen_w64n.' + raw


def split_params(params_str):
    """Split parameter list respecting nested brackets and parentheses."""
    params = []
    depth = 0
    current = []
    for ch in params_str:
        if ch in '({[<':
            depth += 1
            current.append(ch)
        elif ch in ')}]>':
            depth -= 1
            current.append(ch)
        elif ch == ',' and depth == 0:
            item = ''.join(current).strip()
            if item:
                params.append(item)
            current = []
        else:
            current.append(ch)
    tail = ''.join(current).strip()
    if tail:
        params.append(tail)
    return params


def parse_function_signature(rest):
    """Parse `<ret> @name(<params>)<attrs>`, allowing parens in attributes."""
    m = SIG_RE.match(rest)
    if not m:
        return None

    open_idx = m.end() - 1
    depth = 0
    close_idx = -1
    for idx in range(open_idx, len(rest)):
        ch = rest[idx]
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
            if depth == 0:
                close_idx = idx
                break

    if close_idx < 0:
        return None

    ret_type = m.group(1).strip()
    func_name = m.group(2)
    params = rest[open_idx + 1:close_idx]
    attrs = rest[close_idx + 1:]
    return ret_type, func_name, params, attrs


def parse_header(line):
    m = DECL_DEF_RE.match(line)
    if not m:
        return None
    sig = parse_function_signature(m.group(2))
    if not sig:
        return None
    return (m.group(1),) + sig


def extract_param_type_and_name(param):
    p = param.strip()
    m = PARAM_TYPE_NAME_RE.match(p)
    if not m:
        return p, None
    return m.group(1).strip(), m.group(2)


def strip_linkage_prefix(ret_with_prefix):
    tokens = ret_with_prefix.split()
    idx = 0
    while idx < len(tokens) and tokens[idx] in LINKAGE_KEYWORDS:
        idx += 1
    return ' '.join(tokens[idx:])


def unwrap_sysv_string_abi(content):
    """Undo compiler_seen's lowerSysVStringAbi wrappers so Win64 byval/sret lowering
    sees the original struct signatures on all declares and defines."""
    if '__seen_w64n.' not in content:
        return content

    lines = content.split('\n')
    out = []
    i = 0
    n = len(lines)

    while i < n:
        line = lines[i]

        # Case 1: SysV declare + define internal @__seen_w64n.<name>(...) alwaysinline
        if line.startswith('declare ') and i + 1 < n and lines[i + 1].startswith('define internal '):
            dh = parse_header(line)
            wh = parse_header(lines[i + 1])
            if dh and wh and wh[2] == w64_naive_name(dh[2]) and 'alwaysinline' in wh[4]:
                j = i + 2
                while j < n and not lines[j].startswith('}'):
                    j += 1
                if j < n:
                    body = lines[i + 2:j]
                    target_call_needle = f' {dh[2]}('
                    if any(target_call_needle in bl for bl in body) and all(
                        bl.strip() == '' or bl.strip().startswith(('%sv.', 'call ', 'store ', 'ret '))
                        for bl in body
                    ):
                        _, wh_ret_full, w64n_name, orig_params, w64n_attrs = wh
                        _, _, orig_name, _, decl_attrs = dh
                        orig_ret = strip_linkage_prefix(wh_ret_full)
                        parsed_params = [extract_param_type_and_name(p) for p in split_params(orig_params)]
                        decl_param_types = ', '.join(t for t, _ in parsed_params)
                        call_args = ', '.join(f'{t} {v}' for t, v in parsed_params)
                        call_ret = orig_ret.split()[-1] if orig_ret else 'void'
                        out.append(f'declare {orig_ret} {orig_name}({decl_param_types}){decl_attrs}')
                        out.append(f'define {wh_ret_full} {w64n_name}({orig_params}){w64n_attrs}')
                        if call_ret == 'void':
                            out.append(f'  call void {orig_name}({call_args})')
                            out.append('  ret void')
                        else:
                            out.append(f'  %sv.r = call {call_ret} {orig_name}({call_args})')
                            out.append(f'  ret {call_ret} %sv.r')
                        out.append('}')
                        i = j + 1
                        continue

        # Case 2: SysV public define wrapper calling @__seen_w64n.<name>
        if line.startswith('define ') and not line.startswith('define internal '):
            ph = parse_header(line)
            if ph and ph[4].rstrip().endswith('{'):
                w64n_target = w64_naive_name(ph[2])
                j = i + 1
                while j < n and not lines[j].startswith('}'):
                    j += 1
                if j < n and (j - i) <= 40:
                    body = lines[i + 1:j]
                    target_call_needle = f' {w64n_target}('
                    call_line = None
                    is_sv_wrapper = True
                    for bl in body:
                        s = bl.strip()
                        if not s:
                            continue
                        if target_call_needle in s and 'call ' in s:
                            call_line = s
                        elif not s.startswith(('%sv.', 'ret ')):
                            is_sv_wrapper = False
                            break
                    if is_sv_wrapper and call_line:
                        cm = re.match(
                            rf'^(?:%sv\.r\s*=\s*)?call\s+(.+?)\s+{re.escape(w64n_target)}\((.*)\)$',
                            call_line,
                        )
                        if cm:
                            orig_ret = cm.group(1).strip()
                            raw_call_args = split_params(cm.group(2))
                            ret_and_prefix = ph[1]
                            prefix = ''
                            for sysv_rt in ('{ i64, ptr }', '[2 x i64]', orig_ret):
                                if ret_and_prefix.endswith(sysv_rt):
                                    prefix = ret_and_prefix[:-len(sysv_rt)].strip()
                                    break
                            new_params = []
                            new_call_args = []
                            for idx_a, ca in enumerate(raw_call_args):
                                t, _ = extract_param_type_and_name(ca)
                                pname = f'%sv.a{idx_a}'
                                new_params.append(f'{t} {pname}')
                                new_call_args.append(f'{t} {pname}')
                            prefix_str = f'{prefix} ' if prefix else ''
                            out.append(f'define {prefix_str}{orig_ret} {ph[2]}({", ".join(new_params)}){ph[4]}')
                            if orig_ret == 'void':
                                out.append(f'  call void {w64n_target}({", ".join(new_call_args)})')
                                out.append('  ret void')
                            else:
                                out.append(f'  %sv.r = call {orig_ret} {w64n_target}({", ".join(new_call_args)})')
                                out.append(f'  ret {orig_ret} %sv.r')
                            out.append('}')
                            i = j + 1
                            continue

        out.append(line)
        i += 1

    return '\n'.join(out)


def transform_ll_for_win64(content):
    content = unwrap_sysv_string_abi(content)

    # Collect all struct type definitions and their sizes
    struct_types = {}
    for m in STRUCT_DEF_RE.finditer(content):
        name = m.group(1)
        fields = m.group(2).strip()
        size = 0
        for field in fields.split(','):
            field = field.strip()
            if not field:
                continue
            if field.startswith('%'):
                size += 16  # conservative estimate for nested structs
            elif 'i64' in field or 'ptr' in field or 'double' in field:
                size += 8
            elif 'i32' in field or 'float' in field:
                size += 4
            elif 'i16' in field:
                size += 2
            else:
                size += 1
        struct_types[name] = size

    # Struct types that need byval (> 8 bytes)
    byval_types = {name for name, size in struct_types.items() if size > 8}
    if not byval_types:
        return content

    # Precompile fast matchers for all byval types
    byval_union = '|'.join(re.escape(t) for t in sorted(byval_types, key=len, reverse=True))
    any_byval_re = re.compile(rf'(?:{byval_union})(?![\w.$])')
    param_byval_re = re.compile(
        rf'^({byval_union})(?:\s+((?:(?!{LLVM_VALUE})\S+\s+)*)({LLVM_VALUE}))?$'
    )
    call_arg_byval_re = re.compile(
        rf'^({byval_union})(?:\s+(?:noundef|nonnull|readonly|nocapture))*\s+({LLVM_VALUE})$'
    )

    # Update target triple and data layout
    content = re.sub(
        r'target triple = "[^"]*"',
        'target triple = "x86_64-w64-windows-gnu"',
        content,
    )
    content = re.sub(
        r'target datalayout = "[^"]*"',
        'target datalayout = "e-m:w-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"',
        content,
    )
    # MinGW COFF leaves LLVM `weak global` definitions as unresolved weak
    # externals. The compiler emits each of these package constants once, so
    # promote them to normal definitions for the Windows object path.
    content = WEAK_GLOBAL_RE.sub(r'\1global', content)

    # Fix main: void -> i32, and only change "ret void" -> "ret i32 0" inside @main
    lines = content.split('\n')
    new_lines = []
    in_main = False
    for line in lines:
        if line.startswith('define void @main(') and MAIN_DEF_RE.match(line):
            line = MAIN_DEF_RE.sub(r'define i32 @main(i32 \1, ptr \2)', line)
            in_main = True
        elif in_main and line.startswith('}'):
            in_main = False
        elif in_main and line.strip() == 'ret void':
            line = line.replace('ret void', 'ret i32 0')
        new_lines.append(line)

    # Transform declare/define statements: struct params -> ptr byval(T), struct returns -> void + sret
    lines = new_lines
    new_lines = []
    sret_functions = set()
    current_sret_type = None
    current_sret_param = None
    current_sret_ret_re = None
    pending_param_loads = []
    param_counter = [0]

    for line in lines:
        if pending_param_loads:
            if LABEL_RE.match(line):
                new_lines.append(line)
                new_lines.extend(pending_param_loads)
                pending_param_loads = []
                continue
            stripped = line.strip()
            if stripped and not stripped.startswith(';'):
                if not line.startswith('}'):
                    new_lines.extend(pending_param_loads)
                pending_param_loads = []

        if line.startswith(('declare ', 'define ')):
            decl_match = DECL_DEF_RE.match(line)
            keyword = decl_match.group(1)
            rest = decl_match.group(2)
            signature = parse_function_signature(rest)
            if signature:
                ret_type, func_name, params, attrs = signature
                ret_tokens = ret_type.split()
                ret_struct_type = ret_tokens[-1] if ret_tokens else ''
                ret_prefix = ' '.join(ret_tokens[:-1])

                if ret_struct_type in byval_types:
                    sret_functions.add(func_name)
                    # A value return can be readonly, but the Windows sret ABI
                    # writes through its new pointer argument. Retaining a source
                    # memory attribute lets LLVM erase that write and load an
                    # uninitialized aggregate at the caller (notably String).
                    attrs = MEM_ATTR_RE.sub('', attrs)
                    attrs = MEMORY_CALL_RE.sub('', attrs)
                    attrs = re.sub(r'\s+', ' ', attrs).rstrip()

                    sret_param_name = '%_sret_out'
                    if keyword == 'define':
                        current_sret_type = ret_struct_type
                        current_sret_param = sret_param_name
                        current_sret_ret_re = re.compile(rf'^(\s+)ret {re.escape(ret_struct_type)} (.+)$')
                    else:
                        current_sret_type = None
                        current_sret_param = None
                        current_sret_ret_re = None

                    new_params = (
                        f'ptr sret({ret_struct_type}) {sret_param_name}'
                        if keyword == 'define'
                        else f'ptr sret({ret_struct_type})'
                    )
                    if params.strip():
                        if keyword == 'define':
                            transformed_params, pending_param_loads = transform_define_params(
                                params, byval_types, param_byval_re, param_counter
                            )
                        else:
                            transformed_params = [
                                transform_param(param, param_byval_re)
                                for param in split_params(params)
                            ]
                        if transformed_params:
                            new_params += ', ' + ', '.join(transformed_params)
                    prefix_str = f'{ret_prefix} ' if ret_prefix else ''
                    new_lines.append(f'{keyword} {prefix_str}void {func_name}({new_params}){attrs}')
                    continue

                current_sret_type = None
                current_sret_param = None
                current_sret_ret_re = None
                if any_byval_re.search(params):
                    if keyword == 'define':
                        new_params, pending_param_loads = transform_define_params(
                            params, byval_types, param_byval_re, param_counter
                        )
                    else:
                        new_params = [
                            transform_param(param, param_byval_re)
                            for param in split_params(params)
                        ]
                    new_lines.append(f'{keyword} {ret_type} {func_name}({", ".join(new_params)}){attrs}')
                    continue

        elif current_sret_type is not None:
            if line.startswith('}'):
                current_sret_type = None
                current_sret_param = None
                current_sret_ret_re = None
            elif 'ret ' in line:
                ret_match = current_sret_ret_re.match(line)
                if ret_match:
                    indent = ret_match.group(1)
                    val = ret_match.group(2)
                    new_lines.append(f'{indent}store {current_sret_type} {val}, ptr {current_sret_param}')
                    new_lines.append(f'{indent}ret void')
                    continue

        new_lines.append(line)

    # Transform call sites with struct args or struct returns
    out_lines = []
    alloca_counter = [0]
    for line in new_lines:
        if not line.startswith('@') and 'call ' in line and any_byval_re.search(line):
            transformed = transform_call_line(
                line, byval_types, sret_functions, call_arg_byval_re, alloca_counter
            )
            if isinstance(transformed, list):
                out_lines.extend(transformed)
            else:
                out_lines.append(transformed)
        else:
            out_lines.append(line)

    return '\n'.join(out_lines)


def transform_param(param, param_byval_re):
    """Transform a single declare parameter if it's a byval struct type."""
    stripped = param.strip()
    m = param_byval_re.match(stripped)
    if not m:
        return param
    t = m.group(1)
    attrs_raw = m.group(2) or ''
    var = m.group(3)
    if not var:
        return f'ptr byval({t})'
    attrs = ' '.join(a for a in attrs_raw.split() if a != 'returned')
    attrs_prefix = f'{attrs} ' if attrs else ''
    return f'ptr byval({t}) {attrs_prefix}{var}'


def transform_define_params(params, byval_types, param_byval_re, counter):
    """Transform define parameters and load byval struct pointers at entry."""
    new_params = []
    entry_loads = []

    for param in split_params(params):
        stripped = param.strip()
        m = param_byval_re.match(stripped)
        if not m:
            new_params.append(param)
            continue
        t = m.group(1)
        attrs_raw = m.group(2) or ''
        var = m.group(3)
        if not var:
            new_params.append(f'ptr byval({t})')
            continue
        byval_var = byval_param_name(var, counter)
        attrs = ' '.join(a for a in attrs_raw.split() if a != 'returned')
        attrs_prefix = f'{attrs} ' if attrs else ''
        new_params.append(f'ptr byval({t}) {attrs_prefix}{byval_var}')
        entry_loads.append(f'  {var} = load {t}, ptr {byval_var}')

    return new_params, entry_loads


def byval_param_name(var, counter):
    ident = var[1:] if var.startswith('%') else var
    if SIMPLE_IDENT_RE.match(ident):
        return f'{var}.byval'
    name = f'%_byval_param_{counter[0]}'
    counter[0] += 1
    return name


def transform_call_line(line, byval_types, sret_functions, call_arg_byval_re, counter):
    """Transform a call instruction to use byval/sret where needed."""
    indent = line[:len(line) - len(line.lstrip())]

    # Direct or indirect struct return
    ret_match = RET_CALL_RE.match(line)
    if ret_match and ret_match.group(2) in byval_types:
        result_var = ret_match.group(1)
        ret_type = ret_match.group(2)
        callee = ret_match.group(3)
        args_str = ret_match.group(4)
        trailer = ret_match.group(5)
        if callee.startswith('%') or callee in sret_functions:
            lines_out = []
            sret_var = f'%_sret_{counter[0]}'
            counter[0] += 1
            lines_out.append(f'{indent}{sret_var} = alloca {ret_type}')
            new_args, extra_lines = transform_call_args(args_str, call_arg_byval_re, indent, counter)
            lines_out.extend(extra_lines)
            if new_args:
                lines_out.append(f'{indent}call void {callee}(ptr sret({ret_type}) {sret_var}, {new_args}){trailer}')
            else:
                lines_out.append(f'{indent}call void {callee}(ptr sret({ret_type}) {sret_var}){trailer}')
            lines_out.append(f'{indent}{result_var} = load {ret_type}, ptr {sret_var}')
            return lines_out

    # Direct or indirect call with struct args (no struct return)
    call_match = ANY_CALL_RE.match(line)
    if call_match:
        prefix = call_match.group(1)
        args_str = call_match.group(2)
        trailer = call_match.group(3)
        new_args, extra_lines = transform_call_args(args_str, call_arg_byval_re, indent, counter)
        if extra_lines:
            prefix = re.sub(r'\btail\s+call\b', 'call', prefix)
            return extra_lines + [f'{prefix}({new_args}){trailer}']

    return line


def transform_call_args(args_str, call_arg_byval_re, indent, counter):
    """Transform call arguments, adding alloca+store for struct values."""
    args = split_params(args_str)
    new_args = []
    extra_lines = []

    for arg in args:
        m = call_arg_byval_re.match(arg.strip())
        if m:
            t = m.group(1)
            var = m.group(2)
            tmp_var = f'%_byval_{counter[0]}'
            counter[0] += 1
            extra_lines.append(f'{indent}{tmp_var} = alloca {t}')
            extra_lines.append(f'{indent}store {t} {var}, ptr {tmp_var}')
            new_args.append(f'ptr byval({t}) {tmp_var}')
        else:
            new_args.append(arg)

    return ', '.join(new_args), extra_lines


if __name__ == '__main__':
    if len(sys.argv) != 3:
        print(f'Usage: {sys.argv[0]} input.ll output.ll', file=sys.stderr)
        sys.exit(1)

    with open(sys.argv[1]) as f:
        content = f.read()

    result = transform_ll_for_win64(content)

    with open(sys.argv[2], 'w') as f:
        f.write(result)

    print(f'Transformed {sys.argv[1]} -> {sys.argv[2]}', file=sys.stderr)
