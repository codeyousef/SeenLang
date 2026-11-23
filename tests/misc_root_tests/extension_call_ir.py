"""Check the imported receiver fixture's call sites in pre-optimization LLVM IR."""

from pathlib import Path
import re
import sys


DEFINITION = re.compile(
    r'^define [^\n]*?@(?:"([^"]+)"|([-\w.$]+))\([^\n]*\{\n(.*?)^\}',
    re.MULTILINE | re.DOTALL,
)
CALL = re.compile(
    r"^[ \t]*(?:%[^=\n]+=[ \t]*)?(?:(?:tail|musttail|notail)[ \t]+)?"
    r"(?:call|invoke|callbr)[ \t]+[^\n]*", re.MULTILINE
)
CALLEE = re.compile(r'@(?:"([^"]+)"|([-\w.$]+))[ \t]*\(')
ASM_TRAP = re.compile(r'\basm\b[^"]*"[^"]*\bint3\b', re.IGNORECASE)
EXPECTED = {"splitMergeLines": {"lines"}, "main": {"lines", "finish"}}


def logical_name(symbol):
    return re.sub(r"^__seen_module_[0-9a-f]+_", "", symbol.removeprefix("__seen_w64n."))


def check_callers(ir):
    definitions = {match[1] or match[2]: match for match in DEFINITION.finditer(ir)}
    mutation_site = None
    for caller, expected in EXPECTED.items():
        bodies = [body for name, body in definitions.items() if logical_name(name) == caller]
        if not bodies:
            raise ValueError(f"missing function definition for {caller}")
        called = set()
        # String ABI lowering may place the Seen body in __seen_w64n.<name>
        # and publish a forwarding function under the ordinary symbol.
        for body in bodies:
            for instruction in CALL.finditer(body[3]):
                target = CALLEE.search(instruction[0])
                symbol = (target[1] or target[2]) if target else ""
                if symbol in {"llvm.trap", "llvm.debugtrap"} or ASM_TRAP.search(instruction[0]):
                    raise ValueError(f"trap in {caller}")
                name = logical_name(symbol)
                called.add(name)
                if caller == "splitMergeLines" and name == "lines":
                    mutation_site = body.start(3) + instruction.start()
        if expected - called:
            raise ValueError(f"missing call in {caller} to {sorted(expected - called)}")
    return mutation_site


def main(paths):
    for path in paths:
        ir = Path(path).read_text()
        try:
            site = check_callers(ir)
        except ValueError as error:
            raise SystemExit(f"{path}: {error}") from error
        # Keep the genuine call and inject a trap immediately before it. The
        # runtime assertions alone cannot exercise every block of emitted IR.
        mutant = ir[:site] + "  call void @llvm.trap()\n" + ir[site:]
        try:
            check_callers(mutant)
        except ValueError as error:
            if str(error) != "trap in splitMergeLines":
                raise
        else:
            raise SystemExit(f"{path}: injected extension call-site trap went undetected")


if __name__ == "__main__":
    main(sys.argv[1:])
