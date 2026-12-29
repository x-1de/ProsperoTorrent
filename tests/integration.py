#!/usr/bin/env python3
"""End-to-end tests against the real program and a real libtorrent seeder.

  integration.py BUILD_DIR [--elf PS5.elf] [TestClass ...]

Every class uses its own ports and folders, so classes can run at the same time.
"""
import hashlib, http.client, http.server, json, os, random, shutil, signal, socket, stat, struct, subprocess, sys, tempfile, threading, time, unittest, urllib.parse, zipfile

BUILD = ELF = None
MB = 1 << 20


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect(("192.0.2.1", 9))
    return s.getsockname()[0]


class App:
    def __init__(self, port, home=None, fake_free=True, settings=None, env=None):
        self.port, self.home = port, home or tempfile.mkdtemp(prefix="ptit-")
        self.free = os.path.join(self.home, "free")
        self.env = dict(os.environ, PT_HOME=self.home, PT_NO_BROWSER="1", **(env or {}))
        if fake_free:
            self.env["PT_FAKE_FREE_FILE"] = self.free
            self.set_free(100 << 30)
        os.makedirs(self.home + "/state", exist_ok=True)
        base = {"webPort": port, "torrentPort": port + 1000, "dht": False, "lsd": False}
        base.update(settings or {})
        if not os.path.exists(self.home + "/state/settings.json"):
            json.dump(base, open(self.home + "/state/settings.json", "w"))
        self.cookie = self.csrf = None
        self.start()

    def set_free(self, n):
        with open(self.free + ".n", "w") as f: f.write(str(n))
        os.replace(self.free + ".n", self.free)

    def start(self):
        self.out = open(self.home + "/out.txt", "a+")
        self.p = subprocess.Popen([BUILD + "/prosperotorrent"], env=self.env, stdout=self.out, stderr=self.out)
        for _ in range(100):
            try:
                if self.raw("GET", "/api/ping")[0] == 200: break
            except OSError: time.sleep(.1)
        else: raise RuntimeError("no start: " + self.output())
        s, h, _ = self.raw("POST", "/api/auth/local", b"{}", {"Origin": self.origin()})
        assert s == 200, (s, self.output())
        self.cookie = h["Set-Cookie"].split(";")[0]
        self.csrf = self.get("/api/session")["csrf"]

    def output(self): return open(self.home + "/out.txt").read()
    def origin(self, host="127.0.0.1"): return "http://%s:%d" % (host, self.port)

    def raw(self, method, path, body=None, headers=None, host="127.0.0.1"):
        c = http.client.HTTPConnection(host, self.port, timeout=20)
        c.request(method, path, body, headers or {})
        r = c.getresponse()
        data = r.read()
        c.close()
        return r.status, r.headers, data

    def get(self, path, ok=True):
        s, _, d = self.raw("GET", path, None, {"Cookie": self.cookie})
        if ok: assert s == 200, (path, s, d)
        return json.loads(d)

    def post(self, path, data=None, raw=None, want=200):
        h = {"Cookie": self.cookie, "Origin": self.origin(), "X-PT-CSRF": self.csrf, "Content-Type": "application/octet-stream" if raw is not None else "application/json"}
        s, _, d = self.raw("POST", path, raw if raw is not None else json.dumps(data or {}), h)
        j = json.loads(d)
        assert s == 200 if want == 200 else j.get("error") == want, (path, data, s, d)
        return j

    def torrent(self, tid): return next(t for t in self.get("/api/overview")["torrents"] if t["id"] == tid)

    def wait(self, tid, cond, timeout=40):
        end = time.time() + timeout
        while time.time() < end:
            t = self.torrent(tid)
            if cond(t): return t
            time.sleep(.25)
        raise AssertionError("timeout, last: %s\n%s" % (t, self.output()[-3000:]))

    def stop(self, sig=signal.SIGTERM):
        if self.p.poll() is None:
            self.p.send_signal(sig)
            self.p.wait(25)
        return self.p.returncode

    def close(self):
        self.stop(signal.SIGKILL)
        self.out.close()
        shutil.rmtree(self.home, ignore_errors=True)


class Seeder:
    def __init__(self, path, port, *args):
        self.path, self.port, self.args = path, port, args
        self.torrent = path + ".torrent"
        self.start()

    def start(self):
        self.p = subprocess.Popen([BUILD + "/test_seeder", self.path, self.torrent, str(self.port), *map(str, self.args)], stdout=subprocess.PIPE, text=True)
        self.magnet = self.p.stdout.readline().strip()

    def stop(self):
        self.p.kill(); self.p.wait(); self.p.stdout.close()


class Tracker:
    """Minimal HTTP tracker (BEP 3 and 23) that always answers with the seeder's address."""
    def __init__(self, port, peer_port):
        events = self.events = []
        class H(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                q = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
                events.append(q.get("event", [""])[0])
                peer = socket.inet_aton("127.0.0.1") + struct.pack(">H", peer_port)
                body = b"d8:completei1e10:incompletei0e8:intervali10e12:min intervali10e5:peers6:" + peer + b"e"
                self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
            def log_message(self, *a): pass
        self.srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), H)
        self.url = "http://127.0.0.1:%d/announce" % port
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def close(self): self.srv.shutdown(); self.srv.server_close()


def sha(path): return hashlib.sha256(open(path, "rb").read()).hexdigest()


class Case(unittest.TestCase):
    PORT = 0

    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="ptsrc-")
        self.addCleanup(shutil.rmtree, self.dir, True)

    def app(self, n=0, **kw):
        a = App(self.PORT + n, **kw)
        self.addCleanup(a.close)
        return a

    def content(self, name="Test Content", files=(("a.bin", 6), ("sub/b.bin", 3), ("c.txt", 1))):
        root = os.path.join(self.dir, name)
        for f, mb in files:
            p = os.path.join(root, f)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as out:
                for _ in range(mb): out.write(random.randbytes(MB))
        return root

    def seeder(self, path, *args, n=0):
        s = Seeder(path, self.PORT + 2000 + n, *args)
        self.addCleanup(s.stop)
        return s

    def tracker(self):
        t = Tracker(self.PORT + 3000, self.PORT + 2000)
        self.addCleanup(t.close)
        return t

    def add(self, app, seeder, tracker=None):
        """Adds the torrent by magnet: the seeder's address comes from the tracker or the link itself."""
        uri = seeder.magnet if not tracker else seeder.magnet.split("&x.pe=")[0] + "&tr=" + urllib.parse.quote(tracker.url, "")
        tid = app.post("/api/torrents/magnet", {"uri": uri})["id"]
        app.wait(tid, lambda t: t["state"] == "select")
        return tid


class Security(Case):
    PORT = 21100

    def test_web(self):
        a, ip = self.app(), lan_ip()
        self.assertFalse(ip.startswith("127."))
        O = {"Origin": a.origin()}
        S = dict(O, Cookie=a.cookie)
        code = lambda *x, **k: (lambda r: (r[0], json.loads(r[2]).get("error")))(a.raw(*x, **k))
        with self.subTest("login is required"):
            for p in ("/api/overview", "/api/files?storage=internal&path=", "/api/settings", "/api/diagnostics", "/api/diagnostics/export", "/api/installer", "/api/auth/devices", "/api/nothing"):
                self.assertEqual(code("GET", p), (401, "login_required"), p)
            self.assertEqual(code("POST", "/api/system/quit", b"{}", O), (401, "login_required"))
            self.assertEqual(code("GET", "/api/overview", None, {"Cookie": "pt_session=" + "0" * 64})[0], 401)
        with self.subTest("CSRF"):
            self.assertEqual(code("POST", "/api/system/quit", b"{}", S), (403, "bad_csrf"))
            self.assertEqual(code("POST", "/api/system/quit", b"{}", {"Cookie": a.cookie, "X-PT-CSRF": a.csrf}), (403, "bad_origin"))
            for bad in ("http://evil.example", "null", "http://127.0.0.1:8080"):
                self.assertEqual(code("POST", "/api/system/quit", b"{}", dict(S, Origin=bad, **{"X-PT-CSRF": a.csrf})), (403, "bad_origin"))
                self.assertEqual(code("POST", "/api/auth/local", b"{}", {"Origin": bad}), (403, "bad_origin"))
        with self.subTest("DNS rebinding"):
            self.assertEqual(code("GET", "/api/session", None, {"Host": "evil.example:%d" % a.port}), (421, "bad_host"))
        with self.subTest("methods"):
            for m in ("PUT", "DELETE", "OPTIONS", "PATCH"): self.assertEqual(a.raw(m, "/api/overview", None, S)[0], 405)
        with self.subTest("remote device must pair"):
            L = {"Origin": a.origin(ip)}
            self.assertEqual(code("POST", "/api/auth/local", b"{}", L, host=ip), (403, "not_local_screen"))
            pair = lambda c: a.raw("POST", "/api/auth/pair", json.dumps({"code": c, "device": "<img src=x onerror=alert(1)>"}), L, host=ip)
            good = a.get("/api/auth/devices")["code"]
            self.assertEqual(pair("00000000" if good != "00000000" else "1")[0], 403)
            s, h, _ = pair(good)
            self.assertEqual(s, 200)
            for part in ("HttpOnly", "SameSite=Strict"): self.assertIn(part, h["Set-Cookie"])
            self.assertEqual(a.raw("GET", "/api/overview", None, {"Cookie": h["Set-Cookie"].split(";")[0]}, host=ip)[0], 200)
            self.assertEqual(pair(good)[0], 403)
            for _ in range(5): last = pair("1")
            self.assertEqual(last[0], 429)
            self.assertIn("Retry-After", last[1])
            self.assertEqual(pair(a.get("/api/auth/devices")["code"])[0], 429)
        with self.subTest("headers and static files"):
            s, h, d = a.raw("GET", "/")
            self.assertEqual(s, 200)
            self.assertIn("default-src 'none'", h["Content-Security-Policy"])
            self.assertNotIn("unsafe", h["Content-Security-Policy"])
            self.assertEqual((h["X-Frame-Options"], h["X-Content-Type-Options"]), ("DENY", "nosniff"))
            for p in ("/", "/app.js", "/style.css", "/navigation.js", "/i18n.js"):
                text = a.raw("GET", p)[2].decode()
                for bad in ("innerHTML", "outerHTML", "insertAdjacentHTML", "document.write", "eval(", "https://", "//cdn"): self.assertNotIn(bad, text, p)
            for p in ("/../state/settings.json", "/%2e%2e/state/settings.json", "/state/settings.json", "/app.js/../../etc/passwd"): self.assertIn(a.raw("GET", p)[0], (400, 404))
        with self.subTest("path traversal"):
            os.symlink("/etc", a.home + "/downloads/link") if os.path.isdir(a.home + "/downloads") else (os.makedirs(a.home + "/downloads"), os.symlink("/etc", a.home + "/downloads/link"))
            for p in ("../state", "..", "/etc", "a/../../state", "%2e%2e/state", "link", "link/passwd", "a%00b", "a%5c..%5cb"):
                j = a.get("/api/files?storage=internal&path=" + p, ok=False)
                self.assertIn(j.get("error"), ("bad_path", "symlink"), p)
            self.assertEqual(a.get("/api/files?storage=../../etc&path=", ok=False)["error"], "bad_storage")
            a.post("/api/files/delete", {"storage": "internal", "path": ""}, want="bad_path")
            a.post("/api/files/delete", {"storage": "internal", "path": "../state"}, want="bad_path")
            a.post("/api/files/mkdir", {"storage": "internal", "path": "ok"})
            a.post("/api/files/rename", {"storage": "internal", "path": "ok", "name": "../../x"}, want="bad_path")
            a.post("/api/torrents/from-storage", {"storage": "internal", "path": "link/passwd"}, want="symlink")
            a.post("/api/installer/inspect", {"storage": "internal", "path": "../state/settings.json"}, want="bad_path")
        with self.subTest("hostile bodies"):
            H = dict(S, **{"X-PT-CSRF": a.csrf})
            self.assertEqual(a.raw("POST", "/api/settings", b"[" * 100000, H)[0], 400)
            self.assertEqual(a.raw("POST", "/api/settings", b"{\"a\":" * 5000, H)[0], 400)
            self.assertEqual(a.raw("POST", "/api/settings", b"not json", H)[0], 400)
            self.assertEqual(a.raw("POST", "/api/settings", b" " * (2 * MB), H)[0], 413)
            try: self.assertEqual(a.raw("POST", "/api/torrents/file", b"d" * (12 * MB), dict(H, **{"Content-Type": "application/octet-stream"}))[0], 413)
            except (BrokenPipeError, ConnectionResetError): pass  # refused before the body was read
        with self.subTest("export has no secrets"):
            a.post("/api/torrents/magnet", {"uri": "magnet:?xt=urn:btih:" + "ab" * 20 + "&dn=x&tr=http://tracker.example/PASSKEY123/announce"})
            time.sleep(1.5)
            text = a.raw("GET", "/api/diagnostics/export", None, S)[2].decode()
            for bad in (a.cookie.split("=")[1], a.csrf, "PASSKEY123", "ab" * 20, a.get("/api/auth/devices")["code"]): self.assertNotIn(bad, text)
            self.assertIn("ProsperoTorrent", text)
        with self.subTest("LAN access can be turned off"):
            a.post("/api/settings", {"lanAccess": False})
            self.assertEqual(json.loads(a.raw("GET", "/api/ping", host=ip)[2])["error"], "lan_disabled")
        self.assertIsNone(a.p.poll())


class Lifecycle(Case):
    PORT = 21200

    def test_download_pause_restart_verify(self):
        src = self.content()
        s, a, tr = self.seeder(src, "--limit", 1500000), self.app(), self.tracker()
        tid = self.add(a, s, tr)
        d = a.get("/api/torrents/" + tid)
        names = [f["path"] for f in d["files"]]
        self.assertEqual(sorted(names), ["Test Content/a.bin", "Test Content/c.txt", "Test Content/sub/b.bin"])
        self.assertEqual(sum(f["done"] for f in d["files"]), 0)
        a.post("/api/torrents/%s/start" % tid, {"priorities": [0, 0, 0]}, want="nothing_selected")
        a.post("/api/torrents/%s/start" % tid, {"priorities": [4]}, want="bad_selection")
        a.post("/api/torrents/%s/start" % tid, {"priorities": [0 if n.endswith("c.txt") else 4 for n in names]})
        t = a.wait(tid, lambda t: t["done"] > 2 * MB and t["downloadRate"] > 0)
        self.assertEqual((t["state"], t["wanted"], t["seeds"]), ("downloading", 9 * MB, 1))
        self.assertGreater(t["downloadRate"], 0)
        self.assertEqual(t["swarmSeeds"], 1)
        trackers = lambda: [(x["host"], x["ok"]) for x in a.get("/api/torrents/" + tid)["trackers"]]
        for _ in range(30):  # known peers are used before the tracker has answered again
            if trackers()[0][1]: break
            time.sleep(.1)
        self.assertEqual(trackers(), [("http://127.0.0.1:%d" % (self.PORT + 3000), True)])
        self.assertEqual(tr.events, ["started", "stopped", "started"])  # never "paused": it means that nothing is wanted
        a.post("/api/torrents/%s/pause" % tid)
        a.wait(tid, lambda t: t["state"] == "paused" and t["downloadRate"] == 0)
        time.sleep(1)
        x = a.torrent(tid)["done"]
        time.sleep(2)
        self.assertEqual(a.torrent(tid)["done"], x)
        self.assertEqual(a.stop(), 0)
        a.start()
        t = a.wait(tid, lambda t: t["state"] == "paused")
        self.assertGreaterEqual(t["done"], x)
        self.assertFalse(a.get("/api/diagnostics")["previousUnclean"])
        a.post("/api/torrents/%s/resume" % tid)
        a.wait(tid, lambda t: t["wanted"] and t["done"] == t["wanted"], 60)
        for f in ("a.bin", "sub/b.bin"): self.assertEqual(sha(src + "/" + f), sha(a.home + "/downloads/Test Content/" + f))
        self.assertFalse(os.path.exists(a.home + "/downloads/Test Content/c.txt"))
        # a damaged file is found by verification and repaired from the swarm
        s.stop()
        a.post("/api/torrents/%s/pause" % tid)
        with open(a.home + "/downloads/Test Content/a.bin", "r+b") as f: f.seek(100000); f.write(b"damage")
        a.post("/api/torrents/%s/recheck" % tid)
        a.wait(tid, lambda t: t["state"] == "paused" and t["done"] == t["wanted"] - 65536)
        a.post("/api/files/delete", {"storage": "internal", "path": "Test Content/a.bin"}, want="in_use")
        a.post("/api/torrents/%s/remove" % tid, {"deleteFiles": True})
        for _ in range(40):
            if not os.path.exists(a.home + "/downloads/Test Content"): break
            time.sleep(.1)
        self.assertFalse(os.path.exists(a.home + "/downloads/Test Content"))
        self.assertEqual(a.get("/api/overview")["torrents"], [])


class Limits(Case):
    PORT = 21250

    def test_speed_limit_and_queue(self):
        a = self.app(settings={"downloadLimitKib": 1024, "maxActiveDownloads": 1})
        ids = []
        for n in range(2):
            s = Seeder(self.content("T%d" % n, (("a.bin", 6),)), self.PORT + 2000 + n)
            self.addCleanup(s.stop)
            ids.append(self.add(a, s))
        for i in ids: a.post("/api/torrents/%s/start" % i)
        a.wait(ids[0], lambda t: t["done"] > MB // 2)
        self.assertEqual(a.torrent(ids[1])["state"], "queued")
        x, t0 = a.torrent(ids[0])["done"], time.time()
        time.sleep(3)
        rate = (a.torrent(ids[0])["done"] - x) / (time.time() - t0)
        self.assertLess(rate, 1.35 * MB)
        self.assertGreater(rate, 0.4 * MB)
        a.post("/api/settings", {"downloadLimitKib": 0, "maxActiveDownloads": 2})
        for i in ids: a.wait(i, lambda t: t["wanted"] and t["done"] == t["wanted"], 40)


class Power(Case):
    PORT = 21300

    def test_kill_and_recover(self):
        src = self.content(files=(("a.bin", 8),))
        s, a = self.seeder(src, "--limit", 2000000), self.app()
        tid = self.add(a, s)
        a.post("/api/torrents/%s/start" % tid)
        a.wait(tid, lambda t: t["done"] > 2 * MB)
        a.stop(signal.SIGKILL)
        a.start()
        self.assertTrue(a.get("/api/diagnostics")["previousUnclean"])
        self.assertNotIn("completed Test Content", a.output())
        a.wait(tid, lambda t: t["state"] in ("downloading", "seeding") and t["done"] > MB, 30)
        a.wait(tid, lambda t: t["wanted"] and t["done"] == t["wanted"], 80)
        self.assertEqual(sha(src + "/a.bin"), sha(a.home + "/downloads/Test Content/a.bin"))
        self.assertEqual(a.output().count("completed Test Content"), 1)

    def test_kill_right_after_the_start(self):
        a = self.app(1)
        s = self.seeder(self.content(files=(("a.bin", 4), ("b.bin", 4))), "--limit", 1000000, n=1)
        tid = self.add(a, s)
        n = 0
        for delay in (0, .02, .1, .4):
            a.post("/api/torrents/%s/start" % tid, {"priorities": [0, 4]})
            time.sleep(delay)
            a.stop(signal.SIGKILL)
            a.start()
            t = a.wait(tid, lambda t: t["state"] not in ("loading", "checking", "queued"))
            if t["state"] != "select":  # then the selection has to be the chosen one
                a.wait(tid, lambda t: t["wanted"] == 4 * MB)
                break
            n += 1
        self.assertLess(n, 4)
        a.wait(tid, lambda t: t["wanted"] and t["done"] == t["wanted"], 60)


class Disk(Case):
    PORT = 21400

    def test_full_disk(self):
        src = self.content()
        s, a = self.seeder(src, "--limit", 1000000), self.app(settings={"reserveMb": 1024})
        tid = self.add(a, s)
        a.set_free((1024 + 9) * MB)
        j = a.post("/api/torrents/%s/start" % tid, want="not_enough_space")
        self.assertEqual((j["details"]["needed"], j["details"]["available"]), (10 * MB, 9 * MB))
        a.set_free(20 << 30)
        a.post("/api/torrents/%s/start" % tid)
        a.wait(tid, lambda t: t["done"] > MB)
        a.set_free(300 * MB)
        t = a.wait(tid, lambda t: t["state"] == "error")
        self.assertEqual(t["problem"], "disk_full")
        a.post("/api/torrents/%s/resume" % tid, want="not_enough_space")
        a.set_free(20 << 30)
        a.post("/api/torrents/%s/resume" % tid)
        a.wait(tid, lambda t: t["wanted"] and t["done"] == t["wanted"], 40)


class Network(Case):
    PORT = 21500

    def test_connection_loss(self):
        src = self.content(files=(("a.bin", 8),))
        s, a = self.seeder(src, "--limit", 1500000), self.app()
        tid = self.add(a, s, self.tracker())
        a.post("/api/torrents/%s/start" % tid)
        a.wait(tid, lambda t: t["done"] > MB)
        s.stop()
        # a peer over uTP (UDP) vanishes silently, so the averaged rate fades instead of dropping to 0
        t = a.wait(tid, lambda t: t["downloadRate"] < 10000)
        self.assertEqual((t["state"], t["problem"]), ("downloading", ""))
        kept = t["done"]
        os.kill(a.p.pid, signal.SIGCONT)  # what the PS5 sends after rest mode
        time.sleep(2)
        self.assertGreaterEqual(a.torrent(tid)["done"], kept)
        s.start()
        a.wait(tid, lambda t: t["wanted"] and t["done"] == t["wanted"], 135)  # silence is noticed after up to two minutes
        self.assertEqual(sha(src + "/a.bin"), sha(a.home + "/downloads/Test Content/a.bin"))


class BadTorrents(Case):
    PORT = 21600

    def test_corrupt_data_is_never_accepted(self):
        src = self.content(files=(("a.bin", 1),))
        s = self.seeder(src)
        s.stop()
        with open(src + "/a.bin", "r+b") as f: f.write(random.randbytes(MB))
        s = self.seeder(src, "--corrupt")
        a = self.app()
        tid = self.add(a, s)
        a.post("/api/torrents/%s/start" % tid)
        t = a.wait(tid, lambda t: t["failedBytes"] > 0)
        time.sleep(2)
        self.assertEqual(a.torrent(tid)["done"], 0)

    def test_malformed_files(self):
        a = self.app(1)
        src = self.content(files=(("a.bin", 1),))
        s = self.seeder(src, n=1)
        good = open(s.torrent, "rb").read()
        up = lambda d, want: a.post("/api/torrents/file", raw=d, want=want)
        for d in (b"", b"x", b"d", b"de", good[:-10], good[:100], b"<html>404</html>", b"d4:infod4:name1:a6:lengthi-5eee"): up(d, "bad_torrent")
        rnd, bad = random.Random(7), 0
        for _ in range(300):
            d = bytearray(good)
            for _ in range(rnd.randint(1, 6)): d[rnd.randrange(len(d))] = rnd.randrange(256)
            st, _, body = a.raw("POST", "/api/torrents/file", bytes(d), {"Cookie": a.cookie, "Origin": a.origin(), "X-PT-CSRF": a.csrf, "Content-Type": "application/octet-stream"})
            self.assertIn(st, (200, 400, 409))
            if st == 200: a.post("/api/torrents/%s/remove" % json.loads(body)["id"])
            else: bad += 1
        self.assertGreater(bad, 30)
        # names that try to leave the folder are neutralized
        info = b"d5:filesld6:lengthi16384e4:pathl2:..2:..4:evileee4:name5:../up12:piece lengthi16384e6:pieces20:" + b"x" * 20 + b"e"
        tid = up(b"d4:info" + info + b"e", 200)["id"]
        for f in a.get("/api/torrents/" + tid)["files"]: self.assertNotIn("..", f["path"].split("/"))
        link = b"d5:filesld4:attr1:l6:lengthi0e4:pathl1:xe12:symlink pathl3:etceed6:lengthi16384e4:pathl1:yeee4:name1:n12:piece lengthi16384e6:pieces20:" + b"x" * 20 + b"e"
        up(b"d4:info" + link + b"e", "torrent_symlink")
        for m in ("", "magnet:", "magnet:?xt=urn:btih:zz", "http://x/", "magnet:?dn=x", "magnet:?" + "a" * 20000): a.post("/api/torrents/magnet", {"uri": m}, want="bad_magnet")
        self.assertIsNone(a.p.poll())
        self.assertNotIn("internal:", a.output())


class Homebrew(Case):
    PORT = 21700

    def run_job(self, a, op, data):
        a.post("/api/installer/" + op, data)
        for _ in range(200):
            j = a.get("/api/installer")
            if not j["job"]: return j
            time.sleep(.05)
        raise AssertionError("job did not end")

    def put(self, a, name, entries, comp=zipfile.ZIP_DEFLATED):
        os.makedirs(a.home + "/downloads", exist_ok=True)
        p = a.home + "/downloads/" + name
        with zipfile.ZipFile(p, "w", comp) as z:
            for n, d in entries:
                z.writestr(n, d)
        return p

    def inspect(self, a, name): return self.run_job(a, "inspect", {"storage": "internal", "path": name})

    def test_install(self):
        if not ELF: self.skipTest("needs --elf with a real PS5 payload")
        elf, a = open(ELF, "rb").read(), self.app()
        png = b"\x89PNG\r\n\x1a\n" + bytes(64)
        v1 = [("Hello/eboot.elf", elf), ("Hello/sce_sys/icon0.png", png), ("Hello/data/old.txt", "1"), ("README.txt", "outside")]
        self.put(a, "hello.zip", v1)
        j = self.inspect(a, "hello.zip")
        i = j["inspection"]
        self.assertEqual((i["kind"], i["name"], i["installable"], i["icon"], i["files"], i["conflict"]), ("websrv", "Hello", True, True, 3, "none"))
        self.assertEqual(i["sha256"], sha(a.home + "/downloads/hello.zip"))
        self.assertEqual(i["origin"], {"storage": "internal", "path": "hello.zip"})
        self.assertTrue(any(n.startswith("libkernel") for n in i["elfs"][0]["needed"]))
        self.assertEqual(a.raw("GET", "/api/installer/icon", None, {"Cookie": a.cookie})[2], png)
        a.post("/api/installer/install", {"inspection": i["id"], "name": "Hello"}, want="confirmation_required")
        a.post("/api/installer/install", {"inspection": "0" * 32, "name": "Hello", "accept": True}, want="inspection_expired")
        for n in ("../x", "PPSA12345", ".x", ""): a.post("/api/installer/install", {"inspection": i["id"], "name": n, "accept": True}, want="bad_name")
        self.assertFalse(os.path.exists(a.home + "/homebrew"))
        ok = {"inspection": i["id"], "name": "Hello", "accept": True}
        self.assertTrue(self.run_job(a, "install", ok)["result"]["ok"])
        root = a.home + "/homebrew/Hello/"
        self.assertEqual(sha(root + "eboot.elf"), hashlib.sha256(elf).hexdigest())
        self.assertEqual(stat.S_IMODE(os.stat(root + "eboot.elf").st_mode), 0o755)
        self.assertEqual(sorted(os.listdir(root)), ["data", "eboot.elf", "sce_sys"])
        # update: old files go, the user's own files stay
        open(root + "save.dat", "w").write("mine")
        self.put(a, "hello2.zip", [("Hello/eboot.elf", elf), ("Hello/new.txt", "2")])
        i = self.inspect(a, "hello2.zip")["inspection"]
        self.assertEqual(i["conflict"], "ours")
        ok["inspection"] = i["id"]
        self.assertEqual(self.run_job(a, "install", ok)["result"]["error"], "exists")
        self.assertTrue(self.run_job(a, "install", dict(ok, replace=True))["result"]["ok"])
        self.assertEqual((os.path.exists(root + "data/old.txt"), os.path.exists(root + "new.txt"), open(root + "save.dat").read()), (False, True, "mine"))
        # a file swapped after the inspection is refused
        i = self.inspect(a, "hello.zip")["inspection"]
        self.put(a, "hello.zip", v1 + [("Hello/extra", "x")])
        self.assertEqual(self.run_job(a, "install", {"inspection": i["id"], "name": "Other", "accept": True})["result"]["error"], "changed")
        self.assertFalse(os.path.exists(a.home + "/homebrew/Other"))
        # a folder that somebody else made is never replaced
        os.makedirs(a.home + "/homebrew/Foreign")
        i = self.inspect(a, "hello.zip")["inspection"]
        self.assertEqual(self.run_job(a, "install", {"inspection": i["id"], "name": "Foreign", "accept": True, "replace": True})["result"]["error"], "exists_foreign")
        a.post("/api/installer/uninstall", {"name": "Foreign"}, want="not_installed")
        a.set_free(1 << 30)
        self.assertEqual(self.run_job(a, "install", {"inspection": i["id"], "name": "Big", "accept": True})["result"]["error"], "not_enough_space")
        self.assertTrue(a.post("/api/installer/uninstall", {"name": "Hello"})["keptUserFiles"])
        self.assertEqual(os.listdir(root), ["save.dat"])
        self.assertFalse(os.path.exists(a.home + "/state/staging"))
        # an unpacked folder installs the same way
        a.set_free(100 << 30)
        os.makedirs(a.home + "/downloads/Loose/sce_sys")
        open(a.home + "/downloads/Loose/eboot.elf", "wb").write(elf)
        i = self.inspect(a, "Loose")["inspection"]
        self.assertTrue(self.run_job(a, "install", {"inspection": i["id"], "name": i["name"], "accept": True})["result"]["ok"])
        self.assertTrue(os.path.exists(a.home + "/homebrew/Loose/eboot.elf"))

    def test_release_package(self):
        """Our own release archive has to pass our own checks."""
        pkg = os.environ.get("PT_PACKAGE")
        if not pkg: self.skipTest("needs PT_PACKAGE")
        a = self.app(4)
        os.makedirs(a.home + "/downloads", exist_ok=True)
        shutil.copy(pkg, a.home + "/downloads/p.zip")
        i = self.inspect(a, "p.zip")["inspection"]
        self.assertEqual((i["kind"], i["name"], i["installable"], i["icon"]), ("websrv", "ProsperoTorrent", True, True))
        self.assertTrue(self.run_job(a, "install", {"inspection": i["id"], "name": i["name"], "accept": True})["result"]["ok"])
        self.assertEqual(sorted(os.listdir(a.home + "/homebrew/ProsperoTorrent")), ["LICENSE.txt", "THIRD_PARTY.txt", "eboot.elf", "homebrew.js", "sce_sys"])

    def test_hostile_archives(self):
        a = self.app(1)
        err = lambda name: self.inspect(a, name)["result"].get("error")
        for bad in ("../evil", "a/../../evil", "/etc/evil", "C:/evil", "a\\..\\evil", "a/./b"):
            z = zipfile.ZipInfo("x"); z.filename = bad
            self.put(a, "slip.zip", [(z, "x")])
            self.assertEqual(err("slip.zip"), "zip_slip", bad)
        z = zipfile.ZipInfo("link"); z.create_system = 3; z.external_attr = (stat.S_IFLNK | 0o777) << 16
        self.put(a, "link.zip", [(z, "/etc/passwd")]); self.assertEqual(err("link.zip"), "zip_link")
        self.put(a, "bomb.zip", [("z", bytes(80 * MB))]); self.assertEqual(err("bomb.zip"), "zip_bomb")
        import warnings
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")
            self.put(a, "dup.zip", [("a", "1"), ("A", "2")]); self.assertEqual(err("dup.zip"), "zip_duplicate")
            self.put(a, "dup2.zip", [("a", "1"), ("a/b", "2")]); self.assertEqual(err("dup2.zip"), "zip_duplicate")
        p = self.put(a, "ok.zip", [("f%d" % i, random.randbytes(5000)) for i in range(20)])
        self.assertEqual(self.inspect(a, "ok.zip")["inspection"]["kind"], "files")
        good = open(p, "rb").read()
        def variant(d): open(a.home + "/downloads/v.zip", "wb").write(d); return err("v.zip")
        self.assertEqual(variant(good[:3000]), "zip_damaged")
        self.assertEqual(variant(b"PK\3\4" + bytes(200)), "zip_damaged")
        d = bytearray(good); d[2000] ^= 255; self.assertEqual(variant(bytes(d)), "zip_damaged")
        d = bytearray(good); cd = d.index(b"PK\1\2"); d[cd + 8] |= 1; self.assertEqual(variant(bytes(d)), "zip_encrypted")
        # directory promises 10 bytes, data unpacks to more
        d = bytearray(good); struct.pack_into("<I", d, cd + 24, 10); self.assertEqual(variant(bytes(d)), "zip_damaged")
        rnd = random.Random(3)
        for _ in range(60):
            d = bytearray(good)
            for _ in range(4): d[rnd.randrange(cd, len(d))] = rnd.randrange(256)
            variant(bytes(d))
        self.assertIsNone(a.p.poll())
        self.assertFalse(os.path.exists("/etc/evil") or os.path.exists(a.home + "/evil") or os.path.exists(a.home + "/state/evil"))

    def test_other_content_is_only_explained(self):
        a = self.app(2)
        linux = open(BUILD + "/test_seeder", "rb").read()
        for name, entries, kind in (("g.zip", [("PPSA00001/eboot.bin", "x"), ("PPSA00001/sce_sys/param.json", "{}")], "title"), ("p.zip", [("x.pkg", "x")], "package"),
                                    ("e.zip", [("tool.elf", linux)], "payload"), ("l.zip", [("App/eboot.elf", linux)], "websrv"), ("n.zip", [("App/eboot.elf", "#!/bin/sh")], "websrv")):
            self.put(a, name, entries)
            i = self.inspect(a, name)["inspection"]
            self.assertEqual((i["kind"], i["installable"]), (kind, False), name)
            a.post("/api/installer/install", {"inspection": i["id"], "name": "X", "accept": True}, want="not_installable")
        self.assertFalse(os.path.exists(a.home + "/homebrew"))


    def test_interrupted_update(self):
        """Power loss at each point of a replacement: user files must survive."""
        a = self.app(3)
        a.stop()
        st, hb = a.home + "/state/", a.home + "/homebrew/"
        entry = {"files": ["eboot.elf", "new.txt"], "sha256": "", "source": "v2.zip", "size": 2, "installed": 1}
        def w(p, t): os.makedirs(os.path.dirname(p), exist_ok=True); open(p, "w").write(t)
        os.makedirs(hb, exist_ok=True)
        def scene(name, new):
            w(st + "installed.json", json.dumps({name: dict(entry, files=["eboot.elf", "old.txt"])}))
            w(st + "replace.json", json.dumps({"name": name, "old": ["eboot.elf", "old.txt"], "entry": entry}))
            for f in ("eboot.elf", "old.txt", "saves/s.dat"): w(st + "staging/backup/" + f, "v1")
            if new:
                for f in ("eboot.elf", "new.txt"): w(hb + name + "/" + f, "v2")
            a.start()
            tree = {os.path.relpath(os.path.join(d, f), hb + name): open(os.path.join(d, f)).read() for d, _, fs in os.walk(hb + name) for f in fs}
            self.assertFalse(os.path.exists(st + "staging") or os.path.exists(st + "replace.json"))
            a.stop()
            return tree, json.load(open(st + "installed.json"))[name]["files"]
        self.assertEqual(scene("A", False), ({"eboot.elf": "v1", "old.txt": "v1", "saves/s.dat": "v1"}, ["eboot.elf", "old.txt"]))
        self.assertEqual(scene("B", True), ({"eboot.elf": "v2", "new.txt": "v2", "saves/s.dat": "v1"}, ["eboot.elf", "new.txt"]))


class Robust(Case):
    PORT = 21800

    def test_crash_loop_and_instances(self):
        a = self.app()
        second = subprocess.run([BUILD + "/prosperotorrent"], env=a.env, capture_output=True, text=True, timeout=20)
        self.assertEqual(second.returncode, 0)
        self.assertIn("another instance is already running", second.stderr)
        self.assertIsNone(a.p.poll())
        for _ in range(3):
            a.stop(signal.SIGKILL)
            a.start()
        o = a.get("/api/overview")
        self.assertTrue(o["safeMode"] and o["totals"]["paused"])
        a.post("/api/engine/paused", {"paused": False})
        self.assertFalse(a.get("/api/overview")["totals"]["paused"])
        a.stop(signal.SIGSEGV)
        a.start()
        self.assertIn("signal 11", a.get("/api/diagnostics")["previousExit"])
        a.post("/api/system/quit")
        self.assertEqual(a.p.wait(20), 0)
        a.start()
        self.assertEqual(a.get("/api/diagnostics")["previousExit"], "requested in the interface")

    def test_damaged_state(self):
        a = self.app(1)
        tid = a.post("/api/torrents/magnet", {"uri": "magnet:?xt=urn:btih:" + "cd" * 20 + "&dn=Name"})["id"]
        time.sleep(1.5)
        a.stop()
        st = a.home + "/state/"
        self.assertTrue(os.path.exists(st + "torrents/%s.resume" % tid))
        open(st + "torrents/%s.resume" % tid, "wb").write(b"garbage")
        open(st + "torrents/" + "0" * 40 + ".json", "w").write("{")
        for f in ("session.state", "sessions.json", "installed.json", "run.json"): open(st + f, "wb").write(b"\xff\x00garbage")
        a.start()
        self.assertEqual(a.torrent(tid)["problem"], "bad_resume")
        a.post("/api/torrents/%s/remove" % tid)
        self.assertEqual(a.stop(), 0)

    def test_media_tile(self):
        d = tempfile.mkdtemp(prefix="pttile-")
        self.addCleanup(shutil.rmtree, d, True)
        a = App(self.PORT + 3, env={"PT_FAKE_TILE": d})
        self.addCleanup(a.close)
        param, state = d + "/param.json", lambda: a.get("/api/diagnostics")["tile"]["state"]
        def restart():
            self.assertEqual(a.stop(), 0)
            a.start()
        a_said = lambda text: a.output().count(text)
        def settled(want):  # the tile is added just after the page opens
            for _ in range(50):
                if state() == want: return
                time.sleep(.1)
            self.assertEqual(state(), want)
        settled("added")
        p = json.load(open(param))
        self.assertEqual((p["titleId"], p["applicationCategoryType"], p["deeplinkUri"]), ("PTOR00001", 65536, "http://127.0.0.1:%d/" % a.port))
        with self.subTest("registered once"):
            made = os.stat(param).st_ino
            restart(); time.sleep(.5)
            self.assertEqual((os.stat(param).st_ino, a_said("is now in the Media section")), (made, 1))
        with self.subTest("a deleted tile stays deleted until asked for"):
            os.remove(param)
            restart(); time.sleep(.5)
            self.assertEqual((state(), os.path.exists(param)), ("removed", False))
            a.post("/api/system/tile")
            self.assertEqual((state(), os.path.exists(param)), ("added", True))
        with self.subTest("a refusal is harmless and retried"):
            os.remove(a.home + "/state/tile.json"); os.remove(param)
            open(d + "/fail", "w").close()
            restart(); settled("failed")
            a.post("/api/system/tile", want="tile_failed")
            restart(); time.sleep(.5)
            self.assertEqual((state(), a_said("could not add itself")), ("failed", 1))
            os.remove(d + "/fail")
            restart(); settled("added")
        with self.subTest("a console that does not answer blocks nothing"):
            os.remove(a.home + "/state/tile.json"); os.remove(param)
            open(d + "/hang", "w").close()
            restart(); settled("interrupted")
            restart(); time.sleep(.5)
            self.assertEqual(state(), "interrupted")
            a.post("/api/system/tile", want="tile_timeout")
            self.assertIn("does not answer", a.get("/api/settings")["tile"]["error"])
            os.remove(d + "/hang")
            a.post("/api/system/tile")
            self.assertEqual(state(), "added")
        with self.subTest("records of older versions do not stop a new attempt"):
            for old, rev in (("pending", 1), ("failed", 1), ("added", 1), ("added", 2), ("failed", 2)):
                if os.path.exists(param): os.remove(param)
                self.assertEqual(a.stop(), 0)
                json.dump({"result": old, "port": a.port, "revision": rev}, open(a.home + "/state/tile.json", "w"))
                a.start(); settled("added")
        with self.subTest("a registration that ends the program is not repeated"):
            os.remove(a.home + "/state/tile.json"); os.remove(param)
            self.assertEqual(a.stop(), 0)
            open(d + "/crash", "w").close()
            p = subprocess.run([BUILD + "/prosperotorrent"], env=a.env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30)
            self.assertEqual(p.returncode, 139)
            a.start(); time.sleep(.5)
            self.assertEqual((state(), a.p.poll()), ("interrupted", None))

    def test_drive_without_sparse_files(self):
        """exFAT: files grow with the data. Growing them at once stops the whole console."""
        a = App(self.PORT + 4, env={"PT_FAKE_USB_FS": "exFAT"})
        self.addCleanup(a.close)
        os.makedirs(a.home + "/usb0")
        src = self.content(files=(("a.bin", 24), ("b.bin", 12)))
        s = self.seeder(src, "--limit", 4 * MB, n=4)
        a.post("/api/settings", {"downloadStorage": "usb0"})
        tid = self.add(a, s)
        a.post("/api/torrents/%s/start" % tid)
        out, checked, end = a.home + "/usb0/ProsperoTorrent/Test Content/", 0, time.time() + 90
        size = lambda f: os.path.getsize(out + f) if os.path.exists(out + f) else 0
        while time.time() < end:
            on_disk, t = size("a.bin") + size("b.bin"), a.torrent(tid)
            if t["wanted"] and t["done"] == t["wanted"]: break
            if on_disk:
                self.assertLess(on_disk, t["done"] + 10 * MB)
                checked += t["done"] < 20 * MB
            time.sleep(.1)
        self.assertGreater(checked, 10)
        self.assertTrue(a.torrent(tid)["careful"])
        for f in ("a.bin", "b.bin"):
            self.assertEqual(sha(src + "/" + f), sha(out + f))
            self.assertGreaterEqual(os.stat(out + f).st_blocks * 512, os.path.getsize(out + f))
        # and the files survive a restart and a full check
        self.assertEqual(a.stop(), 0)
        a.start()
        a.post("/api/torrents/%s/recheck" % tid)
        a.wait(tid, lambda t: t["verified"] > 0)

    def test_no_far_writes(self):
        """On exFAT one block from the end of a file would fill the whole file with zeros first."""
        a = App(self.PORT + 6, env={"PT_FAKE_USB_FS": "exFAT"})
        self.addCleanup(a.close)
        os.makedirs(a.home + "/usb0")
        a.post("/api/settings", {"downloadStorage": "usb0"})
        src = self.content(files=(("a.bin", 300),))
        s = self.seeder(src, "--limit", 40 * MB, n=6)
        tid = self.add(a, s)
        a.post("/api/torrents/%s/start" % tid)
        out, worst, end = a.home + "/usb0/ProsperoTorrent/Test Content/a.bin", 0, time.time() + 90
        while time.time() < end:
            on_disk, t = os.path.getsize(out) if os.path.exists(out) else 0, a.torrent(tid)
            worst = max(worst, on_disk - t["done"])
            if t["wanted"] and t["done"] == t["wanted"]: break
            time.sleep(.05)
        self.assertEqual(t["done"], t["wanted"])
        self.assertLess(worst, 100 * MB)  # what is requested from one fast peer and on the way to the drive
        self.assertEqual(sha(src + "/a.bin"), sha(out))

    def test_fat32_file_size(self):
        a = App(self.PORT + 5, env={"PT_FAKE_USB_FS": "FAT32"})
        self.addCleanup(a.close)
        os.makedirs(a.home + "/usb0")
        a.post("/api/settings", {"downloadStorage": "usb0"})
        piece, n = 16 << 20, 256
        info = b"d5:filesld6:lengthi1048576e4:pathl5:a.bineed6:lengthi%de4:pathl5:b.bineee4:name1:x12:piece lengthi%de6:pieces%d:" % (n * piece - MB, piece, n * 20) + b"x" * (n * 20) + b"e"
        tid = a.post("/api/torrents/file", raw=b"d4:info" + info + b"e")["id"]
        a.post("/api/torrents/%s/start" % tid)
        big = b"d6:lengthi%de4:name1:y12:piece lengthi%de6:pieces%d:" % (n * piece, piece, n * 20) + b"x" * (n * 20) + b"e"
        tid = a.post("/api/torrents/file", raw=b"d4:info" + big + b"e")["id"]
        a.post("/api/torrents/%s/start" % tid, want="file_too_big")
        a.post("/api/settings", {"downloadStorage": "internal"})
        a.post("/api/torrents/%s/remove" % tid)
        tid = a.post("/api/torrents/file", raw=b"d4:info" + big + b"e")["id"]
        a.post("/api/torrents/%s/start" % tid)

    def test_usb_drive_removed(self):
        a = self.app(2)
        os.makedirs(a.home + "/usb0")
        src = self.content(files=(("a.bin", 5),))
        s = self.seeder(src, "--limit", 700000)
        a.post("/api/settings", {"downloadStorage": "usb0"})
        tid = self.add(a, s)
        a.post("/api/torrents/%s/start" % tid)
        a.wait(tid, lambda t: t["done"] > MB)
        os.rename(a.home + "/usb0", a.home + "/gone")
        a.wait(tid, lambda t: t["problem"] == "storage_missing")
        time.sleep(1)
        self.assertFalse(os.path.exists(a.home + "/usb0"))
        os.rename(a.home + "/gone", a.home + "/usb0")
        a.wait(tid, lambda t: t["wanted"] and t["done"] == t["wanted"], 60)
        self.assertEqual(sha(src + "/a.bin"), sha(a.home + "/usb0/ProsperoTorrent/Test Content/a.bin"))


class Update(Case):
    PORT = 21900

    def test_github_update_installs_without_usb(self):
        elf = b"\x7fELF" + b"\0" * 60
        digest = hashlib.sha256(elf).hexdigest()
        folder = tempfile.mkdtemp(prefix="ptupd-")
        self.addCleanup(shutil.rmtree, folder, True)
        marker = folder + "/relaunched"

        class Releases(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_): pass
            def do_GET(self):
                host = "http://127.0.0.1:%d" % self.server.server_address[1]
                if self.path == "/releases/latest":
                    body = json.dumps({"tag_name": "v9.9.9", "body": "test", "html_url": host, "assets": [
                        {"name": "ProsperoTorrent.elf", "browser_download_url": host + "/ProsperoTorrent.elf"},
                        {"name": "SHA256SUMS", "browser_download_url": host + "/SHA256SUMS"}]}).encode()
                elif self.path == "/SHA256SUMS":
                    body = ("%s  ProsperoTorrent.elf\n" % digest).encode()
                elif self.path == "/ProsperoTorrent.elf":
                    body = elf
                else:
                    self.send_error(404); return
                self.send_response(200); self.send_header("Content-Type", "application/octet-stream"); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)

        srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Releases)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        self.addCleanup(srv.shutdown)
        a = App(self.PORT, env={"PT_UPDATE_API": "http://127.0.0.1:%d/releases/latest" % srv.server_address[1], "PT_UPDATE_RELAUNCH": marker})
        self.addCleanup(a.close)
        checked = a.post("/api/update/check")
        self.assertEqual((checked["available"], checked["latest"]), (True, "9.9.9"))
        try:
            a.post("/api/update/install")
        except OSError:
            pass
        a.p.wait(timeout=15)
        self.assertEqual(open(a.home + "/ProsperoTorrent.elf", "rb").read(), elf)
        self.assertEqual(open(marker).read(), a.home + "/ProsperoTorrent.elf")


if __name__ == "__main__":
    args = sys.argv[1:]
    BUILD = os.path.abspath(args.pop(0))
    if "--elf" in args:
        k = args.index("--elf"); ELF = args[k + 1]; del args[k:k + 2]
    unittest.main(argv=["integration"] + args, verbosity=2, warnings="ignore")
