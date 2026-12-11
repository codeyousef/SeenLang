#!/usr/bin/env python3
"""Measurement and report half of benchmarks/run_language_comparison.sh.

Not meant to be started directly: the shell runner builds the binaries and
passes its configuration through LC_* environment variables.
"""
import datetime
import math
import os
import platform
import re
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.environ["LC_ROOT"]
BIN = os.environ["LC_BIN"]
RESULTS = os.environ["LC_RESULTS"]
RUNS = int(os.environ["LC_RUNS"])
TIMEOUT = int(os.environ["LC_TIMEOUT"])
ONLY = os.environ.get("LC_ONLY", "")
PROVISIONAL = os.environ.get("LC_PROVISIONAL") == "1"
CHECK = os.environ.get("LC_CHECK") == "1"
SUFFIX = "_check" if CHECK else ""
PROBE = os.environ.get("LC_PROBE", "")
VARIANTS = os.environ["LC_VARIANTS"].split()
SEEN = os.environ["LC_SEEN"]
MEASURE = os.environ["LC_MEASURE"]

LABEL = {
    "seen": "Seen",
    "rust": "Rust",
    "cpp": "C++",
    "zig": "Zig",
    "cpp-fm": "C++ -ffast-math",
}
RIVALS = [v for v in ("rust", "cpp", "zig") if v in VARIANTS]


def variants_for(suite):
    """The fast-math reference column only exists for the CPU benchmarks."""
    return [v for v in VARIANTS if suite == "cpu" or v != "cpp-fm"]
FLOAT_TOLERANCE = 1e-9


def programs():
    out = []
    for entry in os.environ["LC_BENCHMARKS"].split():
        num, name = entry.split(":")
        out.append(("cpu", f"{num}_{name}", f"{num}_{name}", []))
    for name in os.environ["LC_MEMORY"].split():
        out.append(("memory", f"mem_{name}", f"mem_{name}", []))
        if name == "footprint":
            # One structure per process: a later phase would otherwise reuse
            # memory retained from an earlier one and under-report its delta.
            for phase in ("structs", "hashmap", "strings"):
                out.append(("memory", f"mem_footprint[{phase}]", "mem_footprint", [phase]))
    if ONLY:
        rx = re.compile(ONLY)
        out = [p for p in out if rx.search(p[1])]
    return out


def run_once(path, args):
    """Run one process through measure_child.c.

    Returns (wall_s, peak_rss_kb, exit_rss_kb, exit_anon_kb, stdout, status)."""
    cmd = [path] + args
    with tempfile.NamedTemporaryFile("r", suffix=".measure") as tf:
        try:
            proc = subprocess.run([MEASURE, tf.name] + cmd, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            return None, None, None, None, "", "timeout"
        fields = tf.read().split()
    if proc.returncode != 0 or len(fields) != 5:
        return None, None, None, None, "", "launcher failed"
    code = int(fields[2])
    exit_rss = int(fields[3]) if int(fields[3]) >= 0 else None
    exit_anon = int(fields[4]) if int(fields[4]) >= 0 else None
    return (int(fields[0]) / 1e9, int(fields[1]), exit_rss, exit_anon,
            proc.stdout.decode("utf-8", "replace"), "ok" if code == 0 else f"exit {code}")


def parse_output(text):
    checksum = None
    metrics = {}
    for line in text.splitlines():
        m = re.match(r"^Checksum:\s*(\S+)\s*$", line)
        if m:
            checksum = m.group(1)
        m = re.match(r"^Metric (\S+):\s*(-?\d+)\s*$", line)
        if m:
            metrics[m.group(1)] = int(m.group(2))
    return checksum, metrics


def same_checksum(a, b):
    if a is None or b is None:
        return False
    if a == b:
        return True
    if re.fullmatch(r"-?\d+", a) and re.fullmatch(r"-?\d+", b):
        return False
    try:
        x, y = float(a), float(b)
    except ValueError:
        return False
    return abs(x - y) <= FLOAT_TOLERANCE * max(abs(x), abs(y), 1e-300)


def measure(progs):
    data = {}
    for suite, name, stem, args in progs:
        for variant in VARIANTS:
            path = os.path.join(BIN, f"{stem}.{variant}")
            if variant not in variants_for(suite):
                status = "n/a"
            else:
                status = "ok" if os.access(path, os.X_OK) else "not built"
            data[(name, variant)] = {"path": path, "args": args, "wall": [], "rss": [], "exit_rss": [],
                                     "exit_anon": [], "checksums": [], "metrics": {}, "status": status}
    for _, name, _, _ in progs:
        sys.stdout.write(f"{name}:")
        sys.stdout.flush()
        # Variants are interleaved within each round so that background load
        # is spread over all languages instead of hitting one of them.
        for _ in range(RUNS):
            for variant in VARIANTS:
                rec = data[(name, variant)]
                if rec["status"] != "ok":
                    continue
                wall, rss, exit_rss, exit_anon, out, state = run_once(rec["path"], rec["args"])
                if state != "ok":
                    rec["status"] = state
                    continue
                checksum, metrics = parse_output(out)
                if checksum is None:
                    rec["status"] = "no checksum"
                    continue
                rec["wall"].append(wall)
                rec["rss"].append(rss)
                rec["exit_rss"].append(exit_rss)
                rec["exit_anon"].append(exit_anon)
                rec["checksums"].append(checksum)
                for key, value in metrics.items():
                    rec["metrics"].setdefault(key, []).append(value)
            sys.stdout.write(".")
            sys.stdout.flush()
        sys.stdout.write("\n")
    return data


def tool_version(cmd, pattern=None):
    try:
        out = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        lines = out.stdout.decode("utf-8", "replace").strip().splitlines()
        if pattern:
            lines = [ln.strip() for ln in lines if re.search(pattern, ln)] or lines
        return lines[0]
    except Exception as exc:  # pragma: no cover - diagnostic only
        return f"unavailable ({exc})"


def sha256_prefix(path):
    import hashlib
    with open(path, "rb") as fh:
        return hashlib.sha256(fh.read()).hexdigest()[:16]


def machine_info():
    cpu = "unknown"
    with open("/proc/cpuinfo") as fh:
        for line in fh:
            if line.startswith("model name"):
                cpu = line.split(":", 1)[1].strip()
                break
    mem_kb = 0
    with open("/proc/meminfo") as fh:
        for line in fh:
            if line.startswith("MemTotal"):
                mem_kb = int(line.split()[1])
    governor = "unknown"
    try:
        with open("/sys/devices/system/cpu/cpu2/cpufreq/scaling_governor") as fh:
            governor = fh.read().strip()
    except OSError:
        pass
    return [
        ("CPU", f"{cpu} ({os.cpu_count()} logical CPUs)"),
        ("Memory", f"{mem_kb / 1048576:.1f} GiB"),
        ("Kernel", platform.release()),
        ("libc", " ".join(platform.libc_ver())),
        ("CPU governor", governor),
        ("CPU affinity", ",".join(map(str, sorted(os.sched_getaffinity(0))))),
        ("Source commit", tool_version(["git", "rev-parse", "HEAD"])),
        ("Load average at start (1/5/15 min)", LOAD_START),
        ("Load average at end (1/5/15 min)", "%.2f %.2f %.2f" % os.getloadavg()),
        ("Date (UTC)", datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M")),
        ("Peak RSS source", "wait4() ru_maxrss of the reaped child via benchmarks/harness/measure_child.c "
         "(the counter /usr/bin/time -v prints)"),
        ("Leftover RSS source", "VmRSS / RssAnon from /proc/<pid>/status at the ptrace exit stop "
         "(PTRACE_O_TRACEEXIT): after the program's last instruction, before its memory is unmapped"),
    ]


def versions():
    return [
        ("Seen", tool_version([SEEN, "--version"]) + f", sha256 {sha256_prefix(SEEN)} (`{SEEN}`)"),
        ("Seen backend", tool_version(["opt", "--version"], "version") + " (opt) / " + tool_version(["clang", "--version"])),
        ("Rust", tool_version(["rustc", "--version"])),
        ("Cargo (memory suite)", tool_version(["cargo", "--version"])),
        ("C++", tool_version(["g++", "--version"])),
        ("Zig", tool_version(["zig", "version"])),
    ]


def fmt_s(value):
    return "-" if value is None else f"{value:.3f}"


def fmt_ratio(a, b):
    if a is None or b is None or b <= 0:
        return "-"
    return f"{a / b:.2f}x"


def stat(rec, key, fn):
    values = [v for v in rec[key] if v is not None]
    return fn(values) if values else None


def geomean(values):
    values = [v for v in values if v and v > 0]
    if not values:
        return None
    return math.exp(sum(math.log(v) for v in values) / len(values))


def write_reports(progs, data):
    os.makedirs(RESULTS, exist_ok=True)
    reference = {}
    verdict = {}
    for _, name, _, _ in progs:
        ref = None
        for variant in VARIANTS:
            sums = data[(name, variant)]["checksums"]
            if sums:
                ref = sums[0]
                break
        reference[name] = ref
        for variant in VARIANTS:
            rec = data[(name, variant)]
            if rec["status"] != "ok" or not rec["checksums"]:
                verdict[(name, variant)] = rec["status"] if rec["status"] != "ok" else "no data"
            elif all(same_checksum(c, ref) for c in rec["checksums"]):
                verdict[(name, variant)] = "ok"
            else:
                verdict[(name, variant)] = "MISMATCH"

    tsv = os.path.join(RESULTS, f"language_comparison{SUFFIX}.tsv")
    with open(tsv, "w") as fh:
        fh.write("suite\tbenchmark\tvariant\truns\twall_min_s\twall_median_s\tpeak_rss_min_kb\t"
                 "peak_rss_median_kb\texit_rss_median_kb\texit_anon_median_kb\tchecksum\tchecksum_status\n")
        for suite, name, _, _ in progs:
            for variant in VARIANTS:
                rec = data[(name, variant)]
                fh.write("\t".join([
                    suite, name, variant, str(len(rec["wall"])),
                    fmt_s(stat(rec, "wall", min)), fmt_s(stat(rec, "wall", statistics.median)),
                    str(stat(rec, "rss", min) or "-"),
                    str(int(stat(rec, "rss", statistics.median) or 0) or "-"),
                    str(int(stat(rec, "exit_rss", statistics.median) or 0) or "-"),
                    str(int(stat(rec, "exit_anon", statistics.median) or 0) or "-"),
                    rec["checksums"][0] if rec["checksums"] else "-",
                    verdict[(name, variant)],
                ]) + "\n")

    metrics_tsv = os.path.join(RESULTS, f"language_comparison{SUFFIX}_metrics.tsv")
    with open(metrics_tsv, "w") as fh:
        fh.write("benchmark\tvariant\tmetric\tmedian\tmin\tmax\n")
        for suite, name, _, _ in progs:
            if suite != "memory":
                continue
            for variant in VARIANTS:
                for key, values in data[(name, variant)]["metrics"].items():
                    fh.write(f"{name}\t{variant}\t{key}\t{int(statistics.median(values))}\t"
                             f"{min(values)}\t{max(values)}\n")

    lines = []
    add = lines.append
    add("# Seen vs Rust, C++ and Zig")
    add("")
    add("Generated by `benchmarks/run_language_comparison.sh`. Do not edit by hand; "
        "interpretation lives in `language_comparison_notes.md`, which is appended below.")
    add("")
    if CHECK:
        add("> **CORRECTNESS RUN, NOT A TIMING RESULT.** Every binary ran once, on a machine that was "
            "busy with other work. This run checks builds, checksums and memory behaviour; its wall "
            "times must not be quoted. The timing report is `language_comparison.md`, produced by the "
            "same command without `--check`.")
        add("")
    if PROVISIONAL:
        add("> **PROVISIONAL TIMINGS.** Other compiler builds were running on this machine during "
            "this run (see the load averages below). Wall-clock numbers and ratios can be off by tens of "
            "percent and must not be quoted. Checksums, peak RSS and the in-program RSS metrics are not "
            "affected by load. The run will be repeated on a quiet machine before publication.")
        add("")
    mismatches = [k for k, v in verdict.items() if v not in ("ok", "n/a")]
    if mismatches:
        add("> **INCOMPLETE:** " + ", ".join(f"{n} [{LABEL[v]}]: {verdict[(n, v)]}" for n, v in mismatches))
    else:
        add(f"All {len(progs)} programs produced matching checksums in every build "
            f"(integers exactly, floating-point sums within {FLOAT_TOLERANCE:g} relative).")
    add("")
    add("## Machine")
    add("")
    add("| | |")
    add("|---|---|")
    for key, value in machine_info():
        add(f"| {key} | {value} |")
    add("")
    add("## Compilers and flags")
    add("")
    add("| Tool | Version |")
    add("|---|---|")
    for key, value in versions():
        add(f"| {key} | {value} |")
    add("")
    add("| Column | Build command |")
    add("|---|---|")
    add(f"| Seen | `seen compile <src> <out> {os.environ['LC_SEEN_FLAGS']}`, with "
        "`SEEN_INTERNAL_UNMIGRATED_TESTS` unset: a release build with every safety check on "
        "(bounds, null, overflow-defined arithmetic, ownership). This is the Seen result. |")
    add(f"| Rust | `rustc {os.environ['LC_RUST_FLAGS']}`; memory suite: `cargo build --release` with "
        "`RUSTFLAGS=\"-C target-cpu=native\"`, profile opt-level 3, fat LTO, codegen-units 1, panic=abort |")
    add(f"| C++ | `g++ {os.environ['LC_CPP_FLAGS']}` |")
    add(f"| Zig | `zig build-exe {os.environ['LC_ZIG_FLAGS']}` |")
    if "cpp-fm" in VARIANTS:
        add("| C++ -ffast-math | C++ flags plus `-ffast-math`. Supplementary relaxed-FP reference; "
            "the four primary columns use strict floating point. |")
    add("")
    add(f"Each binary ran {RUNS} time{'s' if RUNS != 1 else ''}; variants are interleaved inside each round. "
        "Wall time is the whole process (start-up, set-up, workload, exit). Every program performs its "
        "workload exactly once.")
    add("")
    if PROBE:
        add(f"Safety checks verified for this run: `benchmarks/harness/bounds_probe.seen`, built with the same "
            f"Seen flags, stopped on its out-of-bounds read: `{PROBE}`.")
        add("")

    def timing_table(suite):
        cols = variants_for(suite)
        add("| Benchmark | " + " | ".join(f"{LABEL[v]} min / median (s)" for v in cols) + " | " +
            " | ".join(f"Seen / {LABEL[v]}" for v in RIVALS) + " |")
        add("|---|" + "---:|" * (len(cols) + len(RIVALS)))
        for s, name, _, _ in progs:
            if s != suite:
                continue
            cells = []
            for variant in cols:
                rec = data[(name, variant)]
                if verdict[(name, variant)] != "ok":
                    cells.append(verdict[(name, variant)])
                else:
                    cells.append(f"{fmt_s(stat(rec, 'wall', min))} / {fmt_s(stat(rec, 'wall', statistics.median))}")
            seen = stat(data[(name, "seen")], "wall", min)
            ratios = [fmt_ratio(seen, stat(data[(name, v)], "wall", min)) for v in RIVALS]
            add(f"| {name} | " + " | ".join(cells) + " | " + " | ".join(ratios) + " |")
        add("")

    def rss_table(suite, key="rss"):
        add("| Benchmark | " + " | ".join(f"{LABEL[v]} (MB)" for v in variants_for(suite)) + " | " +
            " | ".join(f"Seen / {LABEL[v]}" for v in RIVALS) + " |")
        add("|---|" + "---:|" * (len(variants_for(suite)) + len(RIVALS)))
        for s, name, _, _ in progs:
            if s != suite:
                continue
            cells = []
            for variant in variants_for(suite):
                value = stat(data[(name, variant)], key, statistics.median)
                cells.append("-" if value is None else f"{value / 1024:.1f}")
            seen = stat(data[(name, "seen")], key, statistics.median)
            ratios = [fmt_ratio(seen, stat(data[(name, v)], key, statistics.median)) for v in RIVALS]
            add(f"| {name} | " + " | ".join(cells) + " | " + " | ".join(ratios) + " |")
        add("")

    def summary(suite, key, fn, what):
        add(f"| Seen vs | Seen wins | Ties (within 5%) | Seen loses | Geometric mean of Seen / other ({what}) |")
        add("|---|---:|---:|---:|---:|")
        for rival in RIVALS:
            ratios = []
            for s, name, _, _ in progs:
                if s != suite:
                    continue
                a = stat(data[(name, "seen")], key, fn)
                b = stat(data[(name, rival)], key, fn)
                if a and b:
                    ratios.append(a / b)
            wins = sum(1 for r in ratios if r < 0.95)
            losses = sum(1 for r in ratios if r > 1.05)
            gm = geomean(ratios)
            add(f"| {LABEL[rival]} | {wins} | {len(ratios) - wins - losses} | {losses} | "
                f"{'-' if gm is None else f'{gm:.2f}x'} |")
        add("")

    if any(s == "cpu" for s, _, _, _ in progs):
        add("## CPU benchmarks: wall time")
        add("")
        add("Ratios use the minimum wall time; below 1.00x means Seen is faster.")
        add("")
        timing_table("cpu")
        summary("cpu", "wall", min, "min wall time")
        add("## CPU benchmarks: peak RSS (median)")
        add("")
        rss_table("cpu")
        summary("cpu", "rss", statistics.median, "peak RSS")
        add("## CPU benchmarks: leftover memory at exit (median)")
        add("")
        add("Anonymous resident memory (heap and stacks, not code) still held when the program finished, "
            "read at the exit stop. Programs that release everything show the allocator's retained pages "
            "and the runtime's fixed state.")
        add("")
        rss_table("cpu", "exit_anon")
    if any(s == "memory" for s, _, _, _ in progs):
        add("## Memory suite: wall time")
        add("")
        add("These programs are sized to expose memory behaviour, not throughput; several finish in "
            "well under a second, so their wall times are indicative only.")
        add("")
        timing_table("memory")
        add("## Memory suite: peak RSS (median)")
        add("")
        rss_table("memory")
        add("## Memory suite: leftover memory at exit (median)")
        add("")
        add("Anonymous resident memory still held at the exit stop, after each program freed its data.")
        add("")
        rss_table("memory", "exit_anon")
        add("## Memory suite: in-program RSS metrics (kB, median of runs)")
        add("")
        add("Read by each program from `/proc/self/statm` at the named point. "
            "`*_delta_kb` is relative to that program's baseline.")
        add("")
        for s, name, _, _ in progs:
            if s != "memory":
                continue
            keys = []
            for variant in VARIANTS:
                for key in data[(name, variant)]["metrics"]:
                    if key not in keys:
                        keys.append(key)
            if not keys:
                continue
            add(f"### {name}")
            add("")
            add("| Metric | " + " | ".join(LABEL[v] for v in variants_for("memory")) + " |")
            add("|---|" + "---:|" * len(variants_for("memory")))
            for key in keys:
                cells = []
                for variant in variants_for("memory"):
                    values = data[(name, variant)]["metrics"].get(key)
                    cells.append("-" if not values else str(int(statistics.median(values))))
                add(f"| {key} | " + " | ".join(cells) + " |")
            add("")
    add("## Where Rust, C++ or Zig beat Seen")
    add("")
    add("Every program and measure where a rival is better than Seen by more than 5% "
        "(wall time: minimum; peak and leftover memory: median; leftover differences under 1 MB are "
        "ignored as noise). Generated from the numbers above.")
    add("")
    losses = []
    for s_, name, _, _ in progs:
        for key, label, fn, floor_kb in (("wall", "wall time", min, 0), ("rss", "peak RSS", statistics.median, 0),
                                           ("exit_anon", "leftover memory", statistics.median, 1024)):
            if verdict.get((name, "seen")) != "ok":
                continue
            a = stat(data[(name, "seen")], key, fn)
            for rival in RIVALS:
                if verdict.get((name, rival)) != "ok":
                    continue
                b = stat(data[(name, rival)], key, fn)
                if a is None or b is None or a <= b * 1.05 or a - b < floor_kb:
                    continue
                if key == "wall":
                    detail = f"{a:.3f} s vs {b:.3f} s"
                else:
                    detail = f"{a / 1024:.1f} MB vs {b / 1024:.1f} MB"
                ratio = f"{a / b:.2f}x" if b > 0 else "-"
                losses.append(f"| {name} | {label} | {LABEL[rival]} | {detail} | {ratio} |")
    if losses:
        add("| Benchmark | Measure | Better language | Seen vs it | Seen / it |")
        add("|---|---|---|---|---:|")
        lines.extend(losses)
    else:
        add("None in this run.")
    add("")
    failed = [(n, v, verdict[(n, v)]) for _, n, _, _ in progs for v in VARIANTS
              if verdict[(n, v)] not in ("ok", "n/a")]
    if failed:
        add("Builds that did not produce a valid result (counted as failures, not omitted): " +
            ", ".join(f"{n} [{LABEL[v]}]: {st}" for n, v, st in failed) + ".")
        add("")
    add("## Checksums")
    add("")
    add("| Benchmark | Checksum | " + " | ".join(LABEL[v] for v in VARIANTS) + " |")
    add("|---|---|" + "---|" * len(VARIANTS))
    for _, name, _, _ in progs:
        add(f"| {name} | {reference[name] or '-'} | " +
            " | ".join(verdict[(name, v)] for v in VARIANTS) + " |")
    add("")
    notes = os.path.join(RESULTS, "language_comparison_notes.md")
    if os.path.exists(notes):
        with open(notes) as fh:
            add(fh.read().rstrip())
        add("")
    report = os.path.join(RESULTS, f"language_comparison{SUFFIX}.md")
    with open(report, "w") as fh:
        fh.write("\n".join(lines) + "\n")
    print(f"Wrote {report}\nWrote {tsv}\nWrote {metrics_tsv}")
    return not mismatches


LOAD_START = "%.2f %.2f %.2f" % os.getloadavg()


def main():
    if RUNS < 5 and not CHECK:
        raise ValueError("at least five samples are required")
    # Every measured child inherits the same V-cache CCD core. Fail if CPU 2
    # is unavailable instead of silently recording incomparable timings.
    os.sched_setaffinity(0, {2})
    if os.sched_getaffinity(0) != {2}:
        raise RuntimeError("benchmark affinity must be exactly CPU 2")
    progs = programs()
    if not progs:
        print("no benchmarks selected", file=sys.stderr)
        return 2
    data = measure(progs)
    ok = write_reports(progs, data)
    if not ok:
        print("WARNING: some programs failed or disagreed on checksums (see report)", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
