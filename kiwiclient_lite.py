"""Minimal KiwiSDR audio (SND) client.

Written for Kiwi FreeDV Feeder. The KiwiSDR WebSocket protocol used here was
learned from the open-source kiwiclient project by jks-prv and contributors
(https://github.com/jks-prv/kiwiclient, GPL-2.0). This file is a fresh,
smaller implementation and is released under GPL-2.0-or-later as well.

Only what a listener needs: connect, authenticate, tune (USB/LSB/AM/CW),
AGC, and receive 16-bit mono audio plus the S-meter. Kiwi-side noise
reduction, noise blanker and notch are never turned on, because they upset
digital-voice decoders such as FreeDV.
"""

import struct
import threading
import time
import urllib.parse

import numpy as np
import websocket  # pip package "websocket-client"

CLIENT_VERSION = "1.0"

SND_FLAG_ADC_OVFL = 0x02
SND_FLAG_STEREO = 0x08
SND_FLAG_COMPRESSED = 0x10
SND_FLAG_LITTLE_ENDIAN = 0x80

# --- IMA ADPCM (only used if a Kiwi ignores our request for uncompressed audio)
_STEP = (
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41,
    45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190,
    209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724,
    796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
    2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132,
    7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
    22385, 24623, 27086, 29794, 32767)
_INDEX_ADJ = (-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8)


class ImaAdpcmDecoder:
    def __init__(self):
        self.index = 0
        self.prev = 0

    def _one(self, code):
        step = _STEP[self.index]
        self.index = min(max(self.index + _INDEX_ADJ[code], 0), 88)
        diff = step >> 3
        if code & 1:
            diff += step >> 2
        if code & 2:
            diff += step >> 1
        if code & 4:
            diff += step
        if code & 8:
            diff = -diff
        self.prev = min(max(self.prev + diff, -32768), 32767)
        return self.prev

    def decode(self, data):
        out = np.empty(len(data) * 2, dtype=np.int16)
        j = 0
        for b in data:
            out[j] = self._one(b & 0x0F)
            out[j + 1] = self._one(b >> 4)
            j += 2
        return out


# --- errors
class KiwiError(Exception):
    """Base class. `retry_ok` says whether reconnecting automatically is fair."""
    retry_ok = False


class KiwiNetworkError(KiwiError):
    retry_ok = True


class KiwiBusyError(KiwiError):
    pass


class KiwiPasswordError(KiwiError):
    pass


class KiwiLimitError(KiwiError):
    """Time limit, inactivity timeout or daily IP limit set by the Kiwi's owner."""
    pass


_BADP = {
    "1": "Wrong password, or every free channel needs a password.",
    "2": "The Kiwi is still starting up. Try again in a minute.",
    "5": "This Kiwi doesn't allow a second connection from your IP address.",
    "6": "The Kiwi is updating its database. Try again in a minute.",
}


def parse_kiwi_address(text):
    """Accepts 'host', 'host:port', 'http://host:port/?f=7177usb' and so on.

    Returns (host, port, secure, freq_khz or None, mode or None).
    """
    text = text.strip()
    if not text:
        raise ValueError("Enter a KiwiSDR address, e.g. mykiwi.example.org:8073")
    if "://" not in text:
        text = "http://" + text
    u = urllib.parse.urlparse(text)
    if not u.hostname:
        raise ValueError("Couldn't read a host name from that address.")
    secure = u.scheme in ("https", "wss")
    port = u.port or (443 if secure else 8073)
    freq = mode = None
    q = urllib.parse.parse_qs(u.query)
    f = (q.get("f") or q.get("F") or [None])[0]
    if f:
        num = ""
        for ch in f:
            if ch.isdigit() or ch == ".":
                num += ch
            else:
                break
        rest = f[len(num):].lower()
        try:
            freq = float(num) if num else None
        except ValueError:
            freq = None
        for m in ("usb", "lsb", "am", "cw"):
            if rest.startswith(m):
                mode = m
                break
    return u.hostname, port, secure, freq, mode


class KiwiAudioClient:
    """Connects to one KiwiSDR and delivers audio blocks to a callback.

    Callbacks (called from the client thread):
      on_audio(samples_float32_mono, sample_rate, rssi_dbm)
      on_status(text)
      on_closed(error_or_None)
    """

    def __init__(self, host, port, secure=False, password="", tlimit_password="",
                 ident="FreeDV monitor", on_audio=None, on_status=None,
                 on_closed=None, compression=False, connect_timeout=10.0):
        self.host = host
        self.port = int(port)
        self.secure = secure
        self.password = password or ""
        self.tlimit_password = tlimit_password or ""
        self.ident = ident or "FreeDV monitor"
        self.on_audio = on_audio or (lambda *a: None)
        self.on_status = on_status or (lambda *a: None)
        self.on_closed = on_closed or (lambda *a: None)
        self.compression = compression
        self.connect_timeout = connect_timeout

        self.sample_rate = None
        self.freq_offset_khz = 0.0
        self.version = None
        self.users_max = None
        self.rssi = None
        self.adc_overload = False
        self.messages = {}
        self._ws = None
        self._send_lock = threading.Lock()
        self._thread = None
        self._stop = threading.Event()
        self._ready = False
        self._decoder = ImaAdpcmDecoder()
        self._limit_notice = None
        self._tuning = dict(freq_khz=7177.0, mode="usb", low=50, high=3000)
        self._agc = dict(on=True, gain=50)

    # ---- public API
    def start(self):
        self._stop.clear()
        self._thread = threading.Thread(target=self._run, name="kiwi", daemon=True)
        self._thread.start()

    def stop(self):
        self._stop.set()
        ws = self._ws
        if ws is not None:
            try:
                ws.close(timeout=1)
            except Exception:
                pass

    def join(self, timeout=None):
        if self._thread:
            self._thread.join(timeout)

    def tune(self, freq_khz, mode, low_hz, high_hz):
        mode = mode.lower()
        if mode == "lsb" and low_hz >= 0 and high_hz > 0:
            low_hz, high_hz = -high_hz, -low_hz  # LSB passband sits below the carrier
        self._tuning = dict(freq_khz=float(freq_khz), mode=mode,
                            low=int(low_hz), high=int(high_hz))
        if self._ready:
            self._send_tuning()

    def set_agc(self, on, manual_gain=50):
        self._agc = dict(on=bool(on), gain=int(manual_gain))
        if self._ready:
            self._send_agc()

    # ---- internals
    def _url(self):
        scheme = "wss" if self.secure else "ws"
        ts = int(time.time() * 1000) & 0x7FFFFFFF
        return "%s://%s:%d/%d/SND" % (scheme, self.host, self.port, ts)

    def _send(self, msg):
        ws = self._ws
        if ws is None:
            return
        with self._send_lock:
            ws.send(msg)

    def _send_tuning(self):
        t = self._tuning
        base = t["freq_khz"] - (self.freq_offset_khz or 0.0)
        if base < 0:
            raise KiwiError("That frequency is below this Kiwi's range.")
        self._send("SET mod=%s low_cut=%d high_cut=%d freq=%.3f"
                   % (t["mode"], t["low"], t["high"], base))

    def _send_agc(self):
        a = self._agc
        self._send("SET agc=%d hang=0 thresh=-100 slope=6 decay=1000 manGain=%d"
                   % (1 if a["on"] else 0, a["gain"]))

    def _auth(self):
        pw = self.password
        if self.tlimit_password:
            self._send("SET auth t=kiwi p=%s ipl=%s" % (pw or "#", self.tlimit_password))
        else:
            self._send("SET auth t=kiwi p=%s" % pw)

    def _start_receiving(self):
        self._send("SET squelch=0 max=0")
        self._send("SET genattn=0")
        self._send("SET gen=0 mix=-1")
        self._send("SET ident_user=%s" % urllib.parse.quote(self.ident))
        self._send_tuning()
        self._send_agc()
        self._send("SET compression=%d" % (1 if self.compression else 0))
        self._send("SET keepalive")
        self._ready = True
        self.on_status("Receiving from %s:%d" % (self.host, self.port))

    def _handle_msg(self, body):
        for pair in body.split(" "):
            if not pair:
                continue
            name, _, value = pair.partition("=")
            value = urllib.parse.unquote(value)
            self.messages[name] = value
            if name == "too_busy":
                raise KiwiBusyError("All %s channels on this Kiwi are in use." % value)
            if name == "badp" and value not in ("0", ""):
                raise KiwiPasswordError(_BADP.get(value, "The Kiwi refused the connection (code %s)." % value))
            if name == "down":
                raise KiwiBusyError("This Kiwi is down or being updated.")
            if name == "redirect":
                raise KiwiError("This Kiwi redirects to %s. Use that address instead." % value)
            # Limit notices: the Kiwi may also send some of these at login just to
            # announce its settings, so they are only recorded here and used to
            # explain a disconnect that follows soon after.
            if name.startswith(("inactivity_timeout", "ip_limit", "kiwi_kick", "tlimit")):
                self._limit_notice = (name, time.monotonic())
            if name in ("version_maj", "version_min"):
                maj = self.messages.get("version_maj", "?")
                mnr = self.messages.get("version_min", "?")
                self.version = "%s.%s" % (maj, mnr)
            elif name == "freq_offset":
                try:
                    self.freq_offset_khz = float(value)
                except ValueError:
                    pass
            elif name == "audio_rate":
                self._send("SET AR OK in=%d out=44100" % int(float(value)))
            elif name == "sample_rate":
                self.sample_rate = float(value)
                self._start_receiving()

    def _handle_snd(self, body):
        if len(body) < 7:
            return
        flags, _seq = struct.unpack("<BI", body[0:5])
        (smeter,) = struct.unpack(">H", body[5:7])
        data = body[7:]
        self.rssi = 0.1 * smeter - 127.0
        self.adc_overload = bool(flags & SND_FLAG_ADC_OVFL)
        if flags & SND_FLAG_STEREO:
            data = data[10:]  # skip GPS timestamp; IQ mode isn't used here
            iq = np.frombuffer(data, dtype=">i2").astype(np.float32) / 32768.0
            samples = iq[0::2]
        elif flags & SND_FLAG_COMPRESSED:
            samples = self._decoder.decode(data).astype(np.float32) / 32768.0
        else:
            dt = "<i2" if flags & SND_FLAG_LITTLE_ENDIAN else ">i2"
            samples = np.frombuffer(data, dtype=dt).astype(np.float32) / 32768.0
        if self.sample_rate:
            self.on_audio(samples, self.sample_rate, self.rssi)

    def _run(self):
        err = None
        try:
            self.on_status("Connecting to %s:%d ..." % (self.host, self.port))
            ws = websocket.WebSocket()
            try:
                ws.connect(self._url(), timeout=self.connect_timeout,
                           header=["User-Agent: KiwiFreeDVFeeder/%s" % CLIENT_VERSION],
                           redirect_limit=3)
            except (OSError, websocket.WebSocketException) as e:
                raise KiwiNetworkError("Couldn't connect: %s" % e)
            self._ws = ws
            ws.settimeout(1.0)
            self._auth()
            self.on_status("Connected, waiting for the Kiwi ...")
            last_ka = time.monotonic()
            last_data = time.monotonic()
            while not self._stop.is_set():
                try:
                    op, msg = ws.recv_data()
                except websocket.WebSocketTimeoutException:
                    msg = None
                    op = None
                except (OSError, websocket.WebSocketConnectionClosedException) as e:
                    if self._stop.is_set():
                        break
                    raise KiwiNetworkError("Connection lost: %s" % e)
                now = time.monotonic()
                if op == websocket.ABNF.OPCODE_CLOSE:
                    if self._stop.is_set():
                        break
                    raise KiwiNetworkError("The Kiwi closed the connection.")
                if msg:
                    last_data = now
                    tag = bytes(msg[0:3])
                    if tag == b"MSG":
                        self._handle_msg(bytes(msg[4:]).decode("utf-8", "replace"))
                    elif tag == b"SND":
                        self._handle_snd(bytes(msg[3:]))
                    # W/F and EXT frames are ignored
                if now - last_ka >= 1.0:
                    self._send("SET keepalive")
                    last_ka = now
                if now - last_data > 20.0:
                    raise KiwiNetworkError("No data from the Kiwi for 20 seconds.")
        except KiwiError as e:
            err = e
        except Exception as e:  # unexpected; report it rather than die silently
            err = KiwiNetworkError("Unexpected error: %r" % (e,))
        finally:
            self._ready = False
            ws = self._ws
            self._ws = None
            if ws is not None:
                try:
                    ws.close(timeout=1)
                except Exception:
                    pass
            # If the Kiwi closed us soon after a limit notice, report the limit
            # (and don't auto-reconnect: the limit is the Kiwi owner's rule).
            ln = self._limit_notice
            if isinstance(err, KiwiNetworkError) and ln and time.monotonic() - ln[1] < 15:
                if ln[0].startswith("ip_limit"):
                    err = KiwiLimitError("You've reached this Kiwi's time limit for your IP address.")
                elif ln[0].startswith("kiwi_kick"):
                    err = KiwiLimitError("The Kiwi's owner disconnected this channel.")
                else:
                    err = KiwiLimitError("The Kiwi's time limit was reached.")
            self.on_closed(err)
