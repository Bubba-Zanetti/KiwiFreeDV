"""Fetch and parse the public KiwiSDR list.

Uses the list mirror at rx.linkfanel.net (kiwisdr_com.js), which republishes
the kiwisdr.com public receiver list. The format isn't formally documented,
so the parser is tolerant and this feature is best-effort: typing an address
by hand always works.

Part of Kiwi FreeDV Feeder. GPL-2.0-or-later.
"""

import json
import math
import re
import urllib.request

LIST_URLS = [
    "http://rx.linkfanel.net/kiwisdr_com.js",
    "https://rx.linkfanel.net/kiwisdr_com.js",
]


def _to_int(v, default=0):
    try:
        return int(str(v).strip().split()[0])
    except (ValueError, IndexError):
        return default


def _latlon(gps):
    m = re.search(r"(-?\d+(?:\.\d+)?)\s*,\s*(-?\d+(?:\.\d+)?)", str(gps or ""))
    if not m:
        return None
    return float(m.group(1)), float(m.group(2))


def distance_km(a, b):
    if not a or not b:
        return None
    lat1, lon1 = map(math.radians, a)
    lat2, lon2 = map(math.radians, b)
    h = (math.sin((lat2 - lat1) / 2) ** 2
         + math.cos(lat1) * math.cos(lat2) * math.sin((lon2 - lon1) / 2) ** 2)
    return 6371.0 * 2 * math.asin(min(1.0, math.sqrt(h)))


def parse_list(text):
    """Return a list of receiver dicts from the kiwisdr_com.js text."""
    start, end = text.find("["), text.rfind("]")
    if start < 0 or end < start:
        raise ValueError("The receiver list wasn't in the expected format.")
    body = text[start:end + 1]
    body = re.sub(r",\s*([\]}])", r"\1", body)  # trailing commas
    try:
        raw = json.loads(body)
    except json.JSONDecodeError:
        raw = []
        for block in re.findall(r"\{[^{}]*\}", body, flags=re.S):
            try:
                raw.append(json.loads(re.sub(r",\s*}", "}", block)))
            except json.JSONDecodeError:
                continue
    out = []
    for r in raw:
        if not isinstance(r, dict):
            continue
        url = str(r.get("url", "")).strip()
        if not url:
            continue
        if str(r.get("offline", "no")).lower() == "yes":
            continue
        bands = str(r.get("bands", "0-30000000"))
        m = re.match(r"\s*(\d+)\s*-\s*(\d+)", bands)
        lo, hi = (int(m.group(1)), int(m.group(2))) if m else (0, 30000000)
        snr = str(r.get("snr", ""))
        out.append(dict(
            name=re.sub(r"\s+", " ", str(r.get("name", url)))[:120],
            loc=str(r.get("loc", "")),
            url=url,
            users=_to_int(r.get("users")),
            users_max=_to_int(r.get("users_max")),
            snr=snr.split(",")[0] if snr else "",
            antenna=str(r.get("antenna", "")),
            latlon=_latlon(r.get("gps")),
            band_lo_hz=lo, band_hi_hz=hi,
        ))
    return out


def fetch_list(timeout=15):
    last = None
    for url in LIST_URLS:
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "KiwiFreeDVFeeder/1.0"})
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                text = resp.read().decode("utf-8", "replace")
            return parse_list(text)
        except Exception as e:  # try the next source
            last = e
    raise RuntimeError("Couldn't download the public Kiwi list (%s). "
                       "You can still type a Kiwi's address." % last)
