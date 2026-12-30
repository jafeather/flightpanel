"""Mock of the panel's web server for the device page tests.

Serves firmware/web/bundle.js and app.css at /0.js and /0.css (where ESPHome's
web_server puts js_include and css_include) under the page shell ESPHome
builds for firmware/gameday-common.yaml's web_server options, the ESPHome
/events stream for the entities the page builds controls from, and the
gameday component's routes with the response shapes from
components/gameday/gameday.cpp:

  GET  /gameday/state    the document rebuild_state_() writes
  POST /gameday/set      only the keys in SET_KEYS and FLIGHT_SET_KEYS; 400 when none match
  POST /gameday/action   400 without do=, 404 for a name the firmware does not know;
                         power_ok sets health.power back to "ok"; arcade, only while the
                         state has "arcade", sets it to 1, or answers 409 busy while it is 1
                         and with the error /_reset's "arcade_refuse" names
  GET  /gameday/wifi     the saved networks (components/saved_networks), names only
  POST /gameday/wifi     forget=<ssid> or up=<ssid>; 404 when it is not saved. Or
                         add=<ssid>&password= as a form body, checked as
                         network_list.h's add() does; the log keeps the URL's
                         values and the form's apart
  POST /gameday/landmarks the map landmarks as landmarks.h checks them: 400 with the
                         error word, 409 for another home, 413 too big; "landmarks",
                         "landmarks_n" and "landmarks_saved" in the state follow it
  GET  /land/1/<file>    docs/site/land/1, the site's map landmark files, for a
                         page run by hand with localStorage "gd.landBase" set to
                         http://127.0.0.1:<port>/land/1 (the tests route them)

Test hooks: POST /_reset with an optional JSON body
{"state": {...overrides...}, "fail": ["state", "set"], "wifi": [...]} puts the
state back, merges the overrides and makes the named routes answer 500. Two
more fail names drop the connection with no answer, the way a panel that has
gone does: "events" for the event stream (an open one ends within half a
second), "down" for every route but the test hooks. "events_end" ends each
stream after its first events. "wifi" replaces the saved network list; null
stands for firmware without the list, whose /gameday/wifi answers 404. GET
/_log lists the /gameday/set, /gameday/action and /gameday/wifi requests seen
since the last reset. "arcade_refuse" ("updating" or "unconfirmed") makes do=arcade
answer 409 with it, as a panel installing or just after an update does.

Started by playwright.config.js. Run by hand with `python mock_device.py 8765`
and open http://127.0.0.1:8765/.

The set keys and their limits come from components/gameday/set_request.h.
`python mock_device.py --selftest` runs
tests/fixtures/set_cases.json, the table the firmware's host tests also
check, through apply_set, so the mock can't drift from the panel. It also
checks that the events the page reads fit the panel's stream (events_ok) and
that the shell loads no script but the bundle (shell_ok).
"""
import copy
import itertools
import json
import math
import os
import re
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

REPO = Path(__file__).resolve().parents[2]
WEB = Path(os.environ.get("GAMEDAY_WEB", REPO / "firmware" / "web"))

TZ_RE = re.compile(r'\{"([^"]+)",\s*"([^"]+)",\s*"([^"]+)"\}')
TZ_TEXT = "\n".join(ln for ln in (REPO / "components/gameday/timezones.h").read_text(encoding="utf-8").splitlines()
                    if not ln.lstrip().startswith("//"))
TZ_ROWS = TZ_RE.findall(TZ_TEXT)
TZS = [name for name, _posix, _iana in TZ_ROWS]

SET_H = (REPO / "components/gameday/set_request.h").read_text(encoding="utf-8")
SET_KEYS = tuple(re.findall(r'"(\w+)"', re.search(r"kSetKeys\[\] = \{(.*?)\};", SET_H, re.S).group(1)))
LIMITS = {k: int(v) for k, v in re.findall(
    r"(?:constexpr|static const) int (k\w+) = (\d+);",
    SET_H + (REPO / "components/gameday/idle.h").read_text(encoding="utf-8"))}

COMMON = (REPO / "firmware/gameday-common.yaml").read_text(encoding="utf-8")
MAX_COLS = int(re.search(r"^\s*max_cols: (\d+)", COMMON, re.M)[1])
MAX_ROWS = int(re.search(r"^\s*max_rows: (\d+)", COMMON, re.M)[1])
LAYOUTS_H = (REPO / "components/panel_layout/layouts.h").read_text(encoding="utf-8")
WIRING_COUNT = int(re.search(r"kWiringCount = (\d+);", LAYOUTS_H)[1])



def layout_ok(cols, rows):
    """panel_layouts::layout_ok() with the build's limits."""
    if rows == 1:
        return 1 <= cols <= MAX_COLS
    return rows == 2 and rows <= MAX_ROWS and cols == 2 and cols * rows <= MAX_COLS

FIXTURE = REPO / "tests/fixtures/set_cases.json"

FLIGHTS_H = (REPO / "components/gameday/app_flights.h").read_text(encoding="utf-8")
FLIGHTS_CPP = (REPO / "components/gameday/app_flights.cpp").read_text(encoding="utf-8")
FLIGHT_SET_KEYS = tuple(re.findall(r'"(\w+)"', re.search(r"kFlightSetKeys\[\] = \{(.*?)\};", FLIGHTS_H, re.S).group(1)))
FLIGHT_MAX = {k: int(v) for k, v in zip(("km", "nm", "mi"), re.search(
    r"radius_max\(DistUnit u\) \{ return u == DistUnit::KM \? (\d+) : u == DistUnit::NM \? (\d+) : (\d+);",
    FLIGHTS_CPP).groups())}
FLIGHT_LIMITS = {k: int(v) for k, v in re.findall(r"static const \w+ (k\w+) = (\d+);", FLIGHTS_H)}
FLIGHT_LIMITS_TAILS = 8  # kTails (flights.h)
# Weather's own keys (app_weather.h); its home is the Flight Tracker's
COORDS_RE = re.compile(r"[ \t]*([+-]?)([0-9]{1,3})(?:\.([0-9]*))?(?:[ \t]*,[ \t]*|[ \t]+)"
                       r"([+-]?)([0-9]{1,3})(?:\.([0-9]*))?[ \t]*\Z")


def flights_doc():
    """prefs_state(): the Flight Tracker's settings, as a fresh panel has them."""
    return {"home": "", "place": "", "radius": FLIGHT_LIMITS["kRadiusDefault"], "radius_unit": "mi",
            "receiver": "", "units": "imperial"}


def parse_coords(v):
    """parse_coords(): two decimals, digit by digit, to four places; None when refused."""
    m = COORDS_RE.match(v)
    if not m:
        return None
    out = []
    for sign, whole, frac, top in ((m[1], m[2], m[3], 900000), (m[4], m[5], m[6], 1800000)):
        e4 = (int(whole) * 100000 + int(((frac or "") + "00000")[:5]) + 5) // 10
        if e4 > top:
            return None
        out.append(-e4 if sign == "-" else e4)
    return None if out == [0, 0] else out


def coord_text(e4):
    return "-" * (e4 < 0) + "%d.%04d" % divmod(abs(e4), 10000)


def flights_set(k, v):
    """prefs_set() for one of the Flight Tracker's keys."""
    f = STATE.setdefault("flights", flights_doc())
    spot = ("home", "radius", "radius_unit", "receiver")
    was = [f.get(x) for x in spot]
    flights_set_one(f, k, v)
    # set(): a new spot reads afresh, no longer widened
    if [f.get(x) for x in spot] != was and "wide" in f:
        f.pop("wide")
        if f.get("status") == "wide":
            f["status"] = "waiting"


def flights_set_one(f, k, v):
    if k == "flyhome":
        if v in ("", "none"):
            f["home"], f["place"] = "", ""
        elif parse_coords(v):
            f["home"] = ",".join(coord_text(x) for x in parse_coords(v))
    elif k == "flyplace":
        b = bytes(c for c in v.encode() if c >= 0x20 and c != 0x7F)
        n = min(len(b), FLIGHT_LIMITS["kPlaceMax"])
        while 0 < n < len(b) and b[n] & 0xC0 == 0x80:
            n -= 1
        f["place"] = b[:n].decode()
    elif k == "flyradius":
        m = re.fullmatch(r"([0-9]{1,3})(mi|km|nm)?", v, re.ASCII)
        if m and int(m[1]) >= 1:
            unit = m[2] or "mi"
            f["radius"], f["radius_unit"] = min(int(m[1]), FLIGHT_MAX[unit]), unit
    elif k == "flyreceiver":
        v = "" if v == "none" else v
        if len(v) <= FLIGHT_LIMITS["kReceiverMax"] and all(0x20 < ord(c) < 0x7F for c in v):
            f["receiver"] = v
    elif k == "flytails":
        regs = [] if v == "none" else [x for x in v.upper().replace(" ", "").split(",") if x]
        if len(regs) <= FLIGHT_LIMITS_TAILS and all(re.fullmatch(r"[A-Z0-9][A-Z0-9-]{0,6}[A-Z0-9]", x) for x in regs):
            f["tails"] = [{"reg": x, "live": False} for x in dict.fromkeys(regs)]
    elif k in ("flycardsec", "flylistsec", "flytracksec", "flyqrsec", "flywxsec"):
        if re.fullmatch(r"[0-9]{1,3}", v) and (3 <= int(v) <= 120 or (k in ("flylistsec", "flyqrsec", "flywxsec") and int(v) == 0)):
            f[k[3:]] = int(v)
    elif k == "flylink":
        link = f.setdefault("follow", follow_doc()).setdefault("link", {"on": False, "name": "Pilot"})
        if v in ("", "none"):
            f["follow"]["link"] = {"on": False, "name": link["name"]}
        elif re.fullmatch(r"https://script\.google\.com/.*/s/[\w-]{20,127}/exec|[\w-]{20,127}", v, re.ASCII):
            link.update(on=True, status="waiting", unread=0, flights=[])
    elif k == "flylinkname":
        if 1 <= len(v) <= 11:
            f.setdefault("follow", follow_doc()).setdefault("link", {"on": False})["name"] = v
    elif k.startswith("flyfol"):
        follow_set(f.setdefault("follow", follow_doc()), k, v)


def follow_doc():
    return {"start": 2, "keep": 30, "stay": True, "sec": 8, "speed": "auto", "sample": False, "people": [],
            "link": {"on": False, "name": "Pilot"}}


def follow_set(w, k, v):
    """follow_set(): the followed people's keys; the mock knows three airlines."""
    num = int(v) if re.fullmatch(r"[0-9]{1,3}", v) else -1
    if k == "flyfollow":
        out = []
        for row in [] if v == "none" else v.split(";"):
            p = row.split(",")
            if len(p) != 4 or not 1 <= len(p[0]) <= 11 or not re.fullmatch(r"(DL|UA|AA)[0-9]{1,5}", p[1]):
                return
            out.append({"name": p[0], "flight": p[1], "dep": int(p[2]), "arr": int(p[3]), "state": "waiting"})
        if len(out) <= 4:
            w["people"] = out
    elif k == "flyfolspeed":
        w["speed"] = v if v in ("auto", "mph", "kt", "kmh") else w["speed"]
    elif k == "flyfolsample":
        w["sample"] = v == "1"
    elif k == "flyfolstay" and num in (0, 1):
        w["stay"] = num == 1
    elif k == "flyfolstart" and 0 <= num <= 24:
        w["start"] = num
    elif k == "flyfolkeep" and 0 <= num <= 240:
        w["keep"] = num
    elif k == "flyfolsec" and 3 <= num <= 120:
        w["sec"] = num


INITIAL = {
    "name": "flightpanel-2f6a70", "version": "v1.5.4", "setup": True, "panels": 2, "rows": 1, "wiring": 0,
    "tz": 1, "tz_name": "US Central", "tz_auto": True, "bootaddr": True, "autoupd": False, "beta": False,
    # Clock size and Text size: 0 Normal, 1 Large.
    "clocksize": 0, "textsize": 0, "captive": False,
    "idle": 0, "idledim": 0, "night": False, "nightstart": "22:00", "nightend": "07:00", "nightbri": 20,
    "night_now": False, "dark": False, "display_now": "flights",
    "read_kb": 412, "reads": 23,
    # Flight Tracker settings; resets may add status and planes
    "flights": flights_doc(),
    # GamedayComponent::health_json_(), added at the end of each read.
    "health": {"up": 7260, "start": "restart", "boots": 2, "fault": "crash", "fault_ago": 90000,
               "heap_kb": 143.2, "block_kb": 40.0, "psram_kb": 4100.5, "rssi": -58, "flights": 200,
               "flights_ago": 9, "version": "1.5.4", "built": 1792285260, "channel": "stable",
               # guard_json_keys() (components/gameday/guard.h)
               "temp": 46.5, "heat": 0, "brownouts": 0, "power": "ok"},
    # Spliced in live by the firmware (wifi_history.h): an hour up, one drop.
    "wifi": {"rssi": -61, "step": 300, "hist": [-58, -59, -60, None, -64, -62, -61, -61, -60, -62, -61, -61],
             "weak": False, "drops": 1, "day": 1, "causes": {"signal": 1}, "last": "signal", "last_ago": 2400,
             "last_down": 42},
    # Arcade builds only: 1 while starting
    "arcade": 0,
}

# ESPHome 2026.x state events (detail=all shape) for the entities app.js uses.
ENTITIES = [
    {"id": "switch/Power", "domain": "switch", "name": "Power", "state": "ON", "value": True},
    {"id": "number/Brightness", "domain": "number", "name": "Brightness", "state": "128", "value": "128",
     "min_value": "1", "max_value": "255", "step": "1"},
    {"id": "number/Scroll Speed", "domain": "number", "name": "Scroll Speed", "state": "5", "value": "5",
     "min_value": "1", "max_value": "10", "step": "1"},
    {"id": "select/Select Page", "domain": "select", "name": "Select Page", "state": "Flights",
     "value": "Flights", "option": ["Flights", "Clock"]},
    {"id": "update/Firmware", "domain": "update", "name": "Firmware", "state": "NO UPDATE", "value": "1.5.4",
     "current_version": "1.5.4", "summary": "", "release_url": ""},
    {"id": "text_sensor/IP", "domain": "text_sensor", "name": "IP", "state": "10.10.10.97", "value": "10.10.10.97"},
    {"id": "button/Refresh Now", "domain": "button", "name": "Refresh Now", "state": ""},
    {"id": "button/Check for Updates", "domain": "button", "name": "Check for Updates", "state": ""},
    {"id": "button/Reboot", "domain": "button", "name": "Reboot", "state": ""},
    {"id": "button/Reset Wi-Fi", "domain": "button", "name": "Reset Wi-Fi", "state": ""},
    {"id": "button/Factory Reset", "domain": "button", "name": "Factory Reset", "state": ""},
]
FIRMWARE = next(e for e in ENTITIES if e["name"] == "Firmware")


def web_server_option(key):
    """A web_server option in gameday-common.yaml; None when unset."""
    block = re.search(r"^web_server:\n((?:[ \t]+.*\n)*)", COMMON, re.M)[1]
    found = re.search(rf'^  {key}:[ \t]*"?([^"\n#]*)', block, re.M)
    return found[1].strip() if found else None


def index_html(js="/0.js"):
    """The page shell, as ESPHome's web_server builds it (build_index_html)."""
    js_url = web_server_option("js_url")
    if js_url is None:
        # ESPHome's own page app, which opens its own /events stream
        js_url = f"https://oi.esphome.io/v{web_server_option('version') or 2}/www.js"
    return ("<!DOCTYPE html><html><head><meta charset=UTF-8><link rel=icon href=data:>"
            "<link rel=stylesheet href=/0.css></head><body>"
            f"<script type=module src={js}></script><esp-app></esp-app>"
            + (f'<script src="{js_url}"></script>' if js_url else "") + "</body></html>")


STATE = copy.deepcopy(INITIAL)
FAIL = set()
LOG = []
# The panel's map landmarks, or None
LAND = {"set": None}
# The saved Wi-Fi networks as GET /gameday/wifi lists them, the one tried first
# first. None: firmware without the list.
WIFI_INITIAL = [{"ssid": "Home", "connected": True}, {"ssid": "iPhone", "connected": False}]
WIFI = {"list": copy.deepcopy(WIFI_INITIAL)}
ARCADE = {"refuse": ""}

# The set's caps (landmarks.h) and font marks (px565.h)
LAND_H = (REPO / "components/gameday/landmarks.h").read_text(encoding="utf-8")
LAND_CAP = {k: int(v) for k, v in re.findall(r"(kLand\w+) = (\d+)", LAND_H)}
FONT_MARKS = re.search(r'for \(const char \*m = "(.*?)"; \*m', (REPO / "components/gameday/px565.h")
                       .read_text(encoding="utf-8"))[1].replace("\\'", "'")
LAND_CHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 " + FONT_MARKS)


def land_reach_box(lat_e2, reach):
    """land_reach_box(): the largest offsets, in 1/4000 degree."""
    la = (reach + 10) / 111.32 * 4000
    c = math.cos(lat_e2 / 100 * 0.017453293)
    cap = LAND_CAP["kLandMaxOff"]
    return (cap if la >= cap else math.ceil(la)), (cap if c * cap <= la else math.ceil(la / c))


def land_check(b):
    """land_check(): the error word, or None and the set's center and counts."""
    c = LAND_CAP
    if len(b) < c["kLandHead"] or len(b) > c["kLandMaxBytes"] or b[:4] != b"GL\x02\x00":
        return "format", None
    i16 = lambda at: int.from_bytes(b[at:at + 2], "little", signed=True)
    u16 = lambda at: int.from_bytes(b[at:at + 2], "little")
    lat, lon, np_, nl, npt, reach = i16(4), i16(6), u16(8), u16(10), u16(12), u16(14)
    if not (-9000 <= lat <= 9000 and -18000 <= lon <= 18000 and np_ <= c["kLandMaxPlaces"]
            and nl <= c["kLandMaxLines"] and npt <= c["kLandMaxPoints"] and 1 <= reach <= c["kLandMaxReach"]):
        return "counts", None
    if len(b) != c["kLandHead"] + np_ * c["kLandPlaceBytes"] + nl * 2 + npt * 4:
        return "length", None
    la, lo = land_reach_box(lat, reach)
    off = lambda at: abs(i16(at)) <= la and abs(i16(at + 2)) <= lo
    at = c["kLandHead"]
    for _ in range(np_):
        n, name = b[at + 5], b[at + 6:at + 6 + c["kLandName"]]
        if not off(at) or not 1 <= b[at + 4] <= 4:
            return "place", None
        if not 1 <= n <= c["kLandName"] or any(chr(x) not in LAND_CHARS for x in name[:n]) or any(name[n:]) \
                or name[0] == 32 or name[n - 1] == 32:
            return "name", None
        at += c["kLandPlaceBytes"]
    kinds = [b[at + 2 * k] for k in range(nl)]
    counts = [b[at + 2 * k + 1] for k in range(nl)]
    if any(k > 2 for k in kinds) or any(n < 2 for n in counts) or sum(counts) != npt:
        return "line", None
    at += 2 * nl
    if not all(off(at + 4 * k) for k in range(npt)):
        return "point", None
    return None, {"center": (lat, lon), "places": np_, "lines": nl}


def land_e2(e4):
    return (e4 + 50) // 100 if e4 >= 0 else -((-e4 + 50) // 100)


def land_home():
    """The rounded home the panel checks a set against; None without one."""
    home = (STATE.get("flights") or {}).get("home", "")
    c = parse_coords(home) if home else None
    return (land_e2(c[0]), land_e2(c[1])) if c else None


def reset_state(overrides):
    STATE.clear()
    STATE.update(copy.deepcopy(INITIAL))
    STATE.update(overrides)
    if isinstance(overrides.get("flights"), dict):
        STATE["flights"] = {**flights_doc(), **overrides["flights"]}
    # A null override drops the key, like firmware that doesn't send it.
    for k in [k for k, v in STATE.items() if v is None]:
        del STATE[k]
    # A starting set: lat, lon (e2) and n
    saved = STATE.pop("land_set", None)
    LAND["set"] = None if not saved else {"center": (saved["lat"], saved["lon"]), "places": saved.get("n", 0),
                                          "lines": 0}


# The firmware's C library reads ASCII digits and spaces only; Python's \d and
# \s and str.isdigit() also take other scripts' digits, like "\u0663".
def atoi(v):
    m = re.match(r"\s*[+-]?\d+", v, re.ASCII)
    return int(m.group()) if m else 0


def clamp(v, lo, hi):
    return min(LIMITS[hi], max(LIMITS[lo], v))


def parse_hhmm(v):
    """idle.h's parse_hhmm(): "22:00" or "7:05" to minutes after midnight, -1 for anything else."""
    m = re.fullmatch(r"([0-9]{1,2}):([0-9]{2})", v)
    if not m or int(m[1]) > 23 or int(m[2]) > 59:
        return -1
    return int(m[1]) * 60 + int(m[2])


def timezone_index(v):
    if v.isascii() and v.isdigit():
        return int(v) if int(v) < len(TZ_ROWS) else -1
    return next((i for i, (name, _posix, iana) in enumerate(TZ_ROWS) if v in (name, iana)), -1) if v else -1


def state_doc():
    """rebuild_state_(): what follows from the settings."""
    STATE["display_now"] = "clock" if STATE.get("night_now") else "flights"
    if isinstance(STATE.get("flights"), dict):
        # tz_miles(): the US and UK zones are imperial
        tz = TZS[STATE.get("tz", 1)] if 0 <= STATE.get("tz", 1) < len(TZS) else ""
        STATE["flights"]["units"] = "imperial" if tz.startswith(("US ", "UK ")) else "metric"
    # The landmarks against the saved home
    for k in ("landmarks", "landmarks_n", "landmarks_saved"):
        STATE.pop(k, None)
    st = LAND["set"]
    STATE["landmarks"] = "none" if not st else "ok" if st["center"] == land_home() else "other"
    if st:
        STATE["landmarks_n"], STATE["landmarks_saved"] = st["places"], True
    return STATE


def set_pairs(q):
    """handle_set_(): kSetKeys, then the Flight Tracker's own keys, in order."""
    return [(k, q[k]) for k in SET_KEYS + FLIGHT_SET_KEYS if k in q]


def apply_set(kv):
    """GamedayComponent::apply_set_ through set_request.h's parse_set."""
    for k, v in kv:
        if k == "tz":
            i = timezone_index(v)
            if i >= 0:
                STATE["tz"], STATE["tz_name"] = i, TZS[i]
        elif k == "tzauto":
            STATE["tz_auto"] = v == "1"
        elif k in ("bootaddr", "autoupd", "beta", "night"):
            STATE[k] = v == "1"
        elif k == "panels":
            # "3" or "2x2"; each number a byte
            cols, x, high = v.partition("x")
            cols, rows = atoi(cols), atoi(high) if x else 1
            if 1 <= cols <= 255 and 1 <= rows <= 255 and layout_ok(cols, rows):
                STATE["panels"], STATE["rows"] = cols, rows
        elif k == "wiring":
            if 0 <= atoi(v) < WIRING_COUNT:
                STATE["wiring"] = atoi(v)
        elif k in ("clocksize", "textsize"):
            # One ASCII digit
            if re.fullmatch(r"[0-9]", v, re.ASCII) and int(v) < LIMITS["kSizeCount"]:
                STATE[k] = int(v)
        elif k == "idle":
            if 0 <= atoi(v) < LIMITS["kIdleCount"]:
                STATE["idle"] = atoi(v)
        elif k == "idledim":
            STATE["idledim"] = clamp(atoi(v), "kIdleDimMin", "kIdleDimMax")
        elif k in ("nightstart", "nightend"):
            minute = parse_hhmm(v)
            if minute >= 0:
                STATE[k] = "%02d:%02d" % divmod(minute, 60)
        elif k == "nightbri":
            STATE["nightbri"] = clamp(atoi(v), "kNightBriMin", "kNightBriMax")
        elif k in FLIGHT_SET_KEYS:
            flights_set(k, v)


def selftest():
    """Runs tests/fixtures/set_cases.json through apply_set and state_doc."""
    fx = json.loads(FIXTURE.read_text(encoding="utf-8"))
    bad = 0
    for case in fx["cases"]:
        reset_state({**fx["base"], **case.get("start", {})})
        kv = [(k, v) for key in SET_KEYS + FLIGHT_SET_KEYS for k, v in case["set"] if k == key]
        status = 200 if kv else 400
        if kv:
            apply_set(kv)
        got = state_doc()
        if status != case.get("status", 200):
            bad += 1
            print(f"FAIL {case['name']}: status {status}")
        for key, want in case["expect"].items():
            if got.get(key) != want:
                bad += 1
                print(f"FAIL {case['name']}: {key} is {json.dumps(got.get(key))}, expected {json.dumps(want)}")
    reset_state({})
    print(f"{len(fx['cases'])} set cases, {bad} failures")
    return bad == 0


# Room for one state event (web_server_idf.h)
EVENT_ROOM = 5120 + 128 + 6 - 30 - 6


def landmarks_ok():
    """land_check() takes a good set and refuses each broken field, as the host tests do."""
    def enc(places, lines, lat=4000, lon=-9000, reach=250):
        b = bytearray(b"GL\x02\x00")
        npt = sum(len(p) for _, p in lines)
        for v in (lat, lon, len(places), len(lines), npt, reach):
            b += v.to_bytes(2, "little", signed=True)
        for dlat, dlon, cls, name in places:
            b += dlat.to_bytes(2, "little", signed=True) + dlon.to_bytes(2, "little", signed=True)
            b += bytes([cls, len(name)]) + name.encode().ljust(LAND_CAP["kLandName"], b"\0")
        for kind, pts in lines:
            b += bytes([kind, len(pts)])
        for _, pts in lines:
            for a, o in pts:
                b += a.to_bytes(2, "little", signed=True) + o.to_bytes(2, "little", signed=True)
        return bytes(b)
    good = enc([(600, 2800, 4, "BRIGHTON"), (120, 400, 1, "ST CLAIR")], [(0, [(0, 0), (20, 20)]), (2, [(9, 9), (12, 12)])])
    ok = land_check(good) == (None, {"center": (4000, -9000), "places": 2, "lines": 2})
    la, lo = land_reach_box(4000, 250)
    edge = enc([(la, lo, 2, "EDGE")], [(0, [(-la, -lo), (la, lo)])])
    ok = ok and land_check(edge)[0] is None and (la, lo) == (9343, 12196)
    bad = {"format": good[:2] + b"\x01" + good[3:], "length": good + b"\0", "counts": enc([], [], reach=0),
           "name": enc([(0, 0, 1, "Brighton")], []), "place": enc([(0, lo + 1, 1, "A")], []),
           "line": enc([], [(3, [(0, 0), (1, 1)])]), "point": enc([], [(0, [(0, 0), (la + 1, 1)])])}
    ok = ok and land_check(enc([(0, 0, 0, "A")], []))[0] == "place"
    for word, b in bad.items():
        if land_check(b)[0] != word:
            print(f"landmarks: {word} not refused: {land_check(b)}")
            ok = False
    if land_e2(380499) != 3805 or land_e2(-847349) != -8473 or land_e2(-50) != -1 or land_e2(-49) != 0:
        print("landmarks: rounding")
        ok = False
    return ok


def events_ok():
    """The events the page reads fit the panel's stream."""
    bad = [e["name"] for e in ENTITIES if len(json.dumps(e, separators=(",", ":")).encode()) >= EVENT_ROOM]
    for name in bad:
        print(f"FAIL the mock sends {name}, too long for the panel's stream")
    return not bad


def shell_ok():
    """The page shell loads the bundle and no other script."""
    scripts = re.findall(r'<script[^>]* src="?([^" >]+)', index_html())
    if scripts != ["/0.js"]:
        print(f"FAIL the page shell loads {scripts}: web_server in firmware/gameday-common.yaml needs"
              ' js_url: "", or ESPHome\'s own page app loads too and opens a second /events stream')
    return scripts == ["/0.js"]


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _send(self, code, ctype, body):
        b = body.encode() if isinstance(body, str) else body
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def _json(self, code, doc):
        self._send(code, "application/json", json.dumps(doc))

    def _gone(self, path):
        """True when the panel is set to not answer this path; the connection closes unanswered."""
        if path in ("/_reset", "/_log"):
            return False
        if "down" in FAIL or ("events" in FAIL and path == "/events"):
            self.close_connection = True
            return True
        return False

    def do_GET(self):
        u = urlparse(self.path)
        if self._gone(u.path):
            return
        if u.path == "/":
            return self._send(200, "text/html", index_html())
        if u.path == "/0.js":
            return self._send(200, "text/javascript", (WEB / "bundle.js").read_bytes())
        if u.path == "/0.css":
            return self._send(200, "text/css", (WEB / "app.css").read_bytes())
        if re.fullmatch(r"/land/1/[\w.-]+", u.path):
            f = REPO / "docs/site" / u.path[1:]
            if not f.is_file():
                return self._send(404, "text/plain", "")
            return self._send(200, "application/json" if f.suffix == ".json" else "application/octet-stream", f.read_bytes())
        if u.path == "/gameday/state":
            if "state" in FAIL:
                return self._send(500, "text/plain", "")
            return self._json(200, state_doc())
        if u.path == "/update/Firmware":
            return self._json(200, FIRMWARE)
        if u.path == "/gameday/wifi":
            if WIFI["list"] is None:
                return self._json(404, {"error": "unknown route"})
            return self._json(200, {"networks": WIFI["list"], "max": 5})
        if u.path == "/events":
            return self._events()
        if u.path == "/_log":
            return self._json(200, LOG)
        self._send(404, "text/plain", "Not Found")

    def _events(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.end_headers()
        try:
            ping = {"title": "Apollo Automation Pulse 2f6a70", "comment": STATE["version"]}
            self.wfile.write(("retry: 30000\nevent: ping\ndata: " + json.dumps(ping) + "\n\n").encode())
            for e in ENTITIES:
                self.wfile.write(("event: state\ndata: " + json.dumps(e) + "\n\n").encode())
            self.wfile.flush()
            if "events_end" in FAIL:
                return
            for tick in itertools.count():
                time.sleep(0.5)
                if "down" in FAIL or "events" in FAIL or "events_end" in FAIL:
                    return
                if tick % 10 == 9:
                    self.wfile.write(b'retry: 30000\nevent: ping\ndata: {"uptime":%d}\n\n' % (tick // 2))
                    self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            return

    def do_POST(self):
        u = urlparse(self.path)
        if self._gone(u.path):
            return
        pairs = parse_qs(u.query, keep_blank_values=True)
        if u.path == "/_reset":
            n = int(self.headers.get("Content-Length") or 0)
            body = json.loads(self.rfile.read(n) or b"{}")
            LOG.clear()
            reset_state(body.get("state") or {})
            FAIL.clear()
            FAIL.update(body.get("fail") or [])
            WIFI["list"] = body["wifi"] if "wifi" in body else copy.deepcopy(WIFI_INITIAL)
            ARCADE["refuse"] = body.get("arcade_refuse") or ""
            return self._json(200, {"ok": True})
        if u.path == "/gameday/wifi":
            q = {k: v[0] for k, v in pairs.items()}
            entry = {"path": u.path, "q": dict(q)}
            n = int(self.headers.get("Content-Length") or 0)
            form = {k: v[0] for k, v in parse_qs(self.rfile.read(n).decode(), keep_blank_values=True).items()}
            if form:
                entry["form"] = form
            LOG.append(entry)
            q.update(form)
            if WIFI["list"] is None:
                return self._json(404, {"error": "unknown route"})
            names = [n["ssid"] for n in WIFI["list"]]
            if "add" in q:
                name, password = q["add"], q.get("password", "")
                size = len(password.encode())
                if not 1 <= len(name.encode()) <= 32:
                    return self._json(400, {"error": "name"})
                if size and not 8 <= size <= 63 and not re.fullmatch(r"[0-9a-fA-F]{64}", password):
                    return self._json(400, {"error": "password"})
                if name in names and not password:
                    return self._json(409, {"error": "saved"})
                if name not in names and len(names) >= 5:
                    return self._json(409, {"error": "full"})
                if name not in names:
                    WIFI["list"].append({"ssid": name, "connected": False})
                return self._json(200, {"ok": True, "updated": name in names})
            if q.get("up"):
                if q["up"] not in names:
                    return self._json(404, {"error": "not a saved network"})
                at = names.index(q["up"])
                if at:
                    WIFI["list"].insert(at - 1, WIFI["list"].pop(at))
                return self._json(200, {"ok": True})
            if not q.get("forget"):
                return self._json(400, {"error": "add, up or forget is required"})
            keep = [n for n in WIFI["list"] if n["ssid"] != q["forget"]]
            if len(keep) == len(WIFI["list"]):
                return self._json(404, {"error": "not a saved network"})
            WIFI["list"] = keep
            return self._json(200, {"ok": True})
        if u.path == "/gameday/set":
            q = {k: v[0] for k, v in pairs.items()}
            LOG.append({"path": u.path, "q": q})
            if "set" in FAIL:
                return self._send(500, "text/plain", "")
            kv = set_pairs(q)
            if not kv:
                return self._json(400, {"error": "nothing to set"})
            apply_set(kv)
            return self._json(200, {"ok": True})
        if u.path == "/gameday/action":
            q = {k: v[0] for k, v in pairs.items()}
            LOG.append({"path": u.path, "q": q})
            if not q.get("do"):
                return self._json(400, {"error": "do is required"})
            if q["do"] == "arcade" and "arcade" in STATE:
                # arcade_refusal(): a start under way first
                why = "busy" if STATE["arcade"] == 1 else ARCADE["refuse"]
                if why:
                    return self._json(409, {"error": why})
                STATE["arcade"] = 1
                return self._json(200, {"ok": True})
            if q["do"] not in ("refresh", "qc", "colors", "power_ok"):
                return self._json(404, {"error": "unknown action"})
            if q["do"] == "power_ok" and STATE.get("health"):
                STATE["health"]["power"] = "ok"
            return self._json(200, {"ok": True})
        if u.path == "/gameday/landmarks":
            n = int(self.headers.get("Content-Length") or 0)
            body = self.rfile.read(n)
            LOG.append({"path": u.path, "type": self.headers.get("Content-Type", ""), "n": n})
            if n > LAND_CAP["kLandMaxBytes"]:
                return self._json(413, {"error": "too big"})
            err, info = land_check(body)
            if err:
                return self._json(400, {"error": err})
            if info["center"] != land_home():
                return self._json(409, {"error": "home changed"})
            LAND["set"] = info
            return self._json(200, {"ok": True, "places": info["places"], "lines": info["lines"]})
        if u.path.startswith("/gameday/"):
            return self._json(404, {"error": "unknown route"})
        if u.path.split("/")[1] in ("switch", "number", "select", "button", "update"):
            return self._send(200, "text/plain", "")
        self._send(404, "text/plain", "Not Found")


if __name__ == "__main__":
    if sys.argv[1:] == ["--selftest"]:
        sys.exit(0 if all([selftest(), events_ok(), shell_ok(), landmarks_ok()]) else 1)
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8765
    ThreadingHTTPServer(("127.0.0.1", port), Handler).serve_forever()
