#!/usr/bin/env python3
"""
Minimal Android Auto head-unit simulator (TCP / "wireless" mode).

Behaves like OpenAuto (aasdk) does: it connects to the phone on port 5277,
is the TLS client, pings every few seconds, offers video/input/sensor/audio
channels, acks every video frame and sends touch events.

Use it to test harbour-sailauto without a car or a Raspberry Pi:

    python3 tools/hu_sim.py --host 192.168.1.23 --seconds 10 --out out.h264
    ffmpeg -i out.h264 -frames:v 1 shot.png

Only Python's standard library is needed.
"""
import argparse
import socket
import ssl
import struct
import sys
import threading
import time

# ---- protocol constants (same values as aasdk) ----------------------------
CH_CONTROL, CH_INPUT, CH_SENSOR, CH_VIDEO, CH_MEDIA_AUDIO, CH_BT = 0, 1, 2, 3, 4, 8
CH_EXLAP = 9
F_FIRST, F_LAST, F_BULK, F_CONTROL, F_ENC = 1, 2, 3, 4, 8

VERSION_REQUEST, VERSION_RESPONSE, SSL_HANDSHAKE, AUTH_COMPLETE = 1, 2, 3, 4
SD_REQUEST, SD_RESPONSE, CH_OPEN_REQUEST, CH_OPEN_RESPONSE = 5, 6, 7, 8
PING_REQUEST, PING_RESPONSE, SHUTDOWN_REQUEST, SHUTDOWN_RESPONSE = 0x0B, 0x0C, 0x0F, 0x10
AV_MEDIA_TS, AV_MEDIA, AV_SETUP_REQ, AV_START, AV_STOP, AV_SETUP_RESP = 0, 1, 0x8000, 0x8001, 0x8002, 0x8003
AV_ACK, VIDEO_FOCUS_REQ, VIDEO_FOCUS_IND = 0x8004, 0x8007, 0x8008
INPUT_EVENT, BINDING_REQ, BINDING_RESP = 0x8001, 0x8002, 0x8003
SENSOR_START_REQ, SENSOR_START_RESP, SENSOR_EVENT = 0x8001, 0x8002, 0x8003


# ---- tiny protobuf ---------------------------------------------------------
def varint(v):
    out = bytearray()
    v &= (1 << 64) - 1
    while True:
        b = v & 0x7F
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def f_varint(field, v):
    return varint(field << 3) + varint(v)


def f_bytes(field, b):
    if isinstance(b, str):
        b = b.encode()
    return varint((field << 3) | 2) + varint(len(b)) + b


def pb_parse(data):
    fields, pos = {}, 0
    while pos < len(data):
        key, pos = _rv(data, pos)
        field, wt = key >> 3, key & 7
        if wt == 0:
            val, pos = _rv(data, pos)
        elif wt == 2:
            ln, pos = _rv(data, pos)
            val, pos = data[pos:pos + ln], pos + ln
        elif wt == 1:
            val, pos = struct.unpack_from("<Q", data, pos)[0], pos + 8
        elif wt == 5:
            val, pos = struct.unpack_from("<I", data, pos)[0], pos + 4
        else:
            raise ValueError("wire type %d" % wt)
        fields.setdefault(field, []).append(val)
    return fields


def _rv(d, pos):
    v = shift = 0
    while True:
        b = d[pos]
        pos += 1
        v |= (b & 0x7F) << shift
        if not b & 0x80:
            return v, pos
        shift += 7


# ---- head unit -------------------------------------------------------------
class HeadUnit:
    def __init__(self, args):
        self.args = args
        self.sock = socket.create_connection((args.host, args.port), timeout=10)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE  # aasdk: SSL_VERIFY_NONE
        self.inc, self.outg = ssl.MemoryBIO(), ssl.MemoryBIO()
        self.tls = ctx.wrap_bio(self.inc, self.outg, server_side=False)
        self.handshaken = False
        self.auth_sent = False
        self.rx = b""
        self.partial = {}
        self.lock = threading.Lock()
        self.pings = self.pongs = 0
        self.ping_sent = []       # times of the pings still open
        self.slowest_pong = 0.0   # longest wait for an answer ...
        self.own_stall = 0.0      # ... and the longest time this simulator did not read itself
        self.session = None
        self.frames = 0
        self.config_msgs = 0
        self.video_bytes = 0
        self.out = open(args.out, "wb") if args.out else None
        self.opened = []
        self.audio_setups = 0
        self.audio_starts = self.audio_stops = 0
        self.audio = {}
        self.focus_log = []
        self.touch_ready = False
        self.focus_at = None
        self.errors = []
        self.night_sent = False
        self.done = False
        self.t_start = time.time()
        self.discovery = open(args.discovery, "rb").read() if args.discovery else None
        self.ch_video, self.ch_input, self.ch_sensor = CH_VIDEO, CH_INPUT, CH_SENSOR
        if self.discovery:
            for raw in pb_parse(self.discovery).get(1, []):
                c = pb_parse(raw)
                cid = c[1][0]
                if 3 in c:
                    av = pb_parse(c[3][0])
                    if av.get(1, [0])[0] == 3 or 4 in av:
                        self.ch_video = cid
                elif 4 in c:
                    self.ch_input = cid
                elif 2 in c:
                    self.ch_sensor = cid

    def log(self, *a):
        print("[hu %6.2f]" % (time.time() - self.t0), *a, flush=True)

    # -- frame I/O
    def send(self, ch, msg_id, payload=b"", enc=True, control=False):
        if self.args.silent_after and getattr(self, "t_start", None) and time.time() - self.t_start > self.args.silent_after:
            return  # car "switched off": socket stays open, nothing is sent
        msg = struct.pack(">H", msg_id) + payload
        flags = (F_ENC if enc else 0) | (F_CONTROL if control else 0)
        with self.lock:
            if len(msg) < 0x4000:
                self._frame(ch, flags | F_BULK, msg, None)
            else:
                for off in range(0, len(msg), 0x4000):
                    chunk = msg[off:off + 0x4000]
                    ft = F_FIRST if off == 0 else (F_LAST if off + len(chunk) >= len(msg) else 0)
                    self._frame(ch, flags | ft, chunk, len(msg) if ft == F_FIRST else None)

    def _frame(self, ch, flags, chunk, total):
        if flags & F_ENC:
            self.tls.write(chunk)
            chunk = self.outg.read()
        hdr = struct.pack(">BBH", ch, flags, len(chunk))
        if total is not None:
            hdr += struct.pack(">I", total)
        self.sock.sendall(hdr + chunk)

    play_end, packets, reserve = 0, 0, 9.0

    def recv_loop(self):
        back = time.monotonic()
        while not self.done:
            self.own_stall = max(self.own_stall, time.monotonic() - back)
            try:
                data = self.sock.recv(65536)
                back = time.monotonic()
            except socket.timeout:
                back = time.monotonic()
                continue
            except OSError:
                break
            if not data:
                self.log("phone closed the connection")
                break
            self.rx += data
            while True:
                if len(self.rx) < 4:
                    break
                ch, flags, size = struct.unpack_from(">BBH", self.rx)
                hl = 8 if (flags & 3) == F_FIRST else 4
                if len(self.rx) < hl + size:
                    break
                total = struct.unpack_from(">I", self.rx, 4)[0] if hl == 8 else None
                payload = self.rx[hl:hl + size]
                self.rx = self.rx[hl + size:]
                if flags & F_ENC:
                    # not while another thread sends: OpenSSL objects are not made for that, now and
                    # then read() reported an end of file and this thread died ("ping timeout")
                    with self.lock:
                        self.inc.write(payload)
                        payload = b""
                        while True:
                            try:
                                payload += self.tls.read(65536)
                            except ssl.SSLWantReadError:
                                break
                ft = flags & 3
                if ft == F_BULK:
                    self.handle(ch, flags, payload)
                elif ft == F_FIRST:
                    self.partial[ch] = [payload, total]
                else:
                    self.partial[ch][0] += payload
                    if ft == F_LAST:
                        msg, total = self.partial.pop(ch)
                        if len(msg) != total:
                            self.errors.append("size mismatch on ch %d" % ch)
                        self.handle(ch, flags, msg)
        self.done = True

    # -- protocol
    def start(self):
        self.t0 = time.time()
        threading.Thread(target=self.recv_loop, daemon=True).start()
        threading.Thread(target=self.ping_loop, daemon=True).start()
        self.send(CH_CONTROL, VERSION_REQUEST, struct.pack(">HH", 1, 1), enc=False)

    def ping_loop(self):
        while not self.done:
            time.sleep(self.args.ping)
            if self.pings - self.pongs > 1 and not self.args.silent_after:
                self.errors.append("ping timeout")
                self.log("ping timer exceeded (OpenAuto would quit here)")
                self.done = True
                return
            self.pings += 1
            self.ping_sent.append(time.monotonic())
            self.send(CH_CONTROL, PING_REQUEST, b"", enc=False)

    def handshake_step(self):
        try:
            self.tls.do_handshake()
            self.handshaken = True
        except ssl.SSLWantReadError:
            pass
        out = self.outg.read()
        if out:
            self.send(CH_CONTROL, SSL_HANDSHAKE, out, enc=False)
        if self.handshaken and not self.auth_sent:
            self.auth_sent = True
            self.log("TLS done:", self.tls.version(), self.tls.cipher()[0])
            # --auth-fail: like a car that refuses the phone's certificate
            self.send(CH_CONTROL, AUTH_COMPLETE, f_varint(1, 1 if getattr(self.args, "auth_fail", False) else 0), enc=False)

    def handle(self, ch, flags, msg):
        if ch == CH_EXLAP and not flags & F_CONTROL:
            self.exlap_in(msg)
            return
        msg_id = struct.unpack_from(">H", msg)[0]
        p = msg[2:]
        if ch == CH_CONTROL:
            if msg_id == VERSION_RESPONSE:
                major, minor, status = struct.unpack(">HHH", p[:6])
                self.log("version response %d.%d status %d" % (major, minor, status))
                self.handshake_step()
            elif msg_id == SSL_HANDSHAKE:
                if self.handshaken:
                    # aasdk would answer this with a second AUTH_COMPLETE
                    self.errors.append("handshake data after TLS was finished")
                self.inc.write(p)
                self.handshake_step()
            elif msg_id == SD_REQUEST:
                f = pb_parse(p)
                self.log("service discovery from", f.get(4, [b"?"])[0].decode(), "/", f.get(5, [b"?"])[0].decode())
                self.send(CH_CONTROL, SD_RESPONSE, self.discovery or self.sd_response())
            elif msg_id == PING_RESPONSE:
                self.pongs += 1
                if self.ping_sent:
                    self.slowest_pong = max(self.slowest_pong, time.monotonic() - self.ping_sent.pop(0))
            elif msg_id == 0x12:  # AUDIO_FOCUS_REQUEST -> grant like a car
                req = pb_parse(p).get(1, [0])[0]
                state = {1: 1, 2: 2, 3: 2, 4: 3}.get(req, 1)  # GAIN/TRANSIENT/LOSS
                self.focus_log.append((req, state))
                self.log("audio focus request %d -> %d" % (req, state))
                self.send(CH_CONTROL, 0x13, f_varint(1, state) + f_varint(2, 0))
            elif msg_id == SHUTDOWN_REQUEST:
                self.log("phone requests shutdown")
                self.send(CH_CONTROL, SHUTDOWN_RESPONSE, b"")
                self.done = True
            elif msg_id == SHUTDOWN_RESPONSE:
                self.done = True
            else:
                self.log("control msg 0x%04x" % msg_id)
            return
        if msg_id == CH_OPEN_REQUEST:
            f = pb_parse(p)
            self.log("channel open request ch %d (prio %d)" % (f[2][0], f[1][0]))
            if not flags & F_CONTROL:
                self.errors.append("channel open without CONTROL flag")
            self.opened.append(ch)
            self.send(ch, CH_OPEN_RESPONSE, f_varint(1, 0), control=True)
            if ch == CH_EXLAP:
                self.exlap_open()
            return
        if ch == self.ch_video:
            self.handle_video(msg_id, p)
        elif ch in (self.ch_input, self.ch_sensor, CH_BT):
            self.handle_other(ch, msg_id, p)
        elif msg_id == AV_START:
            self.log("audio START on ch %d %s" % (ch, pb_parse(p)))
            self.audio_starts += 1
            self.play_end = self.packets = 0
        elif msg_id == AV_STOP:
            self.log("audio STOP on ch %d" % ch)
            self.audio_stops += 1
        elif msg_id in (AV_MEDIA_TS, AV_MEDIA):
            data = p[8:] if msg_id == AV_MEDIA_TS else p
            self.audio.setdefault(ch, bytearray()).extend(data)
            if ch == CH_MEDIA_AUDIO:
                self.send(ch, AV_ACK, f_varint(1, 1) + f_varint(2, 1))
                return
            # announcements (16 kHz mono): played in real time and acknowledged once played, 4 packets
            # may be open. What is still to be played when the next one comes is the reserve.
            now = time.monotonic()
            self.packets += 1
            if self.packets > 4 and len(data) >= 640:  # the first four only fill it
                self.reserve = min(self.reserve, self.play_end - now)
            self.play_end = max(self.play_end, now) + len(data) / 32000.0
            threading.Timer(self.play_end - now, self.send, (ch, AV_ACK, f_varint(1, 1) + f_varint(2, 1))).start()
        elif msg_id == AV_SETUP_REQ:
            # audio channel: accept PCM setup like a car does
            self.send(ch, AV_SETUP_RESP, f_varint(1, 2) + f_varint(2, 4) + f_varint(3, 0))
            self.audio_setups += 1
        else:
            self.log("ch %d msg 0x%04x" % (ch, msg_id))

    def handle_other(self, ch, msg_id, p):
        if msg_id == 0x8001 and ch == CH_BT:
            f = pb_parse(p)
            self.log("bluetooth pairing request from", f.get(1, [b"?"])[0].decode(), "method", f.get(2, [0])[0])
            self.send(ch, 0x8002, f_varint(1, 0) + f_varint(2, 1))
        elif ch == self.ch_input and msg_id == BINDING_REQ:
            self.send(ch, BINDING_RESP, f_varint(1, 0))
            self.touch_ready = True
        elif ch == self.ch_sensor and msg_id == SENSOR_START_REQ:
            f = pb_parse(p)
            self.send(ch, SENSOR_START_RESP, f_varint(1, 0))
            if f[1][0] == 13:  # driving status: 0 parked, 25 driving (like a VW)
                self.send(ch, SENSOR_EVENT, f_bytes(13, f_varint(1, 25 if self.args.restricted else 0)))
            elif f[1][0] == 10:
                self.send(ch, SENSOR_EVENT, f_bytes(10, f_varint(1, 1 if self.args.night else 0)))
            elif f[1][0] == 1 and self.args.drive:
                self.drive_at = time.time()
            elif f[1][0] == 1:
                # LocationData: Wolfsburg, 8 m accuracy (int32 as varint)
                loc = (f_varint(1, int(time.time() * 1000)) + f_varint(2, 524229000) + f_varint(3, 107865000)
                       + f_varint(4, 8000))
                self.send(ch, SENSOR_EVENT, f_bytes(1, loc))
                self.log("sent car location")
        else:
            self.log("ch %d msg 0x%04x" % (ch, msg_id))

    def handle_video(self, msg_id, p):
        if msg_id == AV_SETUP_REQ:
            self.send(self.ch_video, AV_SETUP_RESP, f_varint(1, 2) + f_varint(2, 1) + f_varint(3, 0))
        elif msg_id == AV_START:
            f = pb_parse(p)
            self.session = f.get(1, [0])[0]
            self.log("video start, session", self.session)
        elif msg_id == VIDEO_FOCUS_REQ:
            self.send(self.ch_video, VIDEO_FOCUS_IND, f_varint(1, 1) + f_varint(2, 0))
            self.focus_at = time.time()
        elif msg_id in (AV_MEDIA, AV_MEDIA_TS):
            data = p if msg_id == AV_MEDIA else p[8:]
            if msg_id == AV_MEDIA:
                self.config_msgs += 1
            else:
                self.frames += 1
            self.video_bytes += len(data)
            if self.out and not self.out.closed:
                self.out.write(data)
                if msg_id == AV_MEDIA_TS:  # frame times (s since start) for screenshots: <out>.ts
                    if not hasattr(self, "ts_out"):
                        self.ts_out = open(self.args.out + ".ts", "w")
                    self.ts_out.write("%.3f\n" % (time.time() - self.t0))
                    self.ts_out.flush()
            if not (msg_id == AV_MEDIA_TS and self.frames == self.args.lose_ack):
                self.send(self.ch_video, AV_ACK, f_varint(1, self.session or 0) + f_varint(2, 1))
        elif msg_id == AV_STOP:
            self.log("video stop")
        else:
            self.log("video msg 0x%04x" % msg_id)

    def sd_response(self):
        w, h = 800, 480
        vcfg = f_varint(1, 1) + f_varint(2, 1) + f_varint(3, 0) + f_varint(4, 0) + f_varint(5, 140)
        video = f_varint(1, CH_VIDEO) + f_bytes(3, f_varint(1, 3) + f_bytes(4, vcfg) + f_varint(5, 1))
        touch = f_varint(1, w) + f_varint(2, h)
        keys = b"".join(varint(k) for k in (3, 4, 84, 85, 87, 88, 89, 90))
        inp = f_varint(1, CH_INPUT) + f_bytes(4, f_bytes(1, keys) + f_bytes(2, touch))
        sensor = f_varint(1, CH_SENSOR) + f_bytes(2, f_bytes(1, f_varint(1, 13)) + f_bytes(1, f_varint(1, 10))
                                                  + f_bytes(1, f_varint(1, 1)) + f_bytes(1, f_varint(1, 3))
                                                  + f_bytes(1, f_varint(1, 20)) + f_bytes(1, f_varint(1, 21))
                                                  + f_bytes(1, f_varint(1, 8)))
        acfg = f_varint(1, 48000) + f_varint(2, 16) + f_varint(3, 2)
        audio = f_varint(1, CH_MEDIA_AUDIO) + f_bytes(3, f_varint(1, 1) + f_varint(2, 3) + f_bytes(3, acfg))
        speech = f_varint(1, 5) + f_bytes(3, f_varint(1, 1) + f_varint(2, 1) +
                                          f_bytes(3, f_varint(1, 16000) + f_varint(2, 16) + f_varint(3, 1)))
        mic = f_varint(1, 7) + f_bytes(5, f_varint(1, 1) + f_bytes(2, f_varint(1, 16000) + f_varint(2, 16) + f_varint(3, 1)))
        bt = f_varint(1, CH_BT) + f_bytes(6, f_bytes(1, "AA:BB:CC:DD:EE:FF") + f_bytes(2, varint(2) + varint(4)))
        chans = [audio, speech, video, inp, sensor, mic, bt]
        if self.args.exlap:
            chans.append(f_varint(1, CH_EXLAP) + f_bytes(12, f_bytes(1, "com.vwag.infotainment.gal.exlap")
                                                          + f_bytes(2, "de.vw.exlap.android")))
        body = b"".join(f_bytes(1, c) for c in chans)
        body += f_bytes(2, "OpenAuto") + f_bytes(3, "Universal") + f_bytes(4, "2018") + f_bytes(5, "20180301")
        body += f_varint(6, 1) + f_bytes(7, "f1x") + f_bytes(8, "OpenAuto Autoapp") + f_bytes(9, "1") + f_bytes(10, "1.0")
        body += f_varint(11, 0) + f_varint(12, 0)
        return body

    # ---- fake VW ExLAP server on the vendor channel
    EXLAP_CREDS = {"Test_TB-105000": "s4T2K6BAv0a7LQvrv3vdaUl17xEl2WJOpTmAThpRZe0==",
                   "RSE_L-CA2000": "T53Facvq51jO8vQJrBNx3MqLWmPcHf/hkow7yLu7SuA==",
                   "RSE_3-DE1400": "KozPo8iE0j72pkbWXKcP0QihpxgML3Opp8fNJZ0wN24==",
                   "ML_74-125000": "Fo7arEpPhAgMMznzxRlV8B7eeZgNDIYQcy0Gr7Ad1Fg=="}
    EXLAP_URLS = {"RSE_3-DE1400": ["tankLevelPrimary", "outsideTemperature", "totalRange", "Radio_Text", "Sound_Volume",
                                   "Radio_FMStations", "Radio_TA"],
                  "RSE_L-CA2000": ["vehicleSpeed", "totalRange"], "ML_74-125000": [], "Test_TB-105000": ["yawRate"]}

    EXLAP_RADIO_FUNCS = ["Radio_StationNext", "Radio_StationPrevious", "Radio_SeekForward", "Radio_SeekBackward",
                         "Sound_IncreaseVolume", "Sound_DecreaseVolume", "Sound_Mute", "Sound_Unmute",
                         "Radio_TuneStation", "Radio_TuneFrequency", "Radio_ActivateBand"]
    EXLAP_STATIONS = ["HITRADIO OE3", "ANTENNE STMK", "FM4", "RADIO STMK"]
    # receivable stations like the Touran sends them (RDS name, Hz, PI); the first four are EXLAP_STATIONS
    EXLAP_FM = [("OE 3", 89200000, 41763), ("ANTENNE", 99100000, 43331), ("FM4", 101700000, 41796), ("RADIO-ST", 95400000, 41730),
                ("'Servus", 89600000, 41952), ("AKTUAL", 104800000, 37916), ("kronehit", 107500000, 41985), ("OE 1", 91200000, 41761)]

    # In values like the Touran describes them; a call must carry all of them (state="nodata" when unknown)
    EXLAP_IN = {"Radio_TuneStation": [("Absolute", "Frequency"), ("Absolute", "PICode"), ("Absolute", "ServiceId"),
                                      ("Absolute", "EnsembleId"), ("Absolute", "ExtendedCountryCode"),
                                      ("Absolute", "ServiceComponentId"), ("Enumeration", "Band"), ("Text", "Name"),
                                      ("Text", "ShortName")],
                "Radio_TuneFrequency": [("Absolute", "Frequency"), ("Enumeration", "Band"), ("Text", "FrequencyLabel")]}

    def exlap_fm(self, sid):
        elems = "".join('<Elem><Abs name="Frequency" val="%.4gE+7"/><Abs name="PICode" val="%d"/><Abs name="ServiceId" state="nodata"/>'
                        '<Act name="RDS" val="true"/><Enm name="Band_Type" val="FM"/><Txt name="Name" val="%s"/>'
                        '<Txt name="ShortName" state="nodata"/></Elem>' % (f / 1e7, pi, n.replace("'", "&apos;"))
                        for n, f, pi in self.EXLAP_FM)
        self.exlap_send('<ExlapStatement session_id="%s"><Dat url="Radio_FMStations"><List name="Stations">%s</List></Dat></ExlapStatement>'
                        % (sid, elems))

    def ex_src(self):
        return getattr(self, "ex_source", self.args.exlap_source)

    def exlap_source(self, sid):
        self.exlap_send('<ExlapStatement session_id="%s"><Dat url="System_activeSource"><Enm name="SourceContext" val="%s"/></Dat>'
                        '</ExlapStatement>' % (sid, self.ex_src()))

    def exlap_ta(self, on):  # traffic announcement begins / ends
        for sid, u in self.ex_subs:
            if u == "Radio_TA":
                self.exlap_send('<ExlapStatement session_id="%s"><Dat url="Radio_TA"><Act name="Active" val="%s"/></Dat></ExlapStatement>'
                                % (sid, "true" if on else "false"))

    def exlap_tuner(self, sid):
        f = self.EXLAP_FM[getattr(self, "ex_station", 0) % len(self.EXLAP_FM)][1]
        self.exlap_send('<ExlapStatement session_id="%s"><Dat url="Radio_Tuner"><Abs name="Frequency" val="%.4gE+7"/>'
                        '<Enm name="Band_Type" val="FM"/></Dat></ExlapStatement>' % (sid, f / 1e7))

    def exlap_volume(self, sid):
        v, m = getattr(self, "ex_vol", 5), getattr(self, "ex_mute", False)
        self.exlap_send('<ExlapStatement session_id="%s"><Dat url="Sound_Volume"><Abs name="Volume" val="%d"/>'
                        '<Act name="EntertainmentMuted" val="%s"/><Enm name="Source" val="Entertainment"/></Dat></ExlapStatement>'
                        % (sid, v, "true" if m else "false"))

    def exlap_radio(self, sid):
        if getattr(self, "ex_extra", False):  # tuned to a list station without own text: its RDS name
            name = self.EXLAP_FM[self.ex_station][0].replace("'", "&apos;")
        else:
            name = self.EXLAP_STATIONS[getattr(self, "ex_station", 0) % len(self.EXLAP_STATIONS)]
        self.exlap_send('<ExlapStatement session_id="%s"><Dat url="Radio_Text"><Txt name="Text" val="%s"/></Dat></ExlapStatement>' % (sid, name))

    def exlap_send(self, xml):
        data = xml.encode()
        if self.args.exlap == "prefixed":
            data = b"\x00\x00" + data
        with self.lock:
            self._frame(CH_EXLAP, F_ENC | F_BULK, data, None)

    def exlap_open(self):
        import threading
        self.ex_sessions = {}   # sid -> {"user":..., "nonce":...}
        self.ex_subs = []
        sets = []
        for a in self.args.exlap_set: # "URL=XML" or "@file" with such lines
            sets += [l for l in open(a[1:]).read().splitlines() if "=" in l] if a.startswith("@") else [a]
        self.ex_set = dict(a.split("=", 1) for a in sets)
        self.ex_frames = 0
        self.ex_auth_ok = 0
        def loop():
            t0 = time.time()
            while not self.done:
                time.sleep(1.0)
                if self.args.exlap != "silent":
                    self.exlap_send("<ExlapBeacon/>")
                if self.args.exlap_bare and int(time.time() - t0) % 5 == 0:
                    self.exlap_send("<Status><Alive/></Status>")
                el = time.time() - t0
                for sid, url in list(self.ex_subs):
                    if url in self.ex_set:  # "a||b||c": the next one every 3 s
                        parts = self.ex_set[url].split("||")
                        body = parts[int(el / 3) % len(parts)]
                    elif url in ("Radio_Text", "Sound_Volume", "Radio_FMStations", "Radio_TA"):
                        continue  # only on change
                    elif url == "totalRange":
                        body = '<Abs name="range" val="%d"/><Txt name="unit" val="km"/>' % max(0, 95 - int(el * 2))
                    elif url == "tankLevelPrimary":
                        body = '\n  <Enm name="state" val="valid"/>\n  <Rel name="level" val="%s"/>\n' % (".96" if self.args.exlap_touran else "%.2f" % max(0.0, 0.12 - el / 500))
                    elif url == "outsideTemperature":
                        body = '<Abs name="temperature" val="3.5"/>'
                    elif url == "longTermConsumptionPrimary":
                        body = '\n  <Abs name="value" val="5.100000000000001"/>\n  <Enm name="state" val="valid"/>\n  <Enm name="unit" val="l/100km"/>\n'
                    elif url == "System_ProximityRecognition":
                        body = '<Act name="InRange" val="%s"/>' % ("true" if int(el) % 12 < 3 else "false")
                    elif url == "shortTermConsumptionPrimary":
                        body = '<Abs name="value" val="%.1f"/><Enm name="unit" val="l/100km"/>' % (5.5 + (int(time.time()) % 7) / 3.0)
                    elif url == "totalDistance":
                        body = '<Abs name="distanceValue" val="%d"/><Enm name="unit" val="km"/>' % (119945 + int(el / 10))
                    elif url == "fuelWarningPrimaryTank":
                        body = '<Act name="warningPrimaryTank" val="%s"/>' % ("true" if el > 6 else "false")
                    elif url == "yawRate":
                        body = '<Abs name="yawRate" val="-6.0"/>'
                    elif url in ("System_activeSource", "Radio_Tuner"):
                        continue  # sent on change
                    else:
                        body = '<Abs name="speed" val="50"/>'
                    self.exlap_send('<ExlapStatement session_id="%s"><Dat url="%s">%s</Dat></ExlapStatement>' % (sid, url, body))
        threading.Thread(target=loop, daemon=True).start()

    def exlap_in(self, msg):
        import re, hashlib, base64
        if self.args.exlap == "prefixed":
            if msg[:2] != b"\x00\x00":
                self.errors.append("exlap frame without message id")
                return
            msg = msg[2:]
        elif msg[:1] != b"<":
            self.errors.append("exlap frame not plain XML: %r" % msg[:8])
            return
        x = msg.decode()
        self.ex_frames += 1
        m = re.search(r'<ExlapConnectionRequest session_id="([^"]+)"', x)
        if m:
            sid = m.group(1)
            self.ex_sessions[sid] = {}
            self.exlap_send('<ExlapConnectionReturn session_id="%s" connected="true"/>' % sid)
            if self.args.exlap_bare:
                self.exlap_send('<Status><Init/></Status>')
                import threading
                def watchdog(sid=sid):
                    time.sleep(5)
                    if not self.ex_sessions.get(sid, {}).get("proto"):
                        self.log("exlap: no answer to Init, closing")
                        self.exlap_send('<ExlapConnectionClosed/>')
                threading.Thread(target=watchdog, daemon=True).start()
            else:
                self.exlap_send('<ExlapStatement session_id="%s"><Status><Init/></Status></ExlapStatement>' % sid)
            return
        m = re.search(r'<ExlapStatement session_id="([^"]+)"><Req id="(\d+)">(.*)</Req></ExlapStatement>', x, re.S)
        if not m:
            self.log("exlap: ?", x[:80]); return
        sid, rid, body = m.group(1), m.group(2), m.group(3)
        st = self.ex_sessions.setdefault(sid, {})
        def rsp(inner="", status=None, msg=None):
            a = ' status="%s"' % status if status else ""
            a += ' msg="%s"' % msg if msg else ""
            self.exlap_send('<ExlapStatement session_id="%s"><Rsp id="%s"%s>%s</Rsp></ExlapStatement>' % (sid, rid, a, inner))
        if body.startswith("<Protocol"):
            st["proto"] = True
            rsp('<Capabilities/>')
        elif 'phase="challenge"' in body:
            st["nonce"] = "tDJMI/KP3mVbdlD97P2p5A=="
            rsp('<Challenge nonce="%s"/>' % st["nonce"])
        elif 'phase="response"' in body:
            user = re.search(r'user="([^"]+)"', body).group(1)
            cn = re.search(r'cnonce="([^"]+)"', body).group(1)
            dg = re.search(r'digest="([^"]+)"', body).group(1)
            pw = self.EXLAP_CREDS.get(user, "")
            want = base64.b64encode(hashlib.sha256(":".join(v[:44] for v in (user, pw, st.get("nonce", ""), cn)).encode()).digest()).decode()
            if dg == want:
                st["user"] = user
                self.ex_auth_ok += 1
                rsp()
            else:
                self.errors.append("exlap digest wrong for " + user)
                rsp(status="authenticationFailed")
        elif body.startswith("<Heartbeat") or body.startswith("<Alive"):
            rsp()
        elif body.startswith("<Dir"):
            urls = self.EXLAP_URLS.get(st.get("user"), [])
            extra = ""
            if self.args.exlap_touran and st.get("user") == "RSE_3-DE1400":
                urls = ["tankLevelPrimary", "outsideTemperature", "longTermConsumptionPrimary", "fuelWarningPrimaryTank",
                        "shortTermConsumptionPrimary", "totalDistance", "System_ProximityRecognition"]
                extra = '<Match url="Media_Pause" type="function"/>'
            elif self.args.exlap_touran and st.get("user") == "RSE_L-CA2000":
                urls = ["vehicleSpeed"]
            if st.get("user") == "RSE_3-DE1400":
                urls = list(urls) + [u for u in self.ex_set if u not in urls]
                if self.args.exlap_source:
                    urls += ["System_activeSource", "Radio_Tuner"]
                extra += "".join('<Match url="%s" type="function"/>' % f for f in self.EXLAP_RADIO_FUNCS)
            rsp("<UrlList>\n  " + "\n  ".join('<Match url="%s"/>' % u for u in urls) + extra + "\n</UrlList>")
        elif body.startswith("<Subscribe"):
            url = re.search(r'url="([^"]+)"', body).group(1)
            if self.args.exlap_drop:  # like the Touran: a burst of subscribes, most get no answer
                now = time.time()
                self.ex_burst = [t for t in getattr(self, "ex_burst", []) if now - t < 0.1] + [now]
                if len(self.ex_burst) > self.args.exlap_drop:
                    self.log("exlap subscribe dropped", url)
                    return
            if any(u == url for _, u in self.ex_subs):
                self.errors.append("exlap url subscribed twice: " + url)
            self.ex_subs.append((sid, url))
            rsp()
            if url == "Radio_Text" and url not in self.ex_set:
                self.exlap_radio(sid)
            if url == "System_activeSource":
                self.exlap_source(sid)
            if url == "Radio_Tuner":
                self.exlap_tuner(sid)
            if url == "Sound_Volume":
                self.exlap_volume(sid)
            if url == "Radio_FMStations":
                self.exlap_fm(sid)
        elif body.startswith("<Interface"):
            url = re.search(r'url="([^"]+)"', body).group(1)
            ins = self.EXLAP_IN.get(url, [])
            body_in = "".join('<%s name="%s"%s>' % (t, n, "><Member id=\"FM\"/></Enumeration" if t == "Enumeration" else "/")
                              for t, n in ins)
            rsp('<Function url="%s">%s<Out/></Function>' % (url, "<In>%s</In>" % body_in if ins else "<In/>"))
        elif body.startswith("<Call"):
            url = re.search(r'url="([^"]+)"', body).group(1)
            self.log("exlap call", url)
            if url not in self.EXLAP_RADIO_FUNCS:
                rsp(status="noSuchUrl")
                return
            # like the Touran: commands closer than 300 ms are refused
            now = time.time()
            if now - getattr(self, "ex_last_call", 0) < 0.3:
                self.ex_last_call = now
                self.ex_too_fast = getattr(self, "ex_too_fast", 0) + 1
                rsp(status="error", msg="request_too_fast")
                return
            self.ex_last_call = now
            ins = self.EXLAP_IN.get(url)
            if ins:
                got = re.findall(r'<(\w+) name="([^"]+)"', body)
                want = [({"Absolute": "Abs", "Enumeration": "Enm", "Text": "Txt"}[t], n) for t, n in ins]
                rej = getattr(self, "ex_tune_reject", self.args.exlap_tune_reject)
                if url.startswith("Radio_Tune") and rej > 0:
                    self.ex_tune_reject = rej - 1
                    got = None  # pretend the car wants it said differently
                if got != want:
                    self.log("exlap call params", url, "do not match the interface")
                    self.ex_bad_params = getattr(self, "ex_bad_params", 0) + 1
                    rsp(status="invalidParameter")
                    return
            rsp()
            if url == "Radio_ActivateBand":
                self.log("exlap band", "FM" if '<Enm name="Band" val="FM"/>' in body else "NO BAND")
                if self.ex_src() != "radio":
                    self.ex_source = "radio"
                    for s2, u in self.ex_subs:
                        if u == "System_activeSource":
                            self.exlap_source(s2)
                return
            if url.startswith("Sound_"):
                v = getattr(self, "ex_vol", 5)
                self.ex_vol = min(30, v + 1) if url == "Sound_IncreaseVolume" else max(0, v - 1) if url == "Sound_DecreaseVolume" else v
                self.ex_mute = url == "Sound_Mute" if url in ("Sound_Mute", "Sound_Unmute") else getattr(self, "ex_mute", False)
                for s2, u in self.ex_subs:
                    if u == "Sound_Volume":
                        self.exlap_volume(s2)
                return
            if url in ("Radio_TuneStation", "Radio_TuneFrequency"):
                m = re.search(r'<Abs name="Frequency" val="([^"]+)"/>', body)
                hz = int(round(float(m.group(1)))) if m else 0
                idx = [i for i, (n, f, pi) in enumerate(self.EXLAP_FM) if f == hz]
                self.log("exlap tune", url, hz, "band FM" if '<Enm name="Band" val="FM"/>' in body else "NO BAND")
                if not idx:
                    self.errors.append("exlap tune to unknown frequency %r" % body)
                    return
                if self.ex_src() and self.ex_src() != "radio":  # like the Touran: "ok", but the tuner stays
                    self.log("exlap tune ignored, source", self.ex_src())
                    self.ex_tune_ignored = getattr(self, "ex_tune_ignored", 0) + 1
                    return
                if self.args.exlap_tune_only and url != self.args.exlap_tune_only:
                    self.log("exlap tune ignored, not the way this car obeys")
                    return
                self.ex_station = idx[0]
                self.ex_extra = idx[0] >= len(self.EXLAP_STATIONS)
            else:
                self.ex_station = getattr(self, "ex_station", 0) + (1 if url.endswith(("Next", "Forward")) else -1)
                self.ex_extra = False
            for s2, u in self.ex_subs:
                if u == "Radio_Text":
                    self.exlap_radio(s2)
                if u == "Radio_Tuner":
                    self.exlap_tuner(s2)
        else:
            rsp(status="syntaxError")

    def touch(self, action, x, y):
        loc = f_varint(1, x) + f_varint(2, y) + f_varint(3, 0)
        ev = f_bytes(1, loc) + f_varint(2, 0) + f_varint(3, action)
        self.send(self.ch_input, INPUT_EVENT, f_varint(1, int(time.time() * 1e6)) + f_bytes(3, ev))

    def key(self, code, hold=0.0):
        """Press and release; hold > 0 keeps it pressed (VW: long_press after ~0.8 s)."""
        def ev(pressed, long_press):
            e = f_bytes(1, f_varint(1, code) + f_varint(2, pressed) + f_varint(3, 0) + f_varint(4, long_press))
            self.send(self.ch_input, INPUT_EVENT, f_varint(1, int(time.time() * 1e6)) + f_bytes(4, e))
        ev(1, 0)
        t0 = time.time()
        while time.time() - t0 < hold:
            time.sleep(0.2)
            if time.time() - t0 > 0.8:
                ev(1, 1)
        time.sleep(0.05)
        ev(0, 0)

    def tap(self, x, y, drag_to=None, dur=0.25, hold=0.0):
        self.touch(0, x, y)
        time.sleep(0.1)
        if drag_to:
            n = max(5, int(dur / 0.05))
            for i in range(1, n + 1):
                self.touch(2, x + (drag_to[0] - x) * i // n, y + (drag_to[1] - y) * i // n)
                time.sleep(0.05)
            x, y = drag_to
        t0 = time.time()
        while time.time() - t0 < hold:  # keep the finger there (moves keep the touch alive)
            self.touch(2, x, y)
            time.sleep(0.1)
        self.touch(1, x, y)

    def circle(self, cx, cy, r, deg, dur):
        """Finger on a circle from the top, deg degrees (> 0 clockwise), then let go."""
        import math
        pt = lambda a: (int(cx + r * math.sin(math.radians(a))), int(cy - r * math.cos(math.radians(a))))
        self.touch(0, *pt(0))
        n = max(5, int(dur / 0.05))
        for i in range(1, n + 1):
            self.touch(2, *pt(deg * i / n))
            time.sleep(0.05)
        self.touch(1, *pt(deg))

    def rotary(self, delta):
        ev = f_varint(1, 65536) + f_varint(2, delta & 0xffffffffffffffff)
        self.send(self.ch_input, INPUT_EVENT, f_varint(1, int(time.time() * 1e6)) + f_bytes(6, f_bytes(1, ev)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5277)
    ap.add_argument("--seconds", type=float, default=8)
    ap.add_argument("--out", help="write the received H.264 stream here")
    ap.add_argument("--ping", type=float, default=2.0, help="ping interval (OpenAuto: 5 s)")
    ap.add_argument("--night", action="store_true")
    ap.add_argument("--restricted", action="store_true", help="driving status 'driving' (restrictions 25) instead of parked")
    ap.add_argument("--exlap-source", default="",
                    help="System_activeSource at start (e.g. media); tune commands only work once the radio is the source")
    ap.add_argument("--exlap-tune-reject", type=int, default=0,
                    help="refuse the first N Radio_Tune* calls (invalidParameter), to test the other variants")
    ap.add_argument("--exlap-tune-only", default="",
                    help="answer ok to every tune command, but only obey this one (a Touran: Radio_TuneFrequency)")
    ap.add_argument("--exlap-drop", type=int, default=0,
                    help="no answer to a subscribe when more than N arrived within 100 ms (the car drops bursts)")
    ap.add_argument("--exlap-touran", action="store_true",
                    help="fake ExLAP data like a Touran: no range, tank level + consumption, a function URL")
    ap.add_argument("--exlap-bare", action="store_true",
                    help="fake ExLAP server sends Init / Alive without session wrapper and closes "
                         "connections that do not answer Init within 5 s (like a MIB2 Standard)")
    ap.add_argument("--exlap", choices=["raw", "prefixed", "silent"],
                    help="offer a VW ExLAP vendor channel with a fake ExLAP server (silent: no beacons)")
    ap.add_argument("--auth-fail", action="store_true",
                    help="answer the TLS handshake with a failed AUTH_COMPLETE (certificate refused)")
    ap.add_argument("--exlap-set", action="append", default=[],  # value "a||b": changes every 3 s
                    help='ExLAP value: URL=XML, e.g. outsideTemperature=\'<Abs name="temperature" val="1.5"/>\' (repeatable), or @FILE with one per line')
    ap.add_argument("--gear-at", action="append", default=[],
                    help="send gear G at S seconds after focus: S:G (101 = P, 100 = D), repeatable")
    ap.add_argument("--night-at", action="append", default=[],
                    help="send the car's night signal V (0/1) at S seconds after focus: S:V, repeatable")
    ap.add_argument("--silent-after", type=float, default=0, help="stop sending anything after N s (car off, link stale)")
    ap.add_argument("--lose-ack", type=int, default=0, help="never acknowledge picture number N")
    ap.add_argument("--drive", action="store_true", help="send car GPS once a second, driving 50 km/h with turns")
    ap.add_argument("--straight", action="store_true", help="with --drive: straight north instead of curves")
    ap.add_argument("--no-gyro", action="store_true", help="with --drive: send no gyroscope data (cars without it)")
    ap.add_argument("--kmh", type=float, default=50, help="with --drive: speed in km/h (default 50)")
    ap.add_argument("--origin", default="52.4229,10.7865", help="with --drive: start position lat,lon")
    ap.add_argument("--tunnel", help="with --drive: no GPS from A to B seconds (e.g. 6-14), wheel speed goes on")
    ap.add_argument("--status-at", action="append", default=[],
                    help="driving status at S seconds after focus: S:V (0 = standing, 25 = driving), repeatable")
    ap.add_argument("--ta-at", action="append", default=[],
                    help="traffic announcement begins (1) or ends (0) at S seconds after focus: S:V, repeatable")
    ap.add_argument("--focus", action="append", default=[],
                    help="unsolicited audio focus state@seconds, e.g. 5@6 (car interrupts briefly), 1@9 (gives back)")
    ap.add_argument("--key", action="append", default=[],
                    help="steering wheel key code[@seconds[:hold]], e.g. 87@4 (next), 85@5 (play/pause), "
                    "87@4:3 (hold next 3 s = spool)")
    ap.add_argument("--audio-out", help="write received audio as <prefix>-ch<N>.wav")
    ap.add_argument("--sound-test", action="store_true",
                    help="tap Play on the SailAuto music page (media sound test), 2 s after video starts")
    ap.add_argument("--discovery", help="replay a ServiceDiscoveryResponse recorded by SailAuto "
                    "(discovery.bin from ~/Documents/SailAuto/<session>/) instead of the built-in one")
    ap.add_argument("--tap", action="append", default=[],
                    help="x,y[@seconds] tap on the 800x480 car screen, e.g. 300,250@3; "
                    "drag: x,y>x2,y2[~seconds moving[:seconds held]]@at")
    ap.add_argument("--circle", action="append", default=[],
                    help="cx,cy,r,deg~seconds@at: finger turns deg degrees (> 0 clockwise) on a circle from the top")
    ap.add_argument("--rotary", action="append", default=[], help="delta@seconds: rotary knob steps (> 0 clockwise)")
    args = ap.parse_args()

    hu = HeadUnit(args)
    hu.start()
    taps = []
    for t in args.tap:
        pos, _, at = t.partition("@")
        if ">" in pos:
            a, _, b = pos.partition(">")
            b, _, timing = b.partition("~")
            dur, _, hold = timing.partition(":")
            taps.append((float(at or 3), "drag", (tuple(int(v) for v in a.split(",")), tuple(int(v) for v in b.split(",")),
                                                  float(dur or 0.25), float(hold or 0))))
            continue
        x, y = (int(v) for v in pos.split(","))
        taps.append((float(at or 3), x, y))
    for c in args.circle:
        pos, _, at = c.partition("@")
        pos, _, dur = pos.partition("~")
        cx, cy, r, deg = (float(v) for v in pos.split(","))
        taps.append((float(at or 3), "circle", (cx, cy, r, deg, float(dur or 1))))
    for ro in args.rotary:
        d, _, at = ro.partition("@")
        taps.append((float(at or 3), "rotary", int(d)))
    if args.sound_test:
        taps += [(2.0, 300, 250), (3.0, 400, 330)]   # open Musik, press Play
    for k in args.key:
        code, _, at = k.partition("@")
        at, _, hold = at.partition(":")
        taps.append((float(at or 3), "key", (int(code), float(hold or 0))))
    for fo in args.focus:
        st, _, at = fo.partition("@")
        taps.append((float(at or 3), "focus", int(st)))
    for ga in args.gear_at:
        at, _, g = ga.partition(":")
        taps.append((float(at), "gear", int(g)))
    for na in args.night_at:
        at, _, v = na.partition(":")
        taps.append((float(at), "night", int(v or 1)))
    for sa in args.status_at:
        at, _, v = sa.partition(":")
        taps.append((float(at), "status", int(v or 25)))
    for ta in args.ta_at:
        at, _, v = ta.partition(":")
        taps.append((float(at), "ta", int(v or 1)))
    taps.sort(key=lambda t: t[0])

    end = time.time() + args.seconds
    while time.time() < end and not hu.done:
        if taps and hu.touch_ready and hu.focus_at and time.time() - hu.focus_at >= taps[0][0]:
            _, x, y = taps.pop(0)
            if x == "focus":
                hu.log("car focus ->", y)
                hu.send(CH_CONTROL, 0x13, f_varint(1, y) + f_varint(2, 1))
            elif x == "status":
                hu.log("driving status ->", y)
                hu.send(hu.ch_sensor, SENSOR_EVENT, f_bytes(13, f_varint(1, y)))
            elif x == "ta":
                hu.log("traffic announcement ->", y)
                hu.exlap_ta(y)
            elif x == "gear":
                hu.log("gear ->", y)
                hu.send(hu.ch_sensor, SENSOR_EVENT, f_bytes(8, f_varint(1, y)))
            elif x == "night":
                hu.log("night signal ->", y)
                hu.send(hu.ch_sensor, SENSOR_EVENT, f_bytes(10, f_varint(1, y)))
            elif x == "key":
                hu.log("key", *y)
                hu.key(*y)
            elif x == "drag":
                hu.log("drag", *y)
                hu.tap(*y[0], drag_to=y[1], dur=y[2], hold=y[3])
            elif x == "circle":
                hu.log("circle", *y)
                hu.circle(*y)
            elif x == "rotary":
                hu.log("rotary", y)
                hu.rotary(y)
            else:
                hu.log("tap", x, y)
                hu.tap(x, y)
        if args.drive and not args.no_gyro and getattr(hu, "drive_at", None) and time.time() - getattr(hu, "gyro_last", 0) >= 0.1:
            # gyroscope 10x a second: z up, counter-clockwise positive (curve drive turns clockwise 6 deg/s)
            hu.gyro_last = time.time()
            import math
            z = 0.0 if args.straight else -math.radians(6)
            def i32g(v): return int(v) & 0xffffffffffffffff
            hu.send(hu.ch_sensor, SENSOR_EVENT, f_bytes(20, f_varint(1, 0) + f_varint(2, 0) + f_varint(3, i32g(z * 1000))))
        if args.drive and getattr(hu, "drive_at", None) and time.time() - getattr(hu, "drive_last", 0) >= 1.0:
            hu.drive_last = time.time()
            t = (time.time() - hu.drive_at) * args.kmh / 50.0  # distance scales with speed
            import math
            lat0, lon0 = (float(v) for v in args.origin.split(","))
            if args.straight:
                bearing = 0.0
                lat = lat0 + 0.000125 * t        # ~13.9 m/s north
                lon = lon0
            else:
                bearing = (t * 6 * 50.0 / args.kmh) % 360 if args.kmh > 0 else 0  # slow curve, same turn rate
                lat = lat0 + 0.00012 * t * math.cos(math.radians(bearing))
                lon = lon0 + 0.0002 * t * math.sin(math.radians(bearing))
            def i32(v): return int(v) & 0xffffffffffffffff
            loc = (f_varint(1, int(time.time() * 1000)) + f_varint(2, i32(lat * 1e7)) + f_varint(3, i32(lon * 1e7))
                   + f_varint(4, 5000) + f_varint(6, int(args.kmh / 3.6 * 1000)) + f_varint(7, i32(bearing * 1e6)))
            in_tunnel = False
            if args.tunnel:
                a, b = (float(v) for v in args.tunnel.split("-"))
                in_tunnel = a <= t < b
            if not in_tunnel:
                hu.send(hu.ch_sensor, SENSOR_EVENT, f_bytes(1, loc))
            hu.send(hu.ch_sensor, SENSOR_EVENT, f_bytes(21, f_varint(1, 0 if in_tunnel else 9) + f_varint(2, 3 if in_tunnel else 14)))
            hu.send(hu.ch_sensor, SENSOR_EVENT, f_bytes(3, f_varint(1, int(args.kmh / 3.6 * 1000))))  # wheel speed
        time.sleep(0.02)

    elapsed = time.time() - (hu.focus_at or time.time())
    if args.audio_out:
        import wave
        fmt = {CH_MEDIA_AUDIO: (48000, 2), 5: (16000, 1)}
        for ch, pcm in hu.audio.items():
            rate, nch = fmt.get(ch, (48000, 2))
            with wave.open("%s-ch%d.wav" % (args.audio_out, ch), "wb") as w:
                w.setnchannels(nch); w.setsampwidth(2); w.setframerate(rate); w.writeframes(bytes(pcm))
    hu.done = True
    if hu.out:
        hu.out.close()
    print("---")
    print("channels opened : %s" % hu.opened)
    print("audio setups    : %d" % hu.audio_setups)
    print("audio start/stop: %d/%d, focus %s" % (hu.audio_starts, hu.audio_stops, hu.focus_log))
    for ch, pcm in hu.audio.items():
        print("audio ch%d bytes : %d" % (ch, len(pcm)))
    print("announcement    : lowest reserve %d ms" % (hu.reserve * 1000))
    print("codec config msgs: %d" % hu.config_msgs)
    print("video frames    : %d (%.1f fps)" % (hu.frames, hu.frames / elapsed if elapsed > 0 else 0))
    if args.exlap:
        print("exlap           : %d frames, %d logins ok, %d subscriptions" % (getattr(hu, "ex_frames", 0), getattr(hu, "ex_auth_ok", 0), len(getattr(hu, "ex_subs", []))))
    print("video bytes     : %d" % hu.video_bytes)
    print("pings/pongs     : %d/%d" % (hu.pings, hu.pongs))
    print("slowest pong    : %.2f s (simulator itself busy for up to %.2f s)" % (hu.slowest_pong, hu.own_stall))
    print("errors          : %s" % (hu.errors or "none"))
    ok = hu.frames > 0 and hu.config_msgs == 1 and not hu.errors and hu.pongs >= hu.pings - 1
    print("RESULT          :", "OK" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
