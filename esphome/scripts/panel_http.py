"""Requests to a panel, signed in when PANEL_PASSWORD is set."""
import os
import urllib.request


def panel_open(host, path, timeout, post=False):
    """The open response; urllib.error.HTTPError on anything but a 2xx."""
    url = f"http://{host}{path}"
    handlers = [urllib.request.ProxyHandler({})]
    password = os.environ.get("PANEL_PASSWORD")
    if password:
        mgr = urllib.request.HTTPPasswordMgrWithDefaultRealm()
        mgr.add_password(None, url, "admin", password)
        handlers.append(urllib.request.HTTPDigestAuthHandler(mgr))
    req = urllib.request.Request(url, data=b"" if post else None, method="POST" if post else "GET")
    return urllib.request.build_opener(*handlers).open(req, timeout=timeout)
