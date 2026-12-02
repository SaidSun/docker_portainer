#!/usr/bin/env python3
"""Expose freshly read temperatures for the disks used by the fan controller."""

import concurrent.futures
import json
import math
import os
import subprocess
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SMART_TIMEOUT_SECONDS = 6
MAX_DEVICES = 5


def configured_devices(value):
    devices = value.split()
    if not 1 <= len(devices) <= MAX_DEVICES or len(set(devices)) != len(devices):
        raise ValueError("HDD_DEVICES must contain 1-5 distinct paths")
    if any(not p.startswith("/dev/disk/by-id/") or "/../" in p or p.endswith("/") for p in devices):
        raise ValueError("HDD_DEVICES must use /dev/disk/by-id/ paths")
    return devices


def read_temperature(device):
    result = subprocess.run(["/usr/sbin/smartctl", "-A", "-j", device],
                            capture_output=True, text=True, timeout=SMART_TIMEOUT_SECONDS, check=False)
    if result.returncode < 0 or result.returncode & 0x07:
        raise ValueError(f"smartctl read failed for {device} (exit {result.returncode})")
    try:
        value = json.loads(result.stdout)["temperature"]["current"]
    except (json.JSONDecodeError, KeyError, TypeError) as error:
        raise ValueError(f"no interpreted temperature for {device}") from error
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) or not 0 <= value <= 85:
        raise ValueError(f"invalid temperature for {device}")
    return float(value)


def collect_metrics(devices):
    lines = ["# HELP disk_control_read_success All selected disks were successfully read.",
             "# TYPE disk_control_read_success gauge"]
    try:
        # A fresh smartctl read on each scrape: never re-expose a cached success.
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(devices)) as pool:
            temperatures = list(pool.map(read_temperature, devices))
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        print(f"SMART read failed: {error}", flush=True)
        lines.append("disk_control_read_success 0")
    else:
        lines.extend(["disk_control_read_success 1",
                      "# HELP disk_control_max_temperature_celsius Hottest selected disk in Celsius.",
                      "# TYPE disk_control_max_temperature_celsius gauge",
                      f"disk_control_max_temperature_celsius {max(temperatures):.3f}"])
    return "\n".join(lines) + "\n"


def serve(devices):
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path != "/metrics":
                self.send_error(404)
                return
            data = collect_metrics(devices).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/plain; version=0.0.4; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, format, *args):
            pass

    print(f"Monitoring {len(devices)} selected disk(s)", flush=True)
    ThreadingHTTPServer(("0.0.0.0", 9634), Handler).serve_forever()


if __name__ == "__main__":
    try:
        serve(configured_devices(os.environ.get("HDD_DEVICES", "")))
    except ValueError as error:
        raise SystemExit(f"Configuration error: {error}") from error
