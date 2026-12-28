"""Kiwi audio -> resampler -> FIFO -> Windows sound device.

Part of Kiwi FreeDV Feeder. GPL-2.0-or-later.
"""

import math
import threading

import numpy as np

from resampler import AudioFifo, DriftController, StreamResampler

try:
    import sounddevice as sd
except Exception as _e:  # PortAudio missing (only expected outside Windows)
    sd = None
    SD_IMPORT_ERROR = _e
else:
    SD_IMPORT_ERROR = None


class Pipeline:
    """Resamples Kiwi audio to the output rate and buffers it for playback."""

    def __init__(self, out_rate, target_ms=400, gain_db=0.0):
        self.out_rate = float(out_rate)
        self.target = int(self.out_rate * target_ms / 1000.0)
        self.fifo = AudioFifo(capacity=self.target * 4)
        self.fifo.prebuffer_target = self.target
        self.drift = DriftController(target=self.target)
        self.res = StreamResampler()
        self.gain = 10 ** (gain_db / 20.0)
        self.in_rate = None
        self.peak_db = -120.0
        self.rms_db = -120.0
        self._lock = threading.Lock()

    def set_gain_db(self, gain_db):
        self.gain = 10 ** (float(gain_db) / 20.0)

    def reset(self):
        with self._lock:
            self.res.reset()
            self.drift.reset()
            self.fifo.clear()
            self.in_rate = None

    def feed(self, samples, in_rate):
        """Called from the network thread with float32 mono samples."""
        if samples.size == 0:
            return
        with self._lock:
            if self.in_rate is None or abs(in_rate - self.in_rate) > 1.0:
                # first block or the Kiwi changed rate: start clean
                self.res.reset()
                self.drift.reset()
                self.in_rate = float(in_rate)
            dt = samples.size / self.in_rate
            corr = self.drift.update(self.fifo.level(), dt) if not self.fifo.prebuffering else 1.0
            ratio = self.out_rate / self.in_rate * corr
            y = self.res.process(samples, ratio) * self.gain
            np.clip(y, -1.0, 1.0, out=y)
            self.fifo.write(y)
        if y.size:
            pk = float(np.max(np.abs(y)))
            rms = float(np.sqrt(np.mean(y.astype(np.float64) ** 2)))
            self.peak_db = 20 * math.log10(max(pk, 1e-6))
            self.rms_db = 20 * math.log10(max(rms, 1e-6))

    def pull(self, n):
        return self.fifo.read(n)

    def buffer_ms(self):
        return 1000.0 * self.fifo.level() / self.out_rate

    def drift_ppm(self):
        return (self.drift.correction - 1.0) * 1e6


def list_output_devices():
    """Returns a list of dicts: index, name, hostapi, label, default_rate, channels."""
    if sd is None:
        return []
    apis = sd.query_hostapis()
    out = []
    for i, d in enumerate(sd.query_devices()):
        if d["max_output_channels"] < 1:
            continue
        api = apis[d["hostapi"]]["name"]
        out.append(dict(index=i, name=d["name"], hostapi=api,
                        label="%s  [%s]" % (d["name"], api),
                        default_rate=int(d["default_samplerate"] or 48000),
                        channels=int(d["max_output_channels"])))
    return out


class AudioOutput:
    """Plays a Pipeline's FIFO on one output device (mono copied to L and R)."""

    def __init__(self, pipeline, device_index, samplerate, hostapi_name=""):
        if sd is None:
            raise RuntimeError("Sound output isn't available: %s" % SD_IMPORT_ERROR)
        self.pipeline = pipeline
        info = sd.query_devices(device_index)
        self.channels = 2 if info["max_output_channels"] >= 2 else 1
        extra = None
        if "WASAPI" in hostapi_name:
            try:
                extra = sd.WasapiSettings(auto_convert=True)
            except TypeError:
                extra = None
        self.stream = sd.OutputStream(
            device=device_index, samplerate=samplerate, channels=self.channels,
            dtype="float32", latency="high", callback=self._callback,
            extra_settings=extra)

    def _callback(self, outdata, frames, time_info, status):
        mono = self.pipeline.pull(frames)
        outdata[:] = mono[:, None]

    def start(self):
        self.stream.start()

    def close(self):
        try:
            self.stream.stop()
        finally:
            self.stream.close()
