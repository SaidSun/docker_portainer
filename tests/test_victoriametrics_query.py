"""Integration test: set VM_TEST_URL only to an empty, disposable VictoriaMetrics."""

import ast
import json
import os
import pathlib
import re
import time
import unittest
import urllib.parse
import urllib.request

BASE = os.environ.get("VM_TEST_URL", "").rstrip("/")


@unittest.skipUnless(BASE, "VM_TEST_URL must point to a disposable VictoriaMetrics instance")
class VictoriaQueryTest(unittest.TestCase):
    def test_selected_disk_value_and_stale_or_failed_scrapes(self):
        source = (pathlib.Path(__file__).resolve().parents[1] / "esp8266_exporter" / "esp8266_exporter.ino").read_text(encoding="utf-8")
        declaration = re.search(r'constexpr char DISK_QUERY\[\] =\s*(.*?);', source, re.S)
        self.assertIsNotNone(declaration)
        query = "".join(ast.literal_eval(s) for s in re.findall(r'"(?:\\.|[^"\\])*"', declaration.group(1)))
        epoch = int(time.time())
        labels = '{job="disk-control",instance="disk-control-exporter:9634"}'

        def ingest(values, timestamp):
            data = "".join(f"{name}{labels} {value} {timestamp * 1000}\n" for name, value in values.items()).encode()
            request = urllib.request.Request(BASE + "/api/v1/import/prometheus", data=data, method="POST")
            with urllib.request.urlopen(request, timeout=5) as response:
                self.assertEqual(response.status, 204)
            with urllib.request.urlopen(BASE + "/internal/force_flush", timeout=5):
                pass

        def evaluate(at):
            params = urllib.parse.urlencode({"query": query, "time": str(at)})
            with urllib.request.urlopen(BASE + "/api/v1/query?" + params, timeout=5) as response:
                result = json.load(response)
            self.assertEqual(result["status"], "success")
            return result["data"]["result"]

        ingest({"disk_control_max_temperature_celsius": 32,
                "disk_control_read_success": 1, "up": 1}, epoch - 10)
        self.assertEqual(float(evaluate(epoch)[0]["value"][1]), 32)
        self.assertEqual(evaluate(epoch + 100), [])  # Old samples are not accepted as fresh.
        ingest({"disk_control_read_success": 0, "up": 1}, epoch + 1)
        self.assertEqual(evaluate(epoch + 2), [])  # One failed disk invalidates the old max.
        ingest({"disk_control_read_success": 1, "up": 0}, epoch + 3)
        self.assertEqual(evaluate(epoch + 4), [])  # Exporter scrape is down.


if __name__ == "__main__":
    unittest.main()
