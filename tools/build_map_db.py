#!/usr/bin/env python3
"""Build a matching SD-card set from one Radio-browser snapshot.

Reads the site's stations.bin(.gz), geo.bin(.gz), world.bin(.gz) and optional
sound_seed.bin.gz and writes:

  radiomap/star.bin   RMSTAR1  uuid + xy + inv_norm + int8[64] vector
  radiomap/geo.bin    RMGEO1   uuid + lat/lon millidegrees
  radiomap/world.bin  RWLD     uncompressed borders
  radiomap/neigh.bin  RMNB1    20 nearest neighbours (vector + tag TF-IDF, same
                               scoring as the web Start mix / runQuery)
  radiomap/sound.bin  RMSP     prebuilt sound-seed profiles (copied)
  radiodb/search.bin  + urls.bin  names and stream URLs for every map UUID

A shared CRC-32 of the sorted UUID set is stamped into search.bin, star.bin,
geo.bin and neigh.bin. The firmware shows "map data out of date" if they differ.

usage:
  python3 tools/build_map_db.py --site /path/to/Radio-browser -o tools/sdcard
  # then copy tools/sdcard/radiomap/* to /sdcard/radiomap/
  # and     tools/sdcard/radiodb/*  to /sdcard/radiodb/
"""
from __future__ import annotations

import argparse, gzip, json, os, struct, sys, time, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from build_station_db import build, dataset_hash, pack_uuid, good_url

CODEC = ["MP3", "AAC", "AAC+", "FLAC"]
DIM = 64
K_NEIGH = 20
CAND = 200
W_EXACT = 0.6


def open_bin(path):
    raw = open(path, "rb").read()
    if path.endswith(".gz") or (len(raw) >= 2 and raw[0] == 0x1F and raw[1] == 0x8B):
        return gzip.decompress(raw)
    return raw


def parse_uuid_bytes(s):
    h = s.replace("-", "").strip().lower()
    if len(h) != 32:
        return None
    try:
        return bytes.fromhex(h)
    except ValueError:
        return None


def pad4(x):
    return (x + 3) & ~3


def parse_stations(blob):
    if blob[:4] != b"RMAP":
        raise SystemExit("bad stations.bin magic")
    ver = struct.unpack_from("<I", blob, 4)[0]
    if ver not in (2, 3):
        raise SystemExit("stations.bin version %s" % ver)
    N, T = struct.unpack_from("<II", blob, 8)
    o = 28 if ver >= 3 else 24
    vec_off = o
    o = pad4(o + N * DIM)
    inv_off = o
    o += N * 4
    o = pad4(o + T * DIM)  # tag vectors
    xy_off = o
    o = pad4(o + N * 4)
    o = pad4(o + N)  # grp
    clicks_off = o
    o += N * 4
    br_off = o
    o = pad4(o + N * 2)
    codec_off = o
    o = pad4(o + N)
    tagoff = struct.unpack_from("<%dI" % (N + 1), blob, o)
    o += (N + 1) * 4
    ntag = tagoff[N]
    tagids = struct.unpack_from("<%dH" % ntag, blob, o) if ntag else ()
    o = pad4(o + ntag * 2)
    if ver >= 3:
        artoff_n = struct.unpack_from("<I", blob, o + N * 4)[0]
        o += (N + 1) * 4
        o = pad4(o + artoff_n * 2)
        o = pad4(o + artoff_n)
        o = pad4(o + N)  # popularity
    mlen = struct.unpack_from("<I", blob, o)[0]
    o += 4
    meta = json.loads(blob[o : o + mlen].decode("utf-8"))
    uuids = meta.get("uuid") or []
    if len(uuids) < N:
        raise SystemExit("stations.bin meta.uuid length %s < N %s" % (len(uuids), N))
    names = meta.get("names") or [""] * N
    urls = meta.get("urls") or [""] * N
    cc = meta.get("cc") or [""] * N
    tags = meta.get("tags") or []
    langv = meta.get("langv") or []
    li = meta.get("li") or [[] for _ in range(N)]
    countries = meta.get("countries") or {}
    hls = set(int(i) for i in (meta.get("hls") or []) if 0 <= int(i) < N)
    clicks = struct.unpack_from("<%dI" % N, blob, clicks_off)
    bitrate = struct.unpack_from("<%dH" % N, blob, br_off)
    codec = blob[codec_off : codec_off + N]
    stags = []
    for i in range(N):
        a, b = tagoff[i], tagoff[i + 1]
        stags.append(list(tagids[a:b]) if b > a else [])
    vec = memoryview(blob)[vec_off : vec_off + N * DIM]
    inv = memoryview(blob)[inv_off : inv_off + N * 4]
    xy = memoryview(blob)[xy_off : xy_off + N * 4]
    return {
        "N": N,
        "T": T,
        "uuids": uuids,
        "names": names,
        "urls": urls,
        "cc": cc,
        "tags": tags,
        "langv": langv,
        "li": li,
        "countries": countries,
        "hls": hls,
        "clicks": clicks,
        "bitrate": bitrate,
        "codec": codec,
        "stags": stags,
        "vec": bytes(vec),
        "inv": bytes(inv),
        "xy": bytes(xy),
    }


def write_star(st, set_h):
    N = st["N"]
    recs = bytearray()
    n_ok = 0
    ubytes = []
    for i in range(N):
        u = parse_uuid_bytes(st["uuids"][i] if isinstance(st["uuids"][i], str) else "")
        if not u:
            u = b"\x00" * 16
        else:
            n_ok += 1
        ubytes.append(u)
        recs += u + st["xy"][i * 4 : (i + 1) * 4] + st["inv"][i * 4 : (i + 1) * 4] + st["vec"][i * DIM : (i + 1) * DIM]
    assert len(recs) == N * 88
    hdr = bytearray(32)
    hdr[0:8] = b"RMSTAR1\x00"
    struct.pack_into("<HHII", hdr, 8, 1, 0, N, 32)
    struct.pack_into("<I", hdr, 20, set_h)
    return bytes(hdr) + recs, N, n_ok, ubytes


def write_geo(blob, uuids, set_h):
    if blob[:4] != b"RGEO" or blob[4] != 1:
        raise SystemExit("bad geo.bin")
    n = struct.unpack_from("<I", blob, 5)[0]
    recs = bytearray()
    kept = 0
    for k in range(n):
        o = 9 + k * 12
        i, lat, lon = struct.unpack_from("<Iii", blob, o)
        if i < 0 or i >= len(uuids):
            continue
        u = parse_uuid_bytes(uuids[i] if isinstance(uuids[i], str) else "")
        if not u:
            continue
        recs += u + struct.pack("<ii", lat, lon)
        kept += 1
    hdr = bytearray(16)
    hdr[0:8] = b"RMGEO1\x00\x00"
    struct.pack_into("<I", hdr, 8, kept)
    struct.pack_into("<I", hdr, 12, set_h)
    return bytes(hdr) + recs, kept


def write_neigh(st, set_h):
    """Top-K neighbours: SIMD-style vector shortlist, then tag TF-IDF rerank (web runQuery)."""
    import numpy as np

    N = st["N"]
    V = np.frombuffer(st["vec"], dtype=np.int8).reshape(N, DIM).astype(np.int32)
    inv = np.frombuffer(st["inv"], dtype=np.float32)
    stags = st["stags"]
    T = st["T"]
    df = np.zeros(T, dtype=np.float64)
    for ts in stags:
        for j in ts:
            if 0 <= j < T:
                df[j] += 1
    idf = np.log((1 + N) / (1 + df)) + 1

    def sparse(ids):
        w = {}
        n = 0.0
        for j in ids:
            if 0 <= j < T:
                w[j] = idf[j]
                n += idf[j] * idf[j]
        n = n ** 0.5 or 1.0
        return {j: v / n for j, v in w.items()}

    spas = [sparse(ts) for ts in stags]
    recs = bytearray()
    batch = 256
    print("computing neighbours for %d stations (K=%d)..." % (N, K_NEIGH), file=sys.stderr)
    for b0 in range(0, N, batch):
        b1 = min(N, b0 + batch)
        # scores[b, j] = (V[b] · V[j]) * inv[j]
        dots = (V[b0:b1].astype(np.float32) @ V.T.astype(np.float32)) * inv[None, :]
        for r, i in enumerate(range(b0, b1)):
            scores = dots[r]
            scores[i] = -1e30
            if N > CAND:
                part = np.argpartition(-scores, CAND - 1)[:CAND]
            else:
                part = np.arange(N)
            qn = float(np.linalg.norm(V[i].astype(np.float64))) or 1.0
            qm = spas[i]
            qtags = stags[i]
            ranked = []
            for j in part:
                if j == i:
                    continue
                tag = 0.0
                if qm and spas[j]:
                    tag = sum(v * qm.get(k, 0.0) for k, v in spas[j].items())
                sc = W_EXACT * tag + (1.0 - W_EXACT) * (float(scores[j]) / qn)
                ranked.append((sc, int(j)))
            ranked.sort(key=lambda x: (-x[0], x[1]))
            u = parse_uuid_bytes(st["uuids"][i] if isinstance(st["uuids"][i], str) else "") or (b"\x00" * 16)
            recs += u
            for k in range(K_NEIGH):
                recs += struct.pack("<H", ranked[k][1] if k < len(ranked) else 0xFFFF)
        if (b1 % 4096) < batch or b1 == N:
            print("  %d / %d" % (b1, N), file=sys.stderr)
    rec_size = 16 + K_NEIGH * 2
    assert len(recs) == N * rec_size
    hdr = bytearray(32)
    hdr[0:8] = b"RMNB1\x00\x00\x00"
    struct.pack_into("<HH", hdr, 8, 1, 0)
    struct.pack_into("<I", hdr, 12, N)
    struct.pack_into("<HH", hdr, 16, K_NEIGH, rec_size)
    struct.pack_into("<I", hdr, 20, set_h)
    return bytes(hdr) + recs


def rows_for_search(st):
    rows = []
    skipped = 0
    for i in range(st["N"]):
        u = st["uuids"][i] if isinstance(st["uuids"][i], str) else ""
        url = st["urls"][i] if i < len(st["urls"]) else ""
        if not good_url(str(url).strip()):
            skipped += 1
            # still emit a row if we can salvage nothing — skip (PLAY needs a URL)
            continue
        langs = []
        if i < len(st["li"]):
            for idx in st["li"][i] or []:
                if isinstance(idx, int) and 0 <= idx < len(st["langv"]):
                    langs.append(st["langv"][idx])
        tag_names = []
        for tid in st["stags"][i]:
            if 0 <= tid < len(st["tags"]):
                tag_names.append(st["tags"][tid])
        ci = st["codec"][i] if i < len(st["codec"]) else 0
        cc = (st["cc"][i] if i < len(st["cc"]) else "") or ""
        rows.append({
            "stationuuid": u,
            "name": st["names"][i] if i < len(st["names"]) else "",
            "url": str(url).strip(),
            "countrycode": cc,
            "country": st["countries"].get(cc, cc) if isinstance(st["countries"], dict) else cc,
            "language": ", ".join(langs),
            "tags": " ".join(tag_names),
            "codec": CODEC[ci] if isinstance(ci, int) and 0 <= ci < len(CODEC) else "",
            "bitrate": int(st["bitrate"][i]) if i < len(st["bitrate"]) else 0,
            "hls": 1 if i in st["hls"] else 0,
            "clickcount": int(st["clicks"][i]) if i < len(st["clicks"]) else 0,
        })
    return rows, skipped


def find_site(site, *names):
    for n in names:
        p = os.path.join(site, n)
        if os.path.isfile(p):
            return p
    raise SystemExit("missing " + names[0] + " under " + site)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--site", required=True, help="Radio-browser site folder (has bin/stations.bin.gz)")
    ap.add_argument("-o", "--out", default="tools/sdcard")
    args = ap.parse_args()
    site = args.site
    st_path = find_site(site, "bin/stations.bin.gz", "bin/stations.bin", "stations.bin.gz", "stations.bin")
    geo_path = find_site(site, "bin/geo.bin.gz", "bin/geo.bin", "geo.bin.gz", "geo.bin")
    world_path = find_site(site, "bin/world.bin.gz", "bin/world.bin", "world.bin.gz", "world.bin")
    seed_path = None
    for n in ("bin/sound_seed.bin.gz", "bin/sound_seed.bin", "sound_seed.bin.gz"):
        p = os.path.join(site, n)
        if os.path.isfile(p):
            seed_path = p
            break

    st = parse_stations(open_bin(st_path))
    ubytes = []
    for i in range(st["N"]):
        u = parse_uuid_bytes(st["uuids"][i] if isinstance(st["uuids"][i], str) else "")
        if u:
            ubytes.append(u)
    set_h = dataset_hash(ubytes)
    print("dataset hash %08x  (%d uuids, %d stations)" % (set_h, len(ubytes), st["N"]), file=sys.stderr)

    map_dir = os.path.join(args.out, "radiomap")
    db_dir = os.path.join(args.out, "radiodb")
    os.makedirs(map_dir, exist_ok=True)
    os.makedirs(db_dir, exist_ok=True)

    star, N, n_ok, _ = write_star(st, set_h)
    geo, ngeo = write_geo(open_bin(geo_path), st["uuids"], set_h)
    world = open_bin(world_path)
    if world[:4] != b"RWLD":
        raise SystemExit("bad world.bin")
    neigh = write_neigh(st, set_h)

    open(os.path.join(map_dir, "star.bin"), "wb").write(star)
    open(os.path.join(map_dir, "geo.bin"), "wb").write(geo)
    open(os.path.join(map_dir, "world.bin"), "wb").write(world)
    open(os.path.join(map_dir, "neigh.bin"), "wb").write(neigh)
    if seed_path:
        seed = open_bin(seed_path)
        if seed[:4] != b"RMSP":
            raise SystemExit("bad sound_seed.bin")
        open(os.path.join(map_dir, "sound.bin"), "wb").write(seed)

    rows, skipped = rows_for_search(st)
    print("search rows %d (skipped %d without a usable URL)" % (len(rows), skipped), file=sys.stderr)
    stats = build(rows, db_dir, int(time.time()), keep_all_uuids=True, set_hash=set_h)

    # sanity: every star UUID with a URL is in search.bin
    search = open(os.path.join(db_dir, "search.bin"), "rb").read()
    n_s = struct.unpack_from("<I", search, 12)[0]
    off_u = struct.unpack_from("<I", search, 64)[0]
    su = search[off_u : off_u + n_s * 16]
    have = {su[i * 16 : (i + 1) * 16] for i in range(n_s)}
    missing = sum(1 for u in ubytes if u not in have)
    print("search.bin covers %d / %d map UUIDs (%d missing)" % (n_s, len(ubytes), missing), file=sys.stderr)

    def sz(path):
        return os.path.getsize(path)

    print("set_hash  %08x" % set_h)
    print("star.bin  %d stations (%d with uuid), %d bytes" % (N, n_ok, sz(os.path.join(map_dir, "star.bin"))))
    print("geo.bin   %d located stations, %d bytes" % (ngeo, sz(os.path.join(map_dir, "geo.bin"))))
    print("world.bin %d bytes" % sz(os.path.join(map_dir, "world.bin")))
    print("neigh.bin %d bytes (K=%d)" % (sz(os.path.join(map_dir, "neigh.bin")), K_NEIGH))
    if seed_path:
        print("sound.bin %d bytes (seed profiles)" % sz(os.path.join(map_dir, "sound.bin")))
    print("search.bin %d stations, %d bytes" % (stats["stations"], stats["search_bytes"]))
    print("urls.bin   %d bytes" % stats["urls_bytes"])
    print("copy:")
    print("  %s/*  ->  /sdcard/radiomap/" % os.path.abspath(map_dir))
    print("  %s/{search.bin,urls.bin}  ->  /sdcard/radiodb/" % os.path.abspath(db_dir))
    if missing:
        print("warning: %d map UUIDs are not in search.bin (no usable stream URL)" % missing, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
