import importlib.util
import json
import pathlib
import subprocess
import unittest
from unittest.mock import patch

path = pathlib.Path(__file__).resolve().parents[1] / "linux" / "disk_control_exporter.py"
spec = importlib.util.spec_from_file_location("disk_control_exporter", path)
exporter = importlib.util.module_from_spec(spec)
spec.loader.exec_module(exporter)


class Result:
    def __init__(self, value=42, code=0):
        self.returncode = code
        self.stdout = json.dumps({"temperature": {"current": value}})


class ExporterTests(unittest.TestCase):
    def test_device_selection_rejects_empty_duplicates_and_unstable_paths(self):
        self.assertEqual(exporter.configured_devices("/dev/disk/by-id/a /dev/disk/by-id/b"),
                         ["/dev/disk/by-id/a", "/dev/disk/by-id/b"])
        for value in ("", "/dev/sda", "/dev/disk/by-id/a /dev/disk/by-id/a", "/dev/disk/by-id/../a"):
            with self.assertRaises(ValueError):
                exporter.configured_devices(value)

    @patch.object(exporter.subprocess, "run")
    def test_reads_smart_temperature_and_rejects_errors(self, run):
        run.return_value = Result(31, 8)
        self.assertEqual(exporter.read_temperature("/dev/disk/by-id/a"), 31)
        self.assertEqual(run.call_args[0][0], ["/usr/sbin/smartctl", "-A", "-j", "/dev/disk/by-id/a"])
        for result in (Result(31, 2), Result(31, 4), Result(True), Result(99)):
            run.return_value = result
            with self.assertRaises(ValueError):
                exporter.read_temperature("/dev/disk/by-id/a")

    @patch.object(exporter, "read_temperature")
    def test_fresh_max_and_failure_never_exports_previous_value(self, read):
        read.side_effect = lambda device: {"a": 32, "b": 41}[device]
        body = exporter.collect_metrics(["a", "b"])
        self.assertIn("disk_control_read_success 1\n", body)
        self.assertIn("disk_control_max_temperature_celsius 41.000\n", body)
        read.side_effect = lambda device: 32 if device == "a" else (_ for _ in ()).throw(ValueError("gone"))
        body = exporter.collect_metrics(["a", "b"])
        self.assertIn("disk_control_read_success 0\n", body)
        self.assertNotIn("disk_control_max_temperature_celsius", body)
        read.side_effect = subprocess.TimeoutExpired("smartctl", 6)
        self.assertIn("disk_control_read_success 0\n", exporter.collect_metrics(["a"]))


if __name__ == "__main__":
    unittest.main()
