#!/usr/bin/env python3
"""Bundle the device web page: time zone list (timezones.h) + app.js -> bundle.js.

ESPHome embeds a single js_include file, so the list and the app are
concatenated here. Run after editing firmware/web/app.js or regenerating
components/gameday/timezones.h, and commit the bundle.

The bundle carries app.js stripped (strip_js).
"""

import json
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP_JS = ROOT / "firmware" / "web" / "app.js"
BUNDLE = ROOT / "firmware" / "web" / "bundle.js"
TZ_H = ROOT / "components" / "gameday" / "timezones.h"
TZ_RE = re.compile(r'\{"([^"]+)",\s*"([^"]+)",\s*"([^"]+)"\}')

# A slash after these words starts a regex
JS_WORD = re.compile(r"[\w$]+")
REGEX_AFTER = {"return", "typeof", "case", "do", "else", "in", "of", "new", "delete", "void", "throw",
               "instanceof", "yield", "await"}


def strip_js(src):
    """src without comments, indentation, trailing spaces or blank lines."""
    lines, cur = [], []
    subs = []       # brace depth inside each open template ${...}
    tmpl = False    # inside a template literal's text
    last = ""       # last token: "v" a value, else its text
    i, n = 0, len(src)

    def end_line():
        text = "".join(cur).rstrip(" \t")
        if text:
            lines.append(text)
        cur.clear()

    def take(j):
        # src[i:j] as it is
        cur.append(src[i:j])
        return j

    while i < n:
        c = src[i]
        if tmpl:
            j = i
            while j < n and src[j] not in "`\\$":
                j += 1
            if j >= n:
                raise SystemExit("strip_js: a template literal never ends")
            if src[j] == "\\":
                i = take(j + 2)
            elif src[j] == "`":
                i = take(j + 1)
                tmpl, last = False, "v"
            elif src.startswith("${", j):
                i = take(j + 2)
                subs.append(0)
                tmpl, last = False, "{"
            else:
                i = take(j + 1)
            continue
        if c == "\n":
            end_line()
            i += 1
        elif c in " \t\r":
            if cur:
                cur.append(c)
            i += 1
        elif src.startswith("//", i):
            while i < n and src[i] != "\n":
                i += 1
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            if j < 0:
                raise SystemExit("strip_js: a block comment never ends")
            if "\n" in src[i:j]:
                end_line()
            elif cur:
                cur.append(" ")
            i = j + 2
        elif c in "'\"":
            j = i + 1
            while j < n and src[j] != c:
                if src[j] == "\n":
                    raise SystemExit("strip_js: a string runs past its line")
                j += 2 if src[j] == "\\" else 1
            i = take(j + 1)
            last = "v"
        elif c == "`":
            i = take(i + 1)
            tmpl = True
        elif c == "/" and (last not in ("v", ")", "]") and not JS_WORD.fullmatch(last) or last in REGEX_AFTER):
            j, cls = i + 1, False
            while j < n and (cls or src[j] != "/"):
                if src[j] == "\n":
                    raise SystemExit("strip_js: a regex runs past its line")
                cls = (cls or src[j] == "[") and src[j] != "]"
                j += 2 if src[j] == "\\" else 1
            j += 1
            while j < n and src[j].isalpha():
                j += 1
            i = take(j)
            last = "v"
        elif JS_WORD.match(c):
            j = JS_WORD.match(src, i).end()
            last = src[i:j]
            i = take(j)
        else:
            if c == "{" and subs:
                subs[-1] += 1
            elif c == "}" and subs:
                if subs[-1] == 0:
                    subs.pop()
                    i = take(i + 1)
                    tmpl = True
                    continue
                subs[-1] -= 1
            last = c
            i = take(i + 1)
    end_line()
    if tmpl or subs:
        raise SystemExit("strip_js: a template literal never ends")
    return "\n".join(lines) + "\n"


def check_parses(name, text):
    """Stops the build when Node can't parse text."""
    node = shutil.which("node")
    if not node:
        return
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / (name + ".js")
        path.write_text(text, encoding="utf-8")
        r = subprocess.run([node, "--check", str(path)], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(f"stripped {name} doesn't parse:\n{r.stderr}")


def main():
    tz_text = "\n".join(ln for ln in TZ_H.read_text(encoding="utf-8").splitlines() if not ln.lstrip().startswith("//"))
    tzs = [[name, iana] for name, _posix, iana in TZ_RE.findall(tz_text)]
    if not tzs:
        raise SystemExit("timezones.h has no entries")
    app = strip_js(APP_JS.read_text(encoding="utf-8"))
    if strip_js(app) != app:
        raise SystemExit("strip_js isn't stable on app.js")
    check_parses("app", app)
    page = ("// Generated by scripts/build_web.py from timezones.h and app.js. Do not edit.\n"
            "const TZS=" + json.dumps(tzs, separators=(",", ":")) + ";\n" + app)
    BUNDLE.write_text(page, encoding="utf-8", newline="\n")
    print(f"wrote {BUNDLE} ({BUNDLE.stat().st_size} bytes, {len(tzs)} time zones)")


if __name__ == "__main__":
    main()
