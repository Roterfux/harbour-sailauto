#!/usr/bin/env python3
"""Test drives: the whole app against the car simulator, with things going wrong.

    tests/fahrt.py --app build/harbour-sailauto --selftest build/sailauto-selftest [--out DIR] [name ...]
    tests/fahrt.py ... --dauer 7200     # endurance drive: memory must not grow

Each drive has its own app, home folder, D-Bus and port, so they run side by side.
Needs ffmpeg, dbus-run-session, python3-dbus-next. Exit code 0: all fine.
"""
import argparse
import glob
import concurrent.futures
import os
import pty
import random
import re
import select
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import tty

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "tools")
SERVICES = {"WEATHER": "/weather", "REVERSE": "/reverse", "WARN": "/warn", "PHOTON": "/photon", "GEOCODER": "/scout",
            "ROUTE": "/route", "ROUTE_ONLINE": "/route", "TRACE": "/trace", "TRACE_ONLINE": "/trace", "TRAFFIC": "/traffic",
            "FUEL": "/fuel", "OVERPASS": "/overpass", "RADIO": "/radio", "COVER": "/cover", "PIPED": "/piped",
            "TILEJSON": "/tilejson", "STATUS": "/status", "TERRAIN": "/terrain/{z}/{x}/{y}.png"}
RAIL = [("Start", 50, 100), ("Karte", 50, 160), ("Musik", 50, 220), ("Telefon", 50, 280), ("Apps", 50, 340)]
TILES = [(197, 120), (367, 120), (537, 120), (707, 120), (197, 350), (367, 350)]
STEP = 1.5  # seconds between two taps of the tour


class Drive:
    def __init__(self, args, name):
        self.args, self.name = args, name
        self.dir = os.path.join(args.out, name)
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        # in memory: a busy disk of the test machine must not look like a hang of the app
        self.home = tempfile.mkdtemp(prefix="fahrt-home-", dir="/dev/shm" if os.path.isdir("/dev/shm") else None)
        for d in ("xdg", "cert"):
            os.mkdir(os.path.join(self.home, d), 0o700)
        # an own certificate as on the phone; without one the app makes a key at each connection (up to 0.5 s)
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=Test", "-days", "2",
                        "-keyout", os.path.join(self.home, "cert", "key.pem"), "-out", os.path.join(self.home, "cert", "cert.pem")],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.procs, self.bad, self.good = [], [], []
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        self.env = dict(os.environ, HOME=self.home, XDG_RUNTIME_DIR=os.path.join(self.home, "xdg"),
                        SAILAUTO_CERT_DIR=os.path.join(self.home, "cert"), QT_QPA_PLATFORM="offscreen",
                        SAILAUTO_PORT=str(self.port), SAILAUTO_BLE_BUS="session", SAILAUTO_DAY="2027-06-15",
                        ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=0")
        for k in ("XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "SAILAUTO_USB_DEVICE"):
            self.env.pop(k, None)
        self.bus()

    def path(self, *p):
        return os.path.join(self.dir, *p)

    def check(self, ok, text):
        (self.good if ok else self.bad).append(text)

    def start(self, cmd, log, **kw):
        p = subprocess.Popen(cmd, env=self.env, stdout=open(self.path(log), "ab"), stderr=subprocess.STDOUT, **kw)
        self.procs.append(p)
        return p

    def bus(self):
        p = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address"], env=self.env,
                             stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        self.procs.append(p)
        a = p.stdout.readline().strip()
        self.env.update(DBUS_SESSION_BUS_ADDRESS=a, DBUS_SYSTEM_BUS_ADDRESS=a)

    def net(self, how):
        """gut: the fake services; weg: nothing listens; haengt: takes the request and never answers."""
        if how == "gut":
            p = subprocess.Popen([self.args.selftest, "--serve"], env=self.env, stdout=subprocess.PIPE,
                                 stderr=subprocess.DEVNULL, text=True)
            self.procs.append(p)
            port = int(p.stdout.readline())
        elif how == "haengt":
            self.hole = socket.create_server(("127.0.0.1", 0), backlog=500)
            port, held = self.hole.getsockname()[1], []

            def swallow():
                while True:
                    try:
                        held.append(self.hole.accept()[0])
                    except OSError:
                        return
            threading.Thread(target=swallow, daemon=True).start()
        else:
            port = 9
        base = "http://127.0.0.1:%d" % port
        for k, v in SERVICES.items():
            self.env["SAILAUTO_%s_URL" % k] = base + v
        # fixed addresses end at the same place: no drive may depend on the internet
        for k in ("http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY"):
            self.env[k] = base
        self.env["no_proxy"] = self.env["NO_PROXY"] = "127.0.0.1,localhost"

    def settings(self, **kv):
        d = os.path.join(self.home, ".config", "harbour-sailauto")
        os.makedirs(d, exist_ok=True)
        groups = {}
        for k, v in dict({"svc/map/mode": 1}, **kv).items():
            g, _, n = k.partition("/")
            groups.setdefault(g, []).append("%s=%s" % (n.replace("/", "\\"), v))
        with open(os.path.join(d, "harbour-sailauto.conf"), "w") as f:
            for g, lines in groups.items():
                f.write("[%s]\n%s\n\n" % (g, "\n".join(lines)))

    def launch(self):
        self.app = self.start([self.args.app], "app.log")
        if "SAILAUTO_USB_DEVICE" in self.env:
            return
        for _ in range(100):
            if self.app.poll() is not None:
                break
            with socket.socket() as s:
                if s.connect_ex(("127.0.0.1", self.port)) == 0:
                    break
            time.sleep(0.2)
        time.sleep(1.5)  # the look above counted as a car: let the app close it

    def applog(self):
        with open(self.path("app.log"), errors="replace") as f:
            return f.read()

    def car(self, n, seconds, taps=(), extra=(), port=None):
        """One connection of the car. Returns the simulator's process."""
        cmd = [sys.executable, os.path.join(TOOLS, "hu_sim.py"), "--port", str(port or self.port), "--seconds", str(seconds),
               "--exlap", "raw", "--exlap-touran", "--drive", "--origin", "48.2,16.3", "--out", self.path("bild%d.h264" % n)]
        for t in taps:
            cmd += ["--tap", "%d,%d@%.2f" % t]
        return self.start(cmd + list(extra), "auto%d.log" % n)

    def judge(self, n, p, least_fps=2.0):
        """The simulator's own verdict and its numbers."""
        with open(self.path("auto%d.log" % n)) as f:
            log = f.read()
        pong = re.search(r"slowest pong\s+: ([\d.]+) s \(simulator itself busy for up to ([\d.]+)", log)
        fps = re.search(r"video frames\s+: (\d+) \(([\d.]+) fps", log)
        errors = re.search(r"errors\s+: (.*)", log)
        self.check(p.returncode == 0, "Auto %d zufrieden%s" % (n, "" if p.returncode == 0 else ": " + (errors.group(1) if errors else "abgebrochen")))
        if pong:
            wait = float(pong.group(1)) - float(pong.group(2))
            self.check(wait < (5 if self.args.langsam else 1), "Auto %d: längste Antwort %s s" % (n, pong.group(1)))
        if fps:
            self.check(float(fps.group(2)) >= least_fps, "Auto %d: %s Bilder, %s/s" % (n, fps.group(1), fps.group(2)))

    # -- pictures
    def frames(self, n):
        """All pictures of a connection, small (80x48 RGB), with their times since the car asked for the picture."""
        raw = subprocess.run(["ffmpeg", "-v", "error", "-i", self.path("bild%d.h264" % n), "-fps_mode", "passthrough",
                              "-vf", "scale=80:48", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], stdout=subprocess.PIPE,
                             stderr=open(self.path("ffmpeg%d.log" % n), "w")).stdout
        size = 80 * 48 * 3
        pics = [raw[i:i + size] for i in range(0, len(raw) - size + 1, size)]
        with open(self.path("bild%d.h264.ts" % n)) as f:
            times = [float(x) for x in f]
        self.check(os.path.getsize(self.path("ffmpeg%d.log" % n)) == 0 and abs(len(pics) - len(times)) <= 1,
                   "Auto %d: Video fehlerfrei (%d Bilder)" % (n, len(pics)))
        return list(zip(times, pics))

    def tapped(self, n):
        with open(self.path("auto%d.log" % n)) as f:
            return [float(m.group(1)) for m in re.finditer(r"\[hu +([\d.]+)\] tap ", f.read())]

    def tour(self, n, names):
        """After each tap of the tour: a picture that is not empty and not the one before."""
        pics, at = self.frames(n), self.tapped(n)
        if len(at) != len(names) or not pics:
            self.check(False, "Rundgang: %d von %d Tipps, %d Bilder" % (len(at), len(names), len(pics)))
            return
        before, wrong = None, []
        for name, t in zip(names, at):
            shown = [p for s, p in pics if s <= t + STEP - 0.15][-1:]
            if not shown or len(set(zip(shown[0][0::3], shown[0][1::3], shown[0][2::3]))) < 8:
                wrong.append(name + " leer")
            elif before and sum(abs(a - b) for a, b in zip(before, shown[0])) / len(before) < 1.0:
                wrong.append(name + " ohne Wirkung")
            before = shown[0] if shown else None
        self.check(not wrong, "Rundgang: %d Seiten%s" % (len(names), ", " + ", ".join(wrong) if wrong else ""))

    # -- end
    def finish(self):
        if hasattr(self, "app"):
            died = self.app.poll()
            self.check(died is None, "App läuft bis zum Schluss%s" % ("" if died is None else " – beendet mit %s" % died))
            if died is None:
                self.app.send_signal(signal.SIGTERM)
                try:
                    code = self.app.wait(20)
                    self.check(code == 0, "App endet sauber%s" % ("" if code == 0 else ": %s" % code))
                except subprocess.TimeoutExpired:
                    self.check(False, "App endet nicht")
            for f in glob.glob(os.path.join(self.home, "**", "letzter-lauf.txt"), recursive=True):
                with open(f, errors="replace") as crash:  # only there if the app did not end by itself
                    self.check(False, "Absturz: " + " | ".join(crash.read().split("\n")[1:14]))
            log = self.applog()
            san = re.findall(r"(?:ERROR: AddressSanitizer|runtime error:).*", log)
            self.check(not san, "Speicher: %s" % (san[0][:160] if san else "keine Fehler"))
            hangs = re.findall(r"Bilanz: (Hänger .*?);", log)
            if not self.args.langsam:
                self.check(not hangs, "Hänger: %s" % ("; ".join(hangs) or "keine"))
            self.check("Bilanz: " in log, "Bilanz im Protokoll")
        for p in reversed(self.procs):
            if p.poll() is None:
                p.kill()
        for p in self.procs:
            p.wait()
        if hasattr(self, "hole"):
            self.hole.close()
        shutil.rmtree(self.home, ignore_errors=True)
        return self


def tour_taps():
    """Every page of the side bar and every app tile, one after the other."""
    taps, names, t = [], [], 2.5
    stops = [(n, [(x, y)]) for n, x, y in RAIL[1:]] + [("Kachel %d" % (i + 1), [RAIL[4][1:], xy]) for i, xy in enumerate(TILES)] + [("Start", [RAIL[0][1:]])]
    for name, hits in stops:
        for x, y in hits:
            if taps and taps[-1][:2] == (x, y):
                continue  # already there: nothing would change
            taps.append((x, y, t))
            names.append(name if (x, y) == hits[-1] else "Apps")
            t += STEP
    return taps, names, t


def visit(d, n=1, extra=()):
    taps, names, end = tour_taps()
    p = d.car(n, end + 3, taps, extra)
    p.wait()
    d.judge(n, p)
    d.tour(n, names)


def seiten(d):
    """Every page, then the car goes and comes back."""
    d.net("gut"), d.settings(**{"nav/home": "Geheimgasse 7", "map/marker": 8}), d.launch()
    visit(d)
    log = d.applog()
    d.check(log.count("Zuhause wird markiert") == 1 and "Geheimgasse" not in log, "Zuhause gefunden, Adresse nicht im Protokoll")
    p = d.car(2, 6)
    p.wait()
    d.judge(2, p)
    d.frames(2)
    d.check(d.applog().count("Sitzung beendet") >= 2, "zweimal verbunden, zweimal getrennt")


def ankunft(d):
    """Home chosen in the car, driven there: the vehicle's sound comes over the car, once. On Easter Sunday."""
    d.env["SAILAUTO_DAY"] = "2027-03-28"
    d.net("gut"), d.settings(**{"nav/home": "Geheimgasse 7", "nav/work": "Verstecktweg 3", "map/marker": 8, "limit/beep": 0}), d.launch()
    # the notes about weather and petrol lie over the buttons for the first seconds
    p = d.car(1, 52, [(605, 165, 24.0), (300, 110, 27.5)],
              ("--straight", "--origin", "48.1860,16.33152", "--audio-out", d.path("ton")))
    p.wait()
    d.judge(1, p)
    for _ in range(50): # the app notices the end a moment later
        log = d.applog()
        if "Bilder, im Mittel" in log: break
        time.sleep(0.1)
    d.check(log.count("Ziel erreicht") == 1 and log.count("Ankunft: Klang") == 1, "angekommen, Klang gespielt")
    d.check(log.count("Karte: Zuhause wird markiert") == 1 and log.count("Karte: Arbeit wird markiert") == 1, "Zuhause und Arbeit auf der Karte")
    d.check(log.count("Feiertag: Frohe Ostern!") == 1, "Gruß zum Feiertag")
    d.check(re.search(r"Karte: \d+ Bilder, im Mittel", log) is not None, "Zeichenzeit der Karte im Protokoll")
    d.check("Geheimgasse" not in log and "Verstecktweg" not in log, "keine Adressen im Protokoll")
    d.check("abseits der Route" not in log, "nach der Ankunft keine neue Route")
    with open(d.path("auto1.log")) as f:
        out = f.read()
    sizes = [int(x) for x in re.findall(r"audio ch\d+ bytes : (\d+)", out)]
    reserve = int(re.search(r"lowest reserve (-?\d+) ms", out).group(1))
    d.check((1 if d.args.langsam else 80) <= reserve < 2000, "Ton reißt nicht ab: Vorrat mindestens %d ms" % reserve)
    d.check(any(20000 < s < 500000 for s in sizes), "Klang im Auto angekommen: %s Bytes" % sizes)


def fahrzeug(d):
    """Two vehicles chosen on the map, the second while the first one still sounds."""
    d.net("gut"), d.settings(**{"limit/beep": 0}), d.launch()
    p = d.car(1, 14, [(50, 160, 2.0), (452, 390, 4.0), (720, 390, 5.5), (452, 390, 6.3), (520, 390, 7.0)], ("--audio-out", d.path("ton")))
    p.wait()
    d.judge(1, p)
    log = d.applog()
    picked = re.findall(r"map/marker = (\d+)", log)
    d.check(picked == ["6", "5"], "gewählt: %s" % picked)
    d.check(log.count("Fahrzeug: Klang") == 2, "bei jeder Wahl ein Klang")
    with open(d.path("auto1.log")) as f:
        sizes = [int(x) for x in re.findall(r"audio ch\d+ bytes : (\d+)", f.read())]
    d.check(any(60000 < s < 130000 for s in sizes), "Klang im Auto angekommen: %s Bytes" % sizes)


def netz_weg(d):
    """No service can be reached."""
    d.net("weg"), d.settings(), d.launch()
    visit(d)


def netz_haengt(d):
    """Every service takes the request and never answers."""
    d.net("haengt"), d.settings(), d.launch()
    visit(d)


def netz_schwach(d):
    """All services together get 3 kB/s, like 2G."""
    d.env["SAILAUTO_TEST_THROTTLE"] = "3000"
    d.net("gut"), d.settings(), d.launch()
    visit(d)


def apps_stumm(d):
    """Player, phone, Pure Maps … have their names on the bus and never answer (as a frozen TuneBridge).
    Not connman and ofono: Qt itself waits for them when the app starts."""
    d.net("gut"), d.settings()
    d.start([d.args.selftest, "--peers", "apps"], "apps.log")
    time.sleep(1)
    d.launch()
    visit(d)


def obd_stumm(d):
    """A BLE adapter that connects and never says a word."""
    d.net("gut"), d.settings(**{"obd/mode": d.args.obd_ble, "obd/ble": "11:22:33:44:55:66"})
    d.start([sys.executable, os.path.join(TOOLS, "fake_bluez.py"), "--layout", "silent", "--name", "AD20"], "ble.log")
    time.sleep(1.5)
    d.launch()
    visit(d, extra=("--ping", "1"))
    with open(d.path("ble.log")) as f:
        d.check("fake: Connect" in f.read(), "Adapter wurde wirklich gefragt")


def bild_steht(d):
    """The car never acknowledges one picture: the app notices and goes on."""
    d.net("gut"), d.settings()
    d.launch()
    p = d.car(1, 14, [(50, 160, 2.0)], ("--lose-ack", "60"))
    p.wait()
    d.judge(1, p)
    log = d.applog()
    d.check(log.count("Bild steht") == 1, "Stillstand gemeldet")
    times = [t for t, _ in d.frames(1)]
    d.check(len(times) > 120 and times[-1] - times[0] > 10, "Bild läuft weiter (%d Bilder)" % len(times))


def tippen(d):
    """Taps and swipes all over the place, always the same ones."""
    d.net("gut"), d.settings(), d.launch()
    p = d.car(1, 42, wild(random.Random(7), 40, 0.35), ("--gear-at", "20:100", "--status-at", "20:25", "--gear-at", "30:101", "--status-at", "30:0"))
    p.wait()
    d.judge(1, p)


def wild(rnd, seconds, gap):
    taps, t = [], 2.5
    while t < seconds:
        x, y = rnd.choice(RAIL)[1:] if rnd.random() < 0.25 else (rnd.randrange(105, 800), rnd.randrange(0, 480))
        taps.append((x, y, t))
        t += gap
    return taps


def kabel(d):
    """The USB cable comes out in the middle of the picture, twice."""
    d.net("gut"), d.settings()
    link = d.path("usb")
    d.env["SAILAUTO_USB_DEVICE"] = link

    def plug():
        m, s = pty.openpty()
        tty.setraw(m), tty.setraw(s)
        os.symlink(os.ttyname(s), link)
        return m, s
    ends = plug()
    d.launch()
    time.sleep(3)
    for n in (1, 2, 3):
        srv = socket.create_server(("127.0.0.1", 0))
        p = d.car(n, 60, port=srv.getsockname()[1])
        c = srv.accept()[0]
        stop = time.time() + 7
        while time.time() < stop:
            for r in select.select([c, ends[0]], [], [], 0.1)[0]:
                if r is c:
                    os.write(ends[0], c.recv(2048))
                else:
                    c.sendall(os.read(ends[0], 65536))
        os.unlink(link)
        for e in ends:
            os.close(e)
        p.kill()
        p.wait()
        c.close(), srv.close()
        d.check(os.path.getsize(d.path("bild%d.h264" % n)) > 20000, "Verbindung %d: Bild kam" % n)
        if n < 3:
            time.sleep(1)
            ends = plug()
            time.sleep(3.5)
    time.sleep(1)
    log = d.applog()
    d.check(log.count("USB getrennt während der Fahrt") + log.count("Sitzung beendet: USB getrennt") >= 3, "drei Abrisse bemerkt")
    d.check(log.count("Verbindung: wieder da nach") == 2, "zweimal von selbst wieder da")


def dauer(d):
    """Hours of driving with taps, in connections of ten minutes. Memory must level off."""
    d.net("gut"), d.settings(), d.launch()
    rnd, end, mem, n = random.Random(1), time.time() + d.args.dauer, [], 0
    while time.time() < end - 30:
        n += 1
        span = min(600, end - time.time())
        p = d.car(n, span, wild(rnd, span - 5, 2.0))
        while p.poll() is None and d.app.poll() is None:
            time.sleep(10)
            try:
                with open("/proc/%d/statm" % d.app.pid) as f:
                    mem.append(int(f.read().split()[1]) * 4096 / 1e6)
            except (OSError, IndexError):
                break
        p.wait()
        d.judge(n, p, 0.9)  # a page at rest is sent once a second (power save)
        with open(d.path("bild%d.h264.ts" % n)) as f:  # too few pictures: all the time or a gap?
            per = [0] * (int(span) // 60 + 1)
            for x in f:
                per[min(int(float(x) // 60), len(per) - 1)] += 1
        d.check(True, "Auto %d: Bilder je Minute %s" % (n, " ".join(map(str, per))))
        for f in ("bild%d.h264" % n, "bild%d.h264.ts" % n):
            os.remove(d.path(f))
        if d.app.poll() is not None:
            break
        time.sleep(3)
    with open(d.path("speicher.txt"), "w") as f:
        f.write("\n".join("%.0f" % m for m in mem))
    d.check(bool(mem), "Speicher alle 10 min: %s MB" % " ".join("%.0f" % m for m in mem[::60]))
    if len(mem) >= 16:
        q = len(mem) // 4
        early, late = statistics.median(mem[q:2 * q]), statistics.median(mem[3 * q:])
        d.check(late <= early * 1.1 + 15, "Speicher: %.0f MB im zweiten Viertel, %.0f MB im letzten, höchstens %.0f MB" % (early, late, max(mem)))
    else:
        d.check(False, "zu kurz für eine Aussage zum Speicher")


def beenden(d):
    """The signal to end may come at any moment, also while the app is asking for memory: many of them, close together."""
    d.net("gut"), d.settings()
    for n in range(1, 5):
        d.launch()
        p = d.car(n, 3, [(50, 160, 1.0)])
        time.sleep(2)
        until = time.monotonic() + 20
        while d.app.poll() is None and time.monotonic() < until:
            d.app.send_signal(signal.SIGTERM)
            time.sleep(0.0002)
        code = d.app.poll()
        if code is None:
            d.app.kill()
        d.check(code == 0, "Ende %d: %s" % (n, "sauber" if code == 0 else "hängt" if code is None else "Absturz %s" % code))
        p.wait()
    d.launch()  # finish() wants a running app
    d.car(9, 2).wait()


ALL = [beenden, seiten, ankunft, fahrzeug, netz_weg, netz_haengt, netz_schwach, apps_stumm, obd_stumm, bild_steht, tippen, kabel]


def run(args, what):
    d = Drive(args, what.__name__)
    try:
        what(d)
    except Exception as e:  # a broken test is a failed test
        d.check(False, "%s: %s" % (type(e).__name__, e))
    return d.finish()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--app", required=True)
    ap.add_argument("--selftest", required=True)
    ap.add_argument("--out", help="logs and pictures (default: a new folder in the temp directory)")
    ap.add_argument("--jobs", type=int, default=3, help="drives at the same time")
    ap.add_argument("--langsam", action="store_true", help="build with memory checks: slower, hangs do not count")
    ap.add_argument("--dauer", type=int, default=0, help="only the endurance drive, so many seconds")
    ap.add_argument("name", nargs="*", help=", ".join(f.__name__ for f in ALL))
    args = ap.parse_args()
    args.app, args.selftest = os.path.abspath(args.app), os.path.abspath(args.selftest)
    args.out = os.path.abspath(args.out) if args.out else tempfile.mkdtemp(prefix="fahrt-")
    with open(os.path.join(HERE, "..", "src", "car", "obd.h")) as f:
        args.obd_ble = [x.split("=")[0].strip() for x in re.search(r"enum \w+ \{([^}]*\bBle\b[^}]*)\}", f.read()).group(1).split(",")].index("Ble")
    drives = [dauer] if args.dauer else [f for f in ALL if not args.name or f.__name__ in args.name]
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for d in pool.map(lambda f: run(args, f), drives):
            failed += bool(d.bad)
            print("%s  %s" % ("FAIL" if d.bad else "OK  ", d.name))
            for t in d.bad:
                print("      FEHLER: " + t)
            for t in d.good:
                print("      " + t)
            sys.stdout.flush()
    print("Testfahrten: %d OK, %d FEHLER (Protokolle: %s)" % (len(drives) - failed, failed, args.out))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
