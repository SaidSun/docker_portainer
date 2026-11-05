import importlib.util
import json
import pathlib
import unittest
from unittest.mock import patch

path = pathlib.Path(__file__).resolve().parents[1] / "linux" / "hdd_bridge.py"
spec = importlib.util.spec_from_file_location("hdd_bridge", path)
bridge = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bridge)


class Result:
    def __init__(self, temperature=42, returncode=0):
        self.returncode = returncode
        self.stdout = json.dumps({"temperature": {"current": temperature}})


class BridgeTests(unittest.TestCase):
    @patch.object(bridge.subprocess, "run")
    def test_interpreted_temperature_and_smart_warning(self, run):
        run.return_value = Result(42, 8)  # health warning, not a read failure
        self.assertEqual(bridge.read_temperature("/dev/disk/by-id/disk"), 42)
        self.assertEqual(run.call_args.args[0], ["/usr/sbin/smartctl", "-A", "-j", "/dev/disk/by-id/disk"])

    @patch.object(bridge.subprocess, "run")
    def test_rejects_failed_or_invalid_read(self, run):
        for result in (Result(42, 2), Result(42, 4), Result(999), Result(True)):
            run.return_value = result
            with self.assertRaises(ValueError):
                bridge.read_temperature("/dev/disk/by-id/disk")

    @patch.dict(bridge.os.environ, {"ESP8266_IP": "192.168.1.3", "HDD_CONTROL_TOKEN": "a-unique-token-123456", "HDD_DEVICES": "/dev/disk/by-id/a /dev/disk/by-id/b"}, clear=True)
    def test_selected_disks_and_unique_token(self):
        self.assertEqual(len(bridge.settings()[2]), 2)
        bridge.os.environ["HDD_DEVICES"] = "/dev/sda"
        with self.assertRaises(ValueError):
            bridge.settings()

    @patch.object(bridge, "read_temperature")
    def test_uses_hottest_and_rejects_an_incomplete_set(self, read):
        read.side_effect = [35.0, 44.0, 40.0]
        self.assertEqual(bridge.hottest_temperature(["a", "b", "c"]), 44.0)
        read.side_effect = [35.0, ValueError("disk missing")]
        with self.assertRaises(ValueError):
            bridge.hottest_temperature(["a", "b"])

    @patch.object(bridge.urllib.request, "build_opener")
    def test_control_payload_and_invalidation(self, build_opener):
        response = build_opener.return_value.open.return_value.__enter__.return_value
        response.status = 200
        bridge.send_update("192.168.1.3", "test-token-123456", 42.5)
        request = build_opener.return_value.open.call_args.args[0]
        self.assertEqual(request.get_header("X-control-token"), "test-token-123456")
        self.assertEqual(request.data, b"valid=1&temperature_celsius=42.50")
        bridge.send_update("192.168.1.3", "test-token-123456")
        request = build_opener.return_value.open.call_args.args[0]
        self.assertEqual(request.data, b"valid=0")


if __name__ == "__main__":
    unittest.main()
