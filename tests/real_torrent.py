#!/usr/bin/env python3
"""Downloads freely distributable Linux images from the internet through the real program.

  real_torrent.py BUILD_DIR debian [--seconds N]   whole netinst image, compared with SHA256SUMS
                                                   (Debian's torrents also carry an HTTPS web seed)
  real_torrent.py BUILD_DIR ubuntu [--seconds N]   public swarm only: HTTPS tracker and real peers;
                                                   every received piece is re-read and hash-checked
  real_torrent.py BUILD_DIR magnet [--seconds N]   the same Ubuntu torrent, metadata from peers
"""
import hashlib, os, re, sys, time, urllib.parse, urllib.request
import integration as it

it.BUILD, mode = os.path.abspath(sys.argv[1]), sys.argv[2]
limit = int(sys.argv[sys.argv.index("--seconds") + 1]) if "--seconds" in sys.argv else 300
get = lambda u: urllib.request.urlopen(u, timeout=30).read()
if mode == "debian":
    base, tdir, pat = "https://cdimage.debian.org/debian-cd/current/amd64/iso-cd/", "https://cdimage.debian.org/debian-cd/current/amd64/bt-cd/", r'"(debian-[\d.]+-amd64-netinst\.iso)\.torrent"'
else:
    base = tdir = "https://releases.ubuntu.com/26.04/"
    pat = r'"(ubuntu-[\d.]+-live-server-amd64\.iso)\.torrent"'
name = re.search(pat, get(tdir).decode()).group(1)
want = re.search(r"([0-9a-f]{64}) [ *]" + re.escape(name), get(base + "SHA256SUMS").decode()).group(1)
data = get(tdir + name + ".torrent")


def end(p):
    if data[p:p + 1] in b"ld":
        p += 1
        while data[p:p + 1] != b"e": p = end(p)
        return p + 1
    if data[p:p + 1] == b"i": return data.index(b"e", p) + 1
    c = data.index(b":", p)
    return c + 1 + int(data[p:c])


a = it.App({"debian": 22900, "ubuntu": 22930, "magnet": 22960}[mode], fake_free=False, settings={"dht": True})
t0, rc = time.time(), 1
try:
    if mode == "magnet":
        i = data.index(b"4:info") + 6
        n = data.index(b":")  # d8:announce<len>:<url>
        tracker = re.match(rb"d8:announce(\d+):", data)
        url = data[tracker.end():tracker.end() + int(tracker.group(1))].decode()
        tid = a.post("/api/torrents/magnet", {"uri": "magnet:?xt=urn:btih:" + hashlib.sha1(data[i:end(i)]).hexdigest() + "&tr=" + urllib.parse.quote(url, "")})["id"]
        a.wait(tid, lambda t: t["state"] == "select", limit)
        files = [(f["path"], f["size"]) for f in a.get("/api/torrents/" + tid)["files"]]
        print("magnet: metadata from peers after %.0f s: %s" % (time.time() - t0, files))
        rc = 0 if files[0][0] == name else 1
    else:
        tid = a.post("/api/torrents/file", raw=data)["id"]
        a.post("/api/torrents/%s/start" % tid)
        best = 0
        while time.time() - t0 < limit:
            t = a.torrent(tid)
            best = max(best, t["seeds"] + t["peers"])
            if t["done"] == t["wanted"] > 0: break
            time.sleep(1)
        d = a.get("/api/torrents/" + tid)
        print("%s: %d of %d bytes in %.0f s; swarm %s seeds, up to %d connected; memory %s" % (name, t["done"], t["wanted"], time.time() - t0, t["swarmSeeds"], best, a.get("/api/diagnostics").get("memory")))
        print("clients:", sorted({p["client"] for p in d["peerList"]}))
        if t["done"] == t["wanted"] > 0:
            got = it.sha(a.home + "/downloads/" + name)
            print("SHA-256", got, "matches SHA256SUMS" if got == want else "DIFFERS from " + want)
            rc = 0 if got == want else 1
        elif mode == "ubuntu" and t["done"] > 32 << 20:
            a.post("/api/torrents/%s/pause" % tid)
            a.wait(tid, lambda t: t["state"] == "paused")
            x = a.torrent(tid)["done"]
            a.post("/api/torrents/%s/recheck" % tid)
            time.sleep(1)
            y = a.wait(tid, lambda t: t["state"] == "paused", 120)["done"]
            print("time limit reached; %d bytes before and %d after re-reading the disk" % (x, y))
            rc = 0 if y >= x - (4 << 20) else 1
finally:
    if rc: print(a.output()[-2500:])
    a.close()
sys.exit(rc)
