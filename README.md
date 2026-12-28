# KiwiSDR FreeDV

A test tool by K6XOZ to support FreeDV testing: hear your own transmission as a distant KiwiSDR receives it.
It is an independent tool, not an official FreeDV or KiwiSDR program.
It can also stay on the same frequency as your transceiver, by CAT or TCI.

![The KiwiSDR FreeDV window, connected to a KiwiSDR on 40 metres](cpp/manual/main_rgb.png)

Decoding a test signal that is 60 Hz high:

![The Status card: in sync, SNR 18 dB, move your transmitter down 60 Hz, speech level good](cpp/manual/status.png)

The full guide is in [KiwiFreeDV Manual.pdf](KiwiFreeDV%20Manual.pdf).

> **There is now a C++ version, and it's the one to use: `KiwiFreeDV.exe`.** Build it with `cpp/build.bat`. It needs no Python, can
> decode RADE V1 and V2 itself, and can record a signal to decode again later. See `cpp/README.md`. Everything below describes the original Python version.

Listens to a KiwiSDR of your choice and plays its audio into a Windows sound
device, such as a VoiceMeeter virtual input. The standalone FreeDV app then
decodes it as if it came from a radio, so you can check your own FreeDV/RADE
transmission from ArcturusSDR on a distant receiver.

## Install (once)

1. Install Python 3.12 or 3.13 from python.org. Tick "Add python.exe to PATH" in the installer.
2. Put this folder anywhere, for example `C:\KiwiFreeDV`.
3. Double-click `run.bat`. The first run installs three small libraries
   (numpy, websocket-client, sounddevice) into a private `.venv` folder, then opens the app.
   Later runs just open the app.

Optional: `build_exe.bat` makes a single `dist\KiwiFreeDV.exe` with PyInstaller (run `run.bat` once first).

## Set up the app

1. **Address:** type the Kiwi's address (`host:port`, or paste its web link; a `?f=7177usb` part fills in
   the frequency and mode), or press **Public list ...**, enter your location as `lat, lon`, sort by km and double-click one.
2. **Name shown on Kiwi:** other listeners see this. Your callsign plus "FreeDV monitor" is a friendly choice.
3. **Frequency and mode:** the same dial frequency you transmit on in ArcturusSDR, **USB**
   (FreeDV uses USB on every band). Passband 50 to 3000 Hz.
4. **Device:** pick a VoiceMeeter input that ArcturusSDR doesn't use, for example
   `VoiceMeeter VAIO3 Input [MME]` (or `VoiceMeeter Aux Input`). Leave the sample rate on "Device default".
   Use an MME entry first; if you hear gaps, try the Windows WASAPI entry for the same device.
5. Press **Connect**. Signal shows the Kiwi's S-meter; Output level should peak around -20 to -10 dBFS
   (use Output gain if not). "gaps" should stay at 0.

## Route it in VoiceMeeter Potato

On the strip you chose (VAIO3 in this example):

- Turn **off** A1 to A5, so the Kiwi audio doesn't reach your headphones (you'd hear yourself a second or two late).
- Turn **off** B1 and B2, and turn **on only B3**.
- Make sure no other strip sends to B3, so FreeDV hears only the Kiwi.

## Set up the standalone FreeDV app

- **From Radio** (receive input): `VoiceMeeter Out B3` (it may be listed as `VoiceMeeter VAIO3 Output`).
- **To Speaker/Headphones:** wherever you'd like the decoded speech. If it's your headphones,
  turn it down while you transmit.
- **Transmit side:** this FreeDV only listens. Set PTT to none, and don't point its
  "To Radio" output at any device ArcturusSDR uses as its microphone.
- **Mode:** the same mode as ArcturusSDR (RADE V1, 700D, 700E or 1600).

## Good to know

- The Kiwi's audio arrives one to two seconds late. FreeDV doesn't mind.
- Kiwi-side noise reduction, noise blanker and notch are never turned on, because they upset FreeDV.
  Kiwi AGC is on by default; turn it off and set a manual gain if a strong nearby signal pumps it.
- Audio is requested uncompressed (16-bit). The Kiwi's compressed mode is only about 20 dB clean and would hurt decoding.
- Many public Kiwis limit session length or disconnect idle listeners. The app tells you when that happens and
  doesn't reconnect after it, because those limits are the owner's rules. It does reconnect (with growing waits)
  after an ordinary network drop if that box is ticked.
- Settings, including any Kiwi passwords, are saved in plain text in `%APPDATA%\KiwiFreeDV\settings.json`.
- **Open in browser** opens the same Kiwi and frequency in your web browser, handy for checking the waterfall.

## Files

- `kiwi_freedv.py` - the app (tkinter window)
- `kiwiclient_lite.py` - KiwiSDR WebSocket client
- `audio_pipeline.py`, `resampler.py` - 12 kHz to 48 kHz resampling, buffering and clock-drift trim, sound output
- `kiwilist.py` - public receiver list (from the rx.linkfanel.net mirror of the kiwisdr.com list)
- `tests/` - a fake Kiwi server and tests (`python -m tests.test_against_mock`, needs `pip install websockets`)

## Credits and licence

The KiwiSDR protocol handling follows the open-source **kiwiclient** project by Dmitry Janushkevich,
John Seamons ZL4VO/KF6VO and contributors (https://github.com/jks-prv/kiwiclient, GPL-2.0-or-later).
RADE decoding uses FreeDV's own `librade.dll` (https://github.com/freedv/rade_c, BSD-2-Clause), which isn't included here.

Copyright (C) 2026 Bubba-Zanetti. This app is free software under the GNU General Public License version 2 or later; see `LICENSE-GPL-2.txt`.
