# PyInstaller spec for Kiwi FreeDV Feeder (build with build_exe.bat on Windows)
# -*- mode: python ; coding: utf-8 -*-
from PyInstaller.utils.hooks import collect_data_files

datas = collect_data_files("_sounddevice_data")  # bundled PortAudio DLL

a = Analysis(
    ["kiwi_freedv.py"],
    pathex=["."],
    datas=datas,
    hiddenimports=["_sounddevice_data"],
    excludes=["scipy", "matplotlib", "websockets", "tests"],
)
pyz = PYZ(a.pure)
exe = EXE(
    pyz, a.scripts, a.binaries, a.datas, [],
    name="KiwiFreeDV",
    console=False,
    upx=False,
)
