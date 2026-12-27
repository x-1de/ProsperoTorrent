#!/usr/bin/env python3
"""Compares download speeds of two builds over simulated internet links.

  speed.py SEEDER_DIR PROGRAM [PROGRAM ...]      (with /tmp in memory: the disk must not matter)

Peers are reached through a relay that adds a 60 ms round trip and a speed limit per peer.
The numbers compare builds on this PC; they say nothing about the speed on a console.
"""
import asyncio, http.server, multiprocessing, os, random, shutil, socket, struct, sys, tempfile, threading, time, urllib.parse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import integration as it

MB, DELAY = 1 << 20, .03
#            name                 peers  bytes/s per peer  content, MB  processes
SCENARIOS = {"many slow peers":  (150, 100 * 1024, 900, 3),
             "few fast peers":   (8, 4 * MB, 700, 4),
             "very fast peers":  (8, 16 * MB, 1500, 8)}
SECONDS = 36  # shorter runs hid a slowdown that began after 15 seconds


async def pipe(reader, writer, rate, patch):
    """Delays and limits one direction. The first 68 bytes are the handshake: `patch` replaces the peer id."""
    q, clock = asyncio.Queue(64 if rate else 0), time.monotonic()
    async def send():
        while (item := await q.get()) is not None:
            due, data = item
            if (wait := due - time.monotonic()) > 0: await asyncio.sleep(wait)
            writer.write(data); await writer.drain()
        writer.close()
    task = asyncio.create_task(send())
    try:
        if patch:
            hs = await reader.readexactly(68)
            await q.put((time.monotonic() + DELAY, hs[:48] + patch))
        while data := await reader.read(32768):
            now = time.monotonic()
            if rate:
                clock = max(clock, now - .05) + len(data) / rate
                if clock > now: await asyncio.sleep(clock - now)
            await q.put((time.monotonic() + DELAY, data))
    except (OSError, asyncio.IncompleteReadError): pass
    await q.put(None)
    try: await task
    except OSError: pass


def relay(hosts, port, target, rate):
    async def main():
        def handler(host):
            pid = b"-LT2130-" + host.encode().rjust(12, b"0")
            async def client(r, w):
                try: sr, sw = await asyncio.open_connection("127.0.0.1", target, local_addr=(host, 0))
                except OSError: w.close(); return
                await asyncio.gather(pipe(r, sw, 0, None), pipe(sr, w, rate, pid))
            return client
        servers = [await asyncio.start_server(handler(h), h, port) for h in hosts]
        await asyncio.gather(*(s.serve_forever() for s in servers))
    asyncio.run(main())


def tracker(port, hosts, peer_port):
    peers = b"".join(socket.inet_aton(h) + struct.pack(">H", peer_port) for h in hosts)
    body = b"d8:completei%de10:incompletei0e8:intervali30e12:min intervali30e5:peers%d:" % (len(hosts), len(peers)) + peers + b"e"
    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self): self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
        def log_message(self, *a): pass
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def measure(program, name, port, usb=False):
    count, rate, size, procs = SCENARIOS[name]
    hosts = ["127.0.%d.%d" % (1 + i // 200, 1 + i % 200) for i in range(count)]
    d = tempfile.mkdtemp(prefix="ptspeed-")
    os.makedirs(d + "/bin"); shutil.copy(program, d + "/bin/prosperotorrent"); shutil.copy(it.BUILD + "/test_seeder", d + "/bin/test_seeder")
    with open(d + "/data.bin", "wb") as f:
        block = random.randbytes(MB - 1)  # the odd length makes every piece different
        for _ in range(size): f.write(block)
    os.sync()
    seeder = it.Seeder(d + "/data.bin", port + 2000)
    relays = [multiprocessing.Process(target=relay, args=(hosts[i::procs], port + 3000, port + 2000, rate), daemon=True) for i in range(procs)]
    for r in relays: r.start()
    srv = tracker(port + 4000, hosts, port + 3000)
    build, it.BUILD = it.BUILD, d + "/bin"
    a = it.App(port, settings={"encryption": "disabled", "downloadStorage": "usb0" if usb else "internal"}, env={"PT_FAKE_USB_FS": "exFAT"} if usb else None)
    it.BUILD = build
    try:
        if usb: os.makedirs(a.home + "/usb0", exist_ok=True); a.post("/api/settings", {"downloadStorage": "usb0"})
        uri = seeder.magnet.split("&x.pe=")[0] + "&tr=" + urllib.parse.quote("http://127.0.0.1:%d/announce" % (port + 4000), "")
        tid = a.post("/api/torrents/magnet", {"uri": uri})["id"]
        a.wait(tid, lambda t: t["state"] == "select")
        time.sleep(4)  # somebody choosing the files
        a.post("/api/torrents/%s/start" % tid)
        t0, marks, peers = time.monotonic(), [], 0
        while time.monotonic() - t0 < SECONDS:
            t = a.torrent(tid)
            marks.append((time.monotonic() - t0, t["done"])); peers = max(peers, t["seeds"])
            if os.environ.get("PT_TRACE") and len(marks) % 6 == 0: print("%s %5.1f s %6.1f MB %5.1f MB/s %d peers" % (os.path.basename(program), *marks[-1][:1], t["done"] / MB, t["downloadRate"] / MB, t["seeds"]), flush=True)
            if t["wanted"] and t["done"] == t["wanted"]: break
            time.sleep(.25)
        at = lambda s: next((x for x in marks if x[0] >= s), marks[-1])
        (ta, da), (tb, db) = at(8), marks[-1]
        first, steady = next((x[0] for x in marks if x[1]), float("nan")), (db - da) / MB / (tb - ta) if tb - ta > 1 else float("nan")
        mem = next(int(l.split()[1]) / 1024 for l in open("/proc/%d/status" % a.p.pid) if l.startswith("VmHWM"))
        return first, steady, db / MB / tb, peers, mem
    finally:
        a.close(); seeder.stop(); srv.shutdown()
        for r in relays: r.terminate()
        shutil.rmtree(d, ignore_errors=True)


def run(q, *job): q.put((job, measure(*job)))


if __name__ == "__main__":
    it.BUILD, programs = sys.argv[1], sys.argv[2:]
    print("%-18s %-10s %12s %16s %14s %6s %8s" % ("", "", "first data", "after 8 s, MB/s", "average, MB/s", "peers", "memory"))
    for name in SCENARIOS:
        jobs, q, results = [(p, name, 23000 + 100 * i, usb) for i, (p, usb) in enumerate([(p, False) for p in programs] + [(programs[-1], True)])], multiprocessing.Queue(), {}
        together = name != "very fast peers"  # that one needs the whole PC
        ps = []
        for j in jobs:
            p = multiprocessing.Process(target=run, args=(q, *j)); p.start(); ps.append(p)
            if not together: r = q.get(timeout=90); results[r[0]] = r[1]; p.join()
        while len(results) < len(jobs): r = q.get(timeout=90); results[r[0]] = r[1]
        for p in ps: p.join()
        for j in jobs:
            print("%-18s %-10s %10.1f s %16.1f %14.1f %6d %5.0f MB" % (name, os.path.basename(j[0]) + (" USB" if j[3] else ""), *results[j]), flush=True)
