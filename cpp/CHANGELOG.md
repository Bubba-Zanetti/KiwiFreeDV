# Changes

For each new version, raise the number in `CMakeLists.txt` (`project(... VERSION ...)`) and add an entry here.

## 1.5 (2026-12-28)

- Speech level: GOOD is now centred on -26, the loudness FreeDV's own transmit AGC aims for (-32 to -20).
- Manual: how to set microphone level and transmitter drive, from FreeDV's published advice.

## 1.4 (2026-12-28)

- Speech level meter: shows how loud the decoded speech is, to help set the sender's microphone level.
- About button: what the app is for, and who made it.

## 1.3 (2026-12-28)

- Decodes RADE V1 as well as RADE V2, on USB or LSB. Choose which under Output.
- Records the received signal, and plays a recording back through the decoder or to the FreeDV app.

## 1.2 (2026-12-28)

- Help when the mouse rests on a control, a label or a reading.
- Setup guide and manual as a PDF.
- Fixed a stray mark beside the gain slider.

## 1.1 (2026-12-28)

- New dark look in the style of Windows 11.
- Fits any screen: the window shrinks in proportion if it would be too big, and opens in the middle.
- Large sync, SNR and adjustment readouts, now above the panadapter. The adjustment turns green when you are on frequency.

## 1.0 (2026-12-27)

First numbered version. Earlier builds had no number.

- Version number in the title bar and in the exe's file properties.
- Auto frequency adjust switch: decodes RADE V2 signals up to about 90 Hz off frequency.
- Adjustment line: how far to move the transmitter, in Hz and ppm.
