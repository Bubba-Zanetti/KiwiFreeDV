"""Kiwi FreeDV Feeder

Listens to a KiwiSDR and plays its audio into a Windows sound device, such
as a VoiceMeeter virtual input, so the standalone FreeDV app can decode it
as if it came from a radio.

Copyright (C) 2026 Bubba-Zanetti. Released under the GNU General Public License,
version 2 or (at your option) any later version. The KiwiSDR protocol
handling is based on what the kiwiclient project (jks-prv and contributors,
GPL-2.0) does; see kiwiclient_lite.py.
"""

import json
import os
import queue
import sys
import threading
import time
import tkinter as tk
import webbrowser
from tkinter import messagebox, ttk

from audio_pipeline import SD_IMPORT_ERROR, AudioOutput, Pipeline, list_output_devices
from kiwiclient_lite import KiwiAudioClient, KiwiError, parse_kiwi_address
import kiwilist

APP_NAME = "Kiwi FreeDV Feeder"
APP_VERSION = "1.0"


def settings_path():
    base = os.environ.get("APPDATA") or os.path.expanduser("~")
    folder = os.path.join(base, "KiwiFreeDV")
    os.makedirs(folder, exist_ok=True)
    return os.path.join(folder, "settings.json")


DEFAULTS = dict(
    address="", password="", tlimit_password="", ident="FreeDV monitor",
    freq_khz="7177.000", mode="USB", low_hz="50", high_hz="3000",
    agc=True, manual_gain="50", device_label="", out_rate="Device default",
    gain_db=0.0, buffer_ms="400", auto_reconnect=True, my_location="",
    recent=[],
)

S9_DBM = -73.0


def s_units(dbm):
    if dbm is None:
        return ""
    if dbm <= S9_DBM:
        s = max(0, int(round(9 + (dbm - S9_DBM) / 6.0)))
        return "S%d" % s
    return "S9+%d" % int(round(dbm - S9_DBM))


class KiwiListWindow(tk.Toplevel):
    """Browse the public KiwiSDR list and pick one."""

    def __init__(self, app):
        super().__init__(app.root)
        self.app = app
        self.title("Public KiwiSDR receivers")
        self.geometry("980x520")
        self.items = []
        top = ttk.Frame(self, padding=6)
        top.pack(fill="x")
        ttk.Label(top, text="Search:").pack(side="left")
        self.filter_var = tk.StringVar()
        e = ttk.Entry(top, textvariable=self.filter_var, width=24)
        e.pack(side="left", padx=4)
        e.bind("<KeyRelease>", lambda ev: self.refresh_view())
        ttk.Label(top, text="Your location (lat, lon) for distance:").pack(side="left", padx=(12, 2))
        self.loc_var = tk.StringVar(value=app.settings.get("my_location", ""))
        le = ttk.Entry(top, textvariable=self.loc_var, width=18)
        le.pack(side="left")
        le.bind("<Return>", lambda ev: self.refresh_view())
        self.free_only = tk.BooleanVar(value=True)
        ttk.Checkbutton(top, text="Free channel only", variable=self.free_only,
                        command=self.refresh_view).pack(side="left", padx=8)
        ttk.Button(top, text="Reload", command=self.load).pack(side="right")

        cols = ("name", "loc", "users", "snr", "dist", "url")
        heads = ("Name", "Location", "Users", "SNR dB", "km", "Address")
        widths = (330, 210, 60, 60, 70, 230)
        frame = ttk.Frame(self)
        frame.pack(fill="both", expand=True, padx=6)
        self.tree = ttk.Treeview(frame, columns=cols, show="headings")
        for c, h, w in zip(cols, heads, widths):
            self.tree.heading(c, text=h, command=lambda c=c: self.sort_by(c))
            self.tree.column(c, width=w, anchor="w")
        sb = ttk.Scrollbar(frame, orient="vertical", command=self.tree.yview)
        self.tree.configure(yscrollcommand=sb.set)
        self.tree.pack(side="left", fill="both", expand=True)
        sb.pack(side="right", fill="y")
        self.tree.bind("<Double-1>", lambda ev: self.choose())

        bottom = ttk.Frame(self, padding=6)
        bottom.pack(fill="x")
        self.status = ttk.Label(bottom, text="Loading the list ...")
        self.status.pack(side="left")
        ttk.Button(bottom, text="Use this Kiwi", command=self.choose).pack(side="right")
        self.sort_key = "dist"
        self.load()

    def load(self):
        self.status.config(text="Loading the list ...")

        def work():
            try:
                items = kiwilist.fetch_list()
                self.after(0, lambda: self.loaded(items, None))
            except Exception as e:
                self.after(0, lambda e=e: self.loaded([], e))
        threading.Thread(target=work, daemon=True).start()

    def loaded(self, items, err):
        if err:
            self.status.config(text=str(err))
            return
        self.items = items
        self.refresh_view()

    def my_latlon(self):
        try:
            lat, lon = [float(v) for v in self.loc_var.get().split(",")]
            return lat, lon
        except ValueError:
            return None

    def sort_by(self, key):
        self.sort_key = key
        self.refresh_view()

    def refresh_view(self):
        me = self.my_latlon()
        if me:
            self.app.settings["my_location"] = self.loc_var.get()
        try:
            f_hz = float(self.app.freq_var.get()) * 1000
        except ValueError:
            f_hz = None
        q = self.filter_var.get().lower().strip()
        rows = []
        for it in self.items:
            if f_hz and not (it["band_lo_hz"] <= f_hz <= it["band_hi_hz"]):
                continue
            if self.free_only.get() and it["users_max"] and it["users"] >= it["users_max"]:
                continue
            if q and q not in (it["name"] + " " + it["loc"] + " " + it["url"]).lower():
                continue
            d = kiwilist.distance_km(me, it["latlon"]) if me else None
            rows.append((it, d))
        key = self.sort_key
        if key == "dist":
            rows.sort(key=lambda r: (r[1] is None, r[1] or 0))
        elif key == "snr":
            rows.sort(key=lambda r: -float(r[0]["snr"] or 0))
        elif key == "users":
            rows.sort(key=lambda r: r[0]["users"])
        else:
            rows.sort(key=lambda r: str(r[0].get(key, "")).lower())
        self.tree.delete(*self.tree.get_children())
        for it, d in rows:
            self.tree.insert("", "end", values=(
                it["name"], it["loc"], "%d/%d" % (it["users"], it["users_max"]),
                it["snr"], "" if d is None else "%.0f" % d, it["url"]))
        self.status.config(text="%d receivers shown (covering %s kHz). Double-click to choose."
                           % (len(rows), self.app.freq_var.get()))

    def choose(self):
        sel = self.tree.selection()
        if not sel:
            return
        url = self.tree.item(sel[0], "values")[5]
        self.app.addr_var.set(url)
        self.destroy()


class App:
    def __init__(self, root):
        self.root = root
        self.settings = dict(DEFAULTS)
        self._load_settings()
        self.events = queue.Queue()
        self.client = None
        self.pipeline = None
        self.output = None
        self.user_stopped = True
        self.reconnect_attempts = 0
        self.reconnect_job = None
        self.stream_started_at = None
        self.devices = []

        root.title("%s %s" % (APP_NAME, APP_VERSION))
        root.protocol("WM_DELETE_WINDOW", self.on_close)
        self._build()
        self.refresh_devices()
        self.root.after(150, self.poll)

    # ---------- settings
    def _load_settings(self):
        try:
            with open(settings_path(), "r", encoding="utf-8") as f:
                self.settings.update(json.load(f))
        except (OSError, ValueError):
            pass

    def _save_settings(self):
        s = self.settings
        s.update(
            address=self.addr_var.get(), password=self.pw_var.get(),
            tlimit_password=self.tlpw_var.get(), ident=self.ident_var.get(),
            freq_khz=self.freq_var.get(), mode=self.mode_var.get(),
            low_hz=self.low_var.get(), high_hz=self.high_var.get(),
            agc=self.agc_var.get(), manual_gain=self.mgain_var.get(),
            device_label=self.dev_var.get(), out_rate=self.rate_var.get(),
            gain_db=float(self.gain_var.get()), buffer_ms=self.buf_var.get(),
            auto_reconnect=self.auto_var.get())
        try:
            with open(settings_path(), "w", encoding="utf-8") as f:
                json.dump(s, f, indent=2)
        except OSError as e:
            self.log("Couldn't save settings: %s" % e)

    # ---------- layout
    def _build(self):
        s = self.settings
        pad = dict(padx=4, pady=3)
        main = ttk.Frame(self.root, padding=8)
        main.pack(fill="both", expand=True)

        kf = ttk.LabelFrame(main, text="KiwiSDR", padding=6)
        kf.pack(fill="x")
        ttk.Label(kf, text="Address").grid(row=0, column=0, sticky="w", **pad)
        self.addr_var = tk.StringVar(value=s["address"])
        self.addr_box = ttk.Combobox(kf, textvariable=self.addr_var, width=46,
                                     values=s.get("recent", []))
        self.addr_box.grid(row=0, column=1, columnspan=3, sticky="we", **pad)
        ttk.Button(kf, text="Public list ...", command=self.open_list).grid(row=0, column=4, **pad)
        ttk.Button(kf, text="Open in browser", command=self.open_browser).grid(row=0, column=5, **pad)
        ttk.Label(kf, text="Password").grid(row=1, column=0, sticky="w", **pad)
        self.pw_var = tk.StringVar(value=s["password"])
        ttk.Entry(kf, textvariable=self.pw_var, width=14, show="*").grid(row=1, column=1, sticky="w", **pad)
        ttk.Label(kf, text="Time-limit password").grid(row=1, column=2, sticky="e", **pad)
        self.tlpw_var = tk.StringVar(value=s["tlimit_password"])
        ttk.Entry(kf, textvariable=self.tlpw_var, width=14, show="*").grid(row=1, column=3, sticky="w", **pad)
        ttk.Label(kf, text="Name shown on Kiwi").grid(row=2, column=0, sticky="w", **pad)
        self.ident_var = tk.StringVar(value=s["ident"])
        ttk.Entry(kf, textvariable=self.ident_var, width=22).grid(row=2, column=1, sticky="w", **pad)
        ttk.Label(kf, text="(blank passwords are fine for public Kiwis)",
                  foreground="gray").grid(row=2, column=2, columnspan=3, sticky="w", **pad)

        tf = ttk.LabelFrame(main, text="Tuning", padding=6)
        tf.pack(fill="x", pady=(6, 0))
        ttk.Label(tf, text="Frequency kHz").grid(row=0, column=0, sticky="w", **pad)
        self.freq_var = tk.StringVar(value=s["freq_khz"])
        fe = ttk.Entry(tf, textvariable=self.freq_var, width=12)
        fe.grid(row=0, column=1, sticky="w", **pad)
        fe.bind("<Return>", lambda ev: self.apply_tuning())
        ttk.Label(tf, text="Mode").grid(row=0, column=2, sticky="e", **pad)
        self.mode_var = tk.StringVar(value=s["mode"])
        mc = ttk.Combobox(tf, textvariable=self.mode_var, values=("USB", "LSB"),
                          width=6, state="readonly")
        mc.grid(row=0, column=3, sticky="w", **pad)
        mc.bind("<<ComboboxSelected>>", lambda ev: self.apply_tuning())
        ttk.Label(tf, text="Passband Hz").grid(row=0, column=4, sticky="e", **pad)
        self.low_var = tk.StringVar(value=s["low_hz"])
        self.high_var = tk.StringVar(value=s["high_hz"])
        le = ttk.Entry(tf, textvariable=self.low_var, width=6)
        le.grid(row=0, column=5, **pad)
        ttk.Label(tf, text="to").grid(row=0, column=6)
        he = ttk.Entry(tf, textvariable=self.high_var, width=6)
        he.grid(row=0, column=7, **pad)
        for w in (le, he):
            w.bind("<Return>", lambda ev: self.apply_tuning())
        ttk.Button(tf, text="Tune", command=self.apply_tuning).grid(row=0, column=8, **pad)
        self.agc_var = tk.BooleanVar(value=s["agc"])
        ttk.Checkbutton(tf, text="Kiwi AGC", variable=self.agc_var,
                        command=self.apply_agc).grid(row=1, column=0, sticky="w", **pad)
        ttk.Label(tf, text="Manual RF gain (AGC off)").grid(row=1, column=1, columnspan=2, sticky="e", **pad)
        self.mgain_var = tk.StringVar(value=s["manual_gain"])
        ge = ttk.Entry(tf, textvariable=self.mgain_var, width=6)
        ge.grid(row=1, column=3, sticky="w", **pad)
        ge.bind("<Return>", lambda ev: self.apply_agc())
        ttk.Label(tf, text="Kiwi noise reduction, blanker and notch stay off (they upset FreeDV).",
                  foreground="gray").grid(row=1, column=4, columnspan=5, sticky="w", **pad)

        of = ttk.LabelFrame(main, text="Audio output (pick a VoiceMeeter input)", padding=6)
        of.pack(fill="x", pady=(6, 0))
        ttk.Label(of, text="Device").grid(row=0, column=0, sticky="w", **pad)
        self.dev_var = tk.StringVar(value=s["device_label"])
        self.dev_box = ttk.Combobox(of, textvariable=self.dev_var, width=60, state="readonly")
        self.dev_box.grid(row=0, column=1, columnspan=4, sticky="we", **pad)
        ttk.Button(of, text="Refresh", command=self.refresh_devices).grid(row=0, column=5, **pad)
        ttk.Label(of, text="Sample rate").grid(row=1, column=0, sticky="w", **pad)
        self.rate_var = tk.StringVar(value=s["out_rate"])
        ttk.Combobox(of, textvariable=self.rate_var, width=14, state="readonly",
                     values=("Device default", "48000", "44100")).grid(row=1, column=1, sticky="w", **pad)
        ttk.Label(of, text="Buffer ms").grid(row=1, column=2, sticky="e", **pad)
        self.buf_var = tk.StringVar(value=s["buffer_ms"])
        ttk.Combobox(of, textvariable=self.buf_var, width=6, state="readonly",
                     values=("200", "400", "800", "1500")).grid(row=1, column=3, sticky="w", **pad)
        ttk.Label(of, text="Output gain dB").grid(row=2, column=0, sticky="w", **pad)
        self.gain_var = tk.DoubleVar(value=float(s["gain_db"]))
        ttk.Scale(of, from_=-30, to=20, variable=self.gain_var, length=260,
                  command=lambda v: self.apply_gain()).grid(row=2, column=1, columnspan=2, sticky="w", **pad)
        self.gain_lbl = ttk.Label(of, text="")
        self.gain_lbl.grid(row=2, column=3, sticky="w", **pad)

        cf = ttk.Frame(main, padding=(0, 8, 0, 0))
        cf.pack(fill="x")
        self.connect_btn = ttk.Button(cf, text="Connect", command=self.connect)
        self.connect_btn.pack(side="left")
        self.disconnect_btn = ttk.Button(cf, text="Disconnect", command=self.disconnect, state="disabled")
        self.disconnect_btn.pack(side="left", padx=6)
        self.auto_var = tk.BooleanVar(value=s["auto_reconnect"])
        ttk.Checkbutton(cf, text="Reconnect if the connection drops (not after the Kiwi's time limits)",
                        variable=self.auto_var).pack(side="left", padx=10)

        mf = ttk.LabelFrame(main, text="Status", padding=6)
        mf.pack(fill="x", pady=(6, 0))
        self.status_lbl = ttk.Label(mf, text="Not connected", font=("Segoe UI", 10, "bold"))
        self.status_lbl.grid(row=0, column=0, columnspan=4, sticky="w", **pad)
        ttk.Label(mf, text="Signal").grid(row=1, column=0, sticky="w", **pad)
        self.smeter = ttk.Progressbar(mf, length=260, maximum=100)
        self.smeter.grid(row=1, column=1, sticky="w", **pad)
        self.smeter_lbl = ttk.Label(mf, text="", width=22)
        self.smeter_lbl.grid(row=1, column=2, sticky="w", **pad)
        ttk.Label(mf, text="Output level").grid(row=2, column=0, sticky="w", **pad)
        self.level = ttk.Progressbar(mf, length=260, maximum=100)
        self.level.grid(row=2, column=1, sticky="w", **pad)
        self.level_lbl = ttk.Label(mf, text="", width=22)
        self.level_lbl.grid(row=2, column=2, sticky="w", **pad)
        self.info_lbl = ttk.Label(mf, text="", foreground="gray")
        self.info_lbl.grid(row=3, column=0, columnspan=4, sticky="w", **pad)

        lf = ttk.LabelFrame(main, text="Log", padding=4)
        lf.pack(fill="both", expand=True, pady=(6, 0))
        self.log_box = tk.Text(lf, height=7, width=90, state="disabled", wrap="word")
        self.log_box.pack(fill="both", expand=True)
        self.apply_gain()
        if SD_IMPORT_ERROR:
            self.log("Sound output isn't available on this computer: %s" % SD_IMPORT_ERROR)

    # ---------- helpers
    def log(self, text):
        self.log_box.config(state="normal")
        self.log_box.insert("end", time.strftime("%H:%M:%S  ") + text + "\n")
        lines = int(self.log_box.index("end-1c").split(".")[0])
        if lines > 400:
            self.log_box.delete("1.0", "%d.0" % (lines - 400))
        self.log_box.see("end")
        self.log_box.config(state="disabled")

    def set_status(self, text):
        self.status_lbl.config(text=text)

    def refresh_devices(self):
        try:
            self.devices = list_output_devices()
        except Exception as e:
            self.devices = []
            self.log("Couldn't list sound devices: %s" % e)
        labels = [d["label"] for d in self.devices]
        # VoiceMeeter inputs first, then the rest
        labels.sort(key=lambda l: (0 if "voicemeeter" in l.lower() and "input" in l.lower() else 1, l.lower()))
        self.dev_box["values"] = labels
        if self.dev_var.get() not in labels:
            self.dev_var.set(labels[0] if labels else "")

    def device_by_label(self, label):
        for d in self.devices:
            if d["label"] == label:
                return d
        return None

    def tuning_values(self):
        f = float(self.freq_var.get())
        lo = int(float(self.low_var.get()))
        hi = int(float(self.high_var.get()))
        if not (0 <= lo < hi <= 6000):
            raise ValueError("Passband must be like 50 to 3000 Hz (low below high, at most 6000).")
        if not (0 < f <= 32000):
            raise ValueError("Frequency must be in kHz, between 0 and 32000.")
        return f, self.mode_var.get().lower(), lo, hi

    def open_list(self):
        KiwiListWindow(self)

    def open_browser(self):
        try:
            host, port, secure, _, _ = parse_kiwi_address(self.addr_var.get())
            f, mode, _, _ = self.tuning_values()
        except ValueError as e:
            messagebox.showerror(APP_NAME, str(e))
            return
        scheme = "https" if secure else "http"
        webbrowser.open("%s://%s:%d/?f=%.2f%s" % (scheme, host, port, f, mode))

    # ---------- actions
    def apply_tuning(self):
        try:
            f, mode, lo, hi = self.tuning_values()
        except ValueError as e:
            messagebox.showerror(APP_NAME, str(e))
            return
        if self.client:
            try:
                self.client.tune(f, mode, lo, hi)
                self.log("Tuned to %.3f kHz %s, %d to %d Hz" % (f, mode.upper(), lo, hi))
            except KiwiError as e:
                self.log(str(e))

    def apply_agc(self):
        if self.client:
            try:
                g = int(float(self.mgain_var.get()))
            except ValueError:
                g = 50
            self.client.set_agc(self.agc_var.get(), g)

    def apply_gain(self):
        g = float(self.gain_var.get())
        self.gain_lbl.config(text="%+.0f dB" % g)
        if self.pipeline:
            self.pipeline.set_gain_db(g)

    def connect(self):
        try:
            host, port, secure, url_f, url_mode = parse_kiwi_address(self.addr_var.get())
            if url_f:
                self.freq_var.set("%.3f" % url_f)
            if url_mode in ("usb", "lsb"):
                self.mode_var.set(url_mode.upper())
            f, mode, lo, hi = self.tuning_values()
        except ValueError as e:
            messagebox.showerror(APP_NAME, str(e))
            return
        dev = self.device_by_label(self.dev_var.get())
        if dev is None:
            messagebox.showerror(APP_NAME, "Pick an output device first (for example VoiceMeeter Aux Input).")
            return
        rate = dev["default_rate"] if self.rate_var.get() == "Device default" else int(self.rate_var.get())
        addr = self.addr_var.get().strip()
        recent = [addr] + [a for a in self.settings.get("recent", []) if a != addr]
        self.settings["recent"] = recent[:12]
        self.addr_box["values"] = self.settings["recent"]
        self._save_settings()

        self.user_stopped = False
        self.reconnect_attempts = 0
        self._target = dict(host=host, port=port, secure=secure, rate=rate, dev=dev,
                            tuning=(f, mode, lo, hi))
        self._start_session()

    def _start_session(self):
        t = self._target
        self._stop_session()
        try:
            self.pipeline = Pipeline(t["rate"], target_ms=int(self.buf_var.get()),
                                     gain_db=float(self.gain_var.get()))
            self.output = AudioOutput(self.pipeline, t["dev"]["index"], t["rate"], t["dev"]["hostapi"])
            self.output.start()
        except Exception as e:
            self.pipeline = None
            self.output = None
            self.user_stopped = True
            messagebox.showerror(APP_NAME, "Couldn't open %s at %d Hz:\n%s"
                                 % (t["dev"]["label"], t["rate"], e))
            return
        self.log("Audio out: %s at %d Hz" % (t["dev"]["label"], t["rate"]))
        ev = self.events
        pipe = self.pipeline
        self.client = KiwiAudioClient(
            t["host"], t["port"], secure=t["secure"], password=self.pw_var.get(),
            tlimit_password=self.tlpw_var.get(), ident=self.ident_var.get(),
            on_audio=lambda x, sr, rssi: pipe.feed(x, sr),
            on_status=lambda s: ev.put(("status", s)),
            on_closed=lambda err, c=None: ev.put(("closed", err)))
        f, mode, lo, hi = t["tuning"]
        self.client.tune(f, mode, lo, hi)
        try:
            g = int(float(self.mgain_var.get()))
        except ValueError:
            g = 50
        self.client.set_agc(self.agc_var.get(), g)
        self.client.start()
        self.stream_started_at = time.monotonic()
        self.connect_btn.config(state="disabled")
        self.disconnect_btn.config(state="normal")

    def _stop_session(self):
        if self.client:
            c = self.client
            self.client = None
            c.on_closed = lambda err: None
            c.stop()
        if self.output:
            try:
                self.output.close()
            except Exception:
                pass
            self.output = None
        self.pipeline = None

    def disconnect(self):
        self.user_stopped = True
        if self.reconnect_job:
            self.root.after_cancel(self.reconnect_job)
            self.reconnect_job = None
        self._stop_session()
        self.set_status("Not connected")
        self.log("Disconnected.")
        self.connect_btn.config(state="normal")
        self.disconnect_btn.config(state="disabled")

    def on_closed(self, err):
        streamed_for = time.monotonic() - (self.stream_started_at or time.monotonic())
        self._stop_session()
        if self.user_stopped:
            return
        msg = str(err) if err else "The connection ended."
        self.log(msg)
        retry = bool(err is not None and getattr(err, "retry_ok", False))
        if streamed_for > 120:
            self.reconnect_attempts = 0
        if retry and self.auto_var.get() and self.reconnect_attempts < 8:
            delay = min(60, 5 * (2 ** self.reconnect_attempts))
            self.reconnect_attempts += 1
            self.set_status("Connection dropped. Reconnecting in %d s (try %d of 8) ..."
                            % (delay, self.reconnect_attempts))
            self.reconnect_job = self.root.after(delay * 1000, self._reconnect)
        else:
            self.user_stopped = True
            self.set_status("Stopped: " + msg)
            self.connect_btn.config(state="normal")
            self.disconnect_btn.config(state="disabled")

    def _reconnect(self):
        self.reconnect_job = None
        if not self.user_stopped:
            self.log("Reconnecting ...")
            self._start_session()

    def poll(self):
        try:
            while True:
                kind, val = self.events.get_nowait()
                if kind == "status":
                    self.set_status(val)
                    self.log(val)
                elif kind == "closed":
                    self.on_closed(val)
        except queue.Empty:
            pass
        c, p = self.client, self.pipeline
        if c and c.rssi is not None:
            self.smeter["value"] = max(0, min(100, (c.rssi + 127) / 0.8))
            self.smeter_lbl.config(text="%s  %.0f dBm%s" % (s_units(c.rssi), c.rssi,
                                                            "  ADC OVL" if c.adc_overload else ""))
        else:
            self.smeter["value"] = 0
            self.smeter_lbl.config(text="")
        if p and c and c.sample_rate:
            self.level["value"] = max(0, min(100, (p.peak_db + 60) / 0.6))
            self.level_lbl.config(text="peak %.0f dBFS%s" % (p.peak_db, "  CLIPPING" if p.peak_db > -0.5 else ""))
            self.info_lbl.config(text="Kiwi %s, audio %.3f Hz -> %d Hz, buffer %.0f ms, clock trim %+.0f ppm, gaps %d"
                                 % (c.version or "?", c.sample_rate, int(p.out_rate), p.buffer_ms(),
                                    p.drift_ppm(), p.fifo.underruns))
        else:
            self.level["value"] = 0
            self.level_lbl.config(text="")
        self.root.after(150, self.poll)

    def on_close(self):
        self._save_settings()
        self.user_stopped = True
        self._stop_session()
        self.root.destroy()


def main():
    root = tk.Tk()
    try:
        ttk.Style().theme_use("vista" if sys.platform == "win32" else "clam")
    except tk.TclError:
        pass
    App(root)
    root.mainloop()


if __name__ == "__main__":
    main()
