"""A small fake KiwiSDR server for testing the client without a real Kiwi.

It follows the message flow that kiwiclient expects from a real Kiwi
(auth -> version/badp/audio_rate/sample_rate -> SND frames). It is a test
fixture only; a real Kiwi may send more messages than this.

Run:  python mock_kiwi.py [port] [--password PW] [--busy] [--limit SECONDS]
"""

import argparse
import asyncio
import struct
import time

import numpy as np
import websockets

STEP = (
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41,
    45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190,
    209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724,
    796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
    2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132,
    7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350,
    22385, 24623, 27086, 29794, 32767)
IDX = (-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8)


class AdpcmEncoder:
    def __init__(self):
        self.index = 0
        self.prev = 0

    def _enc(self, s):
        step = STEP[self.index]
        diff = int(s) - self.prev
        code = 0
        if diff < 0:
            code = 8
            diff = -diff
        delta = step >> 3
        if diff >= step:
            code |= 4; diff -= step; delta += step
        if diff >= step >> 1:
            code |= 2; diff -= step >> 1; delta += step >> 1
        if diff >= step >> 2:
            code |= 1; delta += step >> 2
        self.prev = max(-32768, min(32767, self.prev - delta if code & 8 else self.prev + delta))
        self.index = max(0, min(88, self.index + IDX[code]))
        return code

    def encode(self, samples):
        out = bytearray()
        for i in range(0, len(samples), 2):
            lo = self._enc(samples[i])
            hi = self._enc(samples[i + 1])
            out.append(lo | (hi << 4))
        return bytes(out)


def make_handler(opts, log):
    async def handler(ws):
        path = ws.request.path
        log.append(("path", path))
        rate = 12000.049
        state = dict(comp=True, mod=None, freq=None, last_ka=time.monotonic(), auth=False)
        sent_rate = False

        async def send_msg(s):
            await ws.send(b"MSG " + s.encode())

        async def reader():
            async for m in ws:
                text = m.decode() if isinstance(m, bytes) else m
                log.append(("rx", text))
                if text.startswith("SET auth"):
                    parts = dict(p.split("=", 1) for p in text.split()[2:] if "=" in p)
                    if opts.busy:
                        await send_msg("too_busy=4")
                        await ws.close()
                        return
                    if opts.password and parts.get("p") != opts.password:
                        await send_msg("badp=1")
                        await ws.close()
                        return
                    state["auth"] = True
                    await send_msg("version_maj=1 version_min=826")
                    await send_msg("badp=0")
                    await send_msg("inactivity_timeout=30")  # announced at login, like a real Kiwi may
                    await send_msg("freq_offset=0.000")
                    await send_msg("audio_rate=12000")
                    await send_msg("sample_rate=%.3f" % rate)
                elif text.startswith("SET compression="):
                    state["comp"] = text.endswith("1")
                elif text.startswith("SET mod="):
                    kv = dict(p.split("=", 1) for p in text.split()[1:])
                    state["mod"] = kv["mod"]
                    state["freq"] = float(kv["freq"])
                elif text == "SET keepalive":
                    state["last_ka"] = time.monotonic()

        async def writer():
            enc = AdpcmEncoder()
            n = 0
            seq = 0
            start = None
            while True:
                await asyncio.sleep(0.02)
                if state["mod"] is None:
                    continue
                if start is None:
                    start = time.monotonic()
                now = time.monotonic()
                if now - state["last_ka"] > 5:
                    log.append(("kick", "no keepalive"))
                    await ws.close()
                    return
                if opts.limit and now - start > opts.limit:
                    await send_msg("inactivity_timeout_msg=1")
                    await asyncio.sleep(0.2)
                    await ws.close()
                    return
                want = int((now - start) * rate)
                while n + 512 <= want:
                    t = np.arange(n, n + 512) / rate
                    x = (0.3 * np.sin(2 * np.pi * 1500.0 * t) * 32767).astype(np.int16)
                    flags = 0
                    if state["comp"]:
                        flags |= 0x10
                        data = enc.encode(x)
                    else:
                        data = x.astype(">i2").tobytes()
                    smeter = int((-80.0 + 127) * 10)
                    frame = b"SND" + struct.pack("<BI", flags, seq) + struct.pack(">H", smeter) + data
                    await ws.send(frame)
                    n += 512
                    seq += 1

        r = asyncio.create_task(reader())
        w = asyncio.create_task(writer())
        done, pending = await asyncio.wait({r, w}, return_when=asyncio.FIRST_COMPLETED)
        for p in pending:
            p.cancel()

    return handler


async def serve(port, opts, log, ready=None, stop=None):
    async with websockets.serve(make_handler(opts, log), "127.0.0.1", port, max_size=None):
        if ready:
            ready.set()
        if stop:
            while not stop.is_set():
                await asyncio.sleep(0.1)
        else:
            await asyncio.Future()


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("port", type=int, nargs="?", default=8073)
    ap.add_argument("--password", default="")
    ap.add_argument("--busy", action="store_true")
    ap.add_argument("--limit", type=float, default=0)
    o = ap.parse_args()
    asyncio.run(serve(o.port, o, []))
