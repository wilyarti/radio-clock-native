#!/usr/bin/env python3
"""Build a SIMD/search-friendly Radio Browser station database for the ESP32-P4 clock.

The firmware used to search by scanning a 64-byte-per-station index (stations.idx)
straight off the SD card and then seeking into a tab-separated text file for the
URL. That is I/O bound: ~3.4 MB of random-ish reads per keystroke.

This script turns a Radio Browser JSON dump (or an existing /radiodb directory)
into two little-endian binary files:

  search.bin  – everything needed to type and filter (names, metadata, indexes).
                The firmware loads this into PSRAM once at boot and never
                touches the card again until you pick a station.
  urls.bin    – dictionary-compressed stream URLs, *not* kept resident. The
                firmware seeks to a recorded offset only when a station is
                selected.

See docs/STATION_DB.md for the on-disk layout, how to copy the files onto the
SD card, and how the firmware searches them.

No third-party packages: Python 3.9+ stdlib only (json, struct, zlib, ...).
"""

from __future__ import annotations

import argparse
import gzip
import json
import os
import socket
import sys
import time
import unicodedata
import urllib.parse
import urllib.request
import zlib
from collections import Counter, defaultdict

# -------------------------------------------------------------------------------------------------
# On-disk constants (must match src/radiodb.h)
# -------------------------------------------------------------------------------------------------
SEARCH_MAGIC = b"RDSRCH1\0"
USER_AGENT = "esp32RadioAlarmClock-db-builder/1.0"
DUMP_URL = "https://backups.radio-browser.info/radiobrowser_stations_latest.json.gz"
DISCOVERY_HOST = "all.api.radio-browser.info"
FALLBACK_API_HOSTS = [
    "de1.api.radio-browser.info",
    "de2.api.radio-browser.info",
    "nl1.api.radio-browser.info",
    "at1.api.radio-browser.info",
    "fi1.api.radio-browser.info",
]
URL_MAGIC = b"RDURLS1\0"
VERSION = 1
HEADER_SIZE = 256
URL_HEADER_SIZE = 64
REC_SIZE = 40
TRI_ALPH = "abcdefghijklmnopqrstuvwxyz0123456789"
TRI_N = len(TRI_ALPH)  # 36
TRI_BUCKETS = TRI_N * TRI_N * TRI_N  # 46656
FLAG_HAS_TRIGRAM = 0x0001
FLAG_HLS = 0x01
TOKEN_BASE = 0x80
TOKEN_ESCAPE = 0xFF
MAX_DICT = 0xFF - TOKEN_BASE  # 127 tokens (0x80..0xFE)
MAX_URL = 255  # must fit RdbStation.url
MAX_NAME = 127  # stored in the name/label blobs (UI then truncates)
LANG_NONE = 0xFFFF
MAX_UINT16_STATIONS = 65535

# Seed phrases we always want in the URL dictionary even if a particular dump
# is short on them. These are the boring, highly repeated pieces of stream URLs.
SEED_DICT = [
    "https://",
    "http://",
    "https://www.",
    "http://www.",
    "https://stream.",
    "http://stream.",
    "stream.",
    "listen.",
    "radio.",
    "icecast",
    "shoutcast",
    ".mp3",
    ".aac",
    ".m3u8",
    ".pls",
    ".flac",
    ".ogg",
    ".com/",
    ".net/",
    ".org/",
    ".fm/",
    ".radio/",
    ":8000/",
    ":8000",
    ":8080/",
    ":443/",
    ":80/",
    "/live",
    "/stream",
    "/radio",
    "/listen",
    "/play",
    "/;",
    "/;",
    "proxy",
    "/icecast",
    "stream-uk1",
    "stream-us1",
]

# Same Latin-1 fold table as rdbToAscii() in src/radiodb.cpp (U+00C0 .. U+00FF).
LATIN1_FOLD = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty"


def to_ascii(s: str, lower: bool = False) -> str:
    """Fold a Unicode name the same way the firmware does.

    Latin-1 letters become their base letter, other non-ASCII becomes one '?',
    control characters become a space, whitespace is collapsed and trimmed.
    `lower=True` produces the search key (case-insensitive substring match).
    """
    if not s:
        return ""
    out = []
    last_space = True
    i = 0
    raw = s.encode("utf-8", errors="ignore")
    while i < len(raw):
        p = raw[i]
        c = ""
        if p < 0x20 or p == 0x7F:
            c = " "
        elif p < 0x7F:
            c = chr(p)
        elif p == 0xC3 and i + 1 < len(raw) and 0x80 <= raw[i + 1] <= 0xBF:
            c = LATIN1_FOLD[raw[i + 1] - 0x80]
            i += 1
        else:
            # Skip the rest of this UTF-8 code point, emit one '?'.
            c = "?"
            i += 1
            while i < len(raw) and (raw[i] & 0xC0) == 0x80:
                i += 1
            i -= 1
        if c == "?" and out and out[-1] == "?":
            i += 1
            continue
        if c == " ":
            if last_space:
                i += 1
                continue
            last_space = True
        else:
            last_space = False
        if lower and "A" <= c <= "Z":
            c = chr(ord(c) - ord("A") + ord("a"))
        out.append(c)
        i += 1
    while out and out[-1] == " ":
        out.pop()
    return "".join(out)


def clean_utf8(s: str, max_bytes: int = MAX_NAME) -> str:
    """Normalise whitespace/control chars while preserving full UTF-8 scripts, clamped to max_bytes."""
    if not s:
        return ""
    out = []
    last_space = True
    for ch in s:
        cp = ord(ch)
        if cp < 0x20 or cp == 0x7F or ch.isspace():
            if last_space:
                continue
            last_space = True
            out.append(" ")
        else:
            last_space = False
            out.append(ch)
    while out and out[-1] == " ":
        out.pop()
    raw = "".join(out).encode("utf-8", errors="ignore")
    if len(raw) <= max_bytes:
        return raw.decode("utf-8")
    cut = max_bytes
    while cut > 0 and (raw[cut] & 0xC0) == 0x80:
        cut -= 1
    return raw[:cut].decode("utf-8", errors="ignore").rstrip()


def align4(n: int) -> int:
    return (n + 3) & ~3


def pack_uuid(s: str) -> bytes:
    hexed = "".join(ch for ch in s if ch in "0123456789abcdefABCDEF")
    if len(hexed) != 32:
        return b"\0" * 16
    return bytes.fromhex(hexed)


def tri_code(a: str, b: str, c: str) -> int | None:
    try:
        return TRI_ALPH.index(a) * TRI_N * TRI_N + TRI_ALPH.index(b) * TRI_N + TRI_ALPH.index(c)
    except ValueError:
        return None


def trigrams_of(name: str) -> list[int]:
    """Alphanumeric trigrams of a lowercase search key, skipping other chars.

    'bbc radio 1' contributes bbc, rad, adi, dio — spaces break the window so
    we never index across a word boundary. A query uses the *rarest* of its
    trigrams as a candidate list, then verifies the full substring.
    """
    seen = []
    have = set()
    buf = []
    for ch in name:
        if ch in TRI_ALPH:
            buf.append(ch)
            if len(buf) >= 3:
                code = tri_code(buf[-3], buf[-2], buf[-1])
                if code is not None and code not in have:
                    have.add(code)
                    seen.append(code)
        else:
            buf = []
    return seen


# -------------------------------------------------------------------------------------------------
# URL dictionary: data-derived common substrings, plus the seed list.
# -------------------------------------------------------------------------------------------------
def build_url_dictionary(urls: list[str], n_tokens: int = MAX_DICT) -> list[bytes]:
    """Pick up to n_tokens substrings that shrink the URL blob the most.

    Score of a candidate is (len-1)*count: each use replaces len bytes with
    one token, but we still have to store the string once in the dictionary.
    We start with SEED_DICT so the obvious prefixes are always present, then
    add frequent 3..16-byte pieces that are not already covered.
    """
    # Count every 3..12-byte slice that starts on a "break" (punctuation or
    # start of string) plus a sample of mid-string slices, so this finishes
    # in a few seconds on 50k URLs without a huge counter.
    counts: Counter[bytes] = Counter()
    breaks = set(b":/?#&.=_-")
    for u in urls:
        b = u.encode("ascii", errors="ignore")
        L = len(b)
        i = 0
        while i < L:
            maxk = min(16, L - i)
            for k in range(3, maxk + 1):
                counts[b[i : i + k]] += 1
            # next break, or +1
            j = i + 1
            while j < L and b[j] not in breaks and not (48 <= b[j] <= 57):  # digits are busy
                j += 1
            i = j if j > i + 1 else i + 1

    seeds: list[bytes] = []
    have = set()
    for s in SEED_DICT:
        bb = s.encode("ascii")
        if 2 <= len(bb) <= 24 and bb not in have:
            have.add(bb)
            seeds.append(bb)

    scored = sorted(
        (( (len(k) - 1) * c - len(k), k) for k, c in counts.items() if 3 <= len(k) <= 16 and c >= 8),
        reverse=True,
    )
    chosen = list(seeds)
    for _sav, k in scored:
        if len(chosen) >= n_tokens:
            break
        if k in have:
            continue
        # Skip if a chosen token already is this string (exact).
        have.add(k)
        chosen.append(k)
    return chosen[:n_tokens]


def encode_url(url: str, tokens: list[bytes]) -> bytes:
    """Greedy longest-match substitution. 0x80+i is tokens[i]; 0xFF escapes a literal >= 0x80."""
    src = url.encode("ascii", errors="ignore")
    # longest first for greedy matching
    by_len = sorted(enumerate(tokens), key=lambda kv: -len(kv[1]))
    out = bytearray()
    i = 0
    n = len(src)
    while i < n:
        hit = None
        for idx, tok in by_len:
            if src.startswith(tok, i):
                hit = idx
                out.append(TOKEN_BASE + idx)
                i += len(tok)
                break
        if hit is None:
            b = src[i]
            if b >= TOKEN_BASE:
                out.append(TOKEN_ESCAPE)
            out.append(b)
            i += 1
    return bytes(out)


def decode_url(buf: bytes, tokens: list[bytes]) -> str:
    out = bytearray()
    i = 0
    while i < len(buf):
        b = buf[i]
        if b == TOKEN_ESCAPE:
            i += 1
            if i < len(buf):
                out.append(buf[i])
            i += 1
        elif b >= TOKEN_BASE:
            t = tokens[b - TOKEN_BASE]
            out.extend(t)
            i += 1
        else:
            out.append(b)
            i += 1
    return out.decode("ascii", errors="ignore")


# -------------------------------------------------------------------------------------------------
# Input loaders
# -------------------------------------------------------------------------------------------------
def load_json_file(path: str) -> list[dict]:
    opener = gzip.open if path.endswith(".gz") else open
    with opener(path, "rt", encoding="utf-8") as f:
        # Allow a full array, or NDJSON (one object per line).
        head = f.read(1)
        if not head:
            return []
        if head == "[":
            rest = head + f.read()
            data = json.loads(rest)
            if not isinstance(data, list):
                raise SystemExit("JSON root is not an array of stations")
            return data
        # NDJSON
        rows = []
        first = head + f.readline()
        for line in [first] + f.readlines():
            line = line.strip()
            if not line:
                continue
            rows.append(json.loads(line))
        return rows


def load_legacy_dat(dirpath: str) -> list[dict]:
    """Read an existing firmware radiodb (stations.dat + stations.idx clicks)."""
    dat = os.path.join(dirpath, "stations.dat")
    idx = os.path.join(dirpath, "stations.idx")
    if not os.path.isfile(dat):
        raise SystemExit(f"no stations.dat in {dirpath}")
    clicks = {}
    if os.path.isfile(idx):
        with open(idx, "rb") as f:
            rec = f.read()
        # 64-byte records: key[46], cc[2], lang[6], clicks u32, off u32, len u16
        import struct as st

        for i in range(0, len(rec) - 63, 64):
            off, length = st.unpack_from("<IH", rec, i + 58)
            clk = st.unpack_from("<I", rec, i + 54)[0]
            clicks[off] = clk
    rows = []
    with open(dat, "rt", encoding="utf-8", errors="replace") as f:
        pos = 0
        for line in f:
            start = pos
            pos += len(line.encode("utf-8"))
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 8:
                continue
            rows.append(
                {
                    "stationuuid": parts[0],
                    "name": parts[1],
                    "url_resolved": parts[2],
                    "url": parts[2],
                    "country": parts[3],
                    "countrycode": "",
                    "language": parts[4],
                    "codec": parts[5],
                    "bitrate": parts[6],
                    "hls": parts[7],
                    "clickcount": clicks.get(start, 0),
                    "tags": "",
                }
            )
    return rows


def fetch_bytes(url: str, timeout: int = 180) -> bytes:
    req = urllib.request.Request(
        url, headers={"User-Agent": USER_AGENT, "Accept": "application/json,application/gzip,*/*"}
    )
    with urllib.request.urlopen(req, timeout=timeout) as r:
        raw = r.read()
    if raw[:2] == b"\x1f\x8b":
        raw = gzip.decompress(raw)
    return raw


def download_stations(url: str) -> list[dict]:
    print(f"downloading {url} ...", file=sys.stderr)
    data = json.loads(fetch_bytes(url).decode("utf-8"))
    if not isinstance(data, list):
        raise SystemExit("downloaded JSON is not an array")
    return data


def discover_api_hosts() -> list[str]:
    """Live Radio Browser mirrors, via /json/servers, DNS, then a built-in list."""
    hosts: list[str] = []

    def add(name: str) -> None:
        name = (name or "").strip().rstrip(".").lower()
        if name.endswith(".api.radio-browser.info") and name not in hosts:
            hosts.append(name)

    try:
        raw = fetch_bytes(f"https://{DISCOVERY_HOST}/json/servers", timeout=30)
        data = json.loads(raw.decode("utf-8"))
        if isinstance(data, list):
            for o in data:
                if isinstance(o, dict):
                    add(str(o.get("name") or o.get("servername") or ""))
        print(f"discovered {len(hosts)} server(s) from /json/servers", file=sys.stderr)
    except Exception as e:
        print(f"server list via {DISCOVERY_HOST} failed ({e})", file=sys.stderr)

    try:
        infos = socket.getaddrinfo(DISCOVERY_HOST, 443, socket.AF_INET, socket.SOCK_STREAM)
        ips = sorted({i[4][0] for i in infos})
        for ip in ips:
            try:
                name, _, _ = socket.gethostbyaddr(ip)
                add(name)
            except (socket.herror, socket.gaierror, OSError):
                continue
        print(f"DNS for {DISCOVERY_HOST}: {', '.join(ips) or 'none'}", file=sys.stderr)
    except Exception as e:
        print(f"DNS discovery failed ({e})", file=sys.stderr)

    for h in FALLBACK_API_HOSTS:
        add(h)
    return hosts


def rows_have_metadata(rows: list[dict], sample: int = 250) -> bool:
    """True if this looks like a live-API payload (codec / bitrate / clicks / votes)."""
    if not rows:
        return False
    n = 0
    k = 0
    for o in rows:
        if k >= sample:
            break
        k += 1
        if not isinstance(o, dict):
            continue
        try:
            clicks = int(float(o.get("clickcount") or 0))
        except (TypeError, ValueError):
            clicks = 0
        try:
            votes = int(float(o.get("votes") or 0))
        except (TypeError, ValueError):
            votes = 0
        try:
            br = int(float(o.get("bitrate") or 0))
        except (TypeError, ValueError):
            br = 0
        codec = str(o.get("codec") or "").strip()
        if clicks or votes or br or codec:
            n += 1
    return n >= max(8, k // 10)


def download_api_pages(host: str, page: int = 5000) -> list[dict]:
    """Page /json/stations so we are not truncated at a server's default limit."""
    rows: list[dict] = []
    seen: set[str] = set()
    step = max(1, page - 25)  # overlap like the firmware CSV download
    for offset in range(0, 250000, step):
        url = (
            f"https://{host}/json/stations?hidebroken=true&order=name"
            f"&limit={page}&offset={offset}"
        )
        print(f"  {host}  offset={offset} ...", file=sys.stderr)
        raw = fetch_bytes(url, timeout=180)
        data = json.loads(raw.decode("utf-8"))
        if not isinstance(data, list):
            raise RuntimeError(f"{host} did not return a JSON array")
        new = 0
        for o in data:
            if not isinstance(o, dict):
                continue
            u = str(o.get("stationuuid") or o.get("uuid") or "").strip()
            if not u or u in seen:
                continue
            seen.add(u)
            rows.append(o)
            new += 1
        print(f"    {len(data):,} rows, {new:,} new, total {len(rows):,}", file=sys.stderr)
        if len(data) < page:
            break
        if new == 0:
            break
    return rows


def download_live_or_dump(url: str | None = None) -> tuple[list[dict], int, str]:
    """Prefer the live API (codec, bitrate, clicks/votes). Fall back to the official dump."""
    # An explicit dump URL skips the API. A specific API URL is tried first, then mirrors, then the dump.
    if url and "backups.radio-browser.info" in url:
        rows = download_stations(url)
        return rows, len(json.dumps(rows, ensure_ascii=False).encode("utf-8")), f"dump {url}"

    tried: list[str] = []
    if url and url not in ("auto", DUMP_URL):
        tried.append(url)

    for host in discover_api_hosts():
        tried.append(host)

    last_err: Exception | None = None
    for item in tried:
        host = item
        if item.startswith("http://") or item.startswith("https://"):
            # One-shot URL (maybe already paged by the caller). If it looks truncated or
            # metadata-free, we still try proper paging on other hosts afterwards.
            try:
                rows = download_stations(item)
                if len(rows) >= 10000 and rows_have_metadata(rows):
                    src = len(json.dumps(rows, ensure_ascii=False).encode("utf-8"))
                    return rows, src, f"live {item}"
                print(
                    f"{item}: {len(rows):,} rows, metadata={rows_have_metadata(rows)} — not enough, continuing",
                    file=sys.stderr,
                )
                # If it's a stations endpoint on a known host, try paging that host next.
                host = urllib.parse.urlsplit(item).hostname or ""
                if host.endswith(".api.radio-browser.info") and len(rows) < 10000:
                    pass
                else:
                    continue
            except Exception as e:
                last_err = e
                print(f"{item} failed ({e})", file=sys.stderr)
                continue
        try:
            rows = download_api_pages(host)
        except Exception as e:
            last_err = e
            print(f"{host} paging failed ({e})", file=sys.stderr)
            continue
        if len(rows) >= 1000 and rows_have_metadata(rows):
            src = len(json.dumps(rows, ensure_ascii=False).encode("utf-8"))
            print(f"using live API {host}: {len(rows):,} stations", file=sys.stderr)
            return rows, src, f"live {host}"
        print(
            f"{host}: {len(rows):,} rows, metadata={rows_have_metadata(rows)} — trying next",
            file=sys.stderr,
        )

    print("falling back to the official daily dump (no codec/bitrate/clicks)", file=sys.stderr)
    if last_err:
        print(f"(last API error: {last_err})", file=sys.stderr)
    rows = download_stations(DUMP_URL)
    return rows, len(json.dumps(rows, ensure_ascii=False).encode("utf-8")), f"dump {DUMP_URL}"


def good_url(u: str) -> bool:
    if not u or len(u) >= MAX_URL:
        return False
    if not (u.startswith("http://") or u.startswith("https://")):
        return False
    if any(ord(c) <= 32 for c in u):
        return False
    try:
        u.encode("ascii")
    except UnicodeEncodeError:
        return False
    return True


def intern_table(values: list[str], empty_ok: bool = False) -> tuple[list[str], dict[str, int]]:
    order: list[str] = []
    idx: dict[str, int] = {}
    for v in values:
        if not v and not empty_ok:
            continue
        if v not in idx:
            idx[v] = len(order)
            order.append(v)
    return order, idx


# -------------------------------------------------------------------------------------------------
# Build
# -------------------------------------------------------------------------------------------------
def normalize_station(o: dict) -> dict | None:
    uuid = str(o.get("stationuuid") or o.get("uuid") or "").strip()
    if not uuid:
        return None
    # Live API: url_resolved / url. Official daily dump: url_stream (and no codec/clicks).
    url = o.get("url_resolved") or ""
    if not good_url(str(url)):
        url = o.get("url") or o.get("url_stream") or ""
    url = str(url).strip()
    if not good_url(url):
        return None
    raw_name = str(o.get("name") or "")
    name = clean_utf8(raw_name, MAX_NAME)
    if not name:
        name = "(unnamed)"
    key = to_ascii(raw_name or name, lower=True)
    if not key:
        key = "unnamed"
    cc = "".join(ch for ch in str(o.get("countrycode") or o.get("iso_3166_1") or "").upper() if ch.isalpha())[:2]
    country = clean_utf8(str(o.get("country") or ""), 44)
    if not country and cc:
        country = cc  # official daily dump has ISO codes but no country names
    lang_src = o.get("language")
    if not lang_src:
        lang_src = o.get("iso_639") or ""
    if isinstance(lang_src, list):
        lang_src = ",".join(str(x) for x in lang_src if x)
    lang_raw = to_ascii(str(lang_src or ""), lower=True)
    langs = []
    for tok in lang_raw.split(","):
        tok = tok.strip()
        if tok and tok not in langs:
            langs.append(tok)
    tags_raw = to_ascii(str(o.get("tags") or ""), lower=True)
    tags = []
    for tok in tags_raw.replace(",", " ").split():
        tok = tok.strip()
        if tok and tok not in tags:
            tags.append(tok)
    codec = to_ascii(str(o.get("codec") or ""), lower=True)[:12]
    try:
        br = int(float(o.get("bitrate") or 0))
    except (TypeError, ValueError):
        br = 0
    br = max(0, min(65535, br))
    hls = o.get("hls")
    is_hls = str(hls).lower() in ("1", "true", "t", "yes")
    try:
        clickcount = int(float(o.get("clickcount") or 0))
    except (TypeError, ValueError):
        clickcount = 0
    clickcount = max(0, clickcount)
    try:
        votes = int(float(o.get("votes") or 0))
    except (TypeError, ValueError):
        votes = 0
    votes = max(0, votes)
    # Popularity written into the firmware clicks field: clickcount, else votes.
    # rdbBinSearch already ranks hits by this value (most popular first).
    clicks = clickcount if clickcount > 0 else votes
    return {
        "uuid": uuid,
        "name": name,
        "key": key[:MAX_NAME],
        "url": url,
        "url_key": canon_url(url),
        "cc": cc,
        "country": country,
        "langs": langs[:3],
        "tags": tags[:8],  # first 8 unique; records store 3
        "codec": codec or "unknown",
        "bitrate": br,
        "hls": is_hls,
        "clickcount": clickcount,
        "votes": votes,
        "clicks": clicks,
    }


def canon_url(url: str) -> str:
    """Normalise a stream URL for name+URL de-duplication."""
    url = (url or "").strip()
    try:
        p = urllib.parse.urlsplit(url)
    except ValueError:
        return url.lower()
    scheme = (p.scheme or "http").lower()
    host = (p.hostname or "").lower()
    if not host:
        return url.lower()
    port = p.port
    if port and not ((scheme == "http" and port == 80) or (scheme == "https" and port == 443)):
        netloc = f"{host}:{port}"
    else:
        netloc = host
    path = p.path.rstrip("/")
    return urllib.parse.urlunsplit((scheme, netloc, path, p.query, ""))


def metadata_score(s: dict) -> int:
    n = 0
    if s.get("clickcount"):
        n += 8
    if s.get("votes"):
        n += 4
    if s.get("codec") and s["codec"] != "unknown":
        n += 4
    if s.get("bitrate"):
        n += 3
    if s.get("cc"):
        n += 1
    if s.get("country") and s["country"] != s.get("cc"):
        n += 1
    if s.get("langs"):
        n += 1
    if s.get("tags"):
        n += 1
    return n


def merge_stations(a: dict, b: dict) -> dict:
    """Keep the richer / more-clicked of two name+URL duplicates; fill missing fields."""
    a_better = (
        a["clicks"] > b["clicks"]
        or (a["clicks"] == b["clicks"] and metadata_score(a) >= metadata_score(b))
    )
    w, o = (a, b) if a_better else (b, a)
    out = dict(w)
    if out["codec"] == "unknown" and o["codec"] != "unknown":
        out["codec"] = o["codec"]
    if not out["bitrate"] and o["bitrate"]:
        out["bitrate"] = o["bitrate"]
    if (not out["country"] or out["country"] == out["cc"]) and o["country"] and o["country"] != o.get("cc"):
        out["country"] = o["country"][:44]
    if not out["cc"] and o["cc"]:
        out["cc"] = o["cc"]
        if not out["country"]:
            out["country"] = (o["country"] or o["cc"])[:44]
    if len(o.get("langs") or []) > len(out.get("langs") or []):
        out["langs"] = o["langs"]
    if len(o.get("tags") or []) > len(out.get("tags") or []):
        out["tags"] = o["tags"]
    if not out.get("uuid") and o.get("uuid"):
        out["uuid"] = o["uuid"]
    out["clickcount"] = max(out.get("clickcount", 0), o.get("clickcount", 0))
    out["votes"] = max(out.get("votes", 0), o.get("votes", 0))
    out["clicks"] = out["clickcount"] if out["clickcount"] > 0 else out["votes"]
    return out


def dataset_hash(uuids: list[bytes]) -> int:
    """CRC-32 of unique 16-byte UUIDs, sorted, so record order does not matter."""
    uniq = sorted({u for u in uuids if u and len(u) == 16 and u != b"\x00" * 16})
    acc = 0
    for u in uniq:
        acc = zlib.crc32(u, acc)
    return acc & 0xFFFFFFFF


def crc32_with_field_zeroed(buf: bytearray, off: int) -> int:
    saved = buf[off : off + 4]
    buf[off : off + 4] = b"\0\0\0\0"
    c = zlib.crc32(buf) & 0xFFFFFFFF
    buf[off : off + 4] = saved
    return c


def build(rows: list[dict], outdir: str, updated: int, *, keep_all_uuids: bool = False, set_hash: int = 0) -> dict:
    os.makedirs(outdir, exist_ok=True)
    seen_uuid = set()
    by_name_url: dict[tuple[str, str], dict] = {}
    n_in = 0
    n_uuid_dup = 0
    n_merged = 0
    for o in rows:
        stn = normalize_station(o if isinstance(o, dict) else {})
        if not stn:
            continue
        n_in += 1
        u = stn["uuid"].lower()
        if u in seen_uuid:
            n_uuid_dup += 1
            continue
        seen_uuid.add(u)
        k = (stn["key"], stn["url_key"])
        if (not keep_all_uuids) and k in by_name_url:
            by_name_url[k] = merge_stations(by_name_url[k], stn)
            n_merged += 1
        else:
            # keep_all_uuids: every UUID stays, even if name+URL collide
            by_name_url[k if not keep_all_uuids else (k[0], k[1], u)] = stn
    stations = list(by_name_url.values())
    if not stations:
        raise SystemExit("no usable stations (need a http(s) URL that fits 255 bytes)")
    if n_merged or n_uuid_dup:
        print(
            f"deduped {n_in:,} usable rows: {n_uuid_dup:,} duplicate UUID(s), "
            f"{n_merged:,} merged (same name + URL), {len(stations):,} unique",
            file=sys.stderr,
        )

    # Most-clicked first, so a scan that stops early still has the popular ones,
    # and language/country counts are meaningful. Search itself re-sorts hits.
    stations.sort(key=lambda s: (-s["clicks"], s["key"]))
    if len(stations) > MAX_UINT16_STATIONS:
        print(
            f"warning: {len(stations)} stations, trigram index only covers the first {MAX_UINT16_STATIONS}",
            file=sys.stderr,
        )

    # Interned tables
    codecs, codec_id = intern_table([s["codec"] for s in stations])
    countries_map: dict[str, dict] = {}
    for s in stations:
        cc = s["cc"]
        if len(cc) != 2:
            continue
        slot = countries_map.setdefault(cc, {"cc": cc, "name": s["country"], "count": 0})
        slot["count"] += 1
        if s["country"] and (not slot["name"] or len(s["country"]) > len(slot["name"])):
            slot["name"] = s["country"]
    countries = sorted(countries_map.values(), key=lambda c: c["name"].lower() or c["cc"])

    lang_count: Counter[str] = Counter()
    tag_count: Counter[str] = Counter()
    for s in stations:
        for L in s["langs"]:
            lang_count[L] += 1
        for t in s["tags"]:
            tag_count[t] += 1
    languages = [{"name": n, "count": c, "id": i} for i, (n, c) in enumerate(lang_count.most_common())]
    lang_id = {e["name"]: e["id"] for e in languages}
    tags = [{"name": n, "count": c, "id": i} for i, (n, c) in enumerate(tag_count.most_common())]
    tag_id = {e["name"]: e["id"] for e in tags}

    urls = [s["url"] for s in stations]
    tokens = build_url_dictionary(urls)
    encoded = [encode_url(u, tokens) for u in urls]
    # Sanity: decode must round-trip.
    for u, e in zip(urls, encoded):
        if decode_url(e, tokens) != u:
            raise SystemExit(f"URL dictionary round-trip failed: {u!r}")

    # ---- blobs (search.bin payload) ----
    def pack_cstr_blob(strings: list[str], utf8: bool = False) -> tuple[bytes, list[int]]:
        buf = bytearray()
        offs = []
        for s in strings:
            offs.append(len(buf))
            if utf8:
                buf.extend(s.encode("utf-8", errors="ignore"))
            else:
                buf.extend(s.encode("ascii", errors="replace"))
            buf.append(0)
        while len(buf) % 4:
            buf.append(0)
        return bytes(buf), offs

    names_blob, name_off = pack_cstr_blob([s["key"] for s in stations])
    labels_blob, label_off = pack_cstr_blob([s["name"] for s in stations], utf8=True)
    country_blob, country_name_off = pack_cstr_blob([c["name"] for c in countries], utf8=True)
    lang_blob, lang_name_off = pack_cstr_blob([L["name"] for L in languages])
    tag_blob, tag_name_off = pack_cstr_blob([t["name"] for t in tags])
    codec_blob, codec_off = pack_cstr_blob(codecs)

    uuids = b"".join(pack_uuid(s["uuid"]) for s in stations)

    # URL payload: concatenated encoded URLs (length stored in the record).
    url_payload = bytearray()
    url_off = []
    url_len = []
    for e in encoded:
        url_off.append(len(url_payload))
        url_payload.extend(e)
        url_len.append(len(e))

    recs = bytearray()
    import struct as st

    for i, s in enumerate(stations):
        langs = [lang_id[n] for n in s["langs"][:3]]
        while len(langs) < 3:
            langs.append(LANG_NONE)
        tgs = [tag_id[n] for n in s["tags"][:3]]
        while len(tgs) < 3:
            tgs.append(LANG_NONE)
        cc = (s["cc"] + "\0\0")[:2]
        flags = FLAG_HLS if s["hls"] else 0
        recs.extend(
            st.pack(
                "<IIIHH I 2sBB 3H 3H I",
                name_off[i],
                label_off[i],
                url_off[i],
                url_len[i],
                s["bitrate"],
                s["clicks"],
                cc.encode("ascii"),
                codec_id[s["codec"]],
                flags,
                langs[0],
                langs[1],
                langs[2],
                tgs[0],
                tgs[1],
                tgs[2],
                0,
            )
        )
    assert len(recs) == REC_SIZE * len(stations)

    # Trigram inverted index (only if it fits in uint16 station ids).
    use_tri = len(stations) <= MAX_UINT16_STATIONS
    tri_dir = bytearray()
    tri_post = bytearray()
    if use_tri:
        buckets: list[list[int]] = [[] for _ in range(TRI_BUCKETS)]
        for i, s in enumerate(stations):
            for code in trigrams_of(s["key"]):
                buckets[code].append(i)
        for b in buckets:
            off = len(tri_post) // 2
            tri_dir.extend(st.pack("<II", off, len(b)))
            for sid in b:
                tri_post.extend(st.pack("<H", sid))
        while len(tri_post) % 4:
            tri_post.extend(b"\0\0")
    else:
        tri_dir = b""
        tri_post = b""

    # Country / language / tag tables (fixed records)
    country_tab = bytearray()
    for i, c in enumerate(countries):
        country_tab.extend(st.pack("<2sHII", c["cc"].encode("ascii"), 0, c["count"], country_name_off[i]))
    lang_tab = bytearray()
    for i, L in enumerate(languages):
        lang_tab.extend(st.pack("<HHII", L["id"], 0, L["count"], lang_name_off[i]))
    tag_tab = bytearray()
    for i, t in enumerate(tags):
        tag_tab.extend(st.pack("<HHII", t["id"], 0, t["count"], tag_name_off[i]))

    flags = FLAG_HAS_TRIGRAM if use_tri else 0

    # Layout after the 256-byte header, each section 4-aligned.
    sections = []
    cursor = HEADER_SIZE

    def place(data: bytes) -> tuple[int, int]:
        nonlocal cursor
        off = cursor
        ln = len(data)
        sections.append(data)
        cursor = align4(cursor + ln)
        pad = cursor - (off + ln)
        if pad:
            sections.append(b"\0" * pad)
        return off, ln

    off_names, len_names = place(names_blob)
    off_labels, len_labels = place(labels_blob)
    off_recs, _ = place(bytes(recs))
    off_uuids, _ = place(uuids)
    off_countries, _ = place(bytes(country_tab))
    off_cstr, len_cstr = place(country_blob)
    off_langs, _ = place(bytes(lang_tab))
    off_lstr, len_lstr = place(lang_blob)
    off_tags, _ = place(bytes(tag_tab))
    off_tstr, len_tstr = place(tag_blob)
    off_codecs, len_codecs = place(codec_blob)
    off_tridir, _ = place(bytes(tri_dir) if use_tri else b"")
    off_tripost, len_tripost = place(bytes(tri_post) if use_tri else b"")
    file_size = cursor

    hdr = bytearray(HEADER_SIZE)
    hdr[0:8] = SEARCH_MAGIC
    st.pack_into("<HH", hdr, 8, VERSION, flags)
    fields = [
        (12, len(stations)),
        (16, len(countries)),
        (20, len(languages)),
        (24, len(tags)),
        (28, len(codecs)),
        (32, updated),
        (36, 0),  # crc
        (40, file_size),
        (44, off_names),
        (48, len_names),
        (52, off_labels),
        (56, len_labels),
        (60, off_recs),
        (64, off_uuids),
        (68, off_countries),
        (72, off_cstr),
        (76, len_cstr),
        (80, off_langs),
        (84, off_lstr),
        (88, len_lstr),
        (92, off_tags),
        (96, off_tstr),
        (100, len_tstr),
        (104, off_codecs),
        (108, len_codecs),
        (112, off_tridir),
        (116, off_tripost),
        (120, len_tripost),
    ]
    for off, val in fields:
        st.pack_into("<I", hdr, off, val)
    if set_hash:
        hdr[124:132] = b"RMSET1\0\0"
        st.pack_into("<I", hdr, 132, set_hash & 0xFFFFFFFF)

    search = bytearray(hdr)
    for s in sections:
        search.extend(s)
    assert len(search) == file_size
    crc = crc32_with_field_zeroed(search, 36)
    st.pack_into("<I", search, 36, crc)

    # ---- urls.bin ----
    dict_blob = bytearray()
    for t in tokens:
        if len(t) > 255:
            t = t[:255]
        dict_blob.append(len(t))
        dict_blob.extend(t)
    while len(dict_blob) % 4:
        dict_blob.append(0)
    url_off_payload = URL_HEADER_SIZE + align4(len(dict_blob))  # after pad
    # rewrite? offDict = URL_HEADER_SIZE, offPayload = aligned
    off_dict = URL_HEADER_SIZE
    off_payload = align4(off_dict + len(dict_blob))
    url_size = off_payload + len(url_payload)
    url_file = bytearray(url_size)
    url_file[0:8] = URL_MAGIC
    st.pack_into("<HH", url_file, 8, VERSION, len(tokens))
    st.pack_into("<I", url_file, 12, len(stations))
    st.pack_into("<I", url_file, 16, 0)  # crc
    st.pack_into("<I", url_file, 20, url_size)
    st.pack_into("<I", url_file, 24, off_dict)
    st.pack_into("<I", url_file, 28, off_payload)
    st.pack_into("<I", url_file, 32, len(url_payload))
    url_file[off_dict : off_dict + len(dict_blob)] = dict_blob
    url_file[off_payload : off_payload + len(url_payload)] = url_payload
    ucrc = crc32_with_field_zeroed(url_file, 16)
    st.pack_into("<I", url_file, 16, ucrc)

    search_path = os.path.join(outdir, "search.bin")
    urls_path = os.path.join(outdir, "urls.bin")
    with open(search_path, "wb") as f:
        f.write(search)
    with open(urls_path, "wb") as f:
        f.write(url_file)

    # Human-readable companions (and a soft fallback for country/language lists
    # if a very old tool looks at the folder). meta.txt format=2 marks the binary DB.
    with open(os.path.join(outdir, "country.txt"), "w", encoding="ascii", errors="replace") as f:
        for c in countries:
            f.write(f"{c['cc']}\t{c['name']}\t{c['count']}\n")
    with open(os.path.join(outdir, "language.txt"), "w", encoding="ascii", errors="replace") as f:
        for L in languages:
            f.write(f"{L['id']}\t{L['name']}\t{L['count']}\n")
    with open(os.path.join(outdir, "meta.txt"), "w", encoding="ascii") as f:
        f.write(
            "format=2\n"
            f"count={len(stations)}\n"
            f"updated={updated}\n"
            f"countries={len(countries)}\n"
            f"languages={len(languages)}\n"
            f"tags={len(tags)}\n"
            f"bytes={len(search) + len(url_file)}\n"
            "binary=1\n"
            + (f"set_hash={set_hash:08x}\n" if set_hash else "")
        )

    raw_url_bytes = sum(len(u.encode("ascii")) for u in urls)
    stats = {
        "stations": len(stations),
        "countries": len(countries),
        "languages": len(languages),
        "tags": len(tags),
        "codecs": len(codecs),
        "dict": len(tokens),
        "search_bytes": len(search),
        "urls_bytes": len(url_file),
        "url_payload": len(url_payload),
        "raw_urls": raw_url_bytes,
        "url_ratio": (len(url_payload) / raw_url_bytes) if raw_url_bytes else 0,
        "names_bytes": len_names,
        "labels_bytes": len_labels,
        "tri_post": len_tripost,
        "trigram": use_tri,
        "crc_search": crc,
        "crc_urls": ucrc,
        "merged": n_merged,
        "uuid_dups": n_uuid_dup,
        "usable_in": n_in,
        "set_hash": set_hash,
    }
    return stats


def print_stats(stats: dict, src_bytes: int | None) -> None:
    sb, ub = stats["search_bytes"], stats["urls_bytes"]
    print(f"stations:     {stats['stations']:,}")
    if stats.get("merged") or stats.get("uuid_dups"):
        print(
            f"deduped:      {stats.get('usable_in', 0):,} usable -> {stats['stations']:,} unique"
            f"  ({stats.get('merged', 0):,} name+URL merges, {stats.get('uuid_dups', 0):,} UUID dups)"
        )
    print(f"countries:    {stats['countries']:,}    languages: {stats['languages']:,}    tags: {stats['tags']:,}")
    print(f"search.bin:   {sb:,} bytes  ({sb/1048576:.2f} MB)   names {stats['names_bytes']:,} + labels {stats['labels_bytes']:,}"
          + (f" + trigram postings {stats['tri_post']:,}" if stats["trigram"] else " (no trigram index)"))
    print(f"urls.bin:     {ub:,} bytes  ({ub/1048576:.2f} MB)   payload {stats['url_payload']:,} from {stats['raw_urls']:,} raw"
          f"  ({stats['url_ratio']*100:.1f}% of raw URLs, {len(SEED_DICT)}+ data-derived tokens = {stats['dict']})")
    print(f"combined:     {sb+ub:,} bytes  ({(sb+ub)/1048576:.2f} MB)")
    if src_bytes:
        print(f"source JSON:  {src_bytes:,} bytes  ({src_bytes/1048576:.2f} MB)")
        print(f"vs JSON:      search {sb/src_bytes*100:.1f}%   urls {ub/src_bytes*100:.1f}%   both {(sb+ub)/src_bytes*100:.1f}%")
        print(f"vs JSON:      {(src_bytes/(sb+ub)):.2f}x smaller overall")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", nargs="?", help="Radio Browser JSON (array or NDJSON, optional .gz), or a radiodb directory with stations.dat")
    ap.add_argument("-o", "--out", default="tools/out", help="output directory (default: tools/out)")
    ap.add_argument("--download", metavar="URL", nargs="?", const="auto",
                    help="download stations (default: live Radio Browser API, paged across discovered mirrors; falls back to the official daily dump)")
    ap.add_argument("--selftest", action="store_true", help="encode a tiny built-in set and check URL round-trip")
    args = ap.parse_args()

    if args.selftest:
        sample = [
            {"stationuuid": "aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa", "name": "Café Jazz", "url": "https://stream.example.com:8000/live.mp3",
             "country": "France", "countrycode": "FR", "language": "french", "codec": "MP3", "bitrate": 128,
             "hls": 0, "clickcount": 10, "tags": "jazz, relax"},
            # Same folded name + same URL (trailing slash, different UUID, votes only): must merge.
            {"stationuuid": "cccccccc-cccc-cccc-cccc-cccccccccccc", "name": "Cafe Jazz", "url_resolved": "https://stream.example.com:8000/live.mp3/",
             "country": "France", "countrycode": "FR", "language": "french", "codec": "MP3", "bitrate": 0,
             "hls": 0, "clickcount": 0, "votes": 50, "tags": "jazz"},
            {"stationuuid": "bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb", "name": "BBC Radio 1", "url": "http://stream.live.bbc.co.uk/radio1",
             "country": "The United Kingdom Of Great Britain And Northern Ireland", "countrycode": "GB",
             "language": "english", "codec": "aac", "bitrate": 96, "hls": 0, "clickcount": 99, "tags": "pop"},
        ]
        tmp = args.out
        stats = build(sample, tmp, int(time.time()))
        print_stats(stats, None)
        if stats["stations"] != 2 or stats.get("merged", 0) != 1:
            raise SystemExit(f"self-test: expected 2 stations after 1 merge, got {stats['stations']} stations / {stats.get('merged')} merges")
        print("self-test OK")
        return 0

    src_bytes = None
    if args.download and not args.input:
        url = None if args.download in ("auto", "") else args.download
        rows, src_bytes, src = download_live_or_dump(url)
        print(f"source: {src}", file=sys.stderr)
    elif not args.input:
        ap.error("give a JSON file / radiodb directory, or pass --download")
        return 2
    elif os.path.isdir(args.input):
        rows = load_legacy_dat(args.input)
        # approximate source size as the dat+idx
        src_bytes = 0
        for n in ("stations.dat", "stations.idx"):
            p = os.path.join(args.input, n)
            if os.path.isfile(p):
                src_bytes += os.path.getsize(p)
    else:
        src_bytes = os.path.getsize(args.input)
        if args.input.endswith(".gz"):
            # report the uncompressed JSON size so ratios are meaningful
            opener = gzip.open
            with opener(args.input, "rb") as f:
                # not ideal to read twice, but the report should not use the gzip size
                raw = f.read()
            src_bytes = len(raw)
            rows = json.loads(raw.decode("utf-8"))
            raw = None
        else:
            rows = load_json_file(args.input)

    print(f"loaded {len(rows):,} records", file=sys.stderr)
    stats = build(rows, args.out, int(time.time()))
    print_stats(stats, src_bytes)
    print(f"wrote {os.path.abspath(args.out)}/search.bin and urls.bin")
    print("Copy those two files (and optionally country.txt, language.txt, meta.txt) into the")
    print("radiodb/ folder on the SD card:  /sdcard/radiodb/search.bin  and  urls.bin")
    return 0


if __name__ == "__main__":
    sys.exit(main())
