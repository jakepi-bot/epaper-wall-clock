#!/usr/bin/env python3
"""clockfeed - the wall clock's data source.

Serves one small JSON document that the ESP32 clock pulls on each sync wake, so the
device holds no Home Assistant credentials and new fields can be added without a reflash.

    GET /clock      -> {"v":1,"ts":...,"dow":"Tuesday","date":"November 24",
                        "indoor":68,"outdoor":24,"line":"","sync_min":60,
                        "refresh_min":1,
                        "event_title":"...","event_date":"Thu Jan 14","event_time":"10:00 AM"}
    GET /firmware   -> {"version":0,"url":"","sha256":""}   (OTA hook, not built yet)
    GET /health     -> {"ok":true,"entities":[...]}

Configuration is from the environment, typically /etc/clockfeed.env:
    HA_URL       Home Assistant base URL (default http://homeassistant.local:8123)
    HA_TOKEN     long-lived access token
    HA_INDOOR    indoor temperature sensor entity id
    HA_OUTDOOR   outdoor temperature sensor entity id
    HA_CALENDAR  optional calendar entity id for the next-event block
    PORT         listen port (default 8099)
    SYNC_MIN     minutes between clock syncs (default 60)
"""
import json
import os
import time
import urllib.parse
import urllib.request
from datetime import datetime, timedelta
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HA_URL = os.environ.get("HA_URL", "http://homeassistant.local:8123").rstrip("/")
HA_TOKEN = os.environ.get("HA_TOKEN", "")
HA_INDOOR = os.environ.get("HA_INDOOR", "sensor.indoor_temperature")
HA_OUTDOOR = os.environ.get("HA_OUTDOOR", "sensor.outdoor_temperature")
HA_CALENDAR = os.environ.get("HA_CALENDAR", "").strip()
PORT = int(os.environ.get("PORT", "8099"))
SYNC_MIN = int(os.environ.get("SYNC_MIN", "60"))

_cache = {"at": 0.0, "payload": None}
CACHE_S = 30


def ha_get(path: str):
    req = urllib.request.Request(
        f"{HA_URL}{path}",
        headers={"Authorization": f"Bearer {HA_TOKEN}"},
    )
    with urllib.request.urlopen(req, timeout=6) as r:
        return json.load(r)


def ha_state(entity_id: str):
    return ha_get(f"/api/states/{entity_id}")


def as_number(state: str):
    try:
        return round(float(state))
    except (TypeError, ValueError):
        return None


def parse_event_start(value):
    """Return an aware local datetime for a calendar event start, or None."""
    if isinstance(value, dict):
        if value.get("dateTime"):
            try:
                return datetime.fromisoformat(value["dateTime"].replace("Z", "+00:00")).astimezone()
            except ValueError:
                return None
        if value.get("date"):
            try:
                return datetime.fromisoformat(value["date"]).astimezone()
            except ValueError:
                return None
    return None


def next_calendar_event():
    """Return (title, 'Thu Jan 14', '10:00 AM') for the next event, or None."""
    if not HA_CALENDAR:
        return None
    now = datetime.now().astimezone()
    end = now + timedelta(days=60)
    query = urllib.parse.urlencode(
        {"start": now.isoformat(timespec="seconds"), "end": end.isoformat(timespec="seconds")}
    )
    events = ha_get(f"/api/calendars/{HA_CALENDAR}?{query}")
    upcoming = []
    for ev in events if isinstance(events, list) else []:
        start = parse_event_start(ev.get("start"))
        if start is not None and start >= now:
            upcoming.append((start, ev))
    if not upcoming:
        return None
    start, ev = min(upcoming, key=lambda item: item[0])
    title = (ev.get("summary") or "Event").strip()
    date_str = f"{start.strftime('%a %b')} {start.day}"
    raw = ev.get("start") if isinstance(ev.get("start"), dict) else {}
    if raw.get("date") and not raw.get("dateTime"):
        time_str = ""           # all-day event
    else:
        time_str = start.strftime("%I:%M %p").lstrip("0")
    return title, date_str, time_str


def build_payload() -> dict:
    now = time.localtime()
    indoor = outdoor = None
    try:
        indoor = as_number(ha_state(HA_INDOOR).get("state"))
    except Exception:
        pass
    try:
        outdoor = as_number(ha_state(HA_OUTDOOR).get("state"))
    except Exception:
        pass

    payload = {
        "v": 1,
        "ts": int(time.time()),
        "dow": time.strftime("%A", now),
        "date": time.strftime("%B %-d", now),
        "indoor": indoor,
        "outdoor": outdoor,
        "line": "",
        "sync_min": SYNC_MIN,
        "refresh_min": 1,
    }
    try:
        event = next_calendar_event()
    except Exception:
        event = None
    if event:
        payload["event_title"], payload["event_date"], payload["event_time"] = event
    return payload


def payload() -> dict:
    if time.time() - _cache["at"] > CACHE_S or _cache["payload"] is None:
        _cache["payload"] = build_payload()
        _cache["at"] = time.time()
    return _cache["payload"]


class Handler(BaseHTTPRequestHandler):
    server_version = "clockfeed/1"

    def _send(self, code: int, body: dict):
        raw = json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(raw)

    def do_GET(self):
        path = self.path.split("?")[0]
        if path in ("/clock", "/clock/"):
            self._send(200, payload())
        elif path in ("/firmware", "/firmware/"):
            self._send(200, {"version": 0, "url": "", "sha256": ""})
        elif path in ("/health", "/"):
            entities = [HA_INDOOR, HA_OUTDOOR]
            if HA_CALENDAR:
                entities.append(HA_CALENDAR)
            self._send(200, {"ok": True, "entities": entities})
        else:
            self._send(404, {"error": "not found"})

    def log_message(self, fmt, *a):
        print("%s %s" % (self.address_string(), fmt % a), flush=True)


if __name__ == "__main__":
    print(f"clockfeed on :{PORT}  HA={HA_URL}", flush=True)
    ThreadingHTTPServer(("0.0.0.0", PORT), Handler).serve_forever()
