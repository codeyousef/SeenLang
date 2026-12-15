#!/usr/bin/env python3
"""Hosted CI budget preflight of scripts/run_ci_required.sh."""

import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class HostedBudget(unittest.TestCase):
    """Exercise real runner preflight, without starting a build-capable scope."""

    def setUp(self):
        cache = ROOT / ".seen/workflow-policy-unit-tests"
        cache.mkdir(parents=True, exist_ok=True)
        self.directory = tempfile.TemporaryDirectory(dir=cache)
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        # Stop after budget selection and before artifact/scope initialization.
        uname = self.root / "uname"
        uname.write_text("#!/bin/sh\nprintf 'preflight-only\\n'\n")
        uname.chmod(0o700)

    @staticmethod
    def now():
        return int(Path("/proc/uptime").read_text().split(".")[0])

    def preflight(self, phase, start=None, hosted=True):
        environment = dict(os.environ, GITHUB_ACTIONS="true" if hosted else "false",
                           PATH=str(self.root) + os.pathsep + os.defpath)
        environment.pop("SEEN_CI_JOB_STARTED_UPTIME_SECS", None)
        if start is not None:
            environment["SEEN_CI_JOB_STARTED_UPTIME_SECS"] = str(start)
        command = ["bash", str(ROOT / "scripts/run_ci_required.sh"), "--phase", phase]
        if phase == "acceptance":
            command += ["--group", "gpu-runtime"]
        return subprocess.run(command, env=environment, capture_output=True, text=True, timeout=5)

    def test_all_hosted_phases_subtract_setup_reserve_and_rounding(self):
        if self.now() < 192:
            self.skipTest("requires at least 192s host uptime")
        for phase, limit in (("bootstrap", 10800), ("acceptance", 11700),
                             ("native-arm-inputs", 8700), ("native-arm", 3000),
                             ("native-windows-inputs", 3000), ("finalize", 1800)):
            result = self.preflight(phase, self.now() - 192)
            self.assertEqual(result.returncode, 126, result.stderr)
            budget = re.search(r"setup=(\d+)s workload=(\d+)s reserve=(\d+)s rounding=(\d+)s",
                               result.stderr)
            self.assertIsNotNone(budget, result.stderr)
            setup, workload, reserve, rounding = map(int, budget.groups())
            self.assertGreaterEqual(setup, 192)
            self.assertEqual((reserve, rounding), (600, 1))
            self.assertEqual(setup + workload + reserve + rounding, limit)
            self.assertIn("core.001b.invalid", result.stderr)

    def test_setup_exhaustion_is_timeout_before_owned_work_starts(self):
        if self.now() < 1200:
            self.skipTest("requires enough uptime to exhaust the finalize budget")
        result = self.preflight("finalize", max(0, self.now() - 1800))
        self.assertEqual(result.returncode, 124, result.stderr)
        self.assertIn("core.001b.timeout", result.stderr)

    def test_missing_malformed_future_clock_and_hosted_full_fail_closed(self):
        for start in (None, "", "-1", "not-a-clock", self.now() + 1000, "99999999999"):
            result = self.preflight("acceptance", start)
            with self.subTest(start=start):
                self.assertEqual(result.returncode, 126, result.stderr)
                self.assertNotIn("hosted phase=", result.stderr)
        result = self.preflight("all", self.now())
        self.assertEqual(result.returncode, 126, result.stderr)

    def test_local_full_and_named_phases_do_not_consume_hosted_reserve(self):
        for phase in ("all", "bootstrap", "acceptance", "native-arm-inputs", "native-arm",
                      "native-windows-inputs", "finalize"):
            result = self.preflight(phase, hosted=False)
            self.assertEqual(result.returncode, 126, result.stderr)
            self.assertNotIn("hosted phase=", result.stderr)
            self.assertIn("core.001b.invalid", result.stderr)



if __name__ == "__main__":
    unittest.main()
