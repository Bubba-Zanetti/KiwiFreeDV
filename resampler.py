"""Streaming resampler and audio FIFO with clock-drift control.

The KiwiSDR sends audio at its own rate (about 12 kHz, e.g. 12000.05 Hz),
while the sound card (or VoiceMeeter) runs at 48 kHz from a different clock.
StreamResampler converts between any two rates with a windowed-sinc kernel,
and DriftController nudges the ratio by a few ppm so the FIFO between the
network thread and the audio callback stays near its target fill.

Part of Kiwi FreeDV Feeder. GPL-2.0-or-later.
"""

import threading

import numpy as np


class StreamResampler:
    """Arbitrary-ratio streaming resampler (Kaiser-windowed sinc).

    process(x, ratio) takes a block of input samples and returns the output
    samples, where ratio = output_rate / input_rate. The ratio may change
    a little from block to block (for drift correction) without clicks.
    """

    def __init__(self, half_taps=24, cutoff=0.45, beta=8.0, phases=1024):
        self.N = int(half_taps)
        self.P = int(phases)
        self.cutoff = float(cutoff)  # in cycles per input sample (< 0.5)
        k = np.arange(-self.N + 1, self.N + 1)  # 2N taps
        self._k = k
        frac = np.arange(self.P + 1)[:, None] / self.P
        u = frac - k[None, :]  # distance from each tap, in input samples
        fc = self.cutoff
        h = 2 * fc * np.sinc(2 * fc * u)
        r = np.clip(u / self.N, -1.0, 1.0)
        w = np.i0(beta * np.sqrt(1.0 - r * r)) / np.i0(beta)
        tab = h * w
        tab /= tab.sum(axis=1, keepdims=True)  # unity DC gain at every phase
        self._tab = tab.astype(np.float64)
        self.reset()

    def reset(self):
        # Pre-fill with zeros so the first output is aligned to the first input.
        self._buf = np.zeros(self.N - 1, dtype=np.float64)
        self._t = float(self.N - 1)  # position of next output, in buffer samples

    def process(self, x, ratio):
        x = np.asarray(x, dtype=np.float64)
        if x.size:
            self._buf = np.concatenate((self._buf, x))
        step = 1.0 / float(ratio)
        last = len(self._buf) - 1 - self.N  # highest usable floor(t)
        if self._t > last:
            return np.zeros(0, dtype=np.float32)
        count = int(np.floor((last + 1 - self._t) / step - 1e-9)) + 1
        t = self._t + step * np.arange(count)
        # guard against float rounding at the end
        t = t[np.floor(t) <= last]
        n = np.floor(t).astype(np.int64)
        frac = t - n
        ph = frac * self.P
        i = np.floor(ph).astype(np.int64)
        a = (ph - i)[:, None]
        wts = self._tab[i] * (1.0 - a) + self._tab[i + 1] * a
        idx = n[:, None] + self._k[None, :]
        y = np.einsum("ij,ij->i", self._buf[idx], wts)
        t_next = (t[-1] + step) if t.size else self._t
        # drop samples no longer needed
        keep_from = int(np.floor(t_next)) - self.N + 1
        if keep_from > 0:
            self._buf = self._buf[keep_from:]
            t_next -= keep_from
        self._t = t_next
        return y.astype(np.float32)


class AudioFifo:
    """Thread-safe float32 FIFO between the network thread and audio callback."""

    def __init__(self, capacity):
        self._cap = int(capacity)
        self._data = np.zeros(self._cap, dtype=np.float32)
        self._r = 0
        self._n = 0
        self._lock = threading.Lock()
        self.underruns = 0
        self.overflows = 0
        self.prebuffering = True
        self.prebuffer_target = 0

    def level(self):
        with self._lock:
            return self._n

    def clear(self):
        with self._lock:
            self._r = 0
            self._n = 0
            self.prebuffering = True

    def write(self, x):
        x = np.asarray(x, dtype=np.float32)
        with self._lock:
            if x.size > self._cap:
                x = x[-self._cap:]
            free = self._cap - self._n
            if x.size > free:  # overflow: drop the oldest audio
                drop = x.size - free
                self._r = (self._r + drop) % self._cap
                self._n -= drop
                self.overflows += 1
            w = (self._r + self._n) % self._cap
            first = min(x.size, self._cap - w)
            self._data[w:w + first] = x[:first]
            if first < x.size:
                self._data[:x.size - first] = x[first:]
            self._n += x.size
            if self.prebuffering and self._n >= self.prebuffer_target:
                self.prebuffering = False

    def read(self, count):
        """Return exactly `count` samples, padding with silence on underrun."""
        out = np.zeros(count, dtype=np.float32)
        with self._lock:
            if self.prebuffering:
                return out
            take = min(count, self._n)
            first = min(take, self._cap - self._r)
            out[:first] = self._data[self._r:self._r + first]
            if first < take:
                out[first:take] = self._data[:take - first]
            self._r = (self._r + take) % self._cap
            self._n -= take
            if take < count:
                self.underruns += 1
                self.prebuffering = True  # wait for the buffer to refill
        return out


class DriftController:
    """PI controller that trims the resampling ratio to hold the FIFO fill.

    Returns a correction factor near 1.0 (limited to +/- max_ppm). Above 1
    means "produce more output samples" (buffer is running low).
    """

    def __init__(self, target, max_ppm=2000.0, kp_ppm_per_target=400.0,
                 ki_ppm_per_target_sec=20.0, smooth_sec=2.0):
        self.target = float(target)
        self.max = max_ppm * 1e-6
        self.kp = kp_ppm_per_target * 1e-6 / self.target
        self.ki = ki_ppm_per_target_sec * 1e-6 / self.target
        self.smooth_sec = smooth_sec
        self.reset()

    def reset(self):
        self._avg = None
        self._integ = 0.0
        self.correction = 1.0

    def update(self, fill, dt):
        if self._avg is None:
            self._avg = float(fill)
        a = min(1.0, dt / self.smooth_sec)
        self._avg += a * (fill - self._avg)
        err = self.target - self._avg
        self._integ += self.ki * err * dt
        self._integ = max(-self.max, min(self.max, self._integ))
        c = self.kp * err + self._integ
        c = max(-self.max, min(self.max, c))
        self.correction = 1.0 + c
        return self.correction
