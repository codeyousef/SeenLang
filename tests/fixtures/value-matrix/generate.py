#!/usr/bin/env python3
"""Writes the programs of seen_value_matrix.sh and what they must print.

    generate.py <operators|conversions|inheritance> <program.seen> <expected.txt>

Every case prints `name value`. The expected values are computed here from the
rules in docs/language-guide.md, "Mixing number types" and "Inheritance".
"""
import struct
import sys

BITS = {"Int8": 8, "Int16": 16, "Int32": 32, "Int": 64, "Int64": 64,
        "UInt8": 8, "UInt16": 16, "UInt32": 32, "UInt64": 64}
FLOATS = ("Float", "Float32")
VALUES = {"Int8": -7, "Int16": -300, "Int32": 70000, "Int": 1000, "Int64": -5,
          "UInt8": 200, "UInt16": 40000, "UInt32": 3000000000,
          "UInt64": 9000000000, "Float": 2.5, "Float32": -1.5}


def hold(value, kind):
    """`value` as `kind` holds it."""
    if kind == "Float":
        return float(value)
    if kind == "Float32":
        return struct.unpack("f", struct.pack("f", value))[0]
    value = int(value) % (1 << BITS[kind])
    if not kind.startswith("U") and value >> (BITS[kind] - 1):
        value -= 1 << BITS[kind]
    return value


def text(value):
    if isinstance(value, bool):
        return "true" if value else "false"
    return "%g" % value if isinstance(value, float) else str(value)


def common(left, right):
    if "Float" in (left, right):
        return "Float"
    if "Float32" in (left, right):
        return "Float32"
    if left == right:
        return left
    if BITS[left] != BITS[right]:
        return left if BITS[left] > BITS[right] else right
    if BITS[left] < 64:
        return "Int"
    return "UInt64" if "UInt64" in (left, right) else "Int"


def operate(operator, left, right, kind):
    if operator in ("<", ">=", "==", "!="):  # By value, whatever the types.
        return {"<": left < right, ">=": left >= right,
                "==": left == right, "!=": left != right}[operator]
    left, right = hold(left, kind), hold(right, kind)
    if operator in "/%" and kind not in FLOATS:
        quotient = abs(left) // abs(right) * (1 if (left < 0) == (right < 0) else -1)
        return hold(quotient if operator == "/" else left - quotient * right, kind)
    return hold({"+": lambda: left + right, "-": lambda: left - right,
                 "*": lambda: left * right, "/": lambda: left / right,
                 "&": lambda: left & right, "|": lambda: left | right}[operator](), kind)


class Program:
    def __init__(self):
        self.declarations, self.cases, self.expected = [], [], []

    def case(self, name, want, body):
        number = len(self.cases)
        lines = "".join("    " + line + "\n" for line in body)
        self.cases.append(f"fun case{number}() r: Void {{\n{lines}}}\n")
        self.expected.append(f"{name} {want}")

    def write(self, program, expected):
        calls = "".join(f"    case{n}()\n" for n in range(len(self.cases)))
        with open(program, "w") as out:
            out.write("\n".join(self.declarations + self.cases) +
                      "\nfun main() {\n" + calls + "}\n")
        with open(expected, "w") as out:
            out.write("\n".join(self.expected) + "\n")


def operators(program):
    for left, a in VALUES.items():
        for right, b in VALUES.items():
            kind = common(left, right)
            names = ["+", "-", "*", "/", "<", ">=", "==", "!="]
            if kind not in FLOATS:
                names += ["%", "&", "|"]
            for operator in names:
                name = f"{left}{operator}{right}"
                program.case(name, text(operate(operator, a, b, kind)), [
                    f"let a: {left} = {a}", f"let b: {right} = {b}",
                    f"let c = a {operator} b", f'println("{name} {{c}}")'])


def conversions(program):
    for target in VALUES:
        program.declarations += [
            f"class Hold{target} {{\n    var y: {target}\n"
            f"    fun set(v: {target}) r: Void {{ this.y = v }}\n"
            f"    fun put(v: {target}) r: Void {{ y = v }} }}",
            f"fun take{target}(v: {target}) r: String {{ return \"{{v}}\" }}",
            f"var global{target}: {target} = 1"]
        for source, value in VALUES.items():
            if source in FLOATS and target not in FLOATS:
                continue  # A float becomes an integer only with `as`.
            program.declarations.append(
                f"fun give{source}{target}(x: {source}) r: {target} {{ return x }}")
            want = text(hold(value, target))
            for place, body in {
                "let": [f"let y: {target} = x", "Y y"],
                "assign": [f"var y: {target} = 1", "y = x", "Y y"],
                "cast": [f"let y = x as {target}", "Y y"],
                "global": [f"global{target} = x", f"Y global{target}"],
                "literal": [f"let h = Hold{target}{{y: x}}", "Y h.y"],
                "field": [f"let h = Hold{target}{{y: 1}}", "h.y = x", "Y h.y"],
                "method": [f"let h = Hold{target}{{y: 1}}", "h.set(x)", "Y h.y"],
                "implicit": [f"let h = Hold{target}{{y: 1}}", "h.put(x)", "Y h.y"],
                "argument": [f"Y take{target}(x)"],
                "result": [f"Y give{source}{target}(x)"],
                "nullable": [f"let y: {target}? = x", "Y y ?: 1"],
                "branch": [f"let y: {target} = if x == x {{ x }} else {{ 1 }}", "Y y"],
                "array": [f"let l: Array<{target}> = [1, x]", "Y l[1]"],
                "element": [f"let l: Array<{target}> = [1]", "l[0] = x", "Y l[0]"],
                "push": [f"let l = Array<{target}>()", "l.push(x)", "Y l[0]"],
            }.items():
                name = f"{place}:{source}>{target}"
                shown = [f'println("{name} {{{line[2:]}}}")' if line.startswith("Y ")
                         else line for line in body]
                program.case(name, want, [f"let x: {source} = {value}"] + shown)
    for target in VALUES:
        for truth in (True, False):
            name = f"cast:{text(truth)}>{target}"
            program.case(name, text(hold(int(truth), target)), [
                f"let x: Bool = {text(truth)}", f"let y = x as {target}",
                f'println("{name} {{y}}")'])


def inheritance(program):
    program.declarations.append("class Box { var z: Int }")
    kinds = [("Int", "7", "7", "{}"), ("Float", "2.5", "2.5", "{}"),
             ("Float32", "2.5", "2.5", "{}"), ("Bool", "true", "true", "{}"),
             ("String", '"zz"', "zz", "{}"), ("Int8", "-7", "-7", "{}"),
             ("UInt8", "200", "200", "{}"), ("Char", "'z'", "z", "{}"),
             ("Box", "Box{z: 3}", "3", "{}.z"), ("Array<Int>", "[4]", "4", "{}[0]"),
             ("Int?", "6", "6", "{} ?: 0"), ("Float?", "6.5", "6.5", "{} ?: 0.0"),
             ("String?", '"q"', "q", "{} ?: other")]
    for number, (kind, value, want, shown) in enumerate(kinds):
        own = "own " if kind in ("String", "Box", "Array<Int>", "String?") else ""
        for generic in (False, True):
            root = f"Root{number}{'G' if generic else 'P'}"
            inner = "T" if generic else kind
            program.declarations.append(
                f"class {root}{'<T>' if generic else ''} {{\n    var v: {inner}\n"
                f"    fun echo(k: Int, {own}x: {inner}) r: {inner} {{ return x }}\n"
                f"    fun store(k: Int, {own}x: {inner}) r: Void {{ this.v = x }}\n"
                f"    fun none() r: Array<{inner}> {{ return Array<{inner}>() }} }}")
            parent = f"{root}<{kind}>" if generic else root
            fields = [f"v: {value}"]
            for depth in range(1, 4):
                name = f"{root}L{depth}"
                program.declarations.append(
                    f"class {name} extends {parent} {{\n    var f{depth}: Int\n"
                    f"    fun viaThis{depth}({own}x: {kind}) r: {kind} {{ return this.echo(1, x) }}\n"
                    f"    fun viaSuper{depth}({own}x: {kind}) r: {kind} {{ return super.echo(1, x) }}\n"
                    f"    fun viaName{depth}({own}x: {kind}) r: {kind} {{ return echo(1, x) }} }}")
                parent = name
                fields.append(f"f{depth}: {depth}")
                make = f"let b = {name}{{{', '.join(fields)}}}"
                for place, call in (("call", f"b.echo(5, {value})"),
                                    ("this", f"b.viaThis{depth}({value})"),
                                    ("super", f"b.viaSuper{depth}({value})"),
                                    ("name", f"b.viaName{depth}({value})")):
                    title = f"{place}:{name}:{kind}"
                    body = [make, f"let r = {call}", 'let other = "n"',
                            f'println("{title} {{{shown.format("r")}}}")']
                    program.case(title, want, body)
                title = f"store:{name}:{kind}"
                program.case(title, want, [make, f"b.store(5, {value})", 'let other = "n"',
                                           f'println("{title} {{{shown.format("b.v")}}}")'])
                title = f"none:{name}:{kind}"
                program.case(title, "0", [make, f'println("{title} {{b.none().length()}}")'])


def main():
    program = Program()
    {"operators": operators, "conversions": conversions,
     "inheritance": inheritance}[sys.argv[1]](program)
    program.write(sys.argv[2], sys.argv[3])


main()
