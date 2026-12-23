#!/usr/bin/env python3
"""Fail fast when CI invokes a repository script that is missing or not executable.

Only direct invocations are checked. Paths passed to bash/sh/source, environment
variables, tests, and data commands are intentionally ignored.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parents[1])
SHELL_FILES = (
    "scripts/seen_stage1_acceptance.sh",
    "scripts/ci_required.sh",
    "scripts/run_ci_required.sh",
    "scripts/run_ci_acceptance_group.sh",
    "scripts/certify_gate0_clean_checkout.sh",
    "scripts/provision_ci_host.sh",
    "scripts/provision_ci_linux_arm64_host.sh",
    "scripts/build_linux_arm64_verification_inputs.sh",
    "scripts/verify_linux_arm64_milestone.sh",
    "scripts/build_windows_iocp_inputs.sh",
)
WORKFLOW = ".github/workflows/ci.yml"
PATH_PATTERN = r'(?:\$\{?(?:REPO_ROOT|ROOT_DIR|ROOT)\}?/)?((?:tests|scripts)/[A-Za-z0-9_./-]+\.sh)'
DIRECT_RE = re.compile(r'^"?\$\{?(?:REPO_ROOT|ROOT_DIR|ROOT)\}?/?' + PATH_PATTERN)
WORKFLOW_RE = re.compile(r'run:\s*"?' + PATH_PATTERN)
CONTROL_RE = re.compile(r'^(?:if|then|else|elif|while|do|!|exec)\s+')
ASSIGNMENT_RE = re.compile(r'^[A-Za-z_][A-Za-z0-9_]*=(?!\()\S*\s+')
WRAPPER_RE = re.compile(r'^(?:acceptance_gpu_step|acceptance_envelope_entry)\s+')
LOCKED_RE = re.compile(r'^acceptance_locked\s+\S+\s+')
ENV_RE = re.compile(r'^env\s+')


def strip_prefix(command: str) -> str:
    command = command.strip()
    while True:
        updated = CONTROL_RE.sub("", command)
        updated = ASSIGNMENT_RE.sub("", updated)
        updated = ENV_RE.sub("", updated)
        updated = WRAPPER_RE.sub("", updated)
        updated = LOCKED_RE.sub("", updated)
        if updated == command:
            return command
        command = updated


def check_path(relative: str, origin: str, failures: list[str]) -> None:
    path = ROOT / relative
    if not path.is_file():
        failures.append(f"{origin}: referenced script is missing: {relative}")
        return
    if not (path.stat().st_mode & 0o111):
        failures.append(f"{origin}: directly invoked script is not executable: {relative}")


def check_shell_file(relative: str, failures: list[str]) -> None:
    path = ROOT / relative
    if not path.is_file():
        failures.append(f"{relative}: CI entry script is missing")
        return
    text = re.sub(r"\\\n[ \t]*", " ", path.read_text())
    for number, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        command = strip_prefix(line)
        match = DIRECT_RE.match(command)
        if match:
            check_path(match.group(1), f"{relative}:{number}", failures)


def check_workflow(failures: list[str]) -> None:
    path = ROOT / WORKFLOW
    if not path.is_file():
        failures.append(f"{WORKFLOW}: CI workflow is missing")
        return
    for number, line in enumerate(path.read_text().splitlines(), 1):
        for match in WORKFLOW_RE.finditer(line.strip()):
            check_path(match.group(1), f"{WORKFLOW}:{number}", failures)


def main() -> int:
    failures: list[str] = []
    for relative in SHELL_FILES:
        check_shell_file(relative, failures)
    check_workflow(failures)
    for failure in failures:
        print(f"FAIL: {failure}", file=sys.stderr)
    if failures:
        return 1
    print("PASS: CI directly invoked scripts exist and are executable")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
