# KiwiSDR FreeDV (C++)

Listens to a KiwiSDR of your choice so you can check your own FreeDV transmission on a distant receiver.
One small `KiwiFreeDV.exe`: no Python, nothing to install except FreeDV 3.0 (see below).

## Two ways to use it (the "Output" box)

**Decode RADE V2 here, or RADE V1 here, and play the speech.** The simple one: no FreeDV app and no VoiceMeeter routing.
Pick the device you want to *hear* the speech on. If ArcturusSDR's microphone path can hear that device,
wear headphones. The status area shows sync, SNR and frequency offset. RADE V2 itself only locks within about 31 Hz, so the
app corrects errors of up to about 90 Hz by itself. **Auto frequency adjust** in the status area switches that off.
Either way, the **Adjustment** line says how far to move your transmitter, and stays there after the signal ends.
It assumes the Kiwi itself is on frequency. If
you're further off than that, RADE can show IN SYNC at the wrong frequency (125 Hz away) with garbled
speech, so tune closer. RADE V1 finds signals within about 50 Hz by itself. Choose the version that is being sent; V1 and V2 can't
decode each other. 700D, 700E and 1600 aren't decoded here.

You hear nothing until a RADE signal locks. To check the audio, press **Test sound**, or press **Analog listen** to hear
the raw signal; it switches instantly, and decoding carries on in the background so the sync status keeps updating.

**Send the Kiwi's audio to the FreeDV app.** For other modes. On this PC:

- Device: `Voicemeeter AUX Input`. VAIO3 is used by the SDR programs, and B3 carries the microphone, so leave both alone.
- In VoiceMeeter, AUX should go to **B1 only**, and FreeDV's "From Radio" should be `Voicemeeter Out B1`.
- FreeDV must only listen: turn off its PTT control, and don't press PTT. Its "To Radio" output shouldn't be
  AUX, or it would be fed back to its own input.

Decoding and sending each remember their own device. Changes apply straight away, even while connected.

## Using it

1. Type a Kiwi's address (or paste its web link), or press **Public list...**, enter your grid square
   (e.g. `IO91wm`) under **My grid** and double-click one. **Sort by** starts on distance, nearest first.
   Kiwis whose owners don't allow apps are left out of the list, and the app never tries to get around that limit.
2. Set the same dial frequency and sideband (**USB** or **LSB**) you transmit on. The sideband must match, or nothing decodes.
   Pick a **Bandwidth**: the RADE V2 widths match ArcturusSDR's (RAD2U is USB here, RAD2L is LSB);
   "Medium" or "Wide" suit other modes.
3. Press **Connect**. "gaps" should stay at 0; if it climbs, raise Buffer ms.

**Panadapter:** click a signal to centre the passband on it, drag the blue edges to change the bandwidth, and use the
mouse wheel to zoom. The red line is the dial frequency. Clicking tunes in 100 Hz steps; that is close enough for auto-tuning. Some Kiwis have few waterfalls; audio still works without one.

**Speech level:** how loud the decoded speech is, before Output gain. It follows the sender's microphone level, whatever the signal
strength, so use it to set transmit audio. GOOD is an average of -32 to -20 dBFS while talking, centred on
the -26 LUFS that FreeDV's transmit AGC aims for. It can't show a clipped microphone or how hard the transmitter is driven.

**Recording:** **Record** saves the received signal, before decoding, to `Documents\KiwiFreeDV recordings` as 16-bit WAV at the
Kiwi's own rate (about 86 MB an hour). **Play recording...** puts a file back through the decoder, or on to the FreeDV app, as if
it were live. The file name holds the frequency and sideband, which the Adjustment line needs. Retuning starts a new file.

**Rig control:** press **Setup...** to connect your transceiver by CAT (the 300 or so rigs in the Hamlib library that comes with
FreeDV 3.0) or TCI (ExpertSDR, Thetis and others). Choose whether the Kiwi follows the rig, the rig follows the app, or both, and
whether the sideband goes with the frequency. The app never keys the transmitter, and doesn't retune it while it reports that it
is transmitting. Two programs can't share a serial port, so if FreeDV has the rig's port, give this app another one.

**Kiwi processing:** noise reduction, noise blanker, de-emphasis, squelch and AGC are all switched off. The app does its
own slow levelling instead. If strong signals overload, lower "Gain" next to "Kiwi AGC"; "Kiwi AGC" can be ticked if you want it.

The audio arrives a second or two late. Settings, including Kiwi passwords, are stored as plain text in
`%APPDATA%\KiwiFreeDV\settings.ini`. The app reconnects after network drops, but not after a Kiwi's own time limits.

## Running it alongside the FreeDV app

This app and FreeDV can run at the same time. Both use `librade.dll`, normally the very same file in FreeDV's folder, but
each program loads it into its own memory. They share no decoder state, so neither can disturb the other's decoding.

- **Audio:** this app has no sound input, because its signal comes over the internet; only its **Device** matters. When it
  decodes the speech itself, choose a Device that isn't carrying FreeDV's radio audio (in VoiceMeeter, a different strip).
  When it sends the Kiwi's audio to FreeDV, the two share a cable on purpose.
- **CPU:** decoding is light work. In a test on a recent laptop, two decoders running at once each needed about 1% of one core. RADE V1 takes about twice that.
- **Updates:** close this app before updating or reinstalling FreeDV. Disconnecting isn't enough: once it has started
  decoding, it holds `librade.dll` until you close it, and Windows won't replace a file that's in use. A new FreeDV may also
  bring a changed `librade.dll`; see the versions accepted below.

## RADE library

Decoding uses `librade.dll` 2.5 or a later 2.x, loaded from next to the program or from an installed FreeDV
(`C:\Program Files\FreeDV*\bin`). It is the official https://github.com/freedv/rade_c library (BSD-2-Clause).

CAT uses `libhamlib-4.dll` (https://hamlib.github.io, LGPL-2.1-or-later) from the same places. It isn't included here, and TCI doesn't need it.

## Building

Run `build.bat` (needs CMake and Visual Studio 2022 or its Build Tools). It also builds `build\Release\kiwi_probe.exe`,
a command-line test tool; run it without arguments for its commands.

The manual's source is `manual\manual.html`. After editing it, run `manual\build_manual.bat` (uses Microsoft Edge) to remake
`KiwiFreeDV Manual.pdf` in the main folder.

Copyright (C) 2026 Bubba-Zanetti. Licence: GPL-2.0-or-later, see `LICENSE-GPL-2.txt` in the main folder. The Kiwi protocol follows https://github.com/jks-prv/kiwiclient (GPL-2.0-or-later).
