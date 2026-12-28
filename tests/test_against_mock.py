"""End-to-end tests against the fake Kiwi: protocol, audio quality, errors.

Run from the kiwi-freedv folder:  python -m tests.test_against_mock
(needs: pip install websockets scipy, in addition to requirements.txt)
"""

import asyncio
import os
import sys
import threading
import time
import types

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)

import mock_kiwi  # noqa: E402
from audio_pipeline import Pipeline  # noqa: E402
from kiwiclient_lite import (KiwiAudioClient, KiwiBusyError, KiwiLimitError,  # noqa: E402
                             KiwiNetworkError, KiwiPasswordError, parse_kiwi_address)


def start_mock(port, **kw):
    opts = types.SimpleNamespace(password=kw.get("password", ""), busy=kw.get("busy", False),
                                 limit=kw.get("limit", 0))
    log, ready, stop = [], threading.Event(), threading.Event()
    th = threading.Thread(target=lambda: asyncio.run(mock_kiwi.serve(port, opts, log, ready, stop)),
                          daemon=True)
    th.start()
    ready.wait(5)
    return log, stop


def run_client(port, seconds, compression=False, password=""):
    pipe = Pipeline(48000, target_ms=400)
    closed = []
    pulled = []
    c = KiwiAudioClient("127.0.0.1", port, password=password, ident="FreeDV monitor",
                        compression=compression,
                        on_audio=lambda x, sr, rssi: pipe.feed(x, sr),
                        on_closed=lambda e: closed.append(e))
    c.tune(7177.0, "usb", 50, 3000)
    c.start()
    t0 = time.monotonic()
    nxt = t0
    while time.monotonic() - t0 < seconds and not closed:
        nxt += 0.01
        pulled.append(pipe.pull(480))  # a 48 kHz "sound card"
        time.sleep(max(0, nxt - time.monotonic()))
    c.stop()
    c.join(3)
    return c, pipe, np.concatenate(pulled), closed


def tone_check(y):
    y = y[y.size // 2:]
    assert y.size > 48000, "too little audio"
    w = np.hanning(y.size)
    sp = np.abs(np.fft.rfft(y * w)) ** 2
    fr = np.fft.rfftfreq(y.size, 1 / 48000)
    k = int(np.argmax(sp))
    peak = fr[k]
    band = sp[max(0, k - 8):k + 9].sum()
    snr = 10 * np.log10(band / (sp.sum() - band + 1e-30))
    return peak, snr


def main():
    ok = True
    print("parse:", parse_kiwi_address("http://kiwi.example.org:8073/?f=7177.5usbz10"))
    assert parse_kiwi_address("kiwi.example.org")[1] == 8073
    assert parse_kiwi_address("https://x.proxy.kiwisdr.com/")[1:3] == (443, True)

    log, stop = start_mock(18073)
    for comp in (False, True):
        c, pipe, y, closed = run_client(18073, 8, compression=comp)
        peak, snr = tone_check(y)
        sent = [m for k, m in log if k == "rx"]
        print("compression=%s: tone %.2f Hz, SNR %.1f dB, rate %.3f, rssi %.1f dBm, version %s, gaps %d, closed=%s"
              % (comp, peak, snr, c.sample_rate, c.rssi, c.version, pipe.fifo.underruns, closed))
        ok &= abs(peak - 1500) < 1 and snr > (20 if comp else 60) and pipe.fifo.underruns == 0
        ok &= closed == [None]
    print("commands sent:", sorted(set(m.split("=")[0].split(" p")[0] for m in sent)))
    ok &= any(m.startswith("SET mod=usb low_cut=50 high_cut=3000 freq=7177.000") for m in sent)
    ok &= any(m.startswith("SET ident_user=FreeDV%20monitor") for m in sent)
    ok &= sum(1 for m in sent if m == "SET keepalive") >= 7
    stop.set()

    log, stop = start_mock(18074, password="secret")
    _, _, _, closed = run_client(18074, 4, password="wrong")
    print("wrong password ->", type(closed[0]).__name__, closed[0])
    ok &= isinstance(closed[0], KiwiPasswordError)
    c, pipe, y, closed = run_client(18074, 4, password="secret")
    print("right password -> audio %d samples, closed=%s" % (y.size, closed))
    ok &= closed == [None] and np.abs(y).max() > 0.1
    stop.set()

    log, stop = start_mock(18075, busy=True)
    _, _, _, closed = run_client(18075, 4)
    print("busy ->", type(closed[0]).__name__, closed[0])
    ok &= isinstance(closed[0], KiwiBusyError)
    stop.set()

    log, stop = start_mock(18076, limit=3)
    _, _, _, closed = run_client(18076, 8)
    print("time limit ->", type(closed[0]).__name__, closed[0], "retry_ok=%s" % closed[0].retry_ok)
    ok &= isinstance(closed[0], KiwiLimitError) and not closed[0].retry_ok
    stop.set()

    _, _, _, closed = run_client(18099, 4)  # nothing listening
    print("no server ->", type(closed[0]).__name__, "retry_ok=%s" % closed[0].retry_ok)
    ok &= isinstance(closed[0], KiwiNetworkError) and closed[0].retry_ok

    print("ALL OK" if ok else "SOME CHECKS FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
