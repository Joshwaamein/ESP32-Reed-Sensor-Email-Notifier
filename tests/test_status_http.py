"""Build the status-page helpers for the host and check the body is real JSON."""

import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent

EXPECTED_KEYS = [
    "firmware", "uptime_s", "utc", "reset_reason", "door", "door_changes",
    "last_change_uptime_ms", "last_change_utc", "wifi", "rssi_dbm", "queued",
    "dropped", "emails_accepted", "email_failed_attempts", "last_email_ok_utc",
    "last_email_fail_utc", "heap", "min_heap", "sensor_stack", "status_stack",
]
TEXT_KEYS = {"firmware", "door", "wifi"}


class StatusPage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which("g++")
        if not compiler:
            raise RuntimeError("g++ is required for the status page tests")
        cls.workspace = tempfile.TemporaryDirectory(prefix="status-http-")
        executable = Path(cls.workspace.name) / "status-http"
        built = subprocess.run(
            [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
             str(HERE / "test_status_http.cpp"), "-o", str(executable)],
            capture_output=True, text=True, timeout=60,
        )
        if built.returncode:
            cls.workspace.cleanup()
            raise RuntimeError(built.stderr)
        cls.result = subprocess.run(
            [str(executable)], capture_output=True, text=True, timeout=10,
        )

    @classmethod
    def tearDownClass(cls):
        cls.workspace.cleanup()

    def test_reader_and_formatter_assertions_pass(self):
        self.assertEqual(self.result.returncode, 0, self.result.stderr)
        self.assertIn("PASS request reader", self.result.stdout)

    def test_bodies_parse_as_json_with_the_documented_fields(self):
        bodies = [line[5:] for line in self.result.stdout.splitlines() if line.startswith("JSON ")]
        self.assertEqual(len(bodies), 3)
        for body in bodies:
            status = json.loads(body)
            self.assertEqual(list(status), EXPECTED_KEYS)
            for key, value in status.items():
                self.assertIsInstance(value, str if key in TEXT_KEYS else int, key)
            self.assertIn(status["door"], ("OPEN", "CLOSED"))
            self.assertIn(status["wifi"], ("primary", "fallback", "none"))
        largest = json.loads(bodies[1])
        self.assertEqual(largest["uptime_s"], 4294967295)
        self.assertEqual(largest["rssi_dbm"], -2147483648)

    def test_every_field_lands_under_its_own_key(self):
        bodies = [line[5:] for line in self.result.stdout.splitlines() if line.startswith("JSON ")]
        self.assertEqual(json.loads(bodies[2]), {
            "firmware": "distinct", "uptime_s": 101, "utc": 102, "reset_reason": 103,
            "door": "CLOSED", "door_changes": 104, "last_change_uptime_ms": 105,
            "last_change_utc": 106, "wifi": "none", "rssi_dbm": -107, "queued": 108,
            "dropped": 109, "emails_accepted": 110, "email_failed_attempts": 111,
            "last_email_ok_utc": 112, "last_email_fail_utc": 113, "heap": 114,
            "min_heap": 115, "sensor_stack": 116, "status_stack": 117,
        })


if __name__ == "__main__":
    unittest.main(verbosity=2)
