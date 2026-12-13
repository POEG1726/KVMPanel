#!/usr/bin/env python3
"""Panel-socket fixture for taking headless Dashboard screenshots.

It stands in for kvmd on a Unix socket so the Dashboard can be run under
KVMPANEL_HEADLESS=1 without a real board. On connect it sends one ``config``
and one ``board`` in panel-socket framing (NDJSON, one object per line), then a
``telemetry`` every 200 ms for 70 iterations with sinusoidal values so the Home
trend charts have shape. A ``board`` is refreshed on every telemetry tick so the
online/offline and power-visibility logic sees current state. With ``--offline``
it sends only ``config`` and a ``board`` whose ``pc_power`` is ``off`` and no
telemetry, which is the PC-offline Home page.

``--cover=<file>`` also sends a ``companion`` message every second with a
playing track whose cover is that JPEG or PNG (sent as is, base64) and 24
application rows. ``--page=<name>`` opens home, ai, apps or media first.

Usage:
    panel_fixture.py <socket-path> [orientation] [--offline] [--cover=<file>] [--page=<name>]

orientation is normal | right | inverted | left and defaults to right.
"""

import base64
import json
import math
import os
import select
import socket
import sys
import time

tick = 0


def wave(period, phase=0.0):
    """A 0..1 raised sine, like the mock's per-tick generator."""
    return (math.sin(2 * math.pi * tick / period + phase) + 1) / 2


def metric(id_, label, unit, group, value, lo, hi, warn=None):
    item = {"id": id_, "label": label, "unit": unit, "group": group,
            "value": round(value, 3), "min": lo, "max": hi}
    if warn is not None:
        item["warn"] = warn
    return item


def config_message(orientation, page="home"):
    return {"t": "config", "config": {
        "kvm": {"enabled": True},
        "usb": {"companion": True},
        "panel": {"start_page": page, "pages": ["home", "ai", "apps", "media"],
                  "hidden_metrics": [], "orientation": orientation, "thresholds": {}},
    }}


def board_message(pc_on):
    return {"t": "board", "pc_power": "on" if pc_on else "off", "display_asleep": False,
            "hostname": "kvmpanel", "version": "0.1.1", "uptime_s": 3600 + tick,
            "cpu_pct": round(12 + 8 * wave(7), 1), "soc_temp_c": round(52 + 3 * wave(41), 1),
            "mem": {"used": int(1.4e9 + 3e7 * wave(23)), "total": 4 * 1024 ** 3},
            "sd": {"used": int(6.4e9), "total": int(3.1e10)},
            "eth": {"iface": "eth0", "link_mbps": 1000, "duplex": "full", "mac": "02:00:00:00:00:01",
                    "rx_bps": int(2.0e6 + 1.5e6 * wave(9)), "tx_bps": int(1.2e6 + 1.0e6 * wave(6))},
            "access": {"url": "https://kvmpanel.local", "tailscale_ip": "100.127.4.19"},
            "kvm": {"sessions": [], "hdmi": {"signal": True, "width": 1920, "height": 1080, "fps": 60},
                    "stream": {"state": "idle", "fps": None}, "media": {"mounted": None, "mode": None},
                    "usb_functions": ["keyboard", "mouse_abs", "net"], "microphone_status": "off"}}


def telemetry_metrics():
    """Realistic per-tick metrics; CPU rides a 9 s sine, GPU a 13 s sine."""
    a, b = wave(9), wave(13, 1.0)
    cpu_ppt, gpu_power = 40 + 170 * a, 40 + 520 * b
    return [
        metric("cpu.load", "Load", "%", "cpu", 10 + 80 * a, 0, 100),
        metric("cpu.tctl", "Tctl", "\u00b0C", "cpu", 42 + 48 * a, 30, 95, 85),
        metric("cpu.clock_eff", "Effective clock", "GHz", "cpu", 4.3 + 1.3 * a, 3, 5.8),
        metric("cpu.ppt", "PPT", "W", "cpu", cpu_ppt, 0, 230),
        metric("cpu.vcore", "Vcore", "V", "cpu", 1.0 + 0.3 * a, 0.9, 1.4),
        metric("gpu.load", "Load", "%", "gpu", 15 + 83 * b, 0, 100),
        metric("gpu.temp", "Temp", "\u00b0C", "gpu", 38 + 34 * b, 30, 90),
        metric("gpu.clock", "Core", "MHz", "gpu", 900 + 2000 * b, 0, 3000),
        metric("gpu.power", "Power", "W", "gpu", gpu_power, 0, 600),
        metric("gpu.vram_used", "VRAM", "GB", "gpu", 4 + 20 * b, 0, 32),
        metric("gpu.mem_junction", "Mem junction", "\u00b0C", "gpu", 44 + 42 * b, 30, 100, 95),
        metric("mem.used", "Used", "GB", "mem", 24 + 5 * a, 0, 64),
        metric("mem.dimm.a2", "DIMM A2", "\u00b0C", "mem", 38 + 10 * a, 30, 60, 60),
        metric("mem.dimm.b2", "DIMM B2", "\u00b0C", "mem", 40 + 10 * a, 30, 60, 60),
        metric("mem.mclk", "MCLK", "MHz", "mem", 3000, 2900, 3100),
        metric("sys.power", "System power", "W", "sys", cpu_ppt + gpu_power + 70, 0, 900),
        metric("ssd.0.temp", "SSD 2T", "\u00b0C", "sys", 38 + 8 * a, 25, 80),
        metric("ssd.1.temp", "990 EVO 4T", "\u00b0C", "sys", 36 + 6 * b, 25, 80),
        metric("net.rx", "Net \u2193", "MB/s", "sys", max(0, 40 + 30 * b), 0, 120),
        metric("net.tx", "Net \u2191", "MB/s", "sys", max(0, 5 + 4 * a), 0, 40),
    ]


def companion_message(cover):
    """A playing track with the given cover bytes and the 24 application rows the contract allows."""
    apps = [{"name": "Application %02d" % i, "cpu_pct": round(40 * wave(9, i), 1),
             "memory_bytes": int(2e8 + 5e7 * i), "disk_bps": 1024 * i, "gpu_pct": None if i % 3 else 12.5}
            for i in range(24)]
    return {"t": "companion", "quotas": None, "applications": apps, "llm": None,
            "media": {"id": "fixture-track", "title": "Fixture track", "artist": "Fixture artist",
                      "source": "Fixture player", "playing": True, "position_s": 30 + tick // 5,
                      "duration_s": 240, "cover": base64.b64encode(cover).decode("ascii")}}


def main(argv):
    global tick
    offline = "--offline" in argv
    options = dict(a[2:].split("=", 1) for a in argv if a.startswith("--") and "=" in a)
    positional = [a for a in argv if not a.startswith("--")]
    if not positional:
        sys.stderr.write("usage: panel_fixture.py <socket-path> [orientation] [--offline]"
                         " [--cover=<file>] [--page=<name>]\n")
        return 2
    path, orientation = positional[0], (positional[1] if len(positional) > 1 else "right")
    cover = None
    if "cover" in options:
        with open(options["cover"], "rb") as f:
            cover = f.read()

    if os.path.exists(path):
        os.unlink(path)
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    server.bind(path)
    server.listen(1)
    sys.stderr.write("panel_fixture: listening on %s (orientation=%s, offline=%s)\n"
                     % (path, orientation, offline))

    def send(conn, message):
        conn.sendall((json.dumps(message) + "\n").encode("utf-8"))

    def alive(conn):
        readable, _, _ = select.select([conn], [], [], 0)
        if not readable:
            return True
        try:
            return len(conn.recv(4096)) > 0
        except OSError:
            return False

    try:
        conn, _ = server.accept()
        sys.stderr.write("panel_fixture: dashboard connected\n")
        send(conn, {"t": "hello", "version": "0.1.1"})
        send(conn, config_message(orientation, options.get("page", "home")))
        send(conn, board_message(not offline))
        if offline:
            deadline = time.time() + 16
            while time.time() < deadline and alive(conn):
                time.sleep(0.5)
        else:
            for tick in range(70):
                time.sleep(0.2)
                send(conn, {"t": "telemetry", "ts": int(time.time()), "metrics": telemetry_metrics()})
                send(conn, board_message(True))
                if cover is not None and tick % 5 == 0:
                    send(conn, companion_message(cover))
                if not alive(conn):
                    break
        conn.close()
    finally:
        server.close()
        if os.path.exists(path):
            os.unlink(path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
