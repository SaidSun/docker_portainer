#!/usr/bin/env python3
"""Send the hottest explicitly selected SMART temperature to an ESP8266."""

import ipaddress
import json
import math
import os
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

INTERVAL_SECONDS = 20
SMART_TIMEOUT_SECONDS = 6
MAX_DEVICES = 5


def read_temperature(device):
    """Use smartctl's interpreted temperature; never guess raw SMART attributes."""
    result = subprocess.run(
        ["/usr/sbin/smartctl", "-a", "-j", device],
        capture_output=True, text=True, timeout=SMART_TIMEOUT_SECONDS, check=False,
    )
    # Bits 0-2: command, open/identify, or SMART command failure. Higher bits
    # report disk health/log warnings and must not hide an otherwise valid read.
    if result.returncode < 0 or result.returncode & 0x07:
        raise ValueError(f"smartctl read failed for {device} (exit {result.returncode})")
    try:
        data = json.loads(result.stdout)
        value = data["temperature"]["current"]
    except (json.JSONDecodeError, KeyError, TypeError) as error:
        raise ValueError(f"no interpreted temperature for {device}") from error
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value) or not 0 <= value <= 85:
        raise ValueError(f"invalid temperature for {device}")
    return float(value)


def hottest_temperature(devices):
    # Complete the whole set before sending: one missing disk invalidates it.
    return max(read_temperature(device) for device in devices)


def send_update(ip, token, temperature=None):
    payload = {"valid": "0"} if temperature is None else {
        "valid": "1", "temperature_celsius": f"{temperature:.2f}"
    }
    request = urllib.request.Request(
        f"http://{ip}/control/hdd", data=urllib.parse.urlencode(payload).encode(),
        headers={"X-Control-Token": token, "Content-Type": "application/x-www-form-urlencoded"},
        method="POST",
    )
    # Do not send LAN control tokens through an environment-configured proxy.
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with opener.open(request, timeout=3) as response:
        if response.status != 200:
            raise ValueError(f"ESP returned HTTP {response.status}")


def settings():
    ip = str(ipaddress.IPv4Address(os.environ.get("ESP8266_IP", "")))
    token = os.environ.get("HDD_CONTROL_TOKEN", "")
    devices = os.environ.get("HDD_DEVICES", "").split()
    if len(token) < 16 or token.startswith("CHANGE_ME") or not token.isascii() or any(c.isspace() for c in token):
        raise ValueError("HDD_CONTROL_TOKEN must be a unique ASCII token of at least 16 characters")
    if not 1 <= len(devices) <= MAX_DEVICES or len(set(devices)) != len(devices):
        raise ValueError(f"HDD_DEVICES must contain 1-{MAX_DEVICES} unique paths")
    if any(not path.startswith("/dev/disk/by-id/") or "/../" in path or path.endswith("/") for path in devices):
        raise ValueError("HDD_DEVICES must contain stable /dev/disk/by-id/ paths")
    return ip, token, devices


def main():
    try:
        ip, token, devices = settings()
    except ValueError as error:
        print(f"Configuration error: {error}", file=sys.stderr, flush=True)
        return 2
    print(f"Monitoring {len(devices)} selected disks; ESP {ip}", flush=True)
    while True:
        started = time.monotonic()
        try:
            temperature = hottest_temperature(devices)
            send_update(ip, token, temperature)
            print(f"Hottest selected HDD: {temperature:.1f} C", flush=True)
        except (OSError, ValueError, subprocess.TimeoutExpired, urllib.error.URLError) as error:
            print(f"HDD/ESP update failed: {error}", file=sys.stderr, flush=True)
            try:
                send_update(ip, token)
            except (OSError, ValueError, urllib.error.URLError) as notify_error:
                print(f"Could not invalidate ESP data: {notify_error}", file=sys.stderr, flush=True)
        time.sleep(max(0, INTERVAL_SECONDS - (time.monotonic() - started)))


if __name__ == "__main__":
    raise SystemExit(main())
