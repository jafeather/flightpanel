#!/usr/bin/env python3
"""FlightWall for a WLED matrix: shows nearby flights on a 128x64 panel.

The flight card and the fetch/enrich/render flow follow TheFlightWall_OSS
(https://github.com/AxisNimble/TheFlightWall_OSS, Apache-2.0). The display
driver is replaced by WLED's network API, and the data comes from sources that
need no key. Standard library only, Python 3.9 or newer.

    python3 flightwall.py                 run
    python3 flightwall.py --demo          show sample flights, no internet needed
    python3 flightwall.py --once          print nearby flights and exit
    python3 flightwall.py --preview DIR   save the demo screens as images
"""
import argparse
import json
import math
import pathlib
import socket
import struct
import sys
import threading
import time
import unicodedata
import urllib.error
import urllib.parse
import urllib.request
import zlib

from fonts import FONT_3X5, FONT_5X7

HERE = pathlib.Path(__file__).resolve().parent
W, H = 128, 64
WHITE, GRAY, DIM = (255, 255, 255), (130, 130, 130), (60, 60, 60)
AMBER, GREEN, BLUE = (255, 150, 0), (0, 210, 0), (90, 170, 255)
DEFAULTS = {
    "wled_host": "192.168.1.50", "latitude": None, "longitude": None,
    "radius_miles": 10, "min_altitude_ft": 500, "max_flights": 5,
    "seconds_per_flight": 6, "adsb_url": None, "when_idle": "clock",
}


# ---------- drawing ----------
class Frame:
    def __init__(self):
        self.px = bytearray(W * H * 3)

    def dot(self, x, y, c):
        if 0 <= x < W and 0 <= y < H:
            i = (y * W + x) * 3
            self.px[i:i + 3] = bytes(c)

    def rect(self, x, y, w, h, c):
        for yy in range(y, y + h):
            for xx in range(x, x + w):
                self.dot(xx, yy, c)

    def polygon(self, pts, c):
        for y in range(math.floor(min(p[1] for p in pts)), math.ceil(max(p[1] for p in pts)) + 1):
            for x in range(math.floor(min(p[0] for p in pts)), math.ceil(max(p[0] for p in pts)) + 1):
                inside = False
                for (x1, y1), (x2, y2) in zip(pts, pts[1:] + pts[:1]):
                    if (y1 > y) != (y2 > y) and x < (x2 - x1) * (y - y1) / (y2 - y1) + x1:
                        inside = not inside
                if inside:
                    self.dot(x, y, c)

    def text(self, x, y, s, c, scale=1, tiny=False):
        """Draw text with its top left corner at x, y. Returns the x after it."""
        font, cols = (FONT_3X5, 3) if tiny else (FONT_5X7, 5)
        for ch in s:
            k = ord(ch) - 32 if 32 <= ord(ch) <= 126 else ord("?") - 32
            for i in range(cols):
                bits = font[k * cols + i]
                for row in range(8):
                    if bits >> row & 1:
                        self.rect(x + i * scale, y + row * scale, scale, scale, c)
            x += (cols + 1) * scale
        return x

    def center(self, cx, y, s, c, scale=1, tiny=False):
        w = width(s, scale, tiny)
        self.text(max(0, min(W - w, cx - w // 2)), y, s, c, scale, tiny)

    def right(self, y, s, c):
        self.text(W - width(s), y, s, c)

    def png(self, path, zoom=6):
        rows = b""
        for y in range(H):
            line = b"".join(bytes(self.px[i:i + 3]) * (zoom - 1) + b"\0\0\0"
                            for i in range(y * W * 3, (y + 1) * W * 3, 3))
            rows += (b"\0" + line) * (zoom - 1) + b"\0" + bytes(len(line))

        def chunk(kind, data):
            return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
        path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W * zoom, H * zoom, 8, 2, 0, 0, 0))
                         + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def width(s, scale=1, tiny=False):
    return len(s) * (4 if tiny else 6) * scale - scale


def ascii_text(s):
    return unicodedata.normalize("NFKD", s or "").encode("ascii", "ignore").decode().strip()


PLANE = [(0, -11), (1.6, -8), (1.6, -3), (11, 4), (11, 6), (1.6, 3), (1.3, 8), (4.5, 10.5), (4.5, 12),
         (0, 11), (-4.5, 12), (-4.5, 10.5), (-1.3, 8), (-1.6, 3), (-11, 6), (-11, 4), (-1.6, -3), (-1.6, -8)]


def draw_flight(f):
    fr = Frame()
    a = math.radians(f.get("track") or 0)
    fr.polygon([(12.5 + x * math.cos(a) - y * math.sin(a), 12.5 + x * math.sin(a) + y * math.cos(a))
                for x, y in PLANE], BLUE)

    route = f.get("route") or {}
    fr.text(29, 0, (route.get("flight") or f["callsign"])[:8], WHITE, 2)
    airline = ascii_text(route.get("airline")) or ("Private" if is_registration(f) else "")
    fr.text(29, 17, airline[:16], AMBER)
    kind = ascii_text(f.get("type_name")) or f.get("type") or f.get("registration") or ""
    fr.text(0, 27, kind[:21], GRAY)

    if route.get("from"):
        o, d = route["from"], route["to"]
        wo, wd = width(o, 2), width(d, 2)
        x = (W - wo - wd - 26) // 2
        fr.text(x, 36, o, WHITE, 2)
        ax = x + wo + 6
        fr.rect(ax, 42, 10, 2, GRAY)
        for i in range(4):
            fr.rect(ax + 10 + i, 39 + i, 1, 8 - 2 * i, GRAY)
        fr.text(ax + 20, 36, d, WHITE, 2)
        fr.center(x + wo // 2, 51, ascii_text(route.get("from_city")).upper()[:15], GRAY, tiny=True)
        fr.center(ax + 20 + wd // 2, 51, ascii_text(route.get("to_city")).upper()[:15], GRAY, tiny=True)
    else:
        fr.center(W // 2, 40, "No route info", DIM)

    x = fr.text(0, 57, f"{round(f['altitude'], -2):,}ft", WHITE)
    rate = f.get("climb") or 0
    if abs(rate) >= 300:
        for i in range(3):
            fr.rect(x + i, (61 - i) if rate > 0 else (59 + i), 5 - 2 * i, 1, GREEN if rate > 0 else AMBER)
    miles = f["miles"]
    fr.right(57, f"{miles:.1f}mi {compass(f['bearing'])}" if miles < 10 else f"{miles:.0f}mi {compass(f['bearing'])}", GRAY)
    return fr


def draw_idle(note=""):
    fr = Frame()
    now = time.localtime()
    fr.center(W // 2, 14, time.strftime("%I:%M", now).lstrip("0"), WHITE, 3)
    fr.center(W // 2, 42, time.strftime("%a %b ", now) + str(now.tm_mday), GRAY)
    fr.center(W // 2, 56, note or "NO FLIGHTS NEARBY", DIM, tiny=True)
    return fr


# ---------- geometry ----------
def distance_bearing(la1, lo1, la2, lo2):
    p1, p2, dl = math.radians(la1), math.radians(la2), math.radians(lo2 - lo1)
    h = math.sin((p2 - p1) / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    miles = 3958.8 * 2 * math.asin(min(1, math.sqrt(h)))
    b = math.atan2(math.sin(dl) * math.cos(p2), math.cos(p1) * math.sin(p2) - math.sin(p1) * math.cos(p2) * math.cos(dl))
    return miles, math.degrees(b) % 360


def compass(deg):
    return ("N", "NE", "E", "SE", "S", "SW", "W", "NW")[int((deg + 22.5) // 45) % 8]


# ---------- data ----------
def get_json(url, timeout=12):
    req = urllib.request.Request(url, headers={"User-Agent": "flightwall-wled/1.0", "Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.load(r)


def is_registration(f):
    cs = f["callsign"]
    return cs == (f.get("registration") or "").replace("-", "") or (cs[:1] == "N" and cs[1:2].isdigit())


def parse_aircraft(data, cfg):
    flights = []
    for a in data.get("ac") or data.get("aircraft") or []:
        callsign, alt = (a.get("flight") or "").strip(), a.get("alt_baro")
        if not callsign or "lat" not in a or "lon" not in a or not isinstance(alt, (int, float)):
            continue  # alt_baro is the string "ground" for aircraft on the ground
        miles, bearing = distance_bearing(cfg["latitude"], cfg["longitude"], a["lat"], a["lon"])
        if miles > cfg["radius_miles"] or alt < cfg["min_altitude_ft"]:
            continue
        flights.append({
            "callsign": callsign, "altitude": alt, "track": a.get("track"), "miles": miles, "bearing": bearing,
            "climb": a.get("baro_rate", a.get("geom_rate")), "lat": a["lat"], "lon": a["lon"],
            "type": a.get("t"), "type_name": a.get("desc"), "registration": a.get("r"),
        })
    return sorted(flights, key=lambda f: f["miles"])[:cfg["max_flights"]]


def fetch_flights(cfg):
    url = cfg["adsb_url"] or "https://api.adsb.lol/v2/point/{:.4f}/{:.4f}/{}".format(
        cfg["latitude"], cfg["longitude"], max(1, math.ceil(cfg["radius_miles"] / 1.15078)))
    return parse_aircraft(get_json(url), cfg)


def parse_route(data, f):
    r = (data.get("response") or {}).get("flightroute")
    if not isinstance(r, dict):
        return None
    o, d, airline = r["origin"], r["destination"], r.get("airline") or {}
    out = {"flight": r.get("callsign_iata"), "airline": airline.get("name")}
    # The route database can be out of date, so only show a route the aircraft is plausibly flying.
    direct = distance_bearing(o["latitude"], o["longitude"], d["latitude"], d["longitude"])[0]
    via = (distance_bearing(o["latitude"], o["longitude"], f["lat"], f["lon"])[0]
           + distance_bearing(f["lat"], f["lon"], d["latitude"], d["longitude"])[0])
    if direct > 1 and via <= direct * 1.25 + 100:
        out.update({"from": o.get("iata_code") or o["icao_code"], "to": d.get("iata_code") or d["icao_code"],
                    "from_city": o.get("municipality"), "to_city": d.get("municipality")})
    return out


class Routes:
    """Looks up airline and route by callsign, and remembers the answers."""

    def __init__(self):
        self.cache = {}

    def add_to(self, f):
        cs, now = f["callsign"], time.time()
        hit = self.cache.get(cs)
        if not hit or hit[0] < now:
            route, keep = None, 3600
            if not is_registration(f):
                try:
                    route = parse_route(get_json("https://api.adsbdb.com/v0/callsign/" + urllib.parse.quote(cs, safe="")), f)
                    keep = 3 * 3600
                except urllib.error.HTTPError as e:
                    keep = 3600 if e.code == 404 else 300
                except (OSError, ValueError, KeyError, TypeError):
                    keep = 300
            self.cache = {k: v for k, v in self.cache.items() if v[0] > now}
            self.cache[cs] = hit = (now + keep, route)
        f["route"] = hit[1]


# ---------- WLED ----------
class Wled:
    """Sends frames with DDP, WLED's realtime protocol (UDP port 4048).

    WLED goes back to its own effect a few seconds after frames stop."""

    def __init__(self, host):
        self.host, self.seq = host, 0
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def check(self):
        info = get_json(f"http://{self.host}/json/info", 6)
        m = info["leds"].get("matrix") or {}
        if (m.get("w"), m.get("h")) != (W, H):
            raise SystemExit(f"WLED at {self.host} reports a {m.get('w')}x{m.get('h')} matrix, expected {W}x{H}")
        print(f"WLED {info['ver']} at {self.host}, {W}x{H} matrix")

    def show(self, frame):
        self.seq = self.seq % 15 + 1
        data, size = bytes(frame.px), 1440
        for off in range(0, len(data), size):
            part = data[off:off + size]
            flags = 0x41 if off + size >= len(data) else 0x40  # last packet tells WLED to draw
            self.sock.sendto(struct.pack(">BBBBIH", flags, self.seq, 0x0B, 1, off, len(part)) + part, (self.host, 4048))
            time.sleep(0.002)  # spread packets so the ESP32 keeps up


# ---------- main ----------
DEMO = [
    {"callsign": "UAL1523", "altitude": 11240, "track": 65, "miles": 3.2, "bearing": 300, "climb": 1800,
     "type_name": "BOEING 737-900", "route": {"flight": "UA1523", "airline": "United Airlines", "from": "EWR",
                                              "to": "SFO", "from_city": "Newark", "to_city": "San Francisco"}},
    {"callsign": "BAW178", "altitude": 36000, "track": 50, "miles": 7.9, "bearing": 185, "climb": 0,
     "type_name": "BOEING 777-300ER", "route": {"flight": "BA178", "airline": "British Airways", "from": "JFK",
                                                "to": "LHR", "from_city": "New York", "to_city": "London"}},
    {"callsign": "N512SR", "altitude": 2500, "track": 200, "miles": 1.4, "bearing": 90, "climb": -500,
     "type_name": "CIRRUS SR-22", "route": None},
]


def load_config(path):
    cfg = dict(DEFAULTS)
    if path.exists():
        cfg.update(json.loads(path.read_text()))
    return cfg


class Feed(threading.Thread):
    """Fetches in the background, so a slow lookup never freezes the display."""

    def __init__(self, cfg):
        super().__init__(daemon=True)
        self.cfg, self.flights, self.note = cfg, [], "LOADING"

    def run(self):
        routes = Routes()
        while True:
            wait = 5 if self.cfg["adsb_url"] else 15
            try:
                flights = fetch_flights(self.cfg)
                for f in flights:
                    routes.add_to(f)
                self.flights, self.note = flights, ""
            except Exception as e:  # keep running whatever the service sends back
                self.flights, self.note, wait = [], "NO FLIGHT DATA", 60
                print(time.strftime("%H:%M:%S"), "flight data failed:", repr(e), file=sys.stderr, flush=True)
            time.sleep(wait)


def run(cfg, wled, demo):
    feed = Feed(cfg)
    if demo:
        feed.flights = DEMO
    else:
        feed.start()
    current, card_until = None, 0.0
    while True:
        now, flights = time.monotonic(), feed.flights
        names = [f["callsign"] for f in flights]
        try:
            if flights:
                if current not in names or now >= card_until:
                    current = names[(names.index(current) + 1) % len(names)] if current in names else names[0]
                    card_until = now + cfg["seconds_per_flight"]
                wled.show(draw_flight(flights[names.index(current)]))
            elif cfg["when_idle"] == "clock":
                wled.show(draw_idle(feed.note))
        except OSError as e:
            print(time.strftime("%H:%M:%S"), "display unreachable:", e, file=sys.stderr, flush=True)
            time.sleep(5)
        time.sleep(1)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--config", type=pathlib.Path, default=HERE / "config.json")
    p.add_argument("--demo", action="store_true")
    p.add_argument("--once", action="store_true")
    p.add_argument("--preview", type=pathlib.Path, metavar="DIR")
    args = p.parse_args()
    cfg = load_config(args.config)
    if args.preview:
        args.preview.mkdir(parents=True, exist_ok=True)
        for f in DEMO:
            draw_flight(f).png(args.preview / f"{f['callsign']}.png")
        draw_idle().png(args.preview / "idle.png")
        return
    if not args.demo and (cfg["latitude"] is None or cfg["longitude"] is None):
        raise SystemExit("Set latitude and longitude in config.json (copy config.example.json)")
    if args.once:
        routes = Routes()
        for f in fetch_flights(cfg):
            routes.add_to(f)
            print(json.dumps(f))
        return
    wled = Wled(cfg["wled_host"])
    wled.check()
    try:
        run(cfg, wled, args.demo)
    except KeyboardInterrupt:
        print("Stopped. WLED returns to its own effect.")


if __name__ == "__main__":
    main()
