# KiwiSDR FreeDV

A test tool by K6XOZ to support FreeDV testing: hear your own transmission as a distant KiwiSDR receives it.
It is an independent tool, not an official FreeDV or KiwiSDR program.
It can also stay on the same frequency as your transceiver, by CAT or TCI.

![The KiwiSDR FreeDV window, connected to a KiwiSDR on 40 metres](cpp/manual/main_rgb.png)

Decoding a test signal that is 60 Hz high:

![The Status card: in sync, SNR 18 dB, move your transmitter down 60 Hz, speech level good](cpp/manual/status.png)

The full guide is in [KiwiFreeDV Manual.pdf](KiwiFreeDV%20Manual.pdf).

## Download

Get `KiwiFreeDV.exe` and the manual from the [Releases](https://github.com/Bubba-Zanetti/KiwiFreeDV/releases) page.
It is a single program for 64-bit Windows: put it in any folder and run it. There is nothing else to install,
apart from FreeDV 3.0 if you want the app to decode RADE itself (it borrows FreeDV's `librade.dll`).
CAT rig control also borrows Hamlib's `libhamlib-4.dll` from FreeDV; TCI needs nothing extra.

Windows may warn that the program is from an unknown publisher, because it isn't code-signed. Choose
**More info**, then **Run anyway**.

## What it does

It listens to a KiwiSDR of your choice and either decodes RADE V1 or V2 itself and plays the speech, or sends the
Kiwi's audio to a sound device such as a VoiceMeeter input, so the standalone FreeDV app can decode other modes.
That lets you check your own FreeDV transmission, for example from ArcturusSDR, on a distant receiver.
The manual covers setup, VoiceMeeter routing, the panadapter, rig control and recording.

## Build it yourself

The source is in the `cpp` folder. Run `cpp\build.bat` (needs CMake and Visual Studio 2022 or its Build Tools);
it puts `KiwiFreeDV.exe` in the main folder. See [cpp/README.md](cpp/README.md) for details, and
[cpp/CHANGELOG.md](cpp/CHANGELOG.md) for what changed in each version.

## Credits and licence

The KiwiSDR protocol handling follows the open-source **kiwiclient** project by Dmitry Janushkevich,
John Seamons ZL4VO/KF6VO and contributors (https://github.com/jks-prv/kiwiclient, GPL-2.0-or-later).
RADE decoding uses FreeDV's own `librade.dll` (https://github.com/freedv/rade_c, BSD-2-Clause), which isn't included here.

Copyright (C) 2026 Bubba-Zanetti. This app is free software under the GNU General Public License version 2 or later; see `LICENSE-GPL-2.txt`.
