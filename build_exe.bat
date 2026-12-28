@echo off
rem Builds dist\KiwiFreeDV.exe (one file, no console window). Run run.bat once first.
cd /d "%~dp0"
if not exist .venv\Scripts\python.exe (
  echo Run run.bat once first to set up the Python environment.
  exit /b 1
)
.venv\Scripts\python.exe -m pip install pyinstaller
.venv\Scripts\python.exe -m PyInstaller --noconfirm KiwiFreeDV.spec
echo.
echo Done. The app is dist\KiwiFreeDV.exe
