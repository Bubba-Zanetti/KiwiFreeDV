"""Opens the real window against the fake Kiwi with a fake sound device.

Checks that the GUI connects, shows signal and level, saves settings, and
disconnects. Needs a display (on Linux CI: xvfb-run).
"""

import os
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)
os.environ["APPDATA"] = tempfile.mkdtemp()

from test_against_mock import start_mock  # noqa: E402
import kiwi_freedv  # noqa: E402


class FakeOutput:
    """Pulls audio at 48 kHz like a sound card would."""
    pulled = 0

    def __init__(self, pipeline, idx, rate, api):
        self.p = pipeline
        self.run = True

    def start(self):
        def loop():
            nxt = time.monotonic()
            while self.run:
                nxt += 0.01
                FakeOutput.pulled += self.p.pull(480).size
                time.sleep(max(0, nxt - time.monotonic()))
        threading.Thread(target=loop, daemon=True).start()

    def close(self):
        self.run = False


kiwi_freedv.list_output_devices = lambda: [
    dict(index=0, name="Speakers", hostapi="MME", label="Speakers  [MME]", default_rate=48000, channels=2),
    dict(index=1, name="VoiceMeeter Aux Input (VB-Audio", hostapi="MME",
         label="VoiceMeeter Aux Input (VB-Audio  [MME]", default_rate=48000, channels=8),
]
kiwi_freedv.AudioOutput = FakeOutput


def main():
    log, stop = start_mock(18080)
    import tkinter as tk
    root = tk.Tk()
    app = kiwi_freedv.App(root)
    results = {}
    print("device list order:", app.dev_box["values"])
    assert app.dev_var.get().startswith("VoiceMeeter Aux Input")
    app.addr_var.set("127.0.0.1:18080")
    app.freq_var.set("14236")

    def step1():
        app.connect()
        root.after(6000, step2)

    def step2():
        results["status"] = app.status_lbl.cget("text")
        results["smeter"] = app.smeter_lbl.cget("text")
        results["level"] = app.level_lbl.cget("text")
        results["info"] = app.info_lbl.cget("text")
        app.freq_var.set("14240")
        app.apply_tuning()
        root.after(800, step3)

    def step3():
        app.disconnect()
        results["after"] = app.status_lbl.cget("text")
        app.open_list()  # the list fetch is expected to fail here (no internet) without crashing
        root.after(4000, step4)

    def step4():
        wins = [w for w in root.winfo_children() if isinstance(w, tk.Toplevel)]
        results["list_status"] = wins[0].status.cget("text") if wins else "no window"
        app.on_close()

    root.after(300, step1)
    root.mainloop()
    stop.set()
    for k, v in results.items():
        print("%-12s %s" % (k, v))
    sent = [m for k, m in log if k == "rx"]
    retune = any("freq=14240.000" in m for m in sent)
    print("retune sent:", retune, "| audio pulled by fake card: %.1f s" % (FakeOutput.pulled / 48000))
    print("settings saved:", open(kiwi_freedv.settings_path()).read()[:120].replace("\n", " "))
    ok = ("Receiving" in results["status"] and "dBm" in results["smeter"]
          and "dBFS" in results["level"] and retune)
    print("GUI OK" if ok else "GUI CHECK FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
