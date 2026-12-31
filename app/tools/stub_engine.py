#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 theghostonline
"""A stand-in for ps5stream-engine.elf on the Mac, for the PS5 React desktop preview.

Answers the app's control API on 127.0.0.1:9962 with the real engine's JSON shapes (payload/engine/
engine.c status_json and api_start), and simulates a stream: starting for 0.6 s, then live with
numbers that move like a real 4K60 HEVC stream to the Mac viewer.

  stub_engine.py [--viewer] [--obs] [--ip 192.168.1.20]

Test hooks (GET):
  /stub?viewer=1|0&obs=1|0     a viewer or OBS connects or leaves
  /stub?event=Some+text        raise an event (the app shows it as a toast)
  /stub?live=1                 start a stream with the last settings
"""
import argparse
import json
import math
import random
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

LOCK = threading.Lock()
STATE = {"viewer": None, "obs": False, "stream": None, "started": 0.0, "event": 0, "eventText": "",
         "frames": 0, "policy": "auto", "version": "1.0.2-HS1", "ip": "192.168.1.20"}
SIZES = {"2160p": (3840, 2160), "1440p": (2560, 1440), "1080p": (1920, 1080), "720p": (1280, 720)}


def event(text):
    STATE["event"] += 1
    STATE["eventText"] = text


def phase():
    s = STATE["stream"]
    if s:
        return "starting" if time.time() - STATE["started"] < 0.6 else "live"
    return "ready" if STATE["viewer"] or STATE["obs"] else "waiting"


def status():
    p = phase()
    out = {"version": STATE["version"], "pid": 4242, "phase": p, "policy": STATE["policy"],
           "viewer": {"ip": STATE["viewer"]} if STATE["viewer"] else None, "obs": STATE["obs"],
           "obsUrl": f"http://{STATE['ip']}:9963/stream.ts", "stream": None, "stats": None,
           "event": STATE["event"], "eventText": STATE["eventText"]}
    s = STATE["stream"]
    if s:
        live_sec = max(0, int(time.time() - STATE["started"] - 0.6))
        out["stream"] = dict(s, liveSec=live_sec)
    if p == "live":
        t = time.time()
        fps = s["fps"] * (0.995 + random.random() * 0.006)
        mbps = s["bitrate"] * (0.25 + 0.55 * (0.5 + 0.5 * math.sin(t / 3.1)) + random.random() * 0.15)
        encode = 18.0 + random.random() * 1.2
        rtt = 1.8 + random.random() * 0.8
        viewer = bool(STATE["viewer"])
        latency = encode + rtt / 2 + 6 + random.random() * 6 if viewer else None
        STATE["frames"] = int((t - STATE["started"]) * s["fps"])
        out["stats"] = {"fps": round(fps, 1), "sendFps": round(fps, 1),
                        "latencyMs": round(latency, 1) if latency else None, "mbps": round(mbps, 1),
                        "linkPct": round(mbps / 940 * 100, 1), "slicesLost": 0, "dropped": random.choice([0, 0, 0, 1]),
                        "frames": STATE["frames"], "encodeMs": round(encode, 1), "rttMs": round(rtt, 1) if viewer else 0.0}
    return out


def start(q):
    if not STATE["viewer"] and not STATE["obs"]:
        return 409, {"error": "Open ps5stream-view on your Mac or add the OBS source first"}
    w, h = SIZES.get(q.get("resolution", "2160p"), SIZES["2160p"])
    pattern = q.get("capture") == "pattern"
    STATE["stream"] = {"codec": "h264" if pattern or q.get("codec") == "h264" else "hevc",
                       "encoder": "x264" if pattern else "hardware", "capture": "pattern" if pattern else "any",
                       "width": w, "height": h, "fps": 30 if q.get("fps") == "30" else 60,
                       "bitrate": int(q.get("bitrate", 40)), "audio": not pattern}
    STATE["started"] = time.time()
    STATE["last"] = q
    return 200, {"ok": True, "notice": "The test pattern is H.264" if pattern and q.get("codec") == "hevc" else ""}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, code, body):
        data = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def route(self):
        url = urlparse(self.path)
        q = {k: v[-1] for k, v in parse_qs(url.query).items()}
        with LOCK:
            if url.path == "/api/status":
                return self.reply(200, status())
            if url.path == "/api/start":
                return self.reply(*start(q))
            if url.path == "/api/stop":
                STATE["stream"] = None
                return self.reply(200, {"ok": True})
            if url.path == "/api/config":
                if "viewer" in q:
                    STATE["policy"] = "last" if q["viewer"] == "last" else "auto"
                return self.reply(200, {"ok": True})
            if url.path == "/stub":
                if "viewer" in q:
                    STATE["viewer"] = "192.168.1.30" if q["viewer"] == "1" else None
                    if not STATE["viewer"] and not STATE["obs"] and STATE["stream"]:
                        STATE["stream"] = None
                        event("Viewer disconnected")
                if "obs" in q:
                    STATE["obs"] = q["obs"] == "1"
                    if STATE["obs"]:
                        event("OBS connected")
                if "event" in q:
                    event(q["event"])
                if q.get("live") == "1":
                    start(STATE.get("last") or {})
                return self.reply(200, status())
        return self.reply(404, {"error": "not found"})

    do_GET = route
    do_POST = route


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--viewer", action="store_true")
    ap.add_argument("--obs", action="store_true")
    ap.add_argument("--ip", default="192.168.1.20")
    ap.add_argument("--version", default=STATE["version"])
    ap.add_argument("--port", type=int, default=9962)
    a = ap.parse_args()
    STATE["viewer"] = "192.168.1.30" if a.viewer else None
    STATE["obs"] = a.obs
    STATE["ip"] = a.ip
    STATE["version"] = a.version
    ThreadingHTTPServer(("127.0.0.1", a.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
