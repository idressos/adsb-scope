#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0
"""Exercise the USB drive and console of a connected board. Linux with udisks only.

Ejects and edits the real drive, reboots the board, and puts its settings back at the end.
"""
import json
import re
import subprocess
import sys
import time
from pathlib import Path

TOOL = Path(__file__).resolve().parents[2] / "scripts" / "configure.py"
LABEL = Path("/dev/disk/by-label/ADSB-SCOPE")


def sh(*args, check=True):
    result = subprocess.run(args, capture_output=True, text=True)
    if check and result.returncode:
        raise SystemExit(f"FAIL {' '.join(map(str, args))}\n{result.stdout}{result.stderr}")
    return result


def tool(*args, check=True):
    return sh(sys.executable, TOOL, *args, check=check)


def status():
    return dict(line.split(": ", 1) if ": " in line else (line.rstrip(":"), "") for line in tool("status").stdout.splitlines())


def get(name):
    return tool("get", name).stdout.strip().split(" = ", 1)[1]


def wait(what, condition, seconds=20):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        try:
            if value := condition():
                return value
        except SystemExit:
            pass
        time.sleep(0.3)
    raise SystemExit(f"FAIL timed out waiting for {what}")


def mounted():
    def look():
        if not LABEL.exists():
            return None
        out = sh("findmnt", "-no", "TARGET", str(LABEL.resolve()), check=False).stdout.strip()
        if not out:
            sh("udisksctl", "mount", "-b", str(LABEL.resolve()), check=False)
        return Path(out) if out else None
    return wait("the drive to be mounted", look)


def eject():
    sh("gio", "mount", "--eject", str(mounted()))  # what the file manager's button does
    time.sleep(1.5)


def edit(old, new):
    path = mounted() / "config.json"
    text = path.read_text()
    changed = re.sub(old, new, text)
    assert changed != text, f"{old} not found"
    path.write_text(changed)
    eject()


def check(what, actual, expected):
    if actual != expected:
        raise SystemExit(f"FAIL {what}: {actual!r}, expected {expected!r}")
    print(f"ok   {what}")


original = (mounted() / "config.json").read_text()
json.loads(re.sub(r"(?m)^\s*//.*$", "", original))
print("ok   config.json on the drive is readable")
boots = int(status()["boots"])
try:
    edit(r'"ssid": "[^"]*"', '"ssid": "Test Net"')
    check("an edited file is applied on eject", (get("wifi.ssid"), status()["settings_from"]), ("Test Net", "config.json"))
    check("the ejected drive belongs to the board", status()["drive"], "board")
    tool("drive")

    edit(r'"port": \d+,', '"port": 8080')
    state = status()
    check("a broken file is refused", state["settings_from"], "previous settings")
    print(f"     reason shown: {state['settings_error']}")
    check("the settings in use are unchanged", get("wifi.ssid"), "Test Net")
    check("the drive comes back for fixing", (mounted() / "config.json").exists(), True)
    log = (mounted() / "logs" / "log.txt").read_text()
    check("the reason is in logs/log.txt", "refused: not valid JSON" in log, True)

    tool("reboot")
    wait("the board to restart", lambda: int(status()["boots"]) == boots + 1)
    state = status()
    check("a broken file does not stop it from starting", state["settings_from"], "previous settings")
    check("the last good settings survive the restart", get("wifi.ssid"), "Test Net")

    path = mounted() / "config.json"
    path.unlink()
    eject()
    check("a deleted file is replaced", status()["settings_from"], "config.json")
    tool("drive")
    check("the replacement holds the settings in use", '"ssid": "Test Net"' in (mounted() / "config.json").read_text(), True)

    tool("set", "wifi.ssid=From console", "wifi.password=correct horse", "display.brightness=90")
    check("configure.py sets values", (get("wifi.ssid"), get("display.brightness")), ("From console", "90"))
    check("the password is not shown", get("wifi.password"), "(set)")
    time.sleep(1)
    text = (mounted() / "config.json").read_text()
    check("and writes them to the file", '"ssid": "From console"' in text and '"password": "correct horse"' in text, True)
    result = tool("set", "wifi.ssid=Nope", "server.port=99999", check=False)
    check("a bad value is refused", (result.returncode, "must be 1 to 65535" in result.stderr), (1, True))
    check("and nothing of that change is kept", get("wifi.ssid"), "From console")
finally:
    if status()["drive"] == "board":
        tool("drive")
    (mounted() / "config.json").write_text(original)
    eject()
    print("restored:", status()["settings_from"])
    tool("drive", check=False)
heap = status()
print(f"heap now {heap['heap_internal']}, lowest {heap['heap_internal_min']}")
print("all passed")
